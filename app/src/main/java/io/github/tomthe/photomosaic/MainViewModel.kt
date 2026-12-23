package io.github.tomthe.photomosaic

import android.app.Application
import android.content.Context
import android.graphics.Bitmap
import android.graphics.RectF
import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

sealed interface Screen {
    data object Home : Screen
    data object Crop : Screen
    data object Draw : Screen
    data object Setup : Screen
    data class Result(val id: String) : Screen
}

class MainViewModel(app: Application) : AndroidViewModel(app) {
    val projects = (app as App).projects
    val stack = mutableStateListOf<Screen>(Screen.Home)
    val screen get() = stack.last()

    var message by mutableStateOf<String?>(null)
    /** All photos on the device, and those of them that may be used, see [useLatest]. The latest come first. */
    var library by mutableStateOf<List<Photo>>(emptyList())
        private set
    var photos by mutableStateOf<List<Photo>>(emptyList())
        private set
    var hasAccess by mutableStateOf(Library.hasFullAccess(app))
        private set

    /** Picture being prepared: as loaded, and after cropping. */
    var source by mutableStateOf<Bitmap?>(null)
    var target by mutableStateOf<Bitmap?>(null)
        private set
    /** Ids of the photos they were taken from, 0 if unknown. */
    private var sourceId = 0L
    private var own by mutableLongStateOf(0)
    var focus by mutableStateOf<List<FocusSpot>>(emptyList())

    /** The mosaic as it would become with the current settings, see [keepPreview]. */
    var preview by mutableStateOf<Preview?>(null)
        private set
    var previewing by mutableStateOf(false)
        private set
    /** What takes longer than usual before there can be a preview, and how much of it is done. */
    var searching by mutableStateOf<JobProgress?>(null)
        private set
    /** Why there is no complete preview. */
    var previewNote by mutableStateOf<String?>(null)
        private set
    private data class Wish(val target: Bitmap?, val own: Long, val settings: MosaicSettings, val focus: List<FocusSpot>, val photos: List<Photo>)
    /** What [preview] was made for, and the same if it can't get any better. */
    private var previewFor: Wish? = null
    private var previewOf: Wish? = null
    /** Whether some photos haven't been searched for pieces yet. */
    @Volatile private var searchLeft = false
    private val wish get() = Wish(target, own, settings, focus, photos)

    private val prefs = app.getSharedPreferences("settings", Context.MODE_PRIVATE)
    var settings by mutableStateOf(
        prefs.getString("last", null)?.let { runCatching { json.decodeFromString<MosaicSettings>(it) }.getOrNull() } ?: MosaicSettings(),
    )

    fun open(s: Screen) { stack += s }
    fun back() { if (stack.size > 1) stack.removeAt(stack.lastIndex) }
    private fun home() { while (stack.size > 1) stack.removeAt(stack.lastIndex) }

    /** Called whenever the app comes to the front: picks up new photos and unfinished jobs. */
    fun refresh() {
        val app = getApplication<App>()
        hasAccess = Library.hasFullAccess(app)
        if (!hasAccess) return
        viewModelScope.launch {
            library = withContext(Dispatchers.IO) { Library.query(app) }
            photos = Library.latest(library)
            MosaicWorker.start(app)
            searchObjects()
        }
    }

    /** Shows how far the search for objects is, and goes on with it if the user wants that. */
    private suspend fun searchObjects() {
        withContext(Dispatchers.IO) { Objects.count(getApplication(), photos) }
        ObjectWorker.start(getApplication())
    }

    /** From now on only the latest [count] photos are used, 0 = all. */
    fun useLatest(count: Int) {
        if (count == Library.limit.value) return
        Library.setLimit(getApplication(), count)
        photos = Library.latest(library)
        MosaicWorker.start(getApplication())
        viewModelScope.launch { searchObjects() }
    }

    fun findObjects(on: Boolean) = Objects.want(getApplication(), on)

    fun pick(uri: Uri) = viewModelScope.launch {
        val b = withContext(Dispatchers.IO) { runCatching { Library.decode(Library.source(getApplication(), uri), 2048) } }
        b.onSuccess { source = it; sourceId = Library.id(uri); open(Screen.Crop) }.onFailure { message = "This picture can't be opened" }
    }

    fun useCrop(r: RectF) {
        val s = source ?: return
        val x = (r.left * s.width).roundToInt().coerceIn(0, s.width - 1)
        val y = (r.top * s.height).roundToInt().coerceIn(0, s.height - 1)
        val w = (r.width() * s.width).roundToInt().coerceIn(1, s.width - x)
        val h = (r.height() * s.height).roundToInt().coerceIn(1, s.height - y)
        setTarget(Bitmap.createBitmap(s, x, y, w, h), sourceId)
    }

    fun setTarget(full: Bitmap, photo: Long = 0) = viewModelScope.launch {
        val (b, faces) = withContext(Dispatchers.Default) {
            val k = TARGET_SIZE / maxOf(full.width, full.height)
            val b = if (k < 1) Bitmap.createScaledBitmap(full, (full.width * k).roundToInt().coerceAtLeast(1), (full.height * k).roundToInt().coerceAtLeast(1), true) else full
            b to Faces.find(b)
        }
        target = b
        own = photo
        focus = faces
        preview = null
        open(Screen.Setup)
    }

    /** Matches again after every change of the settings for as long as the settings screen is open. */
    suspend fun keepPreview() {
        val indexing = Library.index.map { it.running }.distinctUntilChanged()
        val cutting = Objects.search.map { it.running }.distinctUntilChanged()
        combine(snapshotFlow { wish }, indexing, cutting) { w, i, c ->
            Triple(w, i, c && w.settings.style == Style.OBJECTS)
        }.distinctUntilChanged().collectLatest { (w, indexing, cutting) ->
            if (w.settings.style == Style.OBJECTS) Objects.first.value = w.settings
            if (previewOf == w) {
                sharpen()
                return@collectLatest
            }
            previewOf = null
            if (w.target == null || w.photos.isEmpty()) return@collectLatest
            var patience = 4_000L
            while (true) {
                previewing = true
                try {
                    delay(120)  // while a slider is moving
                    if (makePreview(w, w.target, patience)) previewOf = w
                    previewFor = w
                } finally {
                    previewing = false
                    searching = null
                }
                if (previewOf == null && !indexing && searchLeft) {  // go on searching, longer than before
                    patience *= 3
                    continue
                }
                val found = Objects.search.value.found
                sharpen()
                if (previewOf != null || !indexing && !cutting) break
                // Until there is more to choose from.
                if (indexing) delay(3_000) else Objects.search.first { it.complete || it.found > found * 1.2f + 5 }
            }
        }
    }

    /** Draws the preview again from the original photos if the index has too little detail for its tiles. */
    private suspend fun sharpen() {
        val p = preview?.takeIf { it.result.large && !it.sharp } ?: return
        val b = withContext(Dispatchers.Default) { Renderer(getApplication()).draw(p.result, (SKETCH * SKETCH / p.result.aspect).toInt()) }
        if (preview === p) preview = Preview(p.result, b, p.photos, p.millis, sharp = true)
    }

    /** Returns whether the whole library took part. If pieces have to be found first, that stops after [patience] ms. */
    private suspend fun makePreview(w: Wish, target: Bitmap, patience: Long): Boolean {
        val app = getApplication<App>()
        var complete = false
        try {
            preview = withContext(Dispatchers.Default) {
                complete = Library.outdated(app, w.photos).isEmpty()
                val until = System.currentTimeMillis() + patience
                searchLeft = w.settings.style == Style.SEGMENTS && !Engine.findSegments(app, Library.select(w.photos, w.settings)) { stage, f ->
                    searching = JobProgress(stage, f)
                    isActive && System.currentTimeMillis() < until
                }
                searching = null
                if (w.settings.style == Style.OBJECTS) complete = complete && Objects.left(app, Library.select(w.photos, w.settings)).isEmpty()
                complete = complete && !searchLeft
                val began = System.nanoTime()
                val result = Engine.match(app, target, w.settings, w.focus, w.photos, w.own) { _, _ -> isActive }
                ensureActive()
                val millis = (System.nanoTime() - began) / 1_000_000
                Preview(result!!, Renderer(app).sketch(result, SKETCH), Library.select(w.photos, w.settings).size, millis)
            }
            previewNote = when {
                complete -> null
                w.settings.style == Style.OBJECTS -> "Made from the objects found so far"
                else -> "Made from the photos ${if (searchLeft) "searched" else "indexed"} so far"
            }
        } catch (e: CancellationException) {  // is an IllegalStateException, too
            throw e
        } catch (e: IllegalStateException) {
            preview = null
            previewNote = if (complete || searchLeft || w.settings.style == Style.OBJECTS) e.message else "Waiting for the first photos to be indexed"
        }
        return complete
    }

    fun enqueue() {
        val t = target ?: return
        prefs.edit().putString("last", json.encodeToString(MosaicSettings.serializer(), settings)).apply()
        val (s, f, o) = Triple(settings, focus, own)
        // The search for objects may take hours, so what is there now has to do.
        val ready = preview.takeIf { previewOf == wish || s.style == Style.OBJECTS && previewFor == wish }
        viewModelScope.launch {
            withContext(Dispatchers.IO) { projects.create(t, s, f, ready, o) }
            MosaicWorker.start(getApplication())
        }
        home()
    }

    /** Opens the settings of an existing mosaic to queue another version. */
    fun remix(p: Project) = viewModelScope.launch {
        target = withContext(Dispatchers.IO) { android.graphics.BitmapFactory.decodeFile(projects.target(p.id).path) } ?: return@launch
        settings = p.settings
        focus = p.focus
        own = p.own
        preview = null
        open(Screen.Setup)
    }

    fun retry(p: Project) {
        projects.update(p.id) { it.copy(status = Status.QUEUED, error = null) }
        MosaicWorker.start(getApplication())
    }

    fun delete(p: Project) {
        if (screen == Screen.Result(p.id)) back()
        viewModelScope.launch(Dispatchers.IO) { projects.delete(p.id) }
    }

    companion object {
        /** Longest side of the picture the engine works on. */
        const val TARGET_SIZE = 1200f

        /** Width of sketches. */
        const val SKETCH = 1000
    }
}
