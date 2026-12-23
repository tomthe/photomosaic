package io.github.tomthe.photomosaic.ui

import android.graphics.Bitmap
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
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.min
import io.github.tomthe.photomosaic.FocusSpot
import io.github.tomthe.photomosaic.Library
import io.github.tomthe.photomosaic.MOST_TILT
import io.github.tomthe.photomosaic.MainViewModel
import io.github.tomthe.photomosaic.Objects
import io.github.tomthe.photomosaic.Style
import io.github.tomthe.photomosaic.number
import java.util.Locale
import kotlin.math.hypot
import kotlin.math.roundToInt

/** The fewer tiles there are, the more a single one matters. */
private val TILES = (1..20) + (22..40 step 2) + (45..100 step 5) + (110..300 step 10)
private const val FEWEST_PIECES = 10

/** In degrees. Whole photos stop at [MOST_TILT]. */
private val TILTS = (0..MOST_TILT.toInt()) + listOf(30, 35, 40, 45, 60, 75, 90, 120, 150, 180)

@Composable
fun SetupScreen(vm: MainViewModel) {
    val target = vm.target ?: return
    val s = vm.settings
    val usable = remember(vm.photos, s.albums, s.maxAgeYears) { Library.select(vm.photos, s).size }
    var spot by remember { mutableFloatStateOf(.1f) }
    var albumDialog by remember { mutableStateOf(false) }
    var latestDialog by remember { mutableStateOf(false) }
    Scaffold(
        topBar = { BackBar("Settings", vm::back) },
        bottomBar = {
            Surface(tonalElevation = 3.dp) {
                Button(vm::enqueue, Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp, 12.dp), enabled = usable > 0) { Text("Add to queue") }
            }
        },
    ) { pad ->
        BoxWithConstraints(Modifier.fillMaxSize().padding(pad)) {
            val pictureHeight = min(maxHeight * .42f, 360.dp)
            Column {
                Picture(vm, target, spot, Modifier.height(pictureHeight))
                HorizontalDivider()
                Settings(vm, usable, spot, { spot = it }, { latestDialog = true }) { albumDialog = true }
            }
        }
    }
    if (albumDialog) AlbumDialog(vm) { albumDialog = false }
    if (latestDialog) LatestDialog(vm) { latestDialog = false }
}

/** The mosaic as it would become, or the original, with the important areas. */
@Composable
private fun Picture(vm: MainViewModel, target: Bitmap, spot: Float, modifier: Modifier) {
    var original by remember { mutableStateOf(false) }
    val s = vm.settings
    val preview = vm.preview
    val picture = remember(target, preview, original) { (if (original || preview == null) target else preview.sketch).asImageBitmap() }
    val focus by rememberUpdatedState(vm.focus)
    val radius by rememberUpdatedState(spot)
    LaunchedEffect(vm) { vm.keepPreview() }
    Column {
        Box(modifier.fillMaxWidth().padding(16.dp, 8.dp), Alignment.Center) {
            Canvas(
                Modifier.aspectRatio(target.width.toFloat() / target.height).semantics { contentDescription = "Picture, tap important areas" }.pointerInput(target) {
                    detectTapGestures { o ->
                        val x = o.x / size.width
                        val y = o.y / size.width
                        val hit = focus.find { hypot(it.x - x, it.y - y) < it.r }
                        vm.focus = if (hit != null) focus - hit else focus + FocusSpot(x, y, radius)
                    }
                },
            ) {
                drawImage(picture, dstSize = IntSize(size.width.toInt(), size.height.toInt()), filterQuality = FilterQuality.Medium)
                focus.forEach {
                    val c = Offset(it.x * size.width, it.y * size.width)
                    drawCircle(Color.Black.copy(alpha = .5f), it.r * size.width, c, style = Stroke(3.dp.toPx()))
                    drawCircle(Color(0xFFFFD54F), it.r * size.width, c, style = Stroke(1.5.dp.toPx()))
                }
            }
        }
        val searching = vm.searching
        Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(
                when {
                    searching != null -> "${searching.stage} in your photos: ${percent(searching.fraction)}. Only needed once."
                    vm.previewing -> "Choosing photos"
                    preview == null -> vm.previewNote ?: ""
                    vm.previewNote != null -> vm.previewNote!!
                    s.style.pieces -> "${preview.result.tiles.size} pieces of ${number(preview.photos)} photos, chosen in ${seconds(preview.millis)}"
                    else -> "${preview.result.tiles.size} of ${number(preview.photos)} photos, chosen in ${seconds(preview.millis)}"
                },
                Modifier.weight(1f), style = MaterialTheme.typography.bodySmall,
            )
            FilterChip(original, { original = !original }, { Text("Original") })
        }
        Box(Modifier.fillMaxWidth().height(4.dp)) {
            if (searching != null) LinearProgressIndicator({ searching.fraction }, Modifier.fillMaxWidth())
            else if (vm.previewing) LinearProgressIndicator(Modifier.fillMaxWidth())
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Settings(
    vm: MainViewModel, usable: Int, spot: Float, setSpot: (Float) -> Unit, chooseLatest: () -> Unit, chooseAlbums: () -> Unit,
) {
    val s = vm.settings
    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp), Arrangement.spacedBy(20.dp)) {
        Column {
            Text("Tap what matters most in the picture, such as faces. It gets smaller tiles and first pick of the photos. Tap a circle to remove it.", style = MaterialTheme.typography.bodySmall)
            Setting("Size of the next circle", "", spot, .03f..0.35f, set = setSpot)
        }

        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text("Layout", style = MaterialTheme.typography.titleMedium)
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Style.entries.forEach { FilterChip(s.style == it, { vm.settings = s.with(it) }, { Text(it.label) }) }
            }
            Text(s.style.hint, style = MaterialTheme.typography.bodySmall)
            val search by Objects.search.collectAsState()
            if (s.style == Style.OBJECTS && !search.complete) ObjectsCard(vm)
        }
        val counts = if (s.style.pieces) TILES.filter { it >= FEWEST_PIECES } else TILES
        val hint = if (s.style.pieces) "Left: large pieces that are easy to recognise. Right: the picture gets more exact. Gaps may need a few more."
        else "Left: large photos that are easy to recognise. Right: the picture gets more exact."
        Setting(if (s.style.pieces) "Pieces" else "Tiles", "${s.tiles}", counts.indexOfFirst { it >= s.tiles }.toFloat(), 0f..counts.lastIndex.toFloat(), hint) {
            vm.settings = s.copy(tiles = counts[it.roundToInt()])
        }
        if (s.style != Style.GRID) Setting(if (s.style.pieces) "Variety of sizes" else "Variety of tile sizes", percent(s.variation), s.variation, 0f..1f) { vm.settings = s.copy(variation = it) }
        if (s.style != Style.OBJECTS) Setting(
            "Match contrast lines", percent(s.lines), s.lines, 0f..1f,
            if (s.style.pieces) "Left: pieces keep the outline they have in their photo. Right: they are cut off at the lines of the picture."
            else "Left: accurate colours. Right: edges in the right place.",
        ) { vm.settings = s.copy(lines = it) }
        Setting("Recolour photos", if (s.recolor < .01f) "Off" else percent(s.recolor), s.recolor, 0f..1f, "Shifts brightness, contrast and tint towards the picture.") { vm.settings = s.copy(recolor = it) }
        val tilts = if (s.style.pieces) TILTS else TILTS.filter { it <= MOST_TILT }
        Setting("Tilt", if (s.tilt >= 180) "any direction" else "up to ${s.tilt.roundToInt()}°", tilts.indexOfFirst { it >= s.tilt }.toFloat(), 0f..tilts.lastIndex.toFloat()) {
            vm.settings = s.copy(maxTilt = tilts[it.roundToInt()].toFloat())
        }
        if (!s.style.pieces) Setting("Keep photos whole", percent(s.whole), s.whole, 0f..1f, "Left: photos are cut to fit better. Right: more of each photo stays visible.") { vm.settings = s.copy(whole = it) }
        Setting("Uses per photo", if (s.maxUses == 1) "once" else "up to ${s.maxUses}×", s.maxUses.toFloat(), 1f..10f, "Repeats keep their distance. Near-identical shots count as one photo.") { vm.settings = s.copy(maxUses = it.roundToInt()) }
        Setting("Prefer photos with content", percent(s.lively), s.lively, 0f..1f, "Avoids plain skies and walls.") { vm.settings = s.copy(lively = it) }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Allow mirrored photos", Modifier.weight(1f)); Switch(s.mirror, { vm.settings = s.copy(mirror = it) })
        }

        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text("Photos to use: ${number(usable)}", style = MaterialTheme.typography.titleMedium)
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                listOf(0 to "Any age", 1 to "Last year", 3 to "3 years", 10 to "10 years").forEach { (y, n) ->
                    FilterChip(s.maxAgeYears == y, { vm.settings = s.copy(maxAgeYears = y) }, { Text(n) })
                }
            }
            OutlinedButton(chooseAlbums) { Text(if (s.albums.isEmpty()) "All albums" else "${s.albums.size} albums selected") }
            if (canChooseLatest(vm)) OutlinedButton(chooseLatest) { Text(whichPhotos(vm)) }
        }
    }
}

private fun percent(v: Float) = "${(v * 100).roundToInt()} %"

fun seconds(millis: Long) = String.format(Locale.getDefault(), if (millis < 1000) "%.2f s" else "%.1f s", millis / 1000f)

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
