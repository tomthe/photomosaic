package io.github.tomthe.photomosaic

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.work.ListenableWorker
import androidx.work.testing.TestListenableWorkerBuilder
import androidx.work.testing.WorkManagerTestInitHelper
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import kotlin.math.abs
import kotlin.math.hypot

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
        val jobs = (Style.entries - Style.OBJECTS).map { app.projects.create(target, MosaicSettings(style = it, tiles = 80), listOf(FocusSpot(.62f, .27f, .15f))) }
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
        findObjects(photos)
        for (style in Style.entries) for (n in if (style == Style.OBJECTS) listOf(10, 20) else listOf(1, 2, 5, 12)) {
            val r = Engine.match(app, target, MosaicSettings(style = style, tiles = n), emptyList(), photos) { _, _ -> true }!!
            val holes = (0..40).sumOf { y -> (0..40).count { x -> r.tileAt(.001f + x * .02495f, (.001f + y * .02495f) * bottom) < 0 } }
            if (style.pieces) {
                // The only objects in this gallery are twenty ovals.
                val (more, open) = if (style == Style.OBJECTS) 60 to .3 else 25 to .06
                assertTrue("$style with ${r.tiles.size} pieces instead of $n", r.tiles.size in n / 2..n + more)
                assertTrue("$style with $n tiles has $holes holes", holes < 41 * 41 * open)
            } else {
                // Not every number makes an even grid.
                assertEquals("$style", n.toDouble(), r.tiles.size.toDouble(), if (style == Style.GRID) 1.0 else 0.0)
                assertEquals("$style with $n tiles has holes", 0, holes)
            }
            if (n == 5 || n == 10) assertEquals(OUTPUT_PIXELS.toDouble(), Renderer(app).draw(r).run { width.toDouble() * height }, 2e4)
        }
    }

    @Test
    fun swappingATileOnlyChangesItsSurroundings() = swap(Style.ADAPTIVE)

    @Test
    fun swappingACollagePhotoKeepsTheOnesOnTop() = swap(Style.COLLAGE)

    @Test
    fun swappingAPieceOfAPhoto() = swap(Style.SEGMENTS)

    @Test
    fun swappingAnObject() = swap(Style.OBJECTS, 60)

    private fun findObjects(photos: List<Photo>) = runBlocking {
        val reports = ArrayList<Int>()
        Objects.find(app, photos) { reports += it.done }
        assertEquals("The first one lets the notification appear", (0..photos.size).toList(), reports)
    }

    private fun swap(style: Style, count: Int = 200) = runBlocking {
        FakeGallery.install(count)
        if (style == Style.OBJECTS) Library.query(app).let { Library.sync(app, it) {}; findObjects(it) }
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
        assertTrue("${changed.size} pixels changed", changed.size > if (style.pieces) 100 else 500)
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
    fun aMarkedPlaceGetsAPieceEvenIfThereAreFew() = runBlocking {
        FakeGallery.install(200)
        val photos = Library.query(app)
        Library.sync(app, photos) {}
        Engine.findSegments(app, photos) { _, _ -> true }
        // Three large areas and eight equal spots.
        val target = Bitmap.createBitmap(800, 600, Bitmap.Config.ARGB_8888)
        val c = Canvas(target)
        fun paint(r: Int, g: Int, b: Int) = Paint().apply { color = Color.rgb(r, g, b) }
        c.drawColor(Color.rgb(60, 90, 160))
        c.drawRect(0f, 420f, 800f, 600f, paint(30, 30, 30))
        c.drawRect(0f, 0f, 220f, 460f, paint(220, 120, 50))
        val spots = List(8) { 300f + it % 4 * 130 to 120f + it / 4 * 170 }
        for ((x, y) in spots) c.drawCircle(x, y, 40f, paint(170, 200, 220))
        val without = spots.filter { (x, y) ->
            val r = Engine.match(app, target, MosaicSettings(style = Style.SEGMENTS, tiles = 6), listOf(FocusSpot(x / 800, y / 800, .06f)), photos) { _, _ -> true }!!
            r.tiles.none { hypot(it.cx - x / 800, it.cy - y / 800) < .03f }
        }
        assertEquals(emptyList<Any>(), without)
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
    fun theSearchForObjectsCanBePausedAndGoesOn() = runBlocking {
        FakeGallery.install(80)
        WorkManagerTestInitHelper.initializeTestWorkManager(app)
        val photos = Library.query(app)
        suspend fun search() = assertEquals(ListenableWorker.Result.success(), TestListenableWorkerBuilder<ObjectWorker>(app).build().doWork())
        Library.prefs(app).edit().putBoolean("objects", true).apply()
        Objects.load(app)
        search()  // photos that aren't in the index yet are left for later
        assertEquals(Search(80), Objects.search.value)

        Library.sync(app, photos) {}
        val album = setOf(1L)
        Objects.first.value = MosaicSettings(albums = album)
        val searching = async(Dispatchers.Default) { search() }
        Objects.search.first { it.done >= 5 }
        Objects.want(app, false)
        searching.await()
        val half = Objects.search.value
        assertTrue("$half", half.done in 5..60 && !half.running && !half.complete && half.found > 0)
        val left = Objects.left(app, photos)
        assertEquals(80 - half.done, left.size)
        assertTrue("Photos of the chosen album come first", photos.count { it !in left && it.albumId in album } >= minOf(half.done, 20))
        search()
        assertEquals("Nothing happens while it is paused", half, Objects.search.value)

        // What is there can be used already.
        val target = FakeGallery.target()
        val settings = MosaicSettings(style = Style.OBJECTS, tiles = 20)
        val r = Engine.match(app, target, settings, emptyList(), photos) { _, _ -> true }!!
        val known = photos.filter { it !in left }.map { it.id }.toSet()
        assertTrue(r.ground != null && r.tiles.all { t -> t.cands.all { it.id in known && it.cut.size >= 6 } })

        Library.prefs(app).edit().putBoolean("objects", true).apply()
        Objects.load(app)
        search()
        val all = Objects.search.value
        assertTrue("$all", all.complete && !all.running && all.found > half.found && all.found >= 25)
        assertEquals(0, Objects.left(app, photos).size)
        Objects.count(app, photos.take(10))
        assertEquals(10, Objects.search.value.total)
        Objects.first.value = MosaicSettings()
        Objects.want(app, false)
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
