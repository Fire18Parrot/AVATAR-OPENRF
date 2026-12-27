package com.avatardroid.app

/** The T4U's signal in a word. [error]: of the received constellation in dB (-26 near the VTX); [lost]: per cent of the blocks in the last second; [more]: the high data rate. The decoder reads down to about -7 dB at the high rate and -2 dB at the low one; the warning comes 3 to 4 dB before. */
object SignalWord {
    private fun limit(more: Boolean) = if (more) -11.0 else -5.5
    fun weak(error: Double, lost: Double, more: Boolean) = error > limit(more) || lost > 5
    fun of(error: Double, lost: Double, more: Boolean) = when { error >= 0 -> "none"; weak(error, lost, more) -> "WEAK"; error > limit(more) - 5 || lost > 1.5 -> "fair"; else -> "good" }
}
