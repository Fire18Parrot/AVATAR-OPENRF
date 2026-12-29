package com.avatardroid.app

import kotlin.math.max

/**
 * The delay from the camera's lens to this screen: the screen turns black or white, the camera sees it, and the pictures that come back show when.
 * The change needs the screen once and so does the picture, so the result holds one trip through the screen, as for an eye watching.
 */
object DelayTest {
    const val COLS = 16; const val ROWS = 9
    /** Times in ms. [v]: brightness of COLS x ROWS fields of the newest picture at [t]. */
    class Sample(val t: Double, val v: FloatArray)
    class Edge(val t: Double, val white: Boolean)
    class Result(val ms: List<Double>, val contrast: Double, val why: String) { val typical: Double get() = ms.sorted().let { if (it.isEmpty()) 0.0 else it[it.size / 2] } }

    fun fields(p: IntArray, w: Int, h: Int): FloatArray {
        val v = FloatArray(COLS * ROWS)
        for (r in 0 until ROWS) for (c in 0 until COLS) {
            var s = 0f; var n = 0
            for (y in h * r / ROWS until h * (r + 1) / ROWS) for (x in w * c / COLS until w * (c + 1) / COLS) { val q = p[y * w + x]; s += .2126f * (q shr 16 and 255) + .7152f * (q shr 8 and 255) + .0722f * (q and 255); n++ }
            v[r * COLS + c] = s / max(n, 1)
        }
        return v
    }

    fun evaluate(samples: List<Sample>, edges: List<Edge>): Result {
        // The first change has no time before it to compare with.
        val e = edges.drop(1)
        fun mean(a: Double, b: Double, k: Int): Double { var s = 0.0; var n = 0; for (x in samples) if (x.t >= a && x.t < b) { s += x.v[k]; n++ }; return if (n > 0) s / n else Double.NaN }
        var tile = -1; var best = 0.0                                   // the field that follows the screen most surely
        for (k in 0 until COLS * ROWS) {
            // Changes come every 560 to 650 ms. 330 to 480 ms after one the picture has surely settled, and the next has not come [G].
            val d = e.map { (mean(it.t + 330, it.t + 480, k) - mean(it.t - 120, it.t, k)) * if (it.white) 1 else -1 }.filter { !it.isNaN() }.sorted()
            // The weakest quarter decides: a field that only sometimes follows is no use [G].
            if (d.size >= 6 && d[d.size / 4] > best) { best = d[d.size / 4]; tile = k }
        }
        // 12 of 255: more than the noise of a camera [G].
        if (tile < 0 || best < 12) return Result(emptyList(), best, "The camera did not see the screen change. Hold it close to the middle of the screen, dim the room a little and try again.")
        val ms = ArrayList<Double>()
        for (x in e) {
            val a = mean(x.t - 120, x.t, tile); val b = mean(x.t + 330, x.t + 480, tile); val sign = if (x.white) 1 else -1; val half = (a + b) / 2
            if (!((b - a) * sign > best / 2)) continue
            val run = samples.filter { it.t >= x.t && it.t < x.t + 480 }
            // Two pictures in a row past the middle: one alone may be noise.
            val i = run.indices.firstOrNull { j -> (run[j].v[tile] - half) * sign > 0 && (j + 1 >= run.size || (run[j + 1].v[tile] - half) * sign > 0) } ?: continue
            ms += run[i].t - x.t
        }
        return if (ms.size < 8) Result(ms, best, "Only ${ms.size} changes could be read. Hold the camera still, closer to the screen, and try again.") else Result(ms, best, "")
    }
}
