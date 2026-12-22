package io.github.tomthe.photomosaic

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapShader
import android.graphics.BlurMaskFilter
import android.graphics.Canvas
import android.graphics.ColorMatrix
import android.graphics.ColorMatrixColorFilter
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Shader
import kotlinx.coroutines.Deferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.withContext
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.roundToInt
import kotlin.math.sqrt

const val OUTPUT_PIXELS = 10_000_000

/** Draws a result from the original photos. [load] returns a photo with the given longest side, or null. */
class Renderer(private val load: (id: Long, size: Int) -> Bitmap?) {
    constructor(context: Context) : this({ id, size ->
        try { Library.decode(context, Library.uri(id), size) } catch (e: Exception) { null }
    })

    fun createBitmap(aspect: Float, pixels: Int = OUTPUT_PIXELS): Bitmap {
        val w = sqrt(pixels * aspect).roundToInt().coerceAtLeast(1)
        return Bitmap.createBitmap(w, (w / aspect).roundToInt().coerceAtLeast(1), Bitmap.Config.ARGB_8888)
    }

    /** Draws the tiles touching [region] (default: all) in order; photos are decoded in parallel. */
    suspend fun draw(result: MosaicResult, out: Bitmap, region: RectF? = null, onProgress: suspend (Float) -> Unit = {}) =
        coroutineScope {
            val w = out.width.toFloat()
            val canvas = Canvas(out)
            region?.let {
                canvas.clipRect(Rect(floor(it.left).toInt(), floor(it.top).toInt(), ceil(it.right).toInt(), ceil(it.bottom).toInt()))
            }
            val reach = 3 * SHADOW * w
            val tiles = result.tiles.filter { region == null || RectF.intersects(bounds(it, w).apply { inset(-reach, -reach) }, region) }
            val parallel = Runtime.getRuntime().availableProcessors().coerceIn(2, 6)
            val pending = ArrayDeque<Pair<ResultTile, Deferred<Bitmap?>>>()
            var next = 0
            var done = 0
            while (done < tiles.size) {
                while (next < tiles.size && pending.size < parallel) {
                    val t = tiles[next++]
                    pending += t to async(Dispatchers.IO) { photo(t.chosen, t.w * w) }
                }
                val (tile, bitmap) = pending.removeFirst()
                val b = bitmap.await()
                withContext(Dispatchers.Default) { drawTile(canvas, tile, tile.chosen, b, w) }
                b?.recycle()
                onProgress(++done / tiles.size.toFloat())
            }
        }

    /** Loads just enough pixels for a tile that is [tileWidth] pixels wide. */
    private fun photo(p: Placement, tileWidth: Float): Bitmap? {
        // The crop spans the fraction s of the width. Portrait photos are longer than wide, hence the margin.
        val size = ceil(tileWidth / p.s * 1.4f).toInt().coerceIn(64, 4096)
        return load(p.id, size)
    }

    fun drawTile(canvas: Canvas, tile: ResultTile, p: Placement, photo: Bitmap?, w: Float) {
        val path = path(tile, w)
        if (tile.a != 0f) {  // only collage photos are tilted themselves; the shadow makes them lie on top of each other
            canvas.drawPath(path, Paint(Paint.ANTI_ALIAS_FLAG).apply {
                color = 0x70000000
                maskFilter = BlurMaskFilter((SHADOW * w).coerceAtLeast(.5f), BlurMaskFilter.Blur.NORMAL)
            })
        }
        val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG or Paint.DITHER_FLAG)
        // Tiles bleed into each other a little, otherwise antialiasing leaves hairline gaps.
        paint.style = Paint.Style.FILL_AND_STROKE
        paint.strokeWidth = 1.5f
        if (photo == null) {
            paint.color = 0xFF808080.toInt()  // the photo has been deleted since
        } else {
            paint.shader = BitmapShader(photo, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP).apply { setLocalMatrix(matrix(tile, p, photo, w)) }
            paint.colorFilter = ColorMatrixColorFilter(recolor(p))
        }
        canvas.drawPath(path, paint)
    }

    /** The tile as it would look with candidate [p], for the swap list. */
    fun preview(tile: ResultTile, p: Placement, size: Int): Bitmap? {
        val r = bounds(tile, 1f)
        val k = size / maxOf(r.width(), r.height())
        val photo = photo(p, tile.w * k) ?: return null
        val b = Bitmap.createBitmap((r.width() * k).roundToInt().coerceAtLeast(1), (r.height() * k).roundToInt().coerceAtLeast(1), Bitmap.Config.ARGB_8888)
        val c = Canvas(b)
        c.translate(-r.left * k, -r.top * k)
        drawTile(c, tile, p, photo, k)
        photo.recycle()
        return b
    }

    companion object {
        /** Blur radius of collage shadows as a fraction of the mosaic width. */
        private const val SHADOW = .003f

        fun path(tile: ResultTile, w: Float) = Path().apply {
            val o = tile.outline()
            for (i in o.indices step 2) if (i == 0) moveTo(o[0] * w, o[1] * w) else lineTo(o[i] * w, o[i + 1] * w)
            close()
        }

        fun bounds(tile: ResultTile, w: Float): RectF {
            val o = tile.outline()
            val xs = o.filterIndexed { i, _ -> i % 2 == 0 }
            val ys = o.filterIndexed { i, _ -> i % 2 == 1 }
            return RectF(xs.min() * w, ys.min() * w, xs.max() * w, ys.max() * w)
        }

        /** Photo pixels to mosaic pixels, the inverse of the mapping described at [Placement]. */
        fun matrix(tile: ResultTile, p: Placement, photo: Bitmap, w: Float) = Matrix().apply {
            val k = p.s * photo.width / (tile.w * w)
            setTranslate(-p.x * photo.width, -p.y * photo.height)
            postRotate(-Math.toDegrees(p.t.toDouble()).toFloat())
            postScale((if (p.m == 1) -1 else 1) / k, 1 / k)
            postRotate(Math.toDegrees(tile.a.toDouble()).toFloat())
            postTranslate(tile.cx * w, tile.cy * w)
        }

        /** Contrast around the photo's mean brightness plus a shift of all three YCbCr channels. */
        fun recolor(p: Placement): ColorMatrix {
            val g = p.g - 1
            val y = floatArrayOf(.299f * g, .587f * g, .114f * g)
            val base = p.dy - g * p.my
            return ColorMatrix(
                floatArrayOf(
                    1 + y[0], y[1], y[2], 0f, base + 1.402f * p.dr,
                    y[0], 1 + y[1], y[2], 0f, base - .344136f * p.db - .714136f * p.dr,
                    y[0], y[1], 1 + y[2], 0f, base + 1.772f * p.db,
                    0f, 0f, 0f, 1f, 0f,
                ),
            )
        }
    }
}
