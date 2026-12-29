package com.avatardroid.app

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.view.View

/** The flight controller's characters over the picture. The view has the size of the picture. */
class OsdView(c: Context) : View(c) {
    private var font: Bitmap? = null; private var cells = ShortArray(0); private var version = -1; private var blink = true
    /** Something is on the OSD. */
    var busy = false; private set
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG); private val from = Rect(); private val to = Rect()
    private val turn = Runnable { blink = !blink; invalidate() }

    init {
        Thread {
            val b = runCatching { c.assets.open("osd/BTFL_000.bmp").use { BitmapFactory.decodeStream(it) } }.getOrNull() ?: return@Thread
            val px = IntArray(b.width * b.height); b.getPixels(px, 0, b.width, 0, 0, b.width, b.height)
            // 7f7f7f is the transparent colour of these font pictures.
            for (i in px.indices) if (px[i] and 0xffffff == 0x7f7f7f) px[i] = Color.TRANSPARENT
            val f = Bitmap.createBitmap(px, b.width, b.height, Bitmap.Config.ARGB_8888); post { font = f; invalidate() }
        }.start()
    }

    /** Takes the newest screen, if there is one. Main thread. */
    // 0 and 32 are empty characters.
    fun update() { val s = Native.osd(version) ?: return; if (s.size < 3 || s.size != 3 + s[1] * s[2]) return; version = s[0].toInt() and 0xffff; cells = s; busy = (3 until s.size).any { val n = s[it].toInt() and 0x1ff; n != 0 && n != 32 }; invalidate() }

    override fun onDraw(g: Canvas) {
        val f = font ?: return; if (cells.size < 3) return; val cols = cells[1].toInt(); val rows = cells[2].toInt(); var blinks = false
        val gw = f.width / 16; val gh = f.height / 32
        for (r in 0 until rows) for (c in 0 until cols) {
            val v = cells[3 + r * cols + c].toInt() and 0xffff; val n = v and 0x1ff; if (n == 0 || n == 32) continue
            if (v and 0x8000 != 0) { blinks = true; if (!blink) continue }
            from.set(n % 16 * gw, n / 16 * gh, (n % 16 + 1) * gw, (n / 16 + 1) * gh)
            to.set(width * c / cols, height * r / rows, width * (c + 1) / cols, height * (r + 1) / rows); g.drawBitmap(f, from, to, paint)
        }
        // 400 ms: blink rate [G], the same as in the PC window.
        removeCallbacks(turn); if (blinks) postDelayed(turn, 400)
    }
}
