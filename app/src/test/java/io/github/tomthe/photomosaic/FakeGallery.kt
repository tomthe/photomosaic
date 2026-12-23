package io.github.tomthe.photomosaic

import android.Manifest
import android.app.Application
import android.content.ContentProvider
import android.content.ContentUris
import android.content.ContentValues
import android.content.pm.ProviderInfo
import android.content.res.AssetFileDescriptor
import android.database.Cursor
import android.database.MatrixCursor
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ImageDecoder
import android.graphics.Paint
import android.graphics.Path
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.MediaStore
import androidx.test.core.app.ApplicationProvider
import org.robolectric.Shadows.shadowOf
import org.robolectric.shadows.ShadowContentResolver
import java.io.File
import kotlin.random.Random

/** Stands in for MediaStore: real photos from $MOSAIC_PHOTOS if set, otherwise generated pictures. */
class FakeGallery(private var files: List<File>) : ContentProvider() {
    override fun onCreate() = true
    override fun query(uri: Uri, projection: Array<String>?, s: String?, a: Array<String>?, o: String?): Cursor {
        val c = MatrixCursor(projection!!)
        files.indices.forEach { i ->
            c.addRow(projection.map {
                when (it) {
                    MediaStore.Images.Media._ID -> i + 1L
                    MediaStore.Images.Media.DATE_MODIFIED -> 1_700_000_000L
                    MediaStore.Images.Media.DATE_TAKEN -> System.currentTimeMillis() - i * 86_400_000L
                    MediaStore.Images.Media.BUCKET_ID -> (i % 3).toLong()
                    else -> listOf("Camera", "Holiday", "WhatsApp Images")[i % 3]
                }
            })
        }
        return c
    }
    override fun openAssetFile(uri: Uri, mode: String) =
        AssetFileDescriptor(ParcelFileDescriptor.open(files[ContentUris.parseId(uri).toInt() - 1], ParcelFileDescriptor.MODE_READ_ONLY), 0, -1)
    override fun getType(uri: Uri) = "image/jpeg"
    override fun insert(uri: Uri, v: ContentValues?) = null
    override fun delete(uri: Uri, s: String?, a: Array<String>?) = 0
    override fun update(uri: Uri, v: ContentValues?, s: String?, a: Array<String>?) = 0

    companion object {
        private lateinit var installed: FakeGallery

        /** Leaves a single photo in the gallery. */
        fun replace(photo: File) { installed.files = listOf(photo) }

        fun install(count: Int) {
            val app = ApplicationProvider.getApplicationContext<Application>()
            shadowOf(app).grantPermissions(Manifest.permission.READ_MEDIA_IMAGES)
            // Every test starts with an index of its own.
            Engine::class.java.getDeclaredField("handle").apply { isAccessible = true }.setLong(null, 0)
            val dir = System.getProperty("photos.dir").orEmpty()
            val files = if (dir.isNotEmpty()) File(dir).listFiles()!!.sorted().take(count) else generate(app, count)
            // Robolectric's native graphics must be initialised by one thread before several use them.
            Library.pixels(Library.decode(ImageDecoder.createSource(files[0]), 64))
            installed = FakeGallery(files).apply { attachInfo(app, ProviderInfo().apply { authority = "media" }) }
            ShadowContentResolver.registerProviderInternal("media", installed)
        }

        private fun generate(app: Application, count: Int): List<File> {
            val r = Random(7)
            fun color() = Color.rgb(r.nextInt(256), r.nextInt(256), r.nextInt(256))
            return List(count) { i ->
                val b = Bitmap.createBitmap(if (i % 3 == 0) 300 else 400, if (i % 3 == 0) 400 else 300, Bitmap.Config.ARGB_8888)
                val c = Canvas(b)
                c.drawColor(color())
                repeat(3) { c.drawRect(r.nextFloat() * 300, r.nextFloat() * 300, 400f, 400f, Paint().apply { color = color() }) }
                if (i % 2 == 1) {  // something that can be cut out
                    val (w, h) = 60 + r.nextFloat() * 60 to 45 + r.nextFloat() * 50
                    c.rotate(r.nextFloat() * 180, b.width / 2f, b.height / 2f)
                    c.drawOval(b.width / 2 - w, b.height / 2 - h, b.width / 2 + w, b.height / 2 + h, Paint(Paint.ANTI_ALIAS_FLAG).apply { color = color() })
                }
                File(app.cacheDir, "p$i.jpg").also { f -> f.outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 90, it) } }
            }
        }

        /** Sky, a sloping horizon and a disc, or the picture named by $MOSAIC_TARGET. */
        fun target(): Bitmap {
            System.getenv("MOSAIC_TARGET")?.let { return Library.decode(ImageDecoder.createSource(File(it)), 1200) }
            val b = Bitmap.createBitmap(800, 600, Bitmap.Config.ARGB_8888)
            val c = Canvas(b)
            c.drawColor(Color.rgb(60, 90, 140))
            val ground = Path().apply { moveTo(0f, 600f); lineTo(0f, 400f); lineTo(800f, 250f); lineTo(800f, 600f) }
            c.drawPath(ground, Paint().apply { color = Color.rgb(190, 160, 110) })
            c.drawCircle(500f, 220f, 120f, Paint().apply { color = Color.rgb(230, 230, 220) })
            return b
        }
    }
}
