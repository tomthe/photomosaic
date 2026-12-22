package io.github.tomthe.photomosaic

import android.app.Application
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.PointF
import android.graphics.RectF
import android.media.FaceDetector
import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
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
    var photos by mutableStateOf<List<Photo>>(emptyList())
        private set
    var hasAccess by mutableStateOf(Library.hasFullAccess(app))
        private set

    /** Picture being prepared: as loaded, and after cropping. */
    var source by mutableStateOf<Bitmap?>(null)
    var target by mutableStateOf<Bitmap?>(null)
        private set
    var focus by mutableStateOf<List<FocusSpot>>(emptyList())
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
            photos = withContext(Dispatchers.IO) { Library.query(app) }
            MosaicWorker.start(app)
        }
    }

    fun pick(uri: Uri) = viewModelScope.launch {
        val b = withContext(Dispatchers.IO) { runCatching { Library.decode(getApplication(), uri, 2048) } }
        b.onSuccess { source = opaque(it); open(Screen.Crop) }.onFailure { message = "This picture can't be opened" }
    }

    fun useCrop(r: RectF) {
        val s = source ?: return
        val x = (r.left * s.width).roundToInt().coerceIn(0, s.width - 1)
        val y = (r.top * s.height).roundToInt().coerceIn(0, s.height - 1)
        val w = (r.width() * s.width).roundToInt().coerceIn(1, s.width - x)
        val h = (r.height() * s.height).roundToInt().coerceIn(1, s.height - y)
        setTarget(Bitmap.createBitmap(s, x, y, w, h))
    }

    fun setTarget(full: Bitmap) = viewModelScope.launch {
        val (b, faces) = withContext(Dispatchers.Default) {
            val k = TARGET_SIZE / maxOf(full.width, full.height)
            val b = if (k < 1) Bitmap.createScaledBitmap(full, (full.width * k).roundToInt().coerceAtLeast(1), (full.height * k).roundToInt().coerceAtLeast(1), true) else full
            b to findFaces(b)
        }
        target = b
        focus = faces
        open(Screen.Setup)
    }

    fun enqueue() {
        val t = target ?: return
        prefs.edit().putString("last", json.encodeToString(MosaicSettings.serializer(), settings)).apply()
        val (s, f) = settings to focus
        viewModelScope.launch {
            withContext(Dispatchers.IO) { projects.create(t, s, f) }
            MosaicWorker.start(getApplication())
        }
        message = "Added to the queue"
        home()
    }

    /** Opens the settings of an existing mosaic to queue another version. */
    fun remix(p: Project) = viewModelScope.launch {
        target = withContext(Dispatchers.IO) { android.graphics.BitmapFactory.decodeFile(projects.target(p.id).path) } ?: return@launch
        settings = p.settings
        focus = p.focus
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

        fun opaque(b: Bitmap): Bitmap = if (!b.hasAlpha()) b else
            Bitmap.createBitmap(b.width, b.height, Bitmap.Config.ARGB_8888).also {
                Canvas(it).apply { drawColor(Color.WHITE); drawBitmap(b, 0f, 0f, null) }
            }

        fun findFaces(b: Bitmap): List<FocusSpot> = runCatching {
            // The detector needs RGB_565 and an even width.
            val k = minOf(1f, 800f / maxOf(b.width, b.height))
            val w = (b.width * k / 2).toInt() * 2
            val h = (b.height * k).toInt()
            val small = Bitmap.createBitmap(w, h, Bitmap.Config.RGB_565)
            Canvas(small).drawBitmap(b, null, RectF(0f, 0f, w.toFloat(), h.toFloat()), null)
            val faces = arrayOfNulls<FaceDetector.Face>(8)
            val n = FaceDetector(w, h, faces.size).findFaces(small, faces)
            faces.take(n).filterNotNull().filter { it.confidence() > .45f }.map {
                val m = PointF().also(it::getMidPoint)
                val d = it.eyesDistance()
                FocusSpot(m.x / w, (m.y + d * .4f) / w, d * 1.6f / w)
            }
        }.getOrDefault(emptyList())
    }
}
