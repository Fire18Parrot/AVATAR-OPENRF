package com.avatardroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class HevcSizeTest {
    private fun hex(s: String) = s.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
    private val vtx = "00000142010101600000030000030000030000030096a00280802d165ae49326b967350101010400000300280000096020"          // from the V2 1S (live2/d3a.hevc)

    @Test fun theVtx() = assertEquals(1280 to 720, hevcSize(hex(vtx)))
    @Test fun x265at720() = assertEquals(1280 to 720, hevcSize(hex("00000142010101600000030090000003000003005da00280802d16592a4932bc05a020000003002000000303c1")))
    // 1088: coded in blocks of 64 or less, so 8 lines are cut off again.
    @Test fun x265at1080IsCroppedFrom1088() = assertEquals(1920 to 1080, hevcSize(hex("000001420101016000000300900000030000030078a003c08010e5964a924caf016808000003000800000300f040")))
    @Test fun afterAVps() = assertEquals(1280 to 720, hevcSize(hex("0000000140010c01ffff" + "00" + vtx)))
    @Test fun damagedGivesNull() {
        assertNull(hevcSize(ByteArray(0))); assertNull(hevcSize(hex("0000014201"))); assertNull(hevcSize(ByteArray(200)))
        for (n in 0..30) hevcSize(hex(vtx.take(2 * n)))                // must not throw
    }
}
