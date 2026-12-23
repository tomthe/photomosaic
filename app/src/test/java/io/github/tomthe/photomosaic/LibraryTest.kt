package io.github.tomthe.photomosaic

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ImageDecoder
import android.graphics.Paint
import android.net.Uri
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs

@RunWith(AndroidJUnit4::class)
class LibraryTest {
    private val app = ApplicationProvider.getApplicationContext<App>()

    @Test
    fun indexIsReusedAndFollowsTheLibrary() = runBlocking {
        FakeGallery.install(60)
        val photos = Library.query(app)
        assertEquals(60, photos.size)
        Library.sync(app, photos) {}
        assertEquals(0, Library.outdated(app, photos).size)
        assertEquals(1, Library.outdated(app, listOf(photos[0].copy(modified = 5))).size)
        val file = File(app.filesDir, "index.bin")
        val size = file.length()
        Library.sync(app, photos.drop(3)) {}
        assertEquals(photos.take(3), Library.outdated(app, photos))
        assertEquals("A few deleted photos are no reason to rewrite the index", size, file.length())
        Library.sync(app, photos) {}
        assertEquals(0, Library.outdated(app, photos).size)
        Library.sync(app, photos.take(10)) {}
        assertEquals(50, Library.outdated(app, photos).size)
        assertTrue(file.length() < size / 4)
        assertEquals(20, Library.select(photos, MosaicSettings(albums = setOf(1))).size)
    }

    @Test
    fun matchingWorksWhileThePhotosAreIndexed() = runBlocking {
        FakeGallery.install(400)
        val photos = Library.query(app)
        Library.sync(app, photos.take(40)) {}
        val target = FakeGallery.target()
        val indexing = async(Dispatchers.Default) {
            Library.sync(app, photos) {}
            Library.sync(app, photos.take(100)) {}  // rewrites the file
        }
        var rounds = 0
        while (!indexing.isCompleted || rounds == 0) {
            val r = Engine.match(app, target, MosaicSettings(tiles = 30, maxUses = 3), emptyList(), photos) { _, _ -> true }!!
            assertTrue(r.tiles.size in 20..40)
            Renderer(app).sketch(r, 200)
            rounds++
        }
        indexing.await()
        println("Mosaics while indexing: $rounds")
        assertEquals(300, Library.outdated(app, photos).size)
    }

    @Test
    fun onlyTheLatestPhotosAreIndexed() = runBlocking {
        FakeGallery.install(60)
        val all = Library.query(app)
        assertEquals(all.sortedByDescending { it.taken }, all)
        Library.setLimit(app, 20)
        val latest = Library.latest(all)
        assertEquals(all.take(20), latest)
        Library.sync(app, latest, all) {}
        assertEquals(all.drop(20), Library.outdated(app, all))
        Library.sync(app, Library.latest(all, 30), all) {}
        Library.sync(app, latest, all) {}
        assertEquals("Choosing fewer photos doesn't throw away what is there", all.drop(30), Library.outdated(app, all))
        Library.loadLimit(app)
        assertEquals(20, Library.limit.value)
        assertEquals(all, Library.latest(all, 0))
        assertEquals(all, Library.latest(all, 100))
    }

    @Test
    fun theOriginalPhotoIsRecognised() {
        fun id(s: String) = Library.id(Uri.parse(s))
        assertEquals(1000000123, id("content://media/picker/0/com.android.providers.media.photopicker/media/1000000123"))
        assertEquals(77, id("content://media/external/images/media/77"))
        assertEquals(42, id("content://com.android.providers.media.documents/document/image%3A42"))
        assertEquals(0, id("content://com.example.files/document/42"))
        assertEquals(0, id("content://media/picker/0/com.example.cloud/media/abc"))
    }

    /** A picture without any symmetry. */
    private fun picture(w: Int, h: Int) = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888).also { b ->
        Canvas(b).apply {
            drawColor(Color.rgb(200, 180, 90))
            drawRect(0f, 0f, w * .5f, h * .3f, Paint().apply { color = Color.rgb(30, 60, 160) })
            drawRect(w * .7f, h * .6f, w.toFloat(), h.toFloat(), Paint().apply { color = Color.rgb(160, 30, 40) })
        }
    }

    private fun jpeg(b: Bitmap) = ByteArrayOutputStream().also { b.compress(Bitmap.CompressFormat.JPEG, 92, it) }.toByteArray()

    /** Adds an EXIF block with a preview as cameras do. */
    private fun withExif(photo: ByteArray, preview: ByteArray, orientation: Int, saved: String, taken: String): File {
        val t = ByteBuffer.allocate(200 + preview.size).order(ByteOrder.LITTLE_ENDIAN)
        fun entry(tag: Int, type: Int, count: Int, value: Int) { t.putShort(tag.toShort()).putShort(type.toShort()).putInt(count).putInt(value) }
        t.put("II".toByteArray()).putShort(42).putInt(8)
        t.putShort(3)                      // 8: main image
        entry(0x0112, 3, 1, orientation)
        entry(0x0132, 2, 20, 110)
        entry(0x8769, 4, 1, 50)
        t.putInt(68)
        t.putShort(1)                      // 50: details
        entry(0x9003, 2, 20, 130)
        t.putInt(0)
        t.putShort(3)                      // 68: preview
        entry(0x0103, 3, 1, 6)
        entry(0x0201, 4, 1, 150)
        entry(0x0202, 4, 1, preview.size)
        t.putInt(0)
        t.put("$saved\u0000".toByteArray()).put("$taken\u0000".toByteArray()).put(preview)
        val block = "Exif\u0000\u0000".toByteArray() + t.array().copyOf(t.position())
        val size = block.size + 2
        return File(app.cacheDir, "exif.jpg").apply {
            writeBytes(photo.copyOf(2) + byteArrayOf(-1, 0xE1.toByte(), (size shr 8).toByte(), size.toByte()) + block + photo.drop(2).toByteArray())
        }
    }

    @Test
    fun previewsInsidePhotosAreUsedIfTheyCanBeTrusted() {
        FakeGallery.install(1)
        val uri = Library.uri(1)
        fun preview(f: File): Bitmap? { FakeGallery.replace(f); return Library.embeddedPreview(app, uri) }
        val photo = jpeg(picture(800, 600)); val small = jpeg(picture(160, 120))
        val now = "2024:05:01 10:20:30"
        for (orientation in 1..8) {
            val f = withExif(photo, small, orientation, now, now)
            val a = preview(f)
            assertNotNull("orientation $orientation", a)
            val b = Library.decode(ImageDecoder.createSource(f), 160)
            assertEquals(b.width to b.height, a!!.width to a.height)
            val p = Library.pixels(a); val q = Library.pixels(b)
            val d = p.indices.sumOf { i -> listOf(0, 8, 16).sumOf { abs((p[i] shr it and 255) - (q[i] shr it and 255)) } } / (p.size * 3.0)
            assertTrue("orientation $orientation differs by $d", d < 3)
        }
        assertNull("edited later", preview(withExif(photo, small, 1, "2024:05:02 09:00:00", now)))
        assertNull("other shape", preview(withExif(photo, jpeg(picture(160, 90)), 1, now, now)))
        assertNull("too small", preview(withExif(photo, jpeg(picture(80, 60)), 1, now, now)))
        assertNull("no preview", preview(File(app.cacheDir, "plain.jpg").apply { writeBytes(photo) }))
    }

    @Test
    fun dataOfVersion1StillLoads() {
        val s = json.decodeFromString<MosaicSettings>("""{"style":"GRID","tiles":90,"lines":0.7,"recolor":0.2,"maxTilt":5.0,"variation":0.1,"mirror":false,"maxUses":2,"zoom":1.5,"lively":0.4,"albums":[3],"maxAgeYears":1}""")
        assertEquals(MosaicSettings(Style.GRID, 90, .7f, .2f, 5f, .1f, false, 2, .4f, .4f, setOf(3), 1), s)
        val turned = s.copy(style = Style.OBJECTS, maxTilt = 180f)
        assertEquals(180f, turned.engineParams()[3])
        assertEquals("Whole photos aren't turned upside down", 25f, turned.with(Style.COLLAGE).engineParams()[3])
        val few = s.copy(tiles = 7)
        assertEquals("A few pieces say nothing", 40, few.with(Style.SEGMENTS).tiles)
        assertEquals(7, few.with(Style.SEGMENTS).copy(tiles = 60).with(Style.OBJECTS).with(Style.COLLAGE).tiles)
        assertEquals(60, few.with(Style.SEGMENTS).copy(tiles = 60).with(Style.OBJECTS).with(Style.SEGMENTS).tiles)
        assertEquals(few.with(Style.OBJECTS), json.decodeFromString<MosaicSettings>(json.encodeToString(MosaicSettings.serializer(), few.with(Style.OBJECTS))))
        val r = json.decodeFromString<MosaicResult>("""{"aspect":1.5,"tiles":[{"cx":0.5,"cy":0.33,"w":1.0,"h":0.66,"a":0.0,"poly":[],"cands":[{"id":7,"x":0.5,"y":0.5,"s":0.9,"t":0.0,"m":0,"g":1.1,"my":100.0,"dy":3.0,"db":1.0,"dr":-1.0,"e":50.0}]}]}""")
        assertEquals(22, r.tiles[0].pack().size)
        assertEquals(false, r.overlapping)
    }
}
