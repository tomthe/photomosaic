package io.github.tomthe.photomosaic

import android.content.Context
import java.io.File

/** Thin wrapper around the native matching engine and its thumbnail index. */
object Engine {
    fun interface ProgressListener {
        /** Return false to cancel. */
        fun onProgress(stage: String, fraction: Float): Boolean
    }

    init { System.loadLibrary("mosaic") }

    private var handle = 0L

    @Synchronized
    fun handle(context: Context): Long {
        if (handle == 0L) handle = open(File(context.filesDir, "index.bin").path)
        check(handle != 0L) { "The photo index can't be opened" }
        return handle
    }

    private external fun open(path: String): Long
    external fun add(handle: Long, id: Long, mtime: Long, pixels: IntArray?, width: Int, height: Int): Boolean
    external fun entries(handle: Long): LongArray
    external fun retain(handle: Long, ids: LongArray)
    external fun generate(
        handle: Long, pixels: IntArray, width: Int, height: Int, params: FloatArray, focus: FloatArray,
        allowed: LongArray, listener: ProgressListener,
    ): String?
}
