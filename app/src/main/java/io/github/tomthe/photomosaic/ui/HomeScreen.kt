package io.github.tomthe.photomosaic.ui

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Brush
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.PhotoLibrary
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import io.github.tomthe.photomosaic.JobProgress
import io.github.tomthe.photomosaic.Library
import io.github.tomthe.photomosaic.MainViewModel
import io.github.tomthe.photomosaic.Objects
import io.github.tomthe.photomosaic.Project
import io.github.tomthe.photomosaic.Screen
import io.github.tomthe.photomosaic.Status
import io.github.tomthe.photomosaic.duration
import io.github.tomthe.photomosaic.number
import io.github.tomthe.photomosaic.size
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun HomeScreen(vm: MainViewModel, askPermission: () -> Unit) {
    val projects by vm.projects.all.collectAsState()
    val progress by vm.projects.progress.collectAsState()
    val search by Objects.search.collectAsState()
    val pick = rememberLauncherForActivityResult(ActivityResultContracts.PickVisualMedia()) { if (it != null) vm.pick(it) }
    Scaffold(
        topBar = { TopAppBar({ Text("Photomosaic") }) },
        bottomBar = {
            if (vm.hasAccess) Surface(tonalElevation = 3.dp) {
                Row(Modifier.fillMaxWidth().navigationBarsPadding().padding(16.dp, 12.dp), Arrangement.spacedBy(12.dp)) {
                    Button({ pick.launch(PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly)) }, Modifier.weight(1f)) {
                        Icon(Icons.Default.PhotoLibrary, null); Spacer(Modifier.width(8.dp)); Text("Choose picture")
                    }
                    FilledTonalButton({ vm.open(Screen.Draw) }, Modifier.weight(1f)) {
                        Icon(Icons.Default.Brush, null); Spacer(Modifier.width(8.dp)); Text("Draw")
                    }
                }
            }
        },
    ) { pad ->
        LazyVerticalGrid(
            GridCells.Adaptive(160.dp), Modifier.fillMaxSize().padding(pad), contentPadding = PaddingValues(16.dp),
            horizontalArrangement = Arrangement.spacedBy(12.dp), verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            item(span = { GridItemSpan(maxLineSpan) }) { if (vm.hasAccess) IndexCard(vm) else PermissionCard(askPermission) }
            if (vm.hasAccess && search.done > 0 && !search.complete) item(span = { GridItemSpan(maxLineSpan) }) { ObjectsCard(vm) }
            if (projects.isEmpty() && vm.hasAccess) item(span = { GridItemSpan(maxLineSpan) }) {
                Text(
                    "Choose or draw a picture and it will be rebuilt from your own photos.",
                    Modifier.padding(vertical = 24.dp), color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            items(projects, key = { it.id }) { p -> ProjectCard(vm, p, progress[p.id]) }
        }
    }
}

@Composable
private fun PermissionCard(ask: () -> Unit) = Card {
    Column(Modifier.padding(16.dp), Arrangement.spacedBy(12.dp)) {
        Text("Access to your photos", style = MaterialTheme.typography.titleMedium)
        Text(
            "Mosaics are made from your whole library, so please choose \"Allow all\". Everything stays on this phone; the " +
                "app has no internet access. If no question appears, allow Photos in the system settings of the app.",
        )
        Button(ask) { Text("Allow access") }
    }
}

@Composable
private fun IndexCard(vm: MainViewModel) {
    val s by Library.index.collectAsState()
    var choosing by remember { mutableStateOf(false) }
    Card {
        Column(Modifier.fillMaxWidth().padding(16.dp), Arrangement.spacedBy(8.dp)) {
            if (s.running) {
                Text("Indexing photos: ${number(s.done)} of ${number(s.total)}", style = MaterialTheme.typography.titleSmall)
                LinearProgressIndicator({ s.done.toFloat() / s.total.coerceAtLeast(1) }, Modifier.fillMaxWidth())
                Text("Only needed once. Queued mosaics start afterwards.", style = MaterialTheme.typography.bodySmall)
            } else {
                Text(if (s.total == 0) "Checking your library" else "${number(s.total)} photos ready", style = MaterialTheme.typography.titleSmall)
            }
            if (canChooseLatest(vm)) Row(verticalAlignment = Alignment.CenterVertically) {
                Text(whichPhotos(vm), Modifier.weight(1f), style = MaterialTheme.typography.bodySmall)
                TextButton({ choosing = true }) { Text("Change") }
            }
        }
    }
    if (choosing) LatestDialog(vm) { choosing = false }
}

/** How far the search for objects is. It can be started and paused here. */
@Composable
fun ObjectsCard(vm: MainViewModel) {
    val s by Objects.search.collectAsState()
    val wanted by Objects.wanted.collectAsState()
    Card {
        Column(Modifier.fillMaxWidth().padding(16.dp), Arrangement.spacedBy(8.dp)) {
            Text(
                if (s.done == 0 && !wanted) "Objects have to be cut out of your photos first"
                else "${number(s.found)} objects from ${number(s.done)} of ${number(s.total)} photos",
                style = MaterialTheme.typography.titleSmall,
            )
            if (s.done > 0 || wanted) LinearProgressIndicator({ s.done.toFloat() / s.total.coerceAtLeast(1) }, Modifier.fillMaxWidth())
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    when {
                        s.left > 0 -> "Cutting out more, ${duration(s.left)} left. This goes on when you leave the app."
                        s.running -> "Cutting out objects. This goes on when you leave the app."
                        wanted -> "Waiting until the photos are indexed and the battery isn't low"
                        s.done > 0 -> "Paused. What was found can be used."
                        else -> "This is needed once and may take hours for a large library, so it is best done while the phone is charging. It begins with the latest photos, and you can use what was found at any time."
                    },
                    Modifier.weight(1f), style = MaterialTheme.typography.bodySmall,
                )
                TextButton({ vm.findObjects(!wanted) }) { Text(if (wanted) "Pause" else if (s.done > 0) "Continue" else "Start") }
            }
        }
    }
}

@Composable
private fun ProjectCard(vm: MainViewModel, p: Project, progress: JobProgress?) {
    val preview by produceState<Bitmap?>(null, p.id, p.revision) {
        value = withContext(Dispatchers.IO) { BitmapFactory.decodeFile(vm.projects.preview(p.id).path) }
    }
    Card(Modifier.clickable(p.tileCount > 0) { vm.open(Screen.Result(p.id)) }) {
        Box(Modifier.fillMaxWidth().aspectRatio(1f).background(MaterialTheme.colorScheme.surfaceVariant)) {
            preview?.let { Image(it.asImageBitmap(), "Mosaic", Modifier.fillMaxSize(), contentScale = ContentScale.Crop, alpha = if (p.tileCount > 0) 1f else .35f) }
            if (p.status == Status.RUNNING) Box(Modifier.align(Alignment.Center).background(Color.Black.copy(alpha = .45f), CircleShape).padding(8.dp)) {
                if (progress == null) CircularProgressIndicator(color = Color.White)
                else CircularProgressIndicator({ progress.fraction }, color = Color.White, trackColor = Color.Transparent)
            }
            if (p.status != Status.DONE) IconButton({ vm.delete(p) }, Modifier.align(Alignment.TopEnd).padding(4.dp).background(Color.Black.copy(alpha = .45f), MaterialTheme.shapes.extraLarge)) {
                Icon(Icons.Default.Close, "Remove", tint = Color.White)
            }
        }
        Column(Modifier.padding(12.dp, 8.dp)) {
            Text(
                when (p.status) {
                    Status.QUEUED -> "Waiting"
                    Status.RUNNING -> progress?.stage ?: "Starting"
                    Status.DONE -> "${p.size()}, ${p.settings.style.label.lowercase()}"
                    Status.FAILED -> p.error ?: "Failed"
                },
                style = MaterialTheme.typography.bodyMedium, maxLines = 2, overflow = TextOverflow.Ellipsis,
            )
            if (p.status == Status.FAILED) TextButton({ vm.retry(p) }) { Text("Try again") }
        }
    }
}
