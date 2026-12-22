package io.github.tomthe.photomosaic

import android.graphics.Bitmap
import android.graphics.RectF
import android.os.Looper
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.lifecycle.ViewModelProvider
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.work.testing.TestListenableWorkerBuilder
import androidx.work.testing.WorkManagerTestInitHelper
import io.github.tomthe.photomosaic.ui.centredCrop
import io.github.tomthe.photomosaic.ui.dragCrop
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

/** Walks through the app and saves a screenshot of every step to build/screenshots. */
@RunWith(AndroidJUnit4::class)
@Config(qualifiers = "w448dp-h998dp-xhdpi")
class ScreensTest {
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
        shot("4_setup")
        rule.onNodeWithText("Allow mirrored photos").performScrollTo()
        shot("5_setup_lower")
        rule.onNodeWithText("Add to queue").performClick()
        until(20_000) { vm.projects.all.value.isNotEmpty() }
        val id = vm.projects.all.value.first().id
        until(60_000) {
            // The test WorkManager may or may not have run the job already.
            if (vm.projects[id]!!.status == Status.QUEUED) runBlocking { TestListenableWorkerBuilder<MosaicWorker>(app).build().doWork() }
            vm.projects[id]!!.status in listOf(Status.DONE, Status.FAILED)
        }
        assertEquals(vm.projects[id]!!.error, Status.DONE, vm.projects[id]!!.status)
        shot("6_home")

        rule.onNodeWithText("tiles, adaptive", substring = true).performClick()
        until(20_000) { rule.onAllNodesWithContentDescription("Mosaic").fetchSemanticsNodes().isNotEmpty() && vm.screen == Screen.Result(id) }
        shot("7_result")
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
    }

    @Test
    fun cropStaysInsideThePicture() {
        val full = RectF(0f, 0f, 1f, 1f)
        assertEquals(.5f, centredCrop(2f, 1f).width(), 1e-4f)
        assertEquals(full, dragCrop(full, 0, 0, .3f, -.2f, null))
        val r = java.util.Random(1)
        for (ratio in listOf(null, .5f, 1f, 2f)) {
            var c = if (ratio == null) full else centredCrop(1f, ratio)
            repeat(2000) {
                c = dragCrop(c, r.nextInt(3) - 1, r.nextInt(3) - 1, r.nextFloat() - .5f, r.nextFloat() - .5f, ratio)
                assertTrue("$c", c.left >= -1e-3 && c.top >= -1e-3 && c.right <= 1.001f && c.bottom <= 1.001f && c.width() > .01f && c.height() > .01f)
                if (ratio != null) assertEquals(ratio, c.width() / c.height(), .02f)
            }
        }
    }
}
