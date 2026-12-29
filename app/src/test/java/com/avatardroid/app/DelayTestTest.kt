package com.avatardroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.Random

class DelayTestTest {
    /** A camera that sees the screen in a part of its picture, pictures every 10 ms that are looked at every 4 ms, noise. */
    private fun run(delay: Double, seen: Boolean = true): DelayTest.Result {
        // 4: a fixed start, so that every run has the same noise.
        val r = Random(4); val edges = ArrayList<DelayTest.Edge>(); var t = 1000.0; var w = false
        repeat(26) { w = !w; edges += DelayTest.Edge(t, w); t += 560 + r.nextInt(90) }
        val s = ArrayList<DelayTest.Sample>(); var q = 700.0
        while (q < t) { val made = q - (q % 10.0) - delay; val on = edges.lastOrNull { it.t <= made }?.white ?: false
            s += DelayTest.Sample(q, FloatArray(DelayTest.COLS * DelayTest.ROWS) { k -> (if (seen && k in 60..80 && on) 180f else 40f) + r.nextInt(12) }); q += 4 }
        return DelayTest.evaluate(s, edges)
    }
    @Test fun knownDelays() { for (d in listOf(20.0, 45.0, 56.0, 120.0)) { val r = run(d); assertEquals("", r.why); assertTrue("$d gave ${r.typical}", r.typical - d in 0.0..14.0); assertTrue(r.ms.size >= 22) } }
    @Test fun cameraLooksElsewhere() { val r = run(45.0, false); assertTrue(r.why.isNotEmpty()); assertTrue(r.ms.isEmpty()) }
    @Test fun nothingRecorded() { assertTrue(DelayTest.evaluate(emptyList(), emptyList()).why.isNotEmpty()) }
    @Test fun brightness() { val p = IntArray(64 * 36) { i -> if (i % 64 < 32) -1 else 0xff000000.toInt() }; val v = DelayTest.fields(p, 64, 36); assertEquals(255f, v[0], .5f); assertEquals(0f, v[15], .5f) }
}
