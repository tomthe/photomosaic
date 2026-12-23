package io.github.tomthe.photomosaic

import android.Manifest
import android.content.ContentUris
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ColorSpace
import android.graphics.ImageDecoder
import android.graphics.Matrix
import android.media.ExifInterface
import android.net.Uri
import android.os.Build
import android.provider.MediaStore
import android.util.Log
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import java.nio.ByteBuffer
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.roundToInt

const val OUTPUT_ALBUM = "Photomosaic"

data class Photo(val id: Long, val modified: Long, val taken: Long, val albumId: Long, val album: String)
data class Album(val id: Long, val name: String, val count: Int)

data class IndexState(val total: Int = 0, val done: Int = 0, val running: Boolean = false)

object Library {
    val index = MutableStateFlow(IndexState())

    /** The app only deals with this many of the latest photos, 0 = all. Raising it is what costs time and storage. */
    val limit: StateFlow<Int> get() = chosenLimit
    private val chosenLimit = MutableStateFlow(0)

    fun prefs(context: Context) = context.getSharedPreferences("settings", Context.MODE_PRIVATE)
    fun loadLimit(context: Context) { chosenLimit.value = prefs(context).getInt("latest", 0) }
    fun setLimit(context: Context, count: Int) {
        prefs(context).edit().putInt("latest", count).apply()
        chosenLimit.value = count
    }

    /** What the limit leaves of the photos on the device. */
    fun latest(all: List<Photo>, count: Int = limit.value) = if (count in 1..<all.size) all.take(count) else all

    fun uri(id: Long): Uri = ContentUris.withAppendedId(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, id)

    val permission =
        if (Build.VERSION.SDK_INT >= 33) Manifest.permission.READ_MEDIA_IMAGES else Manifest.permission.READ_EXTERNAL_STORAGE

    /** False as well when only selected photos were shared with the app. */
    fun hasFullAccess(context: Context) = context.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    /**
     * The MediaStore id of a picture that was chosen with the photo picker or in a file dialog, 0 if its address doesn't
     * tell.
     */
    fun id(uri: Uri): Long = when (uri.authority) {
        MediaStore.AUTHORITY -> uri.lastPathSegment
        "com.android.providers.media.documents" -> uri.lastPathSegment?.substringAfter("image:")
        else -> null
    }?.toLongOrNull() ?: 0

    /** Every photo on the device except mosaics saved by this app, the latest first. */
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
        return result.sortedByDescending { it.taken }
    }

    fun albums(photos: List<Photo>) = photos.groupBy { it.albumId }
        .map { (id, p) -> Album(id, p.first().album, p.size) }.sortedByDescending { it.count }

    fun select(photos: List<Photo>, s: MosaicSettings, now: Long = System.currentTimeMillis()): List<Photo> {
        val oldest = if (s.maxAgeYears > 0) now - s.maxAgeYears * 365L * 24 * 3600 * 1000 else Long.MIN_VALUE
        return photos.filter { (s.albums.isEmpty() || it.albumId in s.albums) && it.taken >= oldest }
    }

    /** Decodes so that the longer side is at most [size] pixels. */
    fun decode(source: ImageDecoder.Source, size: Int): Bitmap = decode(source) { w, h -> size.toFloat() / max(w, h) }

    /**
     * Decodes with EXIF orientation applied, reduced by the factor [scale] returns for the full size. The result is
     * always opaque and has 8 bits per channel.
     */
    fun decode(source: ImageDecoder.Source, scale: (Int, Int) -> Float): Bitmap {
        val b = ImageDecoder.decodeBitmap(source) { d, info, _ ->
            d.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
            d.setTargetColorSpace(ColorSpace.get(ColorSpace.Named.SRGB))
            val (w, h) = info.size.width to info.size.height
            val k = scale(w, h)
            if (k < 1) d.setTargetSize((w * k).roundToInt().coerceAtLeast(1), (h * k).roundToInt().coerceAtLeast(1))
        }
        if (!b.hasAlpha() && b.config == Bitmap.Config.ARGB_8888) return b
        val plain = Bitmap.createBitmap(b.width, b.height, Bitmap.Config.ARGB_8888)
        Canvas(plain).apply { drawColor(Color.WHITE); drawBitmap(b, 0f, 0f, null) }
        b.recycle()
        return plain
    }

    fun source(context: Context, uri: Uri) = ImageDecoder.createSource(context.contentResolver, uri)

    /**
     * The small preview that cameras store inside a photo, or null if it can't stand in for the photo. Reading it
     * takes a fraction of the time needed for the whole file.
     */
    fun embeddedPreview(context: Context, uri: Uri): Bitmap? = try {
        context.contentResolver.openInputStream(uri)?.buffered()?.use {
            it.mark(2)
            val jpeg = it.read() == 0xFF && it.read() == 0xD8
            it.reset()
            if (jpeg) embeddedPreview(ExifInterface(it)) else null
        }
    } catch (e: SecurityException) {
        throw e
    } catch (e: Exception) {
        null
    }

    private fun embeddedPreview(e: ExifInterface): Bitmap? {
        // Editors often keep the preview of the unedited photo. Compared to the minute, as saving takes a moment.
        val taken = e.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL)?.take(16)
        if (taken == null || taken != e.getAttribute(ExifInterface.TAG_DATETIME)?.take(16)) return null
        val w = e.getAttributeInt(ExifInterface.TAG_IMAGE_WIDTH, 0)
        val h = e.getAttributeInt(ExifInterface.TAG_IMAGE_LENGTH, 0)
        val b = decode(ImageDecoder.createSource(ByteBuffer.wrap(e.thumbnailBytes ?: return null)), 256)
        // A different shape means that it is cropped or has black bars.
        if (w == 0 || h == 0 || max(b.width, b.height) < 128 || abs(b.width.toFloat() * h / (b.height.toFloat() * w) - 1) > .02f) return null
        return upright(b, e.getAttributeInt(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL))
    }

    private fun upright(b: Bitmap, orientation: Int): Bitmap {
        val mirrored = orientation in listOf(
            ExifInterface.ORIENTATION_FLIP_HORIZONTAL, ExifInterface.ORIENTATION_FLIP_VERTICAL,
            ExifInterface.ORIENTATION_TRANSPOSE, ExifInterface.ORIENTATION_TRANSVERSE,
        )
        val angle = when (orientation) {
            ExifInterface.ORIENTATION_ROTATE_180, ExifInterface.ORIENTATION_FLIP_VERTICAL -> 180f
            ExifInterface.ORIENTATION_ROTATE_90, ExifInterface.ORIENTATION_TRANSVERSE -> 90f
            ExifInterface.ORIENTATION_ROTATE_270, ExifInterface.ORIENTATION_TRANSPOSE -> 270f
            else -> 0f
        }
        if (!mirrored && angle == 0f) return b
        return Bitmap.createBitmap(b, 0, 0, b.width, b.height, Matrix().apply { if (mirrored) postScale(-1f, 1f); postRotate(angle) }, true)
    }

    fun pixels(b: Bitmap) = IntArray(b.width * b.height).also { b.getPixels(it, 0, b.width, 0, 0, b.width, b.height) }

    /** Photos missing from the index or changed since they were indexed, or searched for [objects]. */
    fun outdated(context: Context, photos: List<Photo>, objects: Boolean = false): List<Photo> {
        val e = Engine.entries(Engine.handle(context), objects)
        val known = HashMap<Long, Long>(e.size)
        for (i in e.indices step 3) known[e[i]] = e[i + 1]
        return photos.filter { known[it.id] != it.modified }
    }

    /** Brings the index up to date for [photos], the first ones first. Only what isn't in [present] any more is removed. */
    suspend fun sync(context: Context, photos: List<Photo>, present: List<Photo> = photos, onProgress: suspend (Float) -> Unit) {
        val handle = Engine.handle(context)
        if (hasFullAccess(context)) Engine.retain(handle, LongArray(present.size) { present[it].id })
        val todo = outdated(context, photos)
        val before = photos.size - todo.size
        index.value = IndexState(photos.size, before, todo.isNotEmpty())
        val next = AtomicInteger()
        val done = AtomicInteger()
        try {
            coroutineScope {
                repeat(Runtime.getRuntime().availableProcessors().coerceIn(2, 8)) {
                    launch(Dispatchers.IO) {
                        while (true) {
                            ensureActive()
                            val p = todo.getOrNull(next.getAndIncrement()) ?: break
                            val b = try {
                                embeddedPreview(context, uri(p.id)) ?: decode(source(context, uri(p.id)), 256)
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
