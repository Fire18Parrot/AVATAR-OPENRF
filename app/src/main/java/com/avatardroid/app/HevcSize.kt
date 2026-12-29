package com.avatardroid.app

/** The picture size from HEVC parameter sets (each after 00 00 01), without the cropped edge; null if it cannot be read. */
fun hevcSize(sets: ByteArray): Pair<Int, Int>? = runCatching {
    var i = 0
    while (!(sets[i].toInt() == 0 && sets[i + 1].toInt() == 0 && sets[i + 2].toInt() == 1 && (sets[i + 3].toInt() shr 1 and 63) == 33)) i++
    val b = ArrayList<Int>(); var zeros = 0; i += 5                        // the SPS without the 03 bytes put in after two zeros
    while (i < sets.size) { val v = sets[i++].toInt() and 255; if (zeros >= 2 && v == 3) { zeros = 0; continue }; if (zeros >= 2 && v == 1) break; b += v; zeros = if (v == 0) zeros + 1 else 0 }
    var p = 0
    fun bits(n: Int): Int { var r = 0; repeat(n) { r = r shl 1 or (b[p shr 3] shr (7 - (p and 7)) and 1); p++ }; return r }
    fun ue(): Int { var n = 0; while (bits(1) == 0) check(++n < 31); return (1 shl n) - 1 + bits(n) }
    // 96 = 88 + 8 bits. The order and lengths of all fields are those of H.265, 7.3.2.2.
    bits(4); val layers = bits(3); bits(1); p += 96                       // general profile and level
    val sub = List(layers) { bits(1) to bits(1) }; if (layers > 0) p += 2 * (8 - layers)
    sub.forEach { (profile, level) -> p += 88 * profile + 8 * level }
    ue(); val chroma = ue(); if (chroma == 3) bits(1)
    var w = ue(); var h = ue()
    if (bits(1) == 1) { val x = if (chroma == 1 || chroma == 2) 2 else 1; val y = if (chroma == 1) 2 else 1; w -= x * (ue() + ue()); h -= y * (ue() + ue()) }
    // 64 to 8192 [G]: anything else is a damaged stream, not a picture.
    (w to h).takeIf { w in 64..8192 && h in 64..8192 }
}.getOrNull()
