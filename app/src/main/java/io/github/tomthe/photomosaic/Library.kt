package io.github.tomthe.photomosaic

import android.Manifest
import android.content.ContentUris
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.ColorSpace
import android.graphics.ImageDecoder
import android.net.Uri
import android.os.Build
import android.provider.MediaStore
import android.util.Log
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.launch
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.max
import kotlin.math.roundToInt

const val OUTPUT_ALBUM = "Photomosaic"

data class Photo(val id: Long, val modified: Long, val taken: Long, val albumId: Long, val album: String)
data class Album(val id: Long, val name: String, val count: Int)

data class IndexState(val total: Int = 0, val done: Int = 0, val running: Boolean = false)

object Library {
    val index = MutableStateFlow(IndexState())

    fun uri(id: Long): Uri = ContentUris.withAppendedId(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, id)

    val permission =
        if (Build.VERSION.SDK_INT >= 33) Manifest.permission.READ_MEDIA_IMAGES else Manifest.permission.READ_EXTERNAL_STORAGE

    /** False as well when only selected photos were shared with the app. */
    fun hasFullAccess(context: Context) = context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    /** Every photo on the device except mosaics saved by this app. */
    fun query(context: Context): List<Photo> {
        val m = MediaStore.Images.Media.EXTERNAL_CONTENT_URI
        val columns = arrayOf(
            MediaStore.Images.Media._ID, MediaStore.Images.Media.DATE_MODIFIED, MediaStore.Images.Media.DATE_TAKEN,
            MediaStore.Images.Media.BUCKET_ID, MediaStore.Images.Media.BUCKET_DISPLAY_NAME,
        )
        val result = ArrayList<Photo>()
        context.contentResolver.query(m, columns, null, null, "${MediaStore.Images.Media._ID} DESC")?.use { c ->
            while (c.moveToNext()) {
                val album = c.getString(4) ?: "Other"
                if (album == OUTPUT_ALBUM) continue
                val modified = c.getLong(1)
                val taken = c.getLong(2).takeIf { it > 0 } ?: (modified * 1000)
                result += Photo(c.getLong(0), modified, taken, c.getLong(3), album)
            }
        }
        return result
    }

    fun albums(photos: List<Photo>) = photos.groupBy { it.albumId }
        .map { (id, p) -> Album(id, p.first().album, p.size) }.sortedByDescending { it.count }

    fun select(photos: List<Photo>, s: MosaicSettings, now: Long = System.currentTimeMillis()): List<Photo> {
        val oldest = if (s.maxAgeYears > 0) now - s.maxAgeYears * 365L * 24 * 3600 * 1000 else Long.MIN_VALUE
        return photos.filter { (s.albums.isEmpty() || it.albumId in s.albums) && it.taken >= oldest }
    }

    /** Decodes with EXIF orientation applied so that the longer side is at most [size] pixels. */
    fun decode(context: Context, uri: Uri, size: Int, mutable: Boolean = false): Bitmap =
        decode(ImageDecoder.createSource(context.contentResolver, uri), size, mutable)

    fun decode(source: ImageDecoder.Source, size: Int, mutable: Boolean = false): Bitmap =
        ImageDecoder.decodeBitmap(source) { d, info, _ ->
            d.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
            d.isMutableRequired = mutable
            d.setTargetColorSpace(ColorSpace.get(ColorSpace.Named.SRGB))
            val longest = max(info.size.width, info.size.height)
            if (longest > size) {
                val k = size.toFloat() / longest
                d.setTargetSize(
                    (info.size.width * k).roundToInt().coerceAtLeast(1),
                    (info.size.height * k).roundToInt().coerceAtLeast(1),
                )
            }
        }

    fun pixels(b: Bitmap) = IntArray(b.width * b.height).also { b.getPixels(it, 0, b.width, 0, 0, b.width, b.height) }

    /** Photos missing from the index or changed since they were indexed. */
    fun outdated(context: Context, photos: List<Photo>): List<Photo> {
        val e = Engine.entries(Engine.handle(context))
        val known = HashMap<Long, Long>(e.size)
        for (i in e.indices step 2) known[e[i]] = e[i + 1]
        return photos.filter { known[it.id] != it.modified }
    }

    suspend fun sync(context: Context, photos: List<Photo>, onProgress: suspend (Float) -> Unit) {
        val handle = Engine.handle(context)
        if (hasFullAccess(context)) Engine.retain(handle, LongArray(photos.size) { photos[it].id })
        val todo = outdated(context, photos)
        val before = photos.size - todo.size
        index.value = IndexState(photos.size, before, todo.isNotEmpty())
        val next = AtomicInteger()
        val done = AtomicInteger()
        try {
            coroutineScope {
                repeat(Runtime.getRuntime().availableProcessors().coerceIn(2, 6)) {
                    launch(Dispatchers.IO) {
                        while (true) {
                            ensureActive()
                            val p = todo.getOrNull(next.getAndIncrement()) ?: break
                            val b = try {
                                decode(context, uri(p.id), 256)
                            } catch (e: SecurityException) {
                                throw e  // access was withdrawn, which says nothing about the photo
                            } catch (e: Exception) {
                                // Recorded as unusable below, otherwise it would be retried forever.
                                Log.w("Mosaic", "Can't read photo ${p.id}", e)
                                null
                            }
                            Engine.add(handle, p.id, p.modified, b?.let(::pixels), b?.width ?: 0, b?.height ?: 0)
                            b?.recycle()
                            val n = done.incrementAndGet()
                            if (n % 10 == 0 || n == todo.size) {
                                index.value = IndexState(photos.size, before + n, true)
                                onProgress(n.toFloat() / todo.size)
                            }
                        }
                    }
                }
            }
        } finally {
            index.value = IndexState(photos.size, before + done.get(), false)
        }
    }
}
