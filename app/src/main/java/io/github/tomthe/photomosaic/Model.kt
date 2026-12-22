package io.github.tomthe.photomosaic

import kotlinx.serialization.Serializable
import kotlinx.serialization.json.Json

val json = Json { ignoreUnknownKeys = true; encodeDefaults = true }

/** Order matches enum Style in engine.h. */
enum class Style(val label: String, val hint: String) {
    ADAPTIVE("Adaptive", "Rectangles, large where a photo fits well and small around detail"),
    GRID("Grid", "Classic mosaic with equal tiles"),
    POLYGONS("Polygons", "Tile borders follow the outlines of the picture"),
    COLLAGE("Collage", "Overlapping, tilted photos"),
}

@Serializable
data class MosaicSettings(
    val style: Style = Style.ADAPTIVE,
    val tiles: Int = 150,
    val lines: Float = 0.5f,
    val recolor: Float = 0.35f,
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
) {
    /** Order matches jni.cpp. */
    fun engineParams() = floatArrayOf(
        tiles.toFloat(), recolor, lines, maxTilt, variation, if (mirror) 1f else 0f, maxUses.toFloat(),
        style.ordinal.toFloat(), lively, whole,
    )
}

/** Important area; position and radius are fractions of the picture width. */
@Serializable
data class FocusSpot(val x: Float, val y: Float, val r: Float)

fun tiles(count: Int) = if (count == 1) "1 tile" else "$count tiles"

enum class Status { QUEUED, RUNNING, DONE, FAILED }

@Serializable
data class Project(
    val id: String,
    val created: Long,
    val aspect: Float,
    val settings: MosaicSettings,
    val focus: List<FocusSpot> = emptyList(),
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
 * what is added towards the edges of the tile: Y to the right, Y to the bottom, the same for Cb and Cr.
 */
@Serializable
data class Placement(
    val id: Long, val x: Float, val y: Float, val s: Float, val t: Float, val m: Int,
    val g: Float, val my: Float, val dy: Float, val db: Float, val dr: Float, val sl: List<Float> = List(6) { 0f }, val e: Float,
)

/** Lengths are fractions of the mosaic width, a is the tile's rotation in radians. */
@Serializable
data class ResultTile(
    val cx: Float, val cy: Float, val w: Float, val h: Float, val a: Float,
    val poly: List<Float>, val cands: List<Placement>, val pick: Int = 0,
) {
    val chosen get() = cands[pick]

    /** Tile with candidate [p] as expected by jni.cpp. */
    fun pack(p: Placement = chosen) =
        floatArrayOf(cx, cy, w, h, a, p.x, p.y, p.s, p.t, p.m.toFloat(), p.g, p.my, p.dy, p.db, p.dr) + p.sl + poly

    /** Outline as x, y pairs. */
    fun outline(): List<Float> {
        if (poly.isNotEmpty()) return poly
        val c = kotlin.math.cos(a); val s = kotlin.math.sin(a)
        return listOf(-w / 2 to -h / 2, w / 2 to -h / 2, w / 2 to h / 2, -w / 2 to h / 2)
            .flatMap { (x, y) -> listOf(cx + c * x - s * y, cy + s * x + c * y) }
    }

    fun contains(x: Float, y: Float): Boolean {
        val p = outline()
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

@Serializable
data class MosaicResult(val aspect: Float, val tiles: List<ResultTile>) {
    /** Photos of a collage lie on top of each other, the tiles of the other styles side by side. */
    val overlapping by lazy { tiles.all { it.poly.isEmpty() } && tiles.sumOf { it.w.toDouble() * it.h } * aspect > 1.01 }

    /** Whether the tiles are so large that the thumbnails in the index look blurred in them. */
    val large get() = tiles.size <= 60

    /** Topmost tile at a position given in fractions of the width. */
    fun tileAt(x: Float, y: Float) = tiles.indexOfLast { it.contains(x, y) }
    fun withPick(tile: Int, pick: Int) =
        copy(tiles = tiles.mapIndexed { i, t -> if (i == tile) t.copy(pick = pick) else t })
}
