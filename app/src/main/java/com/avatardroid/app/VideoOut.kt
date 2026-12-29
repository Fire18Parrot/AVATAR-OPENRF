package com.avatardroid.app

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import android.view.Surface
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/** The pictures through the phone's HEVC decoder onto the screen. A decoder that fails is made anew and goes on at the next key frame. */
class VideoOut : Native.Sink {
    private class Unit(val data: ByteArray, val key: Boolean, val sets: ByteArray, val at: Long = System.nanoTime())     // with the parameter sets it was made for
    // 30 pictures = half a second [G]: later than that nobody wants to see them.
    private val queue = LinkedBlockingQueue<Unit>(30)
    @Volatile private var csd: ByteArray? = null
    @Volatile private var surface: Surface? = null
    private var thread: Thread? = null
    val shown = AtomicInteger()
    @Volatile var recorder: Recorder? = null
    val restarts = AtomicInteger()
    private val since = java.util.concurrent.ConcurrentHashMap<Long, Long>(); private var held = 0L; private var heldN = 0; private var heldMax = 0L
    @Volatile var freezes = 0; @Volatile var longestFreeze = 0L; private var lastShown = 0L       // pauses of more than 100 ms between two pictures
    /** From a picture's arrival to its way onto the screen, since the last call: mean and longest, ms. */
    @Synchronized fun delay(): Pair<Double, Double> { val r = (if (heldN > 0) held / 1e6 / heldN else 0.0) to heldMax / 1e6; held = 0; heldN = 0; heldMax = 0; return r }
    @Synchronized private fun out(us: Long) { val now = System.nanoTime(); if (lastShown != 0L) { val p = (now - lastShown) / 1000000; if (p > 100) { freezes++; if (p > longestFreeze) longestFreeze = p; Native.note("FREEZE of the picture: $p ms") } }; lastShown = now; val t = since.remove(us) ?: return; val d = System.nanoTime() - t; held += d; heldN++; if (d > heldMax) heldMax = d }
    @Volatile var decoder = ""
        private set
    @Volatile private var needKey = true
    /** Width and height of the stream's pictures; the screen's layout follows it. */
    @Volatile var size = 1280 to 720
        private set

    override fun onPicture(data: ByteArray, key: Boolean, config: Boolean) {
        if (config) { queue.clear(); csd = data; return }        // what waits is of the stream before
        val sets = csd ?: return
        recorder?.picture(data, key, sets)
        if (!queue.offer(Unit(data, key, sets))) { queue.clear(); needKey = true }   // the decoder is behind: catch up at a key frame
    }

    @Synchronized fun fresh() { freezes = 0; longestFreeze = 0; lastShown = 0 }

    fun attach(s: Surface) {
        detach()
        surface = s; needKey = true
        // 120: asks the phone for its fast display mode, since a picture waits less for the next refresh there.
        if (Build.VERSION.SDK_INT >= 30) runCatching { s.setFrameRate(120f, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT) }
        thread = Thread({ loop(s) }, "video").apply { priority = Thread.MAX_PRIORITY; start() }
    }

    /** Returns once nothing draws on the surface any more. */
    fun detach() { surface = null; thread?.interrupt(); thread?.join(2000); thread = null }

    private fun loop(s: Surface) {
        var codec: MediaCodec? = null
        val info = MediaCodec.BufferInfo()
        var n = 0L; var late: Unit? = null; var open: ByteArray? = null
        fun close() { codec?.let { runCatching { it.stop() }; runCatching { it.release() } }; codec = null }
        while (surface === s) {
            try {
                val c = codec
                if (c != null) while (true) {                    // show what is ready; only the newest if several are
                    val i = c.dequeueOutputBuffer(info, 0)
                    if (i == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) shape(c.outputFormat)
                    if (i < 0) { if (i == MediaCodec.INFO_TRY_AGAIN_LATER) break else continue }
                    c.releaseOutputBuffer(i, true); out(info.presentationTimeUs); shown.incrementAndGet()
                }
                val u = late ?: queue.poll(1, TimeUnit.MILLISECONDS) ?: continue
                late = null
                if (u.sets !== open) { open = u.sets; close(); needKey = true }     // another stream, perhaps another size: a new decoder
                if (needKey && !u.key) continue
                val d = codec ?: MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_HEVC).also {
                    codec = it
                    // A size that cannot be read is only a hint for the decoder; it finds the true one in the stream.
                    val (w, h) = hevcSize(u.sets) ?: (1920 to 1080)
                    val f = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_HEVC, w, h)
                    // One byte a pixel: no compressed picture comes near it, and some decoders refuse a picture larger than their default.
                    f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, w * h)
                    f.setByteBuffer("csd-0", ByteBuffer.wrap(u.sets))
                    // 0 = real time; low latency exists from Android 11 on.
                    f.setInteger(MediaFormat.KEY_PRIORITY, 0)
                    if (Build.VERSION.SDK_INT >= 30) f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    it.configure(f, s, null, 0); it.start(); decoder = it.name
                    Log.i(TAG, "decoder ${it.name}, stream ${w}x$h")
                }
                // 4 ms: no input buffer free, so first look for finished pictures again.
                val i = d.dequeueInputBuffer(4000)
                if (i < 0) { late = u; continue }
                needKey = false
                d.getInputBuffer(i)!!.apply { clear(); put(u.data) }
                // 16667 us: the times are made up (60 a second); they only have to rise and to name the picture. 60: no memory for lost ones.
                since[n * 16667] = u.at; if (since.size > 60) since.clear()
                d.queueInputBuffer(i, 0, u.data.size, n++ * 16667, if (u.key) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
            } catch (e: InterruptedException) {
                break
            } catch (e: Exception) {
                Log.w(TAG, "decoder failed, starting it again", e)
                close(); needKey = true; late = null; restarts.incrementAndGet()
                // 50 ms: a decoder that fails at once should not keep the processor busy.
                try { Thread.sleep(50) } catch (_: InterruptedException) { break }
            }
        }
        close()
    }

    /** The decoder's own word on the size counts, less the edge it cuts off. */
    private fun shape(f: MediaFormat) {
        fun n(k: String) = if (f.containsKey(k)) f.getInteger(k) else null
        val r = n("crop-right"); val b = n("crop-bottom")
        val w = if (r != null) r + 1 - (n("crop-left") ?: 0) else n(MediaFormat.KEY_WIDTH) ?: return
        val h = if (b != null) b + 1 - (n("crop-top") ?: 0) else n(MediaFormat.KEY_HEIGHT) ?: return
        if (w > 0 && h > 0) size = w to h
    }

    private companion object { const val TAG = "AvatarDROID" }
}
