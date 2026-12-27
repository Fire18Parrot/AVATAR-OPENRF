package com.avatardroid.app

/** The receiver (native/avatar/engine.h). [stop] and the starts block for up to a second or two: not on the main thread. */
object Native {
    interface Sink {
        /** One whole picture, or with [config] the parameter sets. From a native thread; must not wait. */
        fun onPicture(data: ByteArray, key: Boolean, config: Boolean)
    }
    init { System.loadLibrary("avatardroid") }
    external fun create(assetDir: String, threads: Int, sink: Sink)
    /** [channelMhz] from [channels]. [vtxId]: the 8 hex digits as an Int, 0x1900a1b2 for the first VTX. [goggles]: the ID we call ourselves, the one the VTX was or will be bound with. [bind]: only when the user asked for it; searches up to 60 s, [vtxId] is ignored. [listen]: sends nothing, reads the IDs of goggles and VTX that are linked ("heard_goggles", "heard_vtx" in [status]). [bu]: the adapter is an RTL8812BU. False: see "error" in [status]. */
    external fun startRadio(fd: Int, channelMhz: Int, vtxId: Int, bind: Boolean, goggles: Int, listen: Boolean, bu: Boolean): Boolean
    /** JSON list of {"mhz":5839,"extra":false}. */
    external fun channels(): String
    external fun startReplay(path: String, loop: Boolean): Boolean
    external fun stop()
    external fun command(name: String): Boolean
    /** Our sending power, 0 (lowest) to "power_max" in [status], 0.25 dB a step. */
    external fun power(index: Int)
    /** Asks the VTX for about 6 instead of 1.2 Mbit/s. */
    external fun quality(more: Boolean)
    external fun status(): String
    /** RTL8812BU: the last lines, without IDs; and a line of the app's for them. */
    external fun log(): String
    external fun note(line: String)
    /** RTL8812BU: a few captured blocks of weak signal, null if there were none. Raw radio, so the IDs of VTX and goggles are in it. */
    external fun weak(): ByteArray?
    /** The flight controller's OSD: version, columns, rows, then the cells (character, page << 8, blink << 15). Null if unchanged since version [known]. */
    external fun osd(known: Int): ShortArray?
}
