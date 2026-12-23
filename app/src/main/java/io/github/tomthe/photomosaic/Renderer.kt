package io.github.tomthe.photomosaic

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import kotlinx.coroutines.Deferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.async
import kotlinx.coroutines.coroutineScope
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sqrt

const val OUTPUT_PIXELS = 10_000_000

/** Draws mosaics: a sketch from the index within milliseconds, the finished picture from the original photos. */
class Renderer(private val context: Context) {
    /** Part of a mosaic that is [scale] pixels wide in total. */
    private class Area(val left: Int, val top: Int, val width: Int, val height: Int, val scale: Float) {
        val pixels = IntArray(width * height)

        /** Tiles leave out nothing of a whole mosaic, but around a single one the bitmap is transparent. */
        fun toBitmap(single: Boolean = false): Bitmap {
            for (i in pixels.indices) {
                val p = pixels[i]
                val a = p ushr 24
                if (!single) pixels[i] = p or (255 shl 24)
                else if (a in 1..254) pixels[i] = Color.argb(a, unmultiplied(p shr 16, a), unmultiplied(p shr 8, a), unmultiplied(p, a))
            }
            return Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888).also {
                it.setPixels(pixels, 0, width, 0, 0, width, height)
                if (!single) it.setHasAlpha(false)
            }
        }

        private fun unmultiplied(p: Int, alpha: Int) = ((p and 255) * 255 / alpha).coerceAtMost(255)
    }

    private fun canvas(aspect: Float, width: Int) = Area(0, 0, width, (width / aspect + .01f).toInt().coerceAtLeast(1), width.toFloat())

    /** Draws what gaps between pieces of photos show. */
    private fun ground(a: Area, r: MosaicResult) {
        val g = r.ground ?: return
        val all = ResultTile(.5f, .5f / r.aspect, 1f, 1f / r.aspect, 0f, emptyList(), listOf(Placement(0, .5f, .5f, 1f, 0f, 0, 1f, 0f, 0f, 0f, 0f, e = 0f)))
        Engine.draw(a.pixels, a.left, a.top, a.width, a.height, a.scale, all.pack(), false, g.px.toIntArray(), g.w, g.px.size / g.w)
    }

    fun sketch(result: MosaicResult, width: Int): Bitmap {
        val area = canvas(result.aspect, width)
        ground(area, result)
        result.tiles.forEach { sketch(area, it, it.chosen, result.overlapping) }
        return area.toBitmap()
    }

    private fun sketch(a: Area, tile: ResultTile, p: Placement, overlap: Boolean) =
        Engine.sketch(Engine.handle(context), a.pixels, a.left, a.top, a.width, a.height, a.scale, tile.pack(p), overlap, p.id)

    suspend fun draw(result: MosaicResult, pixels: Int = OUTPUT_PIXELS, onProgress: suspend (Float) -> Unit = {}): Bitmap {
        val area = canvas(result.aspect, sqrt(pixels * result.aspect).roundToInt().coerceAtLeast(1))
        ground(area, result)
        draw(area, result.tiles, result.overlapping, onProgress)
        return area.toBitmap()
    }

    /** Brings the surroundings of one tile in [mosaic] up to date after its photo has changed. */
    suspend fun redraw(result: MosaicResult, tile: Int, mosaic: Bitmap) {
        val w = mosaic.width.toFloat()
        val t = result.tiles[tile]
        val b = bounds(t, w)
        if (t.chosen.cut.isNotEmpty()) {  // any other piece with its shadow may have been there before
            for (p in t.cands) b.union(bounds(t, w, p))
            b.inset(-REACH * w, -REACH * w)
        }
        val r = Rect(floor(b.left).toInt(), floor(b.top).toInt(), ceil(b.right).toInt(), ceil(b.bottom).toInt())
        if (!r.intersect(0, 0, mosaic.width, mosaic.height)) return
        val area = Area(r.left, r.top, r.width(), r.height(), w)
        val near = RectF(r).apply { inset(-REACH * w - 2, -REACH * w - 2) }
        ground(area, result)
        draw(area, result.tiles.filter { RectF.intersects(bounds(it, w), near) }, result.overlapping) {}
        Canvas(mosaic).drawBitmap(area.toBitmap(), r.left.toFloat(), r.top.toFloat(), null)
    }

    /**
     * Draws tiles in order while the next photos are being decoded in parallel. A few tiles need large photos, of
     * which only some fit into memory at once.
     */
    @OptIn(ExperimentalCoroutinesApi::class)
    private suspend fun draw(area: Area, tiles: List<ResultTile>, overlap: Boolean, onProgress: suspend (Float) -> Unit) = coroutineScope {
        val decoders = Dispatchers.IO.limitedParallelism(DECODERS)
        val pending = ArrayDeque<Pair<ResultTile, Deferred<Bitmap?>>>()
        fun size(t: ResultTile) = photoWidth(t.chosen, t.w * area.scale).let { (it * it).toLong() }
        var waiting = 0L
        var next = 0
        var buffer: IntArray? = null
        while (next < tiles.size || pending.isNotEmpty()) {
            while (next < tiles.size && pending.size < 2 * DECODERS && (pending.isEmpty() || waiting + size(tiles[next]) <= MAX_WAITING)) {
                val t = tiles[next++]
                waiting += size(t)
                pending += t to async(decoders) { photo(t.chosen, t.w * area.scale) }
            }
            val (tile, photo) = pending.removeFirst()
            buffer = draw(area, tile, tile.chosen, photo.await(), overlap, buffer)
            waiting -= size(tile)
            onProgress((next - pending.size) / tiles.size.toFloat())
        }
    }

    /** Returns the buffer it used for the photo so that the next photo can use it again. */
    private fun draw(a: Area, tile: ResultTile, p: Placement, photo: Bitmap?, overlap: Boolean, buffer: IntArray? = null): IntArray? {
        val b = photo?.run {
            val size = width * height
            (if (buffer != null && buffer.size >= size) buffer else IntArray(size)).also { getPixels(it, 0, width, 0, 0, width, height) }
        }
        Engine.draw(a.pixels, a.left, a.top, a.width, a.height, a.scale, tile.pack(p), overlap, b, photo?.width ?: 0, photo?.height ?: 0)
        photo?.recycle()
        return b ?: buffer
    }

    /** How many pixels of a photo's width it takes to fill a tile that is [tileWidth] pixels wide. */
    private fun photoWidth(p: Placement, tileWidth: Float) = min(OVERSAMPLING * tileWidth / p.s, MAX_SIDE)

    /** Loads just enough pixels for a tile that is [tileWidth] pixels wide, null if the photo is gone. */
    private fun photo(p: Placement, tileWidth: Float): Bitmap? = try {
        Library.decode(Library.source(context, Library.uri(p.id))) { w, h -> min(photoWidth(p, tileWidth) / w, MAX_SIDE / max(w, h)) }
    } catch (e: Exception) { null }

    /** The tile with candidate [p] for the list of alternatives; [sharp] reads the original photo. */
    fun preview(tile: ResultTile, p: Placement, size: Int, sharp: Boolean): Bitmap {
        val r = bounds(tile, 1f, p)
        val k = size / max(r.width(), r.height()).coerceAtLeast(.001f)
        val area = Area(floor(r.left * k).toInt(), floor(r.top * k).toInt(), ceil(r.width() * k).toInt() + 1, ceil(r.height() * k).toInt() + 1, k)
        if (sharp) draw(area, tile, p, photo(p, tile.w * k), false) else sketch(area, tile, p, false)
        return area.toBitmap(single = true)
    }

    companion object {
        /** How far shadows reach, as a fraction of the mosaic width; see drawShadow in renderer.cpp. */
        private const val REACH = .008f
        private const val OVERSAMPLING = 1.2f
        private const val MAX_SIDE = 4096f
        /** Pixels of photos that may be decoded in advance, four bytes each. */
        private const val MAX_WAITING = 64_000_000L
        private val DECODERS = Runtime.getRuntime().availableProcessors().coerceIn(2, 8)

        private fun path(o: List<Float>, w: Float) = Path().apply {
            for (i in o.indices step 2) if (i == 0) moveTo(o[0] * w, o[1] * w) else lineTo(o[i] * w, o[i + 1] * w)
            close()
        }

        fun path(tile: ResultTile, w: Float) = path(tile.outline(), w).apply {
            if (tile.chosen.cut.isNotEmpty() && tile.poly.isNotEmpty()) op(path(tile.poly, w), Path.Op.INTERSECT)
        }

        private fun bounds(o: List<Float>, w: Float) = RectF(o[0] * w, o[1] * w, o[0] * w, o[1] * w).apply {
            for (i in o.indices step 2) union(o[i] * w, o[i + 1] * w)
        }

        /** Where candidate [p] can be seen, or empty. */
        fun bounds(tile: ResultTile, w: Float, p: Placement = tile.chosen) = bounds(tile.outline(p), w).apply {
            if (p.cut.isNotEmpty() && tile.poly.isNotEmpty() && !intersect(bounds(tile.poly, w))) setEmpty()
        }
    }
}
