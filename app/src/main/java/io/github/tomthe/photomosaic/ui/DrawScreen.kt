package io.github.tomthe.photomosaic.ui

import android.graphics.Bitmap
import android.graphics.Paint
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.drag
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.Redo
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material.icons.filled.FormatColorFill
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import io.github.tomthe.photomosaic.MainViewModel
import kotlin.math.roundToInt

/** Points and width are fractions of the canvas width. */
class Stroke(val color: Int, val width: Float) { val points = mutableStateListOf<Offset>() }

fun paintStrokes(c: android.graphics.Canvas, strokes: List<Stroke>, w: Float) {
    val p = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeCap = Paint.Cap.ROUND; strokeJoin = Paint.Join.ROUND; style = Paint.Style.STROKE }
    for (s in strokes) {
        p.color = s.color
        p.strokeWidth = s.width * w
        val path = android.graphics.Path()
        s.points.forEachIndexed { i, o ->
            when {
                i == 0 -> { path.moveTo(o.x * w, o.y * w); path.lineTo(o.x * w + .1f, o.y * w) }
                else -> { val q = s.points[i - 1]; path.quadTo(q.x * w, q.y * w, (q.x + o.x) / 2 * w, (q.y + o.y) / 2 * w) }
            }
        }
        s.points.lastOrNull()?.let { path.lineTo(it.x * w, it.y * w) }
        c.drawPath(path, p)
    }
}

private val palette = listOf(
    0xFF000000, 0xFF5F6368, 0xFFBDC1C6, 0xFFFFFFFF, 0xFF6D4C41, 0xFFD7A77A, 0xFFF6D7B8, 0xFFC62828, 0xFFFF7043, 0xFFFFB300,
    0xFFFFEB3B, 0xFF9CCC65, 0xFF2E7D32, 0xFF00897B, 0xFF4FC3F7, 0xFF1565C0, 0xFF1A237E, 0xFF7E57C2, 0xFFEC407A,
).map { it.toInt() }

@Composable
fun DrawScreen(vm: MainViewModel) {
    val strokes = remember { mutableStateListOf<Stroke>() }
    val undone = remember { mutableStateListOf<Stroke>() }
    var color by rememberSaveable { mutableIntStateOf(palette[0]) }
    var background by rememberSaveable { mutableIntStateOf(0xFFFFFFFF.toInt()) }
    var width by rememberSaveable { mutableFloatStateOf(.04f) }
    var aspect by rememberSaveable { mutableFloatStateOf(1f) }
    Scaffold(
        topBar = {
            BackBar("Draw", vm::back) {
                IconButton({ undone += strokes.removeAt(strokes.lastIndex) }, enabled = strokes.isNotEmpty()) { Icon(Icons.AutoMirrored.Filled.Undo, "Undo") }
                IconButton({ strokes += undone.removeAt(undone.lastIndex) }, enabled = undone.isNotEmpty()) { Icon(Icons.AutoMirrored.Filled.Redo, "Redo") }
                IconButton({ background = color }) { Icon(Icons.Default.FormatColorFill, "Use the colour as background") }
                TextButton({
                    val b = Bitmap.createBitmap(1024, (1024 / aspect).roundToInt(), Bitmap.Config.ARGB_8888)
                    b.eraseColor(background)
                    paintStrokes(android.graphics.Canvas(b), strokes, 1024f)
                    vm.setTarget(b)
                }) { Text("Next") }
            }
        },
        bottomBar = {
            Column(Modifier.navigationBarsPadding().padding(16.dp, 8.dp), Arrangement.spacedBy(8.dp)) {
                Row(Modifier.horizontalScroll(rememberScrollState()), Arrangement.spacedBy(8.dp)) {
                    palette.forEach { c ->
                        Box(
                            Modifier.size(40.dp).clip(CircleShape).background(Color(c))
                                .border(if (c == color) 4.dp else 1.dp, if (c == color) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outline, CircleShape)
                                .semantics { contentDescription = "Colour" }.clickable { color = c },
                        )
                    }
                }
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Brush"); Spacer(Modifier.width(12.dp))
                    Slider(width, { width = it }, Modifier.weight(1f), valueRange = .005f..0.25f)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    listOf("Square" to 1f, "Portrait" to .75f, "Landscape" to 4 / 3f).forEach { (n, a) -> FilterChip(aspect == a, { aspect = a }, { Text(n) }) }
                }
            }
        },
    ) { pad ->
        BoxWithConstraints(Modifier.fillMaxSize().padding(pad).padding(16.dp), contentAlignment = Alignment.Center) {
            val fit = if (aspect > maxWidth / maxHeight) Modifier.fillMaxWidth() else Modifier.fillMaxHeight()
            Canvas(
                fit.aspectRatio(aspect).clipToBounds().background(Color(background)).border(1.dp, MaterialTheme.colorScheme.outline)
                    .semantics { contentDescription = "Drawing area" }
                    .pointerInput(Unit) {
                        awaitEachGesture {
                            val down = awaitFirstDown()
                            val s = Stroke(color, width)
                            val k = 1f / size.width
                            s.points += down.position * k
                            strokes += s
                            undone.clear()
                            drag(down.id) {
                                it.historical.forEach { h -> s.points += h.position * k }
                                s.points += it.position * k
                                it.consume()
                            }
                        }
                    },
            ) { drawIntoCanvas { paintStrokes(it.nativeCanvas, strokes, size.width) } }
        }
    }
}
