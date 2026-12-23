package io.github.tomthe.photomosaic

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.util.Log
import androidx.work.CoroutineWorker
import androidx.work.ForegroundInfo
import androidx.work.WorkerParameters
import kotlinx.coroutines.CancellationException

/** A worker that shows a notification with its progress, so that it may run for as long as it takes. */
abstract class VisibleWorker(context: Context, params: WorkerParameters, private val id: Int) : CoroutineWorker(context, params) {
    protected val app = context.applicationContext as App
    protected var notified = 0L

    /** Label of a button that pauses the search for objects, or null. */
    protected open val pause: String? = null

    protected suspend fun foreground(text: String, fraction: Float) {
        val now = System.currentTimeMillis()
        if (now - notified < 700) return
        notified = now
        // Refused when started from the background; the work then simply runs without the notification.
        try {
            setForeground(info(text, fraction))
        } catch (e: CancellationException) {  // is an IllegalStateException, too
            throw e
        } catch (e: IllegalStateException) {
            Log.w("Mosaic", "No foreground service", e)
        }
    }

    override suspend fun getForegroundInfo() = info("Working", -1f)

    private fun info(text: String, fraction: Float): ForegroundInfo {
        app.getSystemService(NotificationManager::class.java)
            .createNotificationChannel(NotificationChannel(CHANNEL, "Mosaic queue", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(app, 0, Intent(app, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(app, CHANNEL).setSmallIcon(R.drawable.ic_notification).setContentTitle("Photomosaic")
            .setContentText(text).setContentIntent(open).setOngoing(true).setOnlyAlertOnce(true)
            .setProgress(100, (fraction * 100).toInt(), fraction < 0)
        pause?.let {
            val stop = PendingIntent.getBroadcast(app, 0, Intent(app, PauseReceiver::class.java), PendingIntent.FLAG_IMMUTABLE)
            n.addAction(Notification.Action.Builder(null, it, stop).build())
        }
        return ForegroundInfo(id, n.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
    }

    private companion object { const val CHANNEL = "queue" }
}
