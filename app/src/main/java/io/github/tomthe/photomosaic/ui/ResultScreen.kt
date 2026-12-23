package io.github.tomthe.photomosaic.ui

import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.RectF
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectTransformGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Save
import androidx.compose.material.icons.filled.Share
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.asComposePath
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import io.github.tomthe.photomosaic.MainViewModel
import io.github.tomthe.photomosaic.MosaicResult
import io.github.tomthe.photomosaic.Renderer
import io.github.tomthe.photomosaic.Status
import io.github.tomthe.photomosaic.number
import io.github.tomthe.photomosaic.size
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlin.math.min

/** Screen = picture * scale + offset, picture in mosaic pixels. */
data class View(val scale: Float, val offset: Offset) {
    fun zoom(by: Float, around: Offset, fit: Float): View {
        val s = (scale * by).coerceIn(fit, maxOf(4f, fit))
        return View(s, around - (around - offset) * (s / scale))
    }

    /** Keeps the picture on screen, centred where it is smaller than the screen. */
    fun clamped(screen: IntSize, w: Int, h: Int): View {
        fun axis(o: Float, screenLen: Int, len: Float) = if (len <= screenLen) (screenLen - len) / 2 else o.coerceIn(screenLen - len, 0f)
        return copy(offset = Offset(axis(offset.x, screen.width, w * scale), axis(offset.y, screen.height, h * scale)))
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ResultScreen(vm: MainViewModel, id: String) {
    val projects by vm.projects.all.collectAsState()
    val project = projects.find { it.id == id } ?: return
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val progress by vm.projects.progress.collectAsState()
    val done = project.status == Status.DONE
    val renderer = remember { Renderer(context.applicationContext) }
    val edits = remember { Mutex() }

    var mosaic by remember { mutableStateOf<Bitmap?>(null) }
    /** Whether [mosaic] is the finished picture and not a small stand-in. */
    var full by remember { mutableStateOf(false) }
    var original by remember { mutableStateOf<Bitmap?>(null) }
    var result by remember { mutableStateOf<MosaicResult?>(null) }
    var version by remember { mutableIntStateOf(0) }
    var view by remember { mutableStateOf<View?>(null) }
    LaunchedEffect(id, done) {
        fun show(b: Bitmap, finished: Boolean) {
            mosaic?.let { old -> view = view?.let { it.copy(scale = it.scale * old.width / b.width) } }
            mosaic = b
            full = finished
        }
        if (mosaic == null) withContext(Dispatchers.IO) { BitmapFactory.decodeFile(vm.projects.preview(id).path) }?.let { show(it, false) }
        val r = withContext(Dispatchers.IO) { vm.projects.result(id) }
        if (!done && r != null) show(withContext(Dispatchers.IO) { if (r.large) renderer.draw(r, (1600 * 1600 / r.aspect).toInt()) else renderer.sketch(r, 1600) }, false)
        original = withContext(Dispatchers.IO) { BitmapFactory.decodeFile(vm.projects.target(id).path) }
        result = r
        if (done) {
            val m = withContext(Dispatchers.IO) { BitmapFactory.decodeFile(vm.projects.mosaic(id).path, BitmapFactory.Options().apply { inMutable = true }) }
            if (m == null) vm.message = "The mosaic can't be loaded" else show(m, true)
        }
    }

    var overlay by remember { mutableFloatStateOf(0f) }
    var selected by remember { mutableIntStateOf(-1) }
    var menu by remember { mutableStateOf(false) }
    var confirmDelete by remember { mutableStateOf(false) }
    var details by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf(false) }
    var screen by remember { mutableStateOf(IntSize.Zero) }

    fun export(withOverlay: Boolean, share: Boolean) {
        val m = mosaic?.takeIf { full } ?: return
        busy = true
        scope.launch {
            val r = runCatching {
                withContext(Dispatchers.IO) {
                    edits.withLock {
                        val o = original
                        if (!withOverlay || o == null) vm.projects.exportToGallery(id) else {
                            val b = m.copy(Bitmap.Config.ARGB_8888, true)
                            val paint = android.graphics.Paint(android.graphics.Paint.FILTER_BITMAP_FLAG).apply { alpha = (overlay * 255).toInt() }
                            android.graphics.Canvas(b).drawBitmap(o, null, RectF(0f, 0f, b.width.toFloat(), b.height.toFloat()), paint)
                            vm.projects.exportToGallery(id, b).also { b.recycle() }
                        }
                    }
                }
            }
            busy = false
            r.onSuccess { uri ->
                if (share) context.startActivity(
                    Intent.createChooser(
                        Intent(Intent.ACTION_SEND).setType("image/jpeg").putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION), null,
                    ),
                ) else vm.message = "Saved to Pictures/Photomosaic"
            }.onFailure { vm.message = it.message ?: "Saving failed" }
        }
    }

    fun swap(tile: Int, pick: Int) {
        val m = mosaic?.takeIf { full } ?: return
        val old = result ?: return
        if (old.tiles[tile].pick == pick) return
        val new = old.withPick(tile, pick)
        result = new
        scope.launch {
            // Finish even if the screen is left, so that picture and result stay consistent.
            withContext(NonCancellable + Dispatchers.Default) {
                edits.withLock {
                    // Drawing the latest state makes quick successive swaps end up right.
                    val latest = result ?: new
                    renderer.redraw(latest, tile, m)
                    withContext(Dispatchers.Main) { version++ }
                    if (result !== latest) return@withLock  // the next swap is waiting already and will save both
                    vm.projects.saveResult(id, latest)
                    vm.projects.saveMosaic(id, m)
                    vm.projects.update(id) { it.copy(revision = it.revision + 1) }
                }
            }
        }
    }

    Scaffold(
        topBar = {
            BackBar(project.size(), vm::back) {
                IconButton({ export(false, false) }, enabled = !busy && full) { Icon(Icons.Default.Save, "Save to gallery") }
                IconButton({ export(overlay > 0, true) }, enabled = !busy && full) { Icon(Icons.Default.Share, "Share") }
                IconButton({ menu = true }) { Icon(Icons.Default.MoreVert, "More") }
                DropdownMenu(menu, { menu = false }) {
                    DropdownMenuItem({ Text("Save with the overlay as shown") }, { menu = false; export(true, false) }, enabled = !busy && full && overlay > 0)
                    if (done) DropdownMenuItem({ Text("Details") }, { menu = false; details = true })
                    DropdownMenuItem({ Text("New version with other settings") }, { menu = false; vm.remix(project) })
                    DropdownMenuItem({ Text("Delete") }, { menu = false; confirmDelete = true }, leadingIcon = { Icon(Icons.Default.Delete, null) })
                }
            }
        },
        bottomBar = {
            Surface(tonalElevation = 3.dp) {
                Column(Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp, 8.dp)) {
                    val r = result
                    if (selected >= 0 && r != null && full) Swaps(renderer, r, selected, { swap(selected, it) }) { selected = -1 }
                    if (!done) {
                        Text(
                            when (project.status) {
                                Status.FAILED -> project.error ?: "Failed"
                                Status.QUEUED -> "Sketch. The full picture is waiting in the queue."
                                else -> "Sketch. The full picture is being drawn."
                            },
                            style = MaterialTheme.typography.bodySmall,
                        )
                        if (project.status == Status.RUNNING) LinearProgressIndicator({ progress[id]?.fraction ?: 0f }, Modifier.fillMaxWidth().padding(vertical = 4.dp))
                    }
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text("Original"); Spacer(Modifier.width(12.dp))
                        Slider(overlay, { overlay = it }, Modifier.weight(1f).semantics { contentDescription = "Overlay the original" })
                        Spacer(Modifier.width(12.dp))
                        val m = mosaic
                        val fit = if (m == null || screen.width == 0) 1f else min(screen.width / m.width.toFloat(), screen.height / m.height.toFloat())
                        val atFit = view == null || view!!.scale <= fit * 1.01f
                        FilledTonalButton({
                            if (m != null) view = if (atFit) View(fit, Offset((screen.width - m.width * fit) / 2, (screen.height - m.height * fit) / 2))
                                .let { it.zoom(1 / it.scale, Offset(screen.width / 2f, screen.height / 2f), fit) }.clamped(screen, m.width, m.height) else null
                        }, enabled = full) { Text(if (atFit) "100 %" else "Fit") }
                    }
                }
            }
        },
    ) { pad ->
        Box(Modifier.fillMaxSize().padding(pad).clipToBounds().background(Color.Black).onSizeChanged { screen = it }, Alignment.Center) {
            val m = mosaic
            if (m == null || screen.width == 0) { CircularProgressIndicator(); return@Box }
            val fit = min(screen.width / m.width.toFloat(), screen.height / m.height.toFloat())
            val home = View(fit, Offset.Zero).clamped(screen, m.width, m.height)
            val v = (view ?: home).clamped(screen, m.width, m.height)
            val current by rememberUpdatedState(v)
            val image = remember(m, version) { m.asImageBitmap() }
            val under = remember(original) { original?.asImageBitmap() }
            Canvas(
                Modifier.fillMaxSize().semantics { contentDescription = "Mosaic" }
                    .pointerInput(m, screen) {
                        detectTransformGestures { centre, pan, zoom, _ ->
                            val z = current.zoom(zoom, centre, fit)
                            view = z.copy(offset = z.offset + pan).clamped(screen, m.width, m.height).takeIf { it.scale > fit * 1.001f }
                        }
                    }
                    .pointerInput(m, screen) {
                        detectTapGestures(
                            onDoubleTap = { o -> view = if (view == null) current.zoom(1 / current.scale, o, fit).clamped(screen, m.width, m.height) else null },
                            onTap = { o ->
                                val p = (o - current.offset) / (current.scale * m.width)
                                val t = result?.tileAt(p.x, p.y) ?: -1
                                selected = if (t == selected || !full) -1 else t
                            },
                        )
                    },
            ) {
                withTransform({ translate(v.offset.x, v.offset.y); scale(v.scale, v.scale, Offset.Zero) }) {
                    drawImage(image, filterQuality = FilterQuality.Medium)
                    if (overlay > 0 && under != null) drawImage(under, dstSize = IntSize(m.width, m.height), alpha = overlay, filterQuality = FilterQuality.Medium)
                    result?.tiles?.getOrNull(selected)?.let {
                        val path = Renderer.path(it, m.width.toFloat()).asComposePath()
                        drawPath(path, Color.Black, style = Stroke(6.dp.toPx() / v.scale))
                        drawPath(path, Color(0xFFFFD54F), style = Stroke(3.dp.toPx() / v.scale))
                    }
                }
            }
            if (busy) CircularProgressIndicator()
        }
    }
    if (details) AlertDialog(
        { details = false }, title = { Text("Details") }, confirmButton = { TextButton({ details = false }) { Text("Close") } },
        text = {
            Text(
                listOfNotNull(
                    "${project.size()}, ${project.settings.style.label.lowercase()}",
                    mosaic?.let { "${it.width} × ${it.height} pixels" },
                    "Chosen from ${number(project.photos)} photos in ${seconds(project.matchMillis)}".takeIf { project.matchMillis > 0 },
                    "Drawn in ${seconds(project.drawMillis)}".takeIf { project.drawMillis > 0 },
                ).joinToString("\n"),
            )
        },
    )
    if (confirmDelete) AlertDialog(
        { confirmDelete = false }, title = { Text("Delete this mosaic?") }, text = { Text("Copies saved to the gallery are kept.") },
        confirmButton = { TextButton({ confirmDelete = false; vm.delete(project) }) { Text("Delete") } },
        dismissButton = { TextButton({ confirmDelete = false }) { Text("Cancel") } },
    )
}

@Composable
private fun Swaps(renderer: Renderer, r: MosaicResult, index: Int, choose: (Int) -> Unit, close: () -> Unit) {
    val tile = r.tiles[index]
    // Photos already used elsewhere are marked, picking one makes it appear twice.
    val used = remember(r, index) { r.tiles.filterIndexed { i, _ -> i != index }.mapTo(HashSet()) { it.chosen.id } }
    Column {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(if (r.ground != null) "Other pieces for this place" else "Other photos for this tile", Modifier.weight(1f), style = MaterialTheme.typography.titleSmall)
            TextButton(close) { Text("Done") }
        }
        LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            itemsIndexed(tile.cands, key = { i, _ -> "$index/$i" }) { i, p ->
                val b by produceState<Bitmap?>(null, index, i) {
                    for (sharp in listOf(false, true)) value = withContext(Dispatchers.IO) { renderer.preview(tile, p, 240, sharp) }
                }
                Column(Modifier.clickable { choose(i) }, horizontalAlignment = Alignment.CenterHorizontally) {
                    Box(
                        Modifier.size(88.dp).border(if (i == tile.pick) 3.dp else 0.dp, if (i == tile.pick) MaterialTheme.colorScheme.primary else Color.Transparent),
                        Alignment.Center,
                    ) { b?.let { Image(it.asImageBitmap(), "Candidate ${i + 1}", Modifier.fillMaxSize().padding(5.dp), contentScale = ContentScale.Fit) } }
                    Text(if (p.id in used) "in use" else "", style = MaterialTheme.typography.labelSmall)
                }
            }
        }
    }
}
