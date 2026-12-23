package io.github.tomthe.photomosaic

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.RectF
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.work.ListenableWorker
import androidx.work.testing.TestListenableWorkerBuilder
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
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
            // Pieces are only added as long as they improve something, and there isn't much to improve in this picture.
            assertTrue("$style has ${p.tileCount} tiles", p.tileCount in (if (style.pieces) 40 else 65)..95)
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
    fun aFewTilesCoverThePictureToo() = runBlocking {
        FakeGallery.install(40)
        val photos = Library.query(app)
        Library.sync(app, photos) {}
        val target = FakeGallery.target()
        val bottom = target.height / target.width.toFloat()
        assertTrue(Engine.findSegments(app, photos) { _, _ -> true })
        for (style in Style.entries) for (n in listOf(1, 2, 5, 12)) {
            val r = Engine.match(app, target, MosaicSettings(style = style, tiles = n), emptyList(), photos) { _, _ -> true }!!
            val holes = (0..40).sumOf { y -> (0..40).count { x -> r.tileAt(.001f + x * .02495f, (.001f + y * .02495f) * bottom) < 0 } }
            if (style.pieces) {
                assertTrue("$style with ${r.tiles.size} pieces instead of $n", r.tiles.size in n / 2..n + 25)
                assertTrue("$style with $n tiles has $holes holes", holes < 41 * 41 * .06)
            } else {
                // Not every number makes an even grid.
                assertEquals("$style", n.toDouble(), r.tiles.size.toDouble(), if (style == Style.GRID) 1.0 else 0.0)
                assertEquals("$style with $n tiles has holes", 0, holes)
            }
            if (n == 5) assertEquals(OUTPUT_PIXELS.toDouble(), Renderer(app).draw(r).run { width.toDouble() * height }, 2e4)
        }
    }

    @Test
    fun swappingATileOnlyChangesItsSurroundings() = swap(Style.ADAPTIVE)

    @Test
    fun swappingACollagePhotoKeepsTheOnesOnTop() = swap(Style.COLLAGE)

    @Test
    fun swappingAPieceOfAPhoto() = swap(Style.SEGMENTS)

    private fun swap(style: Style) = runBlocking {
        FakeGallery.install(200)
        // Without tilt nothing but the overlap tells a collage from the other styles.
        val p = app.projects.create(FakeGallery.target(), MosaicSettings(tiles = 40, style = style, maxTilt = 0f), emptyList())
        work()
        val r = app.projects.result(p.id)!!
        assertEquals(style >= Style.COLLAGE, r.overlapping)
        val renderer = Renderer(app)
        val before = renderer.draw(r, 300_000)
        val tile = r.tiles[17]
        val swapped = r.withPick(17, 3)
        val patched = before.copy(Bitmap.Config.ARGB_8888, true)
        renderer.redraw(swapped, 17, patched)
        val a = Library.pixels(before); val b = Library.pixels(patched)
        assertArrayEquals("Differs from a full redraw", Library.pixels(renderer.draw(swapped, 300_000)), b)
        // The shadow of a piece reaches a little farther than its outline.
        val reach = if (style.pieces) .008f * before.width else 2f
        val around = RectF()
        for (k in listOf(0, 3)) around.union(Renderer.bounds(tile, before.width.toFloat(), tile.cands[k]))
        around.inset(-reach, -reach)
        val changed = a.indices.filter { a[it] != b[it] }
        assertTrue("${changed.size} pixels changed", changed.size > if (style.pieces) 100 else 1000)
        assertTrue(changed.all { around.contains((it % before.width).toFloat(), (it / before.width).toFloat()) })
        if (style == Style.ADAPTIVE) assertEquals(17, r.tileAt(tile.cx, tile.cy))
        val d = difference(renderer.sketch(r, 632), before)
        assertTrue("The sketch differs by $d", d < 4)
    }

    @Test
    fun thePictureItselfIsNotUsed() = runBlocking {
        FakeGallery.install(120)
        val photos = Library.query(app)
        Library.sync(app, photos) {}
        Engine.findSegments(app, photos) { _, _ -> true }
        val own = photos[30].id
        val target = Library.decode(Library.source(app, Library.uri(own)), 600)
        for (style in listOf(Style.ADAPTIVE, Style.SEGMENTS)) {
            fun used(own: Long) = Engine.match(app, target, MosaicSettings(style = style, tiles = 12), emptyList(), photos, own) { _, _ -> true }!!
                .tiles.any { t -> t.cands.any { it.id == photos[30].id } }
            assertTrue("$style", used(0))
            assertTrue("$style", !used(own))
        }
    }

    @Test
    fun segmentsAreFoundOnceAndCanBeInterrupted() = runBlocking {
        FakeGallery.install(200)
        val photos = Library.query(app)
        Library.sync(app, photos) {}
        var asked = 0
        assertEquals(false, Engine.findSegments(app, photos) { _, _ -> asked++ < 0 })
        val seen = ArrayList<Float>()
        assertTrue(Engine.findSegments(app, photos) { _, f -> seen.add(f) })
        assertTrue("$seen", seen.isNotEmpty() && seen == seen.sorted())
        assertTrue(Engine.findSegments(app, photos) { _, _ -> error("Everything has been found already") })
    }

    @Test
    fun aFinishedPreviewIsOnlyDrawn() = runBlocking {
        FakeGallery.install(120)
        val photos = Library.query(app)
        Library.sync(app, photos) {}
        val settings = MosaicSettings(tiles = 30)
        val target = FakeGallery.target()
        val r = Engine.match(app, target, settings, emptyList(), photos) { _, _ -> true }!!
        val marked = r.withPick(5, 2)  // recognisable: matching never returns another pick than 0
        val p = app.projects.create(target, settings, emptyList(), Preview(marked, Renderer(app).sketch(marked, 500), 120, 77))
        assertEquals(r.tiles.size, p.tileCount)
        work()
        assertEquals(Status.DONE, app.projects[p.id]!!.status)
        assertEquals(marked, app.projects.result(p.id))
        assertEquals(77, app.projects[p.id]!!.matchMillis)
        assertEquals(null, Engine.match(app, target, settings, emptyList(), photos) { _, _ -> false })
    }
}
