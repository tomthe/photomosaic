package io.github.tomthe.photomosaic

import android.graphics.Bitmap
import android.os.Looper
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.lifecycle.ViewModelProvider
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.work.WorkManager
import androidx.work.testing.WorkManagerTestInitHelper
import kotlinx.coroutines.delay
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.ExternalResource
import org.junit.rules.RuleChain
import org.junit.runner.RunWith
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.io.File
import kotlin.concurrent.thread

/** Walks through the app and saves a screenshot of every step to build/screenshots. */
@RunWith(AndroidJUnit4::class)
@Config(qualifiers = "w448dp-h998dp-xhdpi")
class ScreensTest {
    // Keep this the only test here: view models of a second one would get the application object of the first.

    private val app get() = ApplicationProvider.getApplicationContext<App>()
    private val rule = createAndroidComposeRule<MainActivity>()

    @get:Rule
    val chain: RuleChain = RuleChain.outerRule(object : ExternalResource() {
        override fun before() {
            WorkManagerTestInitHelper.initializeTestWorkManager(app)
            FakeGallery.install(300)
        }
    }).around(rule)

    /** Like waitUntil, but also runs what background work has posted to the main thread. */
    private fun until(millis: Long, condition: () -> Boolean) =
        rule.waitUntil(millis) { shadowOf(Looper.getMainLooper()).idle(); condition() }

    /** Lets the search for objects run, which waits while the battery is low. */
    private fun charge() = WorkManager.getInstance(rule.activity).getWorkInfosForUniqueWork(ObjectWorker.NAME).get()
        .filter { !it.state.isFinished }.forEach { WorkManagerTestInitHelper.getTestDriver(rule.activity)!!.setAllConstraintsMet(it.id) }

    private fun shot(name: String) {
        repeat(5) { rule.waitForIdle(); Thread.sleep(100); shadowOf(Looper.getMainLooper()).idle() }  // images load in the background
        rule.waitForIdle()
        File(System.getProperty("shots.dir")!!).apply { mkdirs() }.resolve("$name.png").outputStream().use {
            rule.runOnUiThread {
                val v = rule.activity.window.decorView
                val b = Bitmap.createBitmap(v.width, v.height, Bitmap.Config.ARGB_8888)
                v.draw(android.graphics.Canvas(b))
                b.compress(Bitmap.CompressFormat.PNG, 100, it)
            }
        }
    }

    @Test
    fun drawCropQueueAndSwap() {
        val vm = ViewModelProvider(rule.activity)[MainViewModel::class.java]
        until(10_000) { vm.photos.isNotEmpty() }
        shot("1_home_empty")

        rule.onNodeWithText("Draw").performClick()
        rule.onAllNodesWithContentDescription("Colour")[7].performClick()
        rule.onNodeWithContentDescription("Drawing area").performTouchInput {
            swipe(Offset(width * .2f, height * .3f), Offset(width * .8f, height * .7f), 300)
        }
        shot("2_draw")
        rule.onNodeWithText("Next").performClick()
        until(10_000) { vm.screen == Screen.Setup }
        val drawn = vm.target!!
        assertEquals(0xFFC62828.toInt(), drawn.getPixel(drawn.width / 2, drawn.height / 2))
        rule.runOnUiThread { vm.back(); vm.back() }

        // Normally reached through the system photo picker.
        rule.runOnUiThread { vm.source = FakeGallery.target(); vm.open(Screen.Crop) }
        rule.onNodeWithText("3:4").performClick()
        shot("3_crop")
        rule.onNodeWithText("Next").performClick()
        until(10_000) { vm.screen == Screen.Setup }
        assertEquals(.75f, vm.target!!.width.toFloat() / vm.target!!.height, .01f)
        rule.runOnUiThread { vm.focus = emptyList(); vm.settings = MosaicSettings(tiles = 60) }
        rule.onNodeWithContentDescription("Picture, tap important areas").performTouchInput { click(center) }
        until(5_000) { vm.focus.size == 1 }
        fun previewReady() = until(60_000) { vm.preview?.photos == 300 && !vm.previewing && vm.previewNote == null }
        previewReady()
        shot("4_setup")
        rule.onNodeWithContentDescription("Tiles").performSemanticsAction(SemanticsActions.SetProgress) { it(5f) }
        until(5_000) { vm.settings.tiles == 6 }
        until(60_000) { !vm.previewing && vm.preview!!.result.tiles.size == 6 }
        until(60_000) { vm.preview!!.sharp }
        shot("4_setup_few")
        rule.runOnUiThread { vm.settings = vm.settings.copy(tiles = 60) }
        until(60_000) { !vm.previewing && vm.preview!!.result.tiles.size in 50..70 }
        // Another layout suggests another number, but only to those who haven't chosen one.
        rule.runOnUiThread { vm.settings = vm.settings.copy(tiles = 150) }
        rule.onNodeWithText("Segments").performScrollTo().performClick()
        until(60_000) { !vm.previewing && vm.preview?.result?.ground != null && vm.previewNote == null && vm.preview!!.sharp }
        assertEquals(Style.SEGMENTS to 40, vm.settings.style to vm.settings.tiles)
        shot("4_setup_segments")
        rule.onNodeWithText("Adaptive").performClick()
        assertEquals(150, vm.settings.tiles)
        rule.runOnUiThread { vm.settings = vm.settings.copy(tiles = 60) }
        until(60_000) { !vm.previewing && vm.preview!!.result.ground == null && vm.preview!!.result.tiles.size in 50..70 }
        val promised = vm.preview!!.result
        rule.onNodeWithText("Allow mirrored photos").performScrollTo()
        shot("5_setup_lower")
        rule.onNodeWithText("Add to queue").performClick()
        until(20_000) { vm.projects.all.value.isNotEmpty() }
        val id = vm.projects.all.value.first().id
        until(60_000) {
            vm.projects[id]!!.status in listOf(Status.DONE, Status.FAILED)
        }
        assertEquals(vm.projects[id]!!.error, Status.DONE, vm.projects[id]!!.status)
        assertEquals(promised, vm.projects.result(id))
        shot("6_home")

        rule.onNodeWithText("tiles, adaptive", substring = true).performClick()
        until(20_000) { rule.onAllNodesWithContentDescription("Mosaic").fetchSemanticsNodes().isNotEmpty() && vm.screen == Screen.Result(id) }
        shot("7_result")
        fun finished() = until(60_000) { SemanticsProperties.Disabled !in rule.onNodeWithText("100 %").fetchSemanticsNode().config }
        finished()
        rule.onNodeWithContentDescription("Mosaic").performTouchInput { click(center) }
        until(10_000) { rule.onAllNodesWithContentDescription("Candidate 3").fetchSemanticsNodes().isNotEmpty() }
        val revision = vm.projects[id]!!.revision
        rule.onNodeWithContentDescription("Candidate 3").performClick()
        until(20_000) { vm.projects[id]!!.revision > revision }
        assertEquals(1, vm.projects.result(id)!!.tiles.count { it.pick == 2 })
        shot("8_swapped")
        rule.onNodeWithText("Done").performClick()
        rule.onNodeWithText("100 %").performClick()
        shot("9_zoomed")
        rule.onNodeWithText("Fit").performClick()
        rule.onNodeWithContentDescription("Overlay the original").performTouchInput { click(center) }
        shot("10_overlay")

        // A mosaic can be looked at before it is drawn.
        vm.projects.create(vm.target!!, vm.settings, vm.focus, vm.preview)
        rule.runOnUiThread { vm.back() }
        shot("11_waiting")
        rule.onNodeWithText("Waiting").performClick()
        until(20_000) { rule.onAllNodesWithText("waiting in the queue", substring = true).fetchSemanticsNodes().isNotEmpty() }
        shot("12_sketch")
        rule.onNodeWithContentDescription("Mosaic").performTouchInput { click(center) }
        rule.onAllNodesWithText("Other photos for this tile").assertCountEquals(0)
        MosaicWorker.start(app)
        finished()
        rule.onAllNodesWithText("Sketch", substring = true).assertCountEquals(0)
        rule.onNodeWithContentDescription("More").performClick()
        rule.onNodeWithText("Details").performClick()
        rule.onNodeWithText("Chosen from 300 photos", substring = true).assertExists()
        rule.onNodeWithText("Drawn in", substring = true).assertExists()
        rule.onNodeWithText("Close").performClick()

        // The app can be restricted to the latest photos.
        rule.runOnUiThread { while (vm.screen != Screen.Home) vm.back() }
        rule.onNodeWithText("All 300 photos on this phone").assertExists()
        rule.onNodeWithText("Change").performClick()
        rule.onNodeWithContentDescription("Number of photos").performSemanticsAction(SemanticsActions.SetProgress) { it(0f) }
        rule.onNodeWithText("The latest 100 photos").assertExists()
        shot("13_latest")
        rule.onNodeWithText("Use these").performClick()
        rule.onNodeWithText("The latest 100 of 300 photos").assertExists()
        assertEquals(vm.library.take(100), vm.photos)
        rule.runOnUiThread { vm.useLatest(0) }
        assertEquals(300, vm.photos.size)

        // Objects have to be cut out first. What was found so far can be used at any time.
        rule.runOnUiThread { vm.useLatest(100); vm.remix(vm.projects[id]!!) }
        until(20_000) { vm.screen == Screen.Setup && !vm.previewing }
        rule.runOnUiThread { vm.settings = vm.settings.copy(tiles = 150) }
        rule.onNodeWithText("Objects").performScrollTo().performClick()
        assertEquals(130, vm.settings.tiles)
        until(20_000) { vm.previewNote == "No objects have been found in these photos yet" }
        rule.onNodeWithText("Objects have to be cut out", substring = true).performScrollTo()
        shot("15_objects_start")
        rule.onNodeWithText("Start").performClick()
        rule.onNodeWithText("the battery isn't low", substring = true).assertExists()
        charge()
        until(60_000) { vm.previewNote == "Made from the objects found so far" && !vm.previewing && Objects.search.value.done >= 30 }
        shot("16_objects_running")
        rule.onNodeWithText("Pause").performScrollTo().performClick()
        until(20_000) { !Objects.search.value.running && !vm.previewing }
        rule.onNodeWithText("Paused", substring = true).assertExists()
        val searched = Objects.search.value.done
        assertTrue("$searched", searched in 30..99)
        lateinit var cut: MosaicResult
        rule.runOnUiThread { cut = vm.preview!!.result; vm.enqueue() }  // in one go, as the preview may still change
        until(60_000) { vm.projects.all.value.let { it.size == 3 && it.first().status == Status.DONE } }
        assertEquals("The mosaic is what the preview showed", cut, vm.projects.result(vm.projects.all.value.first().id))
        shot("17_objects_home")
        rule.onNodeWithText("Continue").performClick()
        charge()
        until(60_000) { Objects.search.value.complete }
        rule.onAllNodesWithText("Pause").assertCountEquals(0)
        rule.runOnUiThread { vm.useLatest(0) }

        // While photos are being indexed, the preview makes do with those that are ready.
        runBlocking { Library.sync(app, vm.photos.take(100)) {} }
        assertEquals(200, Library.outdated(app, vm.photos).size)
        val indexing = thread { runBlocking { Library.sync(app, vm.photos) { delay(1500) } } }
        rule.runOnUiThread { vm.remix(vm.projects[id]!!) }
        until(20_000) { vm.previewNote == "Made from the photos indexed so far" }
        val partial = vm.preview!!
        assertTrue(indexing.isAlive)
        shot("14_indexing")
        previewReady()
        assertTrue(vm.preview !== partial)
        assertEquals(0, Library.outdated(app, vm.photos).size)
    }
}
