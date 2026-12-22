package io.github.tomthe.photomosaic.ui

import android.graphics.RectF
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.drag
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChange
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import io.github.tomthe.photomosaic.MainViewModel
import kotlin.math.abs
import kotlin.math.min

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun BackBar(title: String, onBack: () -> Unit, actions: @Composable RowScope.() -> Unit = {}) = TopAppBar(
    { Text(title) }, navigationIcon = { IconButton(onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") } }, actions = actions,
)

/** Largest centred rectangle with a pixel aspect ratio, in fractions of the picture. */
fun centredCrop(imageAspect: Float, wanted: Float): RectF {
    val w = min(1f, wanted / imageAspect)
    val h = min(1f, imageAspect / wanted)
    return RectF((1 - w) / 2, (1 - h) / 2, (1 + w) / 2, (1 + h) / 2)
}

/** Drags the edges flagged by [ex], [ey] (-1, 0, 1; both 0 moves everything). Fractions; [ratio] = width / height or null. */
fun dragCrop(r: RectF, ex: Int, ey: Int, dx: Float, dy: Float, ratio: Float?, minSize: Float = .08f): RectF {
    if (ex == 0 && ey == 0) {
        val x = dx.within(-r.left, 1 - r.right)
        val y = dy.within(-r.top, 1 - r.bottom)
        return RectF(r.left + x, r.top + y, r.right + x, r.bottom + y)
    }
    if (ratio == null) return RectF(
        if (ex < 0) (r.left + dx).within(0f, r.right - minSize) else r.left,
        if (ey < 0) (r.top + dy).within(0f, r.bottom - minSize) else r.top,
        if (ex > 0) (r.right + dx).within(r.left + minSize, 1f) else r.right,
        if (ey > 0) (r.bottom + dy).within(r.top + minSize, 1f) else r.bottom,
    )
    // Fixed ratio: the opposite corner, or the centre of the opposite edge, stays where it is.
    val grow = if (ex != 0) ex * dx else ey * dy * ratio
    val roomX = when { ex > 0 -> 1 - r.left; ex < 0 -> r.right; else -> 2 * min(r.centerX(), 1 - r.centerX()) }
    val roomY = when { ey > 0 -> 1 - r.top; ey < 0 -> r.bottom; else -> 2 * min(r.centerY(), 1 - r.centerY()) }
    val most = min(roomX, roomY * ratio)
    val w = (r.width() + grow).within(min(minSize, most), most)
    val h = w / ratio
    val left = when { ex > 0 -> r.left; ex < 0 -> r.right - w; else -> r.centerX() - w / 2 }
    val top = when { ey > 0 -> r.top; ey < 0 -> r.bottom - h; else -> r.centerY() - h / 2 }
    return RectF(left, top, left + w, top + h)
}

// Rounding can put the limits in the wrong order by a hair, which coerceIn() refuses.
private fun Float.within(lo: Float, hi: Float) = maxOf(lo, minOf(this, hi))

@Composable
fun CropScreen(vm: MainViewModel) {
    val source = vm.source ?: return
    val image = remember(source) { source.asImageBitmap() }
    val aspect = source.width.toFloat() / source.height
    var crop by remember(source) { mutableStateOf(RectF(0f, 0f, 1f, 1f)) }
    var ratio by remember(source) { mutableStateOf<Float?>(null) }
    var busy by remember { mutableStateOf(false) }
    Scaffold(
        topBar = { BackBar("Crop", vm::back) { TextButton({ busy = true; vm.useCrop(crop) }, enabled = !busy) { Text("Next") } } },
        bottomBar = {
            Row(Modifier.horizontalScroll(rememberScrollState()).navigationBarsPadding().padding(16.dp), Arrangement.spacedBy(8.dp)) {
                listOf("Free" to null, "Original" to aspect, "1:1" to 1f, "4:3" to 4 / 3f, "3:4" to .75f, "3:2" to 1.5f, "2:3" to 2 / 3f, "16:9" to 16 / 9f, "9:16" to 9 / 16f).forEach { (name, v) ->
                    FilterChip(ratio == v, { ratio = v; if (v != null) crop = centredCrop(aspect, v) }, { Text(name) })
                }
            }
        },
    ) { pad ->
        BoxWithConstraints(Modifier.fillMaxSize().padding(pad).padding(24.dp), contentAlignment = androidx.compose.ui.Alignment.Center) {
            val fit = if (aspect > maxWidth / maxHeight) Modifier.fillMaxWidth() else Modifier.fillMaxHeight()
            Canvas(
                fit.aspectRatio(aspect).pointerInput(source) {
                    awaitEachGesture {
                        val down = awaitFirstDown()
                        val x = down.position.x / size.width
                        val y = down.position.y / size.height
                        val tx = 32.dp.toPx() / size.width
                        val ty = 32.dp.toPx() / size.height
                        val inX = x > crop.left - tx && x < crop.right + tx
                        val inY = y > crop.top - ty && y < crop.bottom + ty
                        fun edge(v: Float, a: Float, b: Float, t: Float) = when {
                            abs(v - a) < min(t, (b - a) / 3) || v < a -> -1
                            abs(v - b) < min(t, (b - a) / 3) || v > b -> 1
                            else -> 0
                        }
                        if (!inX || !inY) return@awaitEachGesture
                        val ex = edge(x, crop.left, crop.right, tx)
                        val ey = edge(y, crop.top, crop.bottom, ty)
                        drag(down.id) {
                            val d = it.positionChange()
                            it.consume()
                            crop = dragCrop(crop, ex, ey, d.x / size.width, d.y / size.height, ratio?.div(aspect))
                        }
                    }
                },
            ) {
                drawImage(image, dstOffset = IntOffset.Zero, dstSize = IntSize(size.width.toInt(), size.height.toInt()))
                val o = Offset(crop.left * size.width, crop.top * size.height)
                val s = Size(crop.width() * size.width, crop.height() * size.height)
                val shade = Color.Black.copy(alpha = .6f)
                drawRect(shade, Offset.Zero, Size(size.width, o.y))
                drawRect(shade, Offset(0f, o.y + s.height), Size(size.width, size.height - o.y - s.height))
                drawRect(shade, Offset(0f, o.y), Size(o.x, s.height))
                drawRect(shade, Offset(o.x + s.width, o.y), Size(size.width - o.x - s.width, s.height))
                drawRect(Color.White, o, s, style = Stroke(2.dp.toPx()))
                for (i in 1..2) {
                    val c = Color.White.copy(alpha = .4f)
                    drawLine(c, Offset(o.x + s.width * i / 3, o.y), Offset(o.x + s.width * i / 3, o.y + s.height))
                    drawLine(c, Offset(o.x, o.y + s.height * i / 3), Offset(o.x + s.width, o.y + s.height * i / 3))
                }
                for (cx in listOf(o.x, o.x + s.width)) for (cy in listOf(o.y, o.y + s.height)) drawCircle(Color.White, 7.dp.toPx(), Offset(cx, cy))
            }
        }
    }
}
