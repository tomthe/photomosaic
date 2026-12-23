package io.github.tomthe.photomosaic

import android.content.Context
import android.graphics.BitmapFactory
import android.util.Log
import androidx.work.ExistingWorkPolicy
import androidx.work.OneTimeWorkRequestBuilder
import androidx.work.WorkManager
import androidx.work.WorkerParameters
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.mapLatest
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

/** Brings the photo index up to date, then works through the queue. */
class MosaicWorker(context: Context, params: WorkerParameters) : VisibleWorker(context, params, 1) {
    private val projects = app.projects

    override suspend fun doWork(): Result = withContext(Dispatchers.Default) {
        exclusive.withLock {
            busy.value = true
            try { work() } finally { busy.value = false }
        }
    }

    @OptIn(ExperimentalCoroutinesApi::class)
    private suspend fun work(): Result {
        // Only one worker runs at a time, so a job still marked as running was left behind by an earlier one.
        projects.all.value.filter { it.status == Status.RUNNING }.forEach { p -> projects.update(p.id) { it.copy(status = Status.QUEUED) } }
        if (!Library.hasFullAccess(app)) return Result.success()
        val all = Library.query(app)
        if (projects.nextQueued() != null || Library.outdated(app, Library.latest(all)).size > 20) foreground("Preparing", -1f)
        var news = false
        val photos = try {
            // Starts again if the user asks for more or fewer photos meanwhile.
            Library.limit.mapLatest { n ->
                Library.latest(all, n).also { photos -> Library.sync(app, photos, all) { news = true; foreground("Indexing photos", it) } }
            }.first()
        } catch (e: SecurityException) {
            Log.w("Mosaic", "Photo access withdrawn", e)
            return Result.success()  // the queue waits until access is back
        }
        // If the search for objects is running already, it has left out photos that weren't in the index.
        if (news) ObjectWorker.start(app, ExistingWorkPolicy.APPEND_OR_REPLACE)
        while (true) {
            val p = projects.nextQueued() ?: break
            process(p, photos)
        }
        return Result.success()
    }

    private suspend fun process(p: Project, photos: List<Photo>) {
        projects.update(p.id) { it.copy(status = Status.RUNNING, error = null) }
        try {
            notified = 0
            val renderer = Renderer(app)
            // Already there if the settings screen has done it, or if drawing was interrupted.
            var result = projects.result(p.id)
            if (result == null) {
                report(p, "Matching photos", 0f)
                val target = checkNotNull(BitmapFactory.decodeFile(projects.target(p.id).path)) { "The picture is missing" }
                val go = Engine.ProgressListener { stage, f ->
                    projects.progress.value = mapOf(p.id to JobProgress(stage, f))
                    !isStopped && !projects.isCancelled(p.id)
                }
                val found = p.settings.style != Style.SEGMENTS || Engine.findSegments(app, Library.select(photos, p.settings), go)
                val began = System.nanoTime()
                result = if (found) Engine.match(app, target, p.settings, p.focus, photos, p.own, go) else null
                if (result == null) {
                    if (isStopped) throw CancellationException("stopped")
                    return  // deleted while running
                }
                val millis = (System.nanoTime() - began) / 1_000_000
                projects.saveMatch(p.id, Preview(result, renderer.sketch(result, MainViewModel.SKETCH), Library.select(photos, p.settings).size, millis))
            }
            val began = System.nanoTime()
            val picture = renderer.draw(result) {
                report(p, "Drawing", it)
                if (projects.isCancelled(p.id)) throw Deleted()
            }
            projects.saveMosaic(p.id, picture)
            val millis = (System.nanoTime() - began) / 1_000_000
            projects.update(p.id) { it.copy(status = Status.DONE, tileCount = result.tiles.size, revision = it.revision + 1, drawMillis = millis) }
        } catch (_: Deleted) {
        } catch (e: CancellationException) {
            projects.update(p.id) { it.copy(status = Status.QUEUED) }
            throw e
        } catch (e: Throwable) {  // includes OutOfMemoryError: one bad job must not stop the queue
            Log.e("Mosaic", "Job failed", e)
            projects.update(p.id) { it.copy(status = Status.FAILED, error = e.message ?: e.javaClass.simpleName) }
        } finally {
            projects.progress.value = emptyMap()
        }
    }

    private class Deleted : Exception()

    private suspend fun report(p: Project, stage: String, f: Float) {
        projects.progress.value = mapOf(p.id to JobProgress(stage, f))
        foreground("$stage, ${projects.all.value.count { it.status == Status.QUEUED }} more in the queue", f)
    }

    companion object {
        private val exclusive = Mutex()
        val busy = MutableStateFlow(false)

        fun start(context: Context) {
            // Appending instead of keeping: a job added while the worker is finishing must not be missed.
            WorkManager.getInstance(context).enqueueUniqueWork(
                "mosaic", ExistingWorkPolicy.APPEND_OR_REPLACE, OneTimeWorkRequestBuilder<MosaicWorker>().build(),
            )
        }
    }
}
