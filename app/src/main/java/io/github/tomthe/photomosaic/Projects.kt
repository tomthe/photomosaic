package io.github.tomthe.photomosaic

import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import java.io.File
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

data class JobProgress(val stage: String, val fraction: Float)

/** A mosaic whose photos have been chosen, with a [sketch] of it, which is [sharp] if it shows the original photos. */
class Preview(val result: MosaicResult, val sketch: Bitmap, val photos: Int, val millis: Long, val sharp: Boolean = false)

/** All mosaics, each in its own folder: project.json, target.png, result.json, mosaic.jpg, preview.jpg. */
class Projects(private val context: Context) {
    private val root = File(context.filesDir, "projects").apply { mkdirs() }
    private val list = MutableStateFlow(load())
    val all: StateFlow<List<Project>> = list
    val progress = MutableStateFlow<Map<String, JobProgress>>(emptyMap())
    private val cancelled: MutableSet<String> = ConcurrentHashMap.newKeySet()

    fun dir(id: String) = File(root, id)
    fun target(id: String) = File(dir(id), "target.png")
    fun mosaic(id: String) = File(dir(id), "mosaic.jpg")
    fun preview(id: String) = File(dir(id), "preview.jpg")
    private fun resultFile(id: String) = File(dir(id), "result.json")

    private fun load(): List<Project> = root.listFiles().orEmpty().mapNotNull { d ->
        runCatching { json.decodeFromString<Project>(File(d, "project.json").readText()) }.getOrNull()
    }.map {
        // The process died while working on it: start over.
        if (it.status == Status.RUNNING) it.copy(status = Status.QUEUED) else it
    }.sortedByDescending { it.created }

    operator fun get(id: String) = list.value.find { it.id == id }

    /** Queues a mosaic. If there is a [preview], its photos are used and only the drawing is left to do. */
    fun create(target: Bitmap, settings: MosaicSettings, focus: List<FocusSpot>, preview: Preview? = null, own: Long = 0): Project {
        var p = Project(UUID.randomUUID().toString(), System.currentTimeMillis(), target.width.toFloat() / target.height, settings, focus, own)
        dir(p.id).mkdirs()
        target(p.id).outputStream().use { target.compress(Bitmap.CompressFormat.PNG, 100, it) }
        if (preview == null) writePreview(p.id, target) else p = matched(p, preview)
        put(p)
        return p
    }

    @Synchronized
    fun put(p: Project) {
        writeAtomically(File(dir(p.id), "project.json"), json.encodeToString(Project.serializer(), p).toByteArray())
        list.value = (list.value.filter { it.id != p.id } + p).sortedByDescending { it.created }
    }

    /** Applies a change unless the project was deleted in the meantime. */
    @Synchronized
    fun update(id: String, change: (Project) -> Project) { get(id)?.let { put(change(it)) } }

    @Synchronized
    fun delete(id: String) {
        cancelled += id
        list.value = list.value.filter { it.id != id }
        dir(id).deleteRecursively()
    }

    fun isCancelled(id: String) = id in cancelled
    fun nextQueued() = list.value.filter { it.status == Status.QUEUED }.minByOrNull { it.created }

    fun result(id: String): MosaicResult? =
        runCatching { json.decodeFromString<MosaicResult>(resultFile(id).readText()) }.getOrNull()

    fun saveResult(id: String, r: MosaicResult) {
        if (dir(id).exists()) writeAtomically(resultFile(id), json.encodeToString(MosaicResult.serializer(), r).toByteArray())
    }

    /** The photos have been chosen; until the mosaic is drawn a sketch takes its place. */
    fun saveMatch(id: String, m: Preview) = update(id) { matched(it, m) }

    private fun matched(p: Project, m: Preview): Project {
        saveResult(p.id, m.result)
        writePreview(p.id, m.sketch)
        return p.copy(tileCount = m.result.tiles.size, revision = p.revision + 1, photos = m.photos, matchMillis = m.millis)
    }

    fun saveMosaic(id: String, b: Bitmap) {
        if (!dir(id).exists()) return
        val tmp = File(dir(id), "mosaic.tmp")
        tmp.outputStream().buffered().use { b.compress(Bitmap.CompressFormat.JPEG, 96, it) }
        tmp.renameTo(mosaic(id))
        writePreview(id, b)
    }

    private fun writePreview(id: String, b: Bitmap) {
        val k = 640f / maxOf(b.width, b.height, 640)
        val small = Bitmap.createScaledBitmap(b, (b.width * k).toInt().coerceAtLeast(1), (b.height * k).toInt().coerceAtLeast(1), true)
        preview(id).outputStream().use { small.compress(Bitmap.CompressFormat.JPEG, 88, it) }
    }

    private fun writeAtomically(f: File, data: ByteArray) {
        val tmp = File(f.path + ".tmp")
        tmp.writeBytes(data)
        check(tmp.renameTo(f)) { "Can't write ${f.name}" }
    }

    /** Saves a finished mosaic; [overlay] replaces the stored picture. */
    fun exportToGallery(id: String, overlay: Bitmap? = null): Uri {
        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, "mosaic_${System.currentTimeMillis()}.jpg")
            put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg")
            put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/$OUTPUT_ALBUM")
            put(MediaStore.Images.Media.IS_PENDING, 1)
        }
        val r = context.contentResolver
        val uri = checkNotNull(r.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)) { "Can't save the picture" }
        try {
            checkNotNull(r.openOutputStream(uri)).use { out ->
                if (overlay == null) mosaic(id).inputStream().use { it.copyTo(out) }
                else overlay.compress(Bitmap.CompressFormat.JPEG, 95, out)
            }
        } catch (e: Exception) {
            r.delete(uri, null, null)
            throw e
        }
        r.update(uri, ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }, null, null)
        return uri
    }
}
