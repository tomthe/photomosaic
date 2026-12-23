package io.github.tomthe.photomosaic

import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json
import java.util.Locale
import kotlin.math.roundToInt

val json = Json { ignoreUnknownKeys = true; encodeDefaults = true }

/** Order matches enum Style in engine.h. [count] is a number of tiles that suits the layout. */
enum class Style(val label: String, val hint: String, val count: Int) {
    ADAPTIVE("Adaptive", "Rectangles, large where a photo fits well and small around detail", 150),
    GRID("Grid", "Classic mosaic with equal tiles", 150),
    POLYGONS("Polygons", "Tile borders follow the outlines of the picture", 150),
    COLLAGE("Collage", "Overlapping, tilted photos", 150),
    SEGMENTS("Segments", "Large areas of photos, such as sky, walls or clothes, that have the shapes of the picture", 40),
    OBJECTS("Objects", "Things that were cut out of your photos, such as people, animals or cups", 130),
    ;

    /** Made of pieces with an outline of their own instead of tiles that share the picture among them. */
    val pieces get() = this >= SEGMENTS
}

@Serializable
data class MosaicSettings(
    val style: Style = Style.ADAPTIVE,
    val tiles: Int = 150,
    val lines: Float = 0.5f,
    val recolor: Float = 0.35f,
    /** In degrees. More than [MOST_TILT] only counts for pieces, see [tilt]. */
    val maxTilt: Float = 10f,
    val variation: Float = 0.5f,
    val mirror: Boolean = true,
    val maxUses: Int = 1,
    val lively: Float = 0.5f,
    /** 0 = crop photos freely to fit better, 1 = show as much of each photo as possible. */
    val whole: Float = 0.4f,
    /** MediaStore bucket ids; empty = every album. */
    val albums: Set<Long> = emptySet(),
    /** Only photos of the last n years; 0 = any age. */
    val maxAgeYears: Int = 0,
    /** What [tiles] was for other kinds of layouts, see [with]. */
    val otherTiles: Map<Style, Int> = emptyMap(),
) {
    /** Pieces may be turned in any direction, whole photos would look odd. */
    val tilt get() = if (style.pieces) maxTilt else minOf(maxTilt, MOST_TILT)

    /** Order matches jni.cpp. */
    fun engineParams() = floatArrayOf(
        tiles.toFloat(), recolor, lines, tilt, variation, if (mirror) 1f else 0f, maxUses.toFloat(),
        style.ordinal.toFloat(), lively, whole,
    )

    /** Changes the layout. Pieces need other numbers than whole photos, so each kind of layout has its own. */
    fun with(new: Style): MosaicSettings {
        fun kind(s: Style) = if (s.pieces) s else Style.ADAPTIVE
        if (kind(new) == kind(style)) return copy(style = new)
        return copy(style = new, tiles = otherTiles[kind(new)] ?: new.count, otherTiles = otherTiles + (kind(style) to tiles))
    }
}

/** The most that rectangular photos are tilted, in degrees. */
const val MOST_TILT = 25f

/** Important area; position and radius are fractions of the picture width. */
@Serializable
data class FocusSpot(val x: Float, val y: Float, val r: Float)

/** Such as "80 tiles". */
fun Project.size() = (if (settings.style.pieces) "piece" else "tile").let { if (tileCount == 1) "1 $it" else "$tileCount ${it}s" }
fun number(n: Int): String = String.format(Locale.getDefault(), "%,d", n)
fun duration(millis: Long): String {
    val minutes = (millis / 60_000f).roundToInt()
    return if (minutes < 1) "less than a minute" else if (minutes < 60) "about $minutes min" else "about ${minutes / 60} h ${minutes % 60} min"
}

enum class Status { QUEUED, RUNNING, DONE, FAILED }

@Serializable
data class Project(
    val id: String,
    val created: Long,
    val aspect: Float,
    val settings: MosaicSettings,
    val focus: List<FocusSpot> = emptyList(),
    /** The photo this picture was taken from, it isn't used in the mosaic; 0 if unknown. */
    val own: Long = 0,
    val status: Status = Status.QUEUED,
    val error: String? = null,
    /** 0 until the photos have been chosen. From then on the mosaic can be looked at. */
    val tileCount: Int = 0,
    /** Changes whenever an image of the mosaic was rewritten. */
    val revision: Int = 0,
    val photos: Int = 0,
    val matchMillis: Long = 0,
    val drawMillis: Long = 0,
)

/**
 * A photo placed in a tile: photo = (x, y) + scale * R(t) * M * tile, M mirroring x if m = 1. x and y are
 * fractions of the photo's width and height, s is the crop width as a fraction of the photo width.
 * g, my, dy, db, dr describe the recolouring in YCbCr: contrast around the brightness my, then a shift. sl holds
 * what is added towards the edges of the tile: Y to the right, Y to the bottom, the same for Cb and Cr. If only a
 * piece of the photo is shown, cut is its outline in the mosaic as x, y pairs.
 */
@Serializable
data class Placement(
    val id: Long, val x: Float, val y: Float, val s: Float, val t: Float, val m: Int,
    val g: Float, val my: Float, val dy: Float, val db: Float, val dr: Float, val sl: List<Float> = List(6) { 0f }, val e: Float,
    val cut: List<Float> = emptyList(),
)

/**
 * Lengths are fractions of the mosaic width, a is the tile's rotation in radians. poly is the outline of the tile if it
 * isn't a rectangle. For pieces of photos it is what hides them outside, if there is something.
 */
@Serializable
data class ResultTile(
    val cx: Float, val cy: Float, val w: Float, val h: Float, val a: Float,
    val poly: List<Float>, val cands: List<Placement>, val pick: Int = 0,
) {
    val chosen get() = cands[pick]

    /** Tile with candidate [p] as expected by jni.cpp. */
    fun pack(p: Placement = chosen): FloatArray {
        val numbers = floatArrayOf(cx, cy, w, h, a, p.x, p.y, p.s, p.t, p.m.toFloat(), p.g, p.my, p.dy, p.db, p.dr) + p.sl
        return if (p.cut.isEmpty()) numbers + poly.size / 2f + poly else numbers + p.cut.size / 2f + p.cut + poly
    }

    /** Outline as x, y pairs. A piece may be hidden in part, see [poly]. */
    fun outline(p: Placement = chosen): List<Float> {
        if (p.cut.isNotEmpty()) return p.cut
        if (poly.isNotEmpty()) return poly
        val c = kotlin.math.cos(a); val s = kotlin.math.sin(a)
        return listOf(-w / 2 to -h / 2, w / 2 to -h / 2, w / 2 to h / 2, -w / 2 to h / 2)
            .flatMap { (x, y) -> listOf(cx + c * x - s * y, cy + s * x + c * y) }
    }

    fun contains(x: Float, y: Float) = inside(outline(), x, y) && (chosen.cut.isEmpty() || poly.isEmpty() || inside(poly, x, y))

    private fun inside(p: List<Float>, x: Float, y: Float): Boolean {
        val n = p.size / 2
        var inside = false
        var j = n - 1
        for (i in 0 until n) {
            val xi = p[2 * i]; val yi = p[2 * i + 1]; val xj = p[2 * j]; val yj = p[2 * j + 1]
            if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) inside = !inside
            j = i
        }
        return inside
    }
}

/** The picture in a few pixels, [w] in a row. */
@Serializable
data class Ground(val w: Int, val px: List<Int>)

/** [ground] is what the tiny gaps between pieces of photos show. */
@Serializable
data class MosaicResult(val aspect: Float, val tiles: List<ResultTile>, val ground: Ground? = null) {
    /** Pieces and the photos of a collage lie on top of each other, the tiles of the other styles side by side. */
    val overlapping by lazy { ground != null || tiles.all { it.poly.isEmpty() } && tiles.sumOf { it.w.toDouble() * it.h } * aspect > 1.01 }

    /** Whether the tiles are so large that the thumbnails in the index look blurred in them. */
    val large get() = tiles.size <= if (ground != null) 150 else 60

    /** Topmost tile at a position given in fractions of the width. */
    fun tileAt(x: Float, y: Float) = tiles.indexOfLast { it.contains(x, y) }
    fun withPick(tile: Int, pick: Int) =
        copy(tiles = tiles.mapIndexed { i, t -> if (i == tile) t.copy(pick = pick) else t })
}
