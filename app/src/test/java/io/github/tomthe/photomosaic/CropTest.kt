package io.github.tomthe.photomosaic

import android.graphics.RectF
import androidx.test.ext.junit.runners.AndroidJUnit4
import io.github.tomthe.photomosaic.ui.centredCrop
import io.github.tomthe.photomosaic.ui.dragCrop
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class CropTest {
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
