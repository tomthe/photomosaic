package io.github.tomthe.photomosaic.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import io.github.tomthe.photomosaic.FocusSpot
import io.github.tomthe.photomosaic.Library
import io.github.tomthe.photomosaic.MainViewModel
import io.github.tomthe.photomosaic.Style
import kotlin.math.hypot
import kotlin.math.roundToInt

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SetupScreen(vm: MainViewModel) {
    val target = vm.target ?: return
    val s = vm.settings
    val image = remember(target) { target.asImageBitmap() }
    val aspect = target.width.toFloat() / target.height
    val usable = remember(vm.photos, s.albums, s.maxAgeYears) { Library.select(vm.photos, s).size }
    var spot by remember { mutableFloatStateOf(.1f) }
    var albumDialog by remember { mutableStateOf(false) }
    Scaffold(
        topBar = { BackBar("Settings", vm::back) },
        bottomBar = {
            Surface(tonalElevation = 3.dp) {
                Button(vm::enqueue, Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp, 12.dp), enabled = usable > 0) { Text("Add to queue") }
            }
        },
    ) { pad ->
        Column(Modifier.fillMaxSize().padding(pad).verticalScroll(rememberScrollState()).padding(16.dp), Arrangement.spacedBy(20.dp)) {
            Box(Modifier.fillMaxWidth().height(260.dp), Alignment.Center) {
                val focus by rememberUpdatedState(vm.focus)
                Canvas(
                    Modifier.aspectRatio(aspect).semantics { contentDescription = "Picture, tap important areas" }.pointerInput(target) {
                        detectTapGestures { o ->
                            val x = o.x / size.width
                            val y = o.y / size.width
                            val hit = focus.find { hypot(it.x - x, it.y - y) < it.r }
                            vm.focus = if (hit != null) focus - hit else focus + FocusSpot(x, y, spot)
                        }
                    },
                ) {
                    drawImage(image, dstSize = IntSize(size.width.toInt(), size.height.toInt()))
                    vm.focus.forEach {
                        val c = Offset(it.x * size.width, it.y * size.width)
                        drawCircle(Color.Black.copy(alpha = .5f), it.r * size.width, c, style = Stroke(5.dp.toPx()))
                        drawCircle(Color(0xFFFFD54F), it.r * size.width, c, style = Stroke(2.5.dp.toPx()))
                    }
                }
            }
            Column {
                Text("Tap what matters most, such as faces. It gets smaller tiles and first pick of the photos. Tap a circle to remove it.", style = MaterialTheme.typography.bodySmall)
                Setting("Size of the next circle", "", spot, .03f..0.35f) { spot = it }
            }

            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text("Layout", style = MaterialTheme.typography.titleMedium)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Style.entries.forEach { FilterChip(s.style == it, { vm.settings = s.copy(style = it) }, { Text(it.label) }) }
                }
                Text(s.style.hint, style = MaterialTheme.typography.bodySmall)
            }
            Setting("Tiles", "${s.tiles}", s.tiles.toFloat(), 30f..300f) { vm.settings = s.copy(tiles = (it / 5).roundToInt() * 5) }
            if (s.style != Style.GRID) Setting("Variety of tile sizes", percent(s.variation), s.variation, 0f..1f) { vm.settings = s.copy(variation = it) }
            Setting("Match contrast lines", percent(s.lines), s.lines, 0f..1f, "Left: accurate colours. Right: edges in the right place.") { vm.settings = s.copy(lines = it) }
            Setting("Recolour photos", if (s.recolor < .01f) "Off" else percent(s.recolor), s.recolor, 0f..1f, "Shifts brightness, contrast and tint towards the picture.") { vm.settings = s.copy(recolor = it) }
            Setting("Tilt", "up to ${s.maxTilt.roundToInt()}°", s.maxTilt, 0f..25f) { vm.settings = s.copy(maxTilt = it.roundToInt().toFloat()) }
            Setting("Crop", "up to ${s.zoom.times(10).roundToInt() / 10f}×", s.zoom, 1f..3f, "How far photos may be zoomed in to fit better.") { vm.settings = s.copy(zoom = it) }
            Setting("Uses per photo", if (s.maxUses == 1) "once" else "up to ${s.maxUses}×", s.maxUses.toFloat(), 1f..10f, "Repeats keep their distance. Near-identical shots count as one photo.") { vm.settings = s.copy(maxUses = it.roundToInt()) }
            Setting("Prefer photos with content", percent(s.lively), s.lively, 0f..1f, "Avoids plain skies and walls.") { vm.settings = s.copy(lively = it) }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Allow mirrored photos", Modifier.weight(1f)); Switch(s.mirror, { vm.settings = s.copy(mirror = it) })
            }

            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text("Photos to use: $usable", style = MaterialTheme.typography.titleMedium)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    listOf(0 to "Any age", 1 to "Last year", 3 to "3 years", 10 to "10 years").forEach { (y, n) ->
                        FilterChip(s.maxAgeYears == y, { vm.settings = s.copy(maxAgeYears = y) }, { Text(n) })
                    }
                }
                OutlinedButton({ albumDialog = true }) { Text(if (s.albums.isEmpty()) "All albums" else "${s.albums.size} albums selected") }
            }
        }
    }
    if (albumDialog) AlbumDialog(vm) { albumDialog = false }
}

private fun percent(v: Float) = "${(v * 100).roundToInt()} %"

@Composable
private fun Setting(name: String, value: String, v: Float, range: ClosedFloatingPointRange<Float>, hint: String? = null, set: (Float) -> Unit) = Column {
    Row { Text(name, Modifier.weight(1f)); Text(value, color = MaterialTheme.colorScheme.primary) }
    Slider(v.coerceIn(range), set, Modifier.semantics { contentDescription = name }, valueRange = range)
    if (hint != null) Text(hint, style = MaterialTheme.typography.bodySmall)
}

@Composable
private fun AlbumDialog(vm: MainViewModel, close: () -> Unit) {
    val albums = remember(vm.photos) { Library.albums(vm.photos) }
    AlertDialog(
        close, confirmButton = { TextButton(close) { Text("Done") } },
        dismissButton = { TextButton({ vm.settings = vm.settings.copy(albums = emptySet()) }) { Text("Use all") } },
        title = { Text("Albums") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                val chosen = vm.settings.albums
                albums.forEach { a ->
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Checkbox(a.id in chosen, { on -> vm.settings = vm.settings.copy(albums = if (on) chosen + a.id else chosen - a.id) })
                        Text("${a.name} (${a.count})")
                    }
                }
            }
        },
    )
}
