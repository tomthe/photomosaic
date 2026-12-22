package io.github.tomthe.photomosaic

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.RectF
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.work.ListenableWorker
import androidx.work.testing.TestListenableWorkerBuilder
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import kotlin.math.abs

/** Runs the real worker, engine and renderer on a fake photo library. */
@RunWith(AndroidJUnit4::class)
class PipelineTest {
    private val app = ApplicationProvider.getApplicationContext<App>()

    private fun work() = runBlocking {
        assertEquals(ListenableWorker.Result.success(), TestListenableWorkerBuilder<MosaicWorker>(app).build().doWork())
    }

    /** Mean absolute difference per channel on a coarse grid. */
    private fun difference(a: Bitmap, b: Bitmap): Double {
        fun small(x: Bitmap): IntArray {  // halving averages properly, one big step would skip pixels
            var s = Bitmap.createScaledBitmap(x, 768, 768, true)
            while (s.width > 12) s = Bitmap.createScaledBitmap(s, s.width / 2, s.height / 2, true)
            return Library.pixels(s)
        }
        val p = small(a); val q = small(b)
        return p.indices.sumOf { i -> listOf(0, 8, 16).sumOf { abs((p[i] shr it and 255) - (q[i] shr it and 255)) } } / (p.size * 3.0)
    }

    @Test
    fun queueIsWorkedOffAndMosaicsResembleTheTarget() {
        FakeGallery.install(600)
        val target = FakeGallery.target()
        val jobs = Style.entries.map { app.projects.create(target, MosaicSettings(style = it, tiles = 80), listOf(FocusSpot(.62f, .27f, .15f))) }
        val broken = app.projects.create(target, MosaicSettings(albums = setOf(99)), emptyList())
        work()
        assertEquals(Status.FAILED, app.projects[broken.id]!!.status)
        for (j in jobs) {
            val p = app.projects[j.id]!!
            val style = j.settings.style
            assertEquals("$style: ${p.error}", Status.DONE, p.status)
            assertTrue("$style has ${p.tileCount} tiles", p.tileCount in 65..95)
            val m = BitmapFactory.decodeFile(app.projects.mosaic(j.id).path)
            assertEquals(OUTPUT_PIXELS.toDouble(), m.width.toDouble() * m.height, 2e4)
            File(System.getProperty("shots.dir")!!).apply { mkdirs() }.resolve("mosaic_$style.jpg").outputStream().use {
                Bitmap.createScaledBitmap(m, 1000, 1000 * m.height / m.width, true).compress(Bitmap.CompressFormat.JPEG, 90, it)
            }
            val d = difference(m, target)
            println("$style: ${p.tileCount} tiles, difference $d")
            assertTrue("$style differs by $d", d < 25)
        }
        assertEquals(null, app.projects.nextQueued())
    }

    @Test
    fun swappingATileOnlyChangesItsSurroundings() = swap(Style.ADAPTIVE)

    @Test
    fun swappingACollagePhotoKeepsTheOnesOnTop() = swap(Style.COLLAGE)

    private fun swap(style: Style) = runBlocking {
        FakeGallery.install(200)
        val p = app.projects.create(FakeGallery.target(), MosaicSettings(tiles = 40, style = style), emptyList())
        work()
        val r = app.projects.result(p.id)!!
        val renderer = Renderer(app)
        val before = renderer.createBitmap(r.aspect, 300_000)
        renderer.draw(r, before)
        val tile = r.tiles[17]
        val swapped = r.withPick(17, 3)
        val region = Renderer.bounds(tile, before.width.toFloat()).apply { inset(-2f, -2f) }
        val patched = before.copy(Bitmap.Config.ARGB_8888, true)
        renderer.draw(swapped, patched, region)
        val full = renderer.createBitmap(r.aspect, 300_000)
        renderer.draw(swapped, full)
        val a = Library.pixels(before); val b = Library.pixels(patched); val c = Library.pixels(full)
        val grown = RectF(region).apply { inset(-1f, -1f) }
        var changed = 0; var wrong = 0; var worst = 0
        for (i in a.indices) {
            if (a[i] != b[i]) { changed++; assertTrue(grown.contains((i % before.width).toFloat(), (i / before.width).toFloat())) }
            val off = (0..16 step 8).maxOf { abs((b[i] shr it and 255) - (c[i] shr it and 255)) }
            worst = maxOf(worst, off)
            if (off > 3) wrong++
        }
        assertTrue(changed > 1000)
        // Edges cut off by the region are antialiased slightly differently.
        assertTrue("$wrong pixels differ from a full redraw, by up to $worst", wrong < 150 && worst < 50)
        if (style == Style.ADAPTIVE) assertEquals(17, r.tileAt(tile.cx, tile.cy))
    }

    @Test
    fun indexIsReusedAndFollowsTheLibrary() = runBlocking {
        FakeGallery.install(60)
        val photos = Library.query(app)
        assertEquals(60, photos.size)
        Library.sync(app, photos) {}
        assertEquals(0, Library.outdated(app, photos).size)
        assertEquals(1, Library.outdated(app, listOf(photos[0].copy(modified = 5))).size)
        Library.sync(app, photos.take(10)) {}
        assertEquals(50, Library.outdated(app, photos).size)
        assertEquals(20, Library.select(photos, MosaicSettings(albums = setOf(1))).size)
    }
}
