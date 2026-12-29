package com.avatardroid.app

import android.content.ContentResolver
import android.content.ContentValues
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaMuxer
import android.net.Uri
import android.os.Environment
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.provider.MediaStore
import android.util.Log
import java.nio.ByteBuffer
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.LinkedBlockingQueue

/** The received pictures, as they are, into MP4 files in the gallery (Movies/AvatarDROID). A stream of another size gets a new file. */
class Recorder(private val resolver: ContentResolver) {
    private class Item(val data: ByteArray?, val key: Boolean, val sets: ByteArray?, val us: Long)     // no data: the end
    // 240 pictures = 4 s at 60 a second [G]: slow storage may pause that long.
    private val queue = LinkedBlockingQueue<Item>(240)
    @Volatile var on = false
        private set
    @Volatile var error = ""
        private set
    /** Files finished in this recording. */
    @Volatile var files = 0
        private set
    @Volatile private var since = 0L
    private var thread: Thread? = null

    val seconds get() = if (since == 0L) 0 else (SystemClock.elapsedRealtime() - since) / 1000

    fun start() { if (on || thread?.isAlive == true) return; queue.clear(); error = ""; files = 0; since = 0; on = true; thread = Thread(::loop, "recorder").apply { start() } }

    /** Finishes the file; waits for it, at most a few seconds. */
    // 4 s: the file is lost if it is not finished, but the app must not hang either [G].
    fun stop() { if (!on && thread == null) return; on = false; queue.clear(); queue.offer(Item(null, false, null, 0)); thread?.join(4000); thread = null; since = 0 }

    /** From the receiver's thread: never waits. If the storage is too slow, pictures up to the next key frame are left out. */
    fun picture(data: ByteArray, key: Boolean, sets: ByteArray) { if (on && !queue.offer(Item(data, key, sets, System.nanoTime() / 1000))) { queue.clear(); skip = true } }
    @Volatile private var skip = false

    private fun loop() {
        var muxer: MediaMuxer? = null; var fd: ParcelFileDescriptor? = null; var uri: Uri? = null; var track = 0; var open: ByteArray? = null; var first = 0L; var last = -1L
        val info = MediaCodec.BufferInfo()
        fun close() {
            val u = uri ?: return; uri = null
            val good = last >= 0 && runCatching { muxer?.stop() }.isSuccess
            runCatching { muxer?.release() }; runCatching { fd?.close() }; muxer = null; fd = null
            // "Pending" until now: the gallery never shows half a file.
            if (good) { resolver.update(u, ContentValues().apply { put(MediaStore.Video.Media.IS_PENDING, 0) }, null, null); files++ } else resolver.delete(u, null, null)
        }
        try {
            while (true) {
                val p = queue.take(); val data = p.data ?: break
                if (skip) { if (!p.key) continue; skip = false }
                if (uri == null || !p.sets.contentEquals(open)) {
                    if (!p.key) continue                                 // a file starts with a key frame
                    close(); open = p.sets
                    val (w, h) = hevcSize(p.sets!!) ?: (1920 to 1080)
                    val name = "Avatar_" + SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).format(Date()) + ".mp4"
                    val u = resolver.insert(MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), ContentValues().apply {
                        put(MediaStore.Video.Media.DISPLAY_NAME, name); put(MediaStore.Video.Media.MIME_TYPE, "video/mp4")
                        put(MediaStore.Video.Media.RELATIVE_PATH, Environment.DIRECTORY_MOVIES + "/AvatarDROID"); put(MediaStore.Video.Media.IS_PENDING, 1) }) ?: error("no file")
                    uri = u; last = -1; first = p.us
                    fd = resolver.openFileDescriptor(u, "rw") ?: error("no file")
                    muxer = MediaMuxer(fd!!.fileDescriptor, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4).apply {
                        track = addTrack(MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_HEVC, w, h).apply { setByteBuffer("csd-0", ByteBuffer.wrap(p.sets)) }); start() }
                    if (since == 0L) since = SystemClock.elapsedRealtime()
                }
                // 1000 us more than the last at least: MediaMuxer refuses times that stand still.
                val t = maxOf(p.us - first, last + 1000); last = t        // times must rise
                info.set(0, data.size, t, if (p.key) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
                muxer!!.writeSampleData(track, ByteBuffer.wrap(data), info)
            }
        } catch (e: Exception) {
            Log.w("AvatarDROID", "recording failed", e); error = "The recording stopped: ${e.message ?: "the storage failed"}."
        }
        on = false
        runCatching { close() }
    }
}
