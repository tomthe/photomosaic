package io.github.tomthe.photomosaic

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.util.Log
import androidx.work.Constraints
import androidx.work.ExistingWorkPolicy
import androidx.work.OneTimeWorkRequestBuilder
import androidx.work.WorkManager
import androidx.work.WorkerParameters
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.mapLatest
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.util.concurrent.atomic.AtomicInteger

/** [done] of [total] photos were searched, [found] objects are there, and [left] is the time still needed in ms, 0 = unknown. */
data class Search(val total: Int = 0, val done: Int = 0, val found: Int = 0, val running: Boolean = false, val left: Long = 0) {
    val complete get() = total > 0 && done >= total
}

/**
 * The search for things that can be cut out of photos, see [Style.OBJECTS]. As it takes hours for a large library, it
 * only runs if the user wants it. It can be paused at any time, and whatever was found can be used right away.
 */
object Objects {
    val search = MutableStateFlow(Search())

    /** The photos that these settings allow are searched first. */
    val first = MutableStateFlow(MosaicSettings())

    val wanted: StateFlow<Boolean> get() = chosen
    private val chosen = MutableStateFlow(false)

    fun load(context: Context) { chosen.value = Library.prefs(context).getBoolean("objects", false) }

    fun want(context: Context, on: Boolean) {
        Library.prefs(context).edit().putBoolean("objects", on).apply()
        chosen.value = on
        if (on) ObjectWorker.start(context, ExistingWorkPolicy.APPEND_OR_REPLACE)
    }

    /** Photos that haven't been searched yet. */
    fun left(context: Context, photos: List<Photo>) = Library.outdated(context, photos, objects = true)

    /** Works out how far the search has got. */
    fun count(context: Context, photos: List<Photo>) {
        val entries = Engine.entries(Engine.handle(context), true)
        val ids = photos.mapTo(HashSet()) { it.id }
        val found = (entries.indices step 3).sumOf { if (entries[it] in ids) entries[it + 2].toInt() else 0 }
        search.value = Search(photos.size, photos.size - left(context, photos).size, found, search.value.running, search.value.left)
    }

    /** Searches [photos] in this order, several at a time. The first report comes at once if there is something to do. */
    suspend fun find(context: Context, photos: List<Photo>, onProgress: suspend (Search) -> Unit) {
        count(context, photos)
        val before = search.value
        val todo = left(context, photos)
        if (todo.isEmpty()) return
        // A bit more than the large cores of a phone. Each needs a lot of memory.
        val threads = (Runtime.getRuntime().availableProcessors() / 2 + 1).coerceIn(2, 6)
        val next = AtomicInteger()
        val lock = Mutex()
        var done = 0
        var found = 0
        var time = 0.0  // for one photo, on average of the last ones
        search.value = before.copy(running = true, left = 0)
        try {
            onProgress(search.value)
            coroutineScope {
                repeat(threads) {
                    launch(Dispatchers.Default) {
                        while (true) {
                            // Mosaics are more urgent, and photos have to be in the index first.
                            MosaicWorker.busy.first { !it }
                            Engine.matching.first { it == 0 }
                            ensureActive()
                            val p = todo.getOrNull(next.getAndIncrement()) ?: break
                            val began = System.nanoTime()
                            val b = try {
                                Library.decode(Library.source(context, Library.uri(p.id)), SIZE)
                            } catch (e: SecurityException) {
                                throw e  // access was withdrawn, which says nothing about the photo
                            } catch (e: Exception) {
                                Log.w("Mosaic", "Can't read photo ${p.id}", e)
                                null
                            }
                            val n = Engine.findObjects(context, p, b)
                            b?.recycle()
                            if (n < 0) continue
                            lock.withLock {
                                done++
                                found += n
                                time += ((System.nanoTime() - began) / 1e6 - time) / minOf(done, 200)
                                val left = if (done < 2 * threads) 0 else (time * (todo.size - done) / threads).toLong()
                                search.value = Search(before.total, before.done + done, before.found + found, true, left)
                                onProgress(search.value)
                            }
                        }
                    }
                }
            }
        } finally {
            search.value = search.value.copy(running = false, left = 0)
            Engine.rest(Engine.handle(context))
        }
    }

    /** Longer side of the photos that are searched, like ObjectFinder::SIDE. */
    private const val SIZE = 640
}

class ObjectWorker(context: Context, params: WorkerParameters) : VisibleWorker(context, params, 2) {
    override val pause = "Pause"

    @OptIn(ExperimentalCoroutinesApi::class)
    override suspend fun doWork(): Result = withContext(Dispatchers.Default) {
        exclusive.withLock {
            if (!Library.hasFullAccess(app) || !Objects.wanted.value) return@withLock
            val all = Library.query(app)
            val first = Objects.first.map { it.albums to it.maxAgeYears }.distinctUntilChanged()
            try {
                // Starts again with other photos if the user changes something meanwhile.
                combine(Library.limit, Objects.wanted, first) { n, on, _ -> if (on) Library.latest(all, n) else emptyList() }.mapLatest { photos ->
                    val preferred = Library.select(photos, Objects.first.value).toSet()
                    if (photos.isNotEmpty()) Objects.find(app, preferred.toList() + photos.filter { it !in preferred }) { report(it) }
                }.first()
            } catch (e: SecurityException) {
                Log.w("Mosaic", "Photo access withdrawn", e)
            }
        }
        Result.success()
    }

    private suspend fun report(s: Search) {
        val left = if (s.left > 0) ", ${duration(s.left)} left" else ""
        foreground("Cutting out objects: ${number(s.done)} of ${number(s.total)} photos$left", s.done.toFloat() / s.total)
    }

    companion object {
        private val exclusive = Mutex()

        const val NAME = "objects"

        /** Goes on with the search if there is something left to do. It is interrupted while the battery is low. */
        fun start(context: Context, policy: ExistingWorkPolicy = ExistingWorkPolicy.KEEP) {
            if (!Objects.wanted.value) return
            val charged = Constraints.Builder().setRequiresBatteryNotLow(true).build()
            WorkManager.getInstance(context).enqueueUniqueWork(NAME, policy, OneTimeWorkRequestBuilder<ObjectWorker>().setConstraints(charged).build())
        }
    }
}

/** The button in the notification. */
class PauseReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) = Objects.want(context, false)
}
