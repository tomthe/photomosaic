package io.github.tomthe.photomosaic

import android.content.Context
import android.graphics.Bitmap
import java.io.File

/** Thin wrapper around the native matching engine and its thumbnail index. Everything may run in parallel. */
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

    /**
     * Looks for the pieces that [Style.SEGMENTS] is made of in photos that haven't been searched yet. Takes about a
     * thousandth of a second per photo. False if [go] stopped it; what was found until then is kept.
     */
    fun findSegments(context: Context, photos: List<Photo>, go: ProgressListener) =
        findAreas(handle(context), LongArray(photos.size) { photos[it].id }, go)

    /** Chooses the photos for a mosaic; null if [go] returned false. [own] is the photo that the target shows, or 0. */
    fun match(
        context: Context, target: Bitmap, settings: MosaicSettings, focus: List<FocusSpot>, photos: List<Photo>, own: Long = 0,
        go: ProgressListener,
    ): MosaicResult? {
        val allowed = Library.select(photos, settings)
        check(allowed.isNotEmpty()) { "No photos match the chosen albums and age" }
        val text = generate(
            handle(context), Library.pixels(target), target.width, target.height, settings.engineParams(),
            focus.flatMap { listOf(it.x, it.y, it.r) }.toFloatArray(), LongArray(allowed.size) { allowed[it].id }, own, go,
        ) ?: return null
        check(!text.startsWith("!")) { text.drop(1) }
        return json.decodeFromString<MosaicResult>(text)
    }

    private external fun open(path: String): Long
    external fun add(handle: Long, id: Long, mtime: Long, pixels: IntArray?, width: Int, height: Int): Boolean
    external fun entries(handle: Long): LongArray
    external fun retain(handle: Long, ids: LongArray)
    private external fun findAreas(handle: Long, ids: LongArray, listener: ProgressListener): Boolean
    private external fun generate(
        handle: Long, pixels: IntArray, width: Int, height: Int, params: FloatArray, focus: FloatArray,
        allowed: LongArray, own: Long, listener: ProgressListener,
    ): String?

    /**
     * Adds a tile (see [ResultTile.pack]) to a part of the mosaic: [out] holds [width] x [height] pixels, the first
     * one is at ([left], [top]) of a mosaic that is [scale] pixels wide. Colours in [out] are premultiplied.
     */
    external fun draw(
        out: IntArray, left: Int, top: Int, width: Int, height: Int, scale: Float, tile: FloatArray, overlap: Boolean,
        photo: IntArray?, photoWidth: Int, photoHeight: Int,
    )

    /** The same with the small version of photo [id] in the index. */
    external fun sketch(
        handle: Long, out: IntArray, left: Int, top: Int, width: Int, height: Int, scale: Float, tile: FloatArray,
        overlap: Boolean, id: Long,
    )
}
