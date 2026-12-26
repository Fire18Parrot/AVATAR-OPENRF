package com.avatardroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

class ProfilesTest {
    private val two = Profiles().bound("1900abcd", 5805, "19a4c25e")

    @Test fun firstStart() {
        for (s in listOf(null, "")) assertEquals(Profiles(listOf(Vtx("My VTX", "1900a1b2", 5839)), 0, false), Profiles.parse(s))
    }
    @Test fun roundTrip() {
        val p = two.rename("Ä \"quoted\" \\ 飛").copy(extra = true, me = "1912ab34")
        assertEquals(p, Profiles.parse(p.toJson())); assertEquals(p.select(0), Profiles.parse(p.select(0).toJson()))
    }
    @Test fun damagedDataNeverThrows() {
        val good = two.toJson()
        for (n in 0..good.length) assertTrue(Profiles.parse(good.take(n)).list.isNotEmpty())
        for (n in good.indices) assertTrue(Profiles.parse(good.replaceRange(n, n + 1, "\u0000")).list.isNotEmpty())
        for (s in listOf("null", "[]", "{}", "7", "{\"list\":7}", "{\"list\":[]}", "{\"list\":[null,3,{}]}", "{\"list\":[{\"id\":\"xyz\"}]}", "{\"list\":[{\"id\":\"ffffffff\"}]}")) assertEquals(Profiles(), Profiles.parse(s))
    }
    @Test fun wrongFieldsAreRepaired() {
        val p = Profiles.parse("""{"selected":"nope","extra":"x","list":[{"id":"1900ABCD","name":"  ","channel":5600},{"id":"1900abcd"},{"id":"1900a1b2","name":"a\nb","channel":5735},5]}""")
        assertEquals(listOf(Vtx("VTX 1900abcd", "1900abcd", 5839), Vtx("a b", "1900a1b2", 5735)), p.list); assertEquals(0, p.selected); assertEquals(false, p.extra)
    }
    @Test fun changesTouchOnlyTheChosenOne() {
        val p = two.select(0).channel(5735).rename("Whoop")
        assertEquals(listOf(Vtx("Whoop", "1900a1b2", 5735), Vtx("VTX 2", "1900abcd", 5805, "19a4c25e")), p.list)
        assertEquals("Whoop", p.rename(" \n ").now.name); assertSame(p, p.select(5))
    }
    @Test fun delete() {
        assertEquals(listOf(Vtx.name("My VTX")), two.delete().list.map { it.name }); assertEquals(0, two.delete().selected)
        assertEquals("1900abcd", two.select(0).delete().now.id)
        assertSame(two.delete().delete().list.single(), two.list[0])
    }
    @Test fun bindingAKnownVtxKeepsItsName() {
        val p = two.bound("1900a1b2", 5770, "19a4c25e")
        assertEquals(2, p.list.size); assertEquals(Vtx("My VTX", "1900a1b2", 5770, "19a4c25e"), p.now)
    }
    @Test fun newNamesAreFree() {
        val p = two.delete().rename("VTX 2").bound("1900abcd", 5805, "19a4c25e"); assertEquals("VTX 3", p.now.name)
    }
    @Test fun ids() {
        assertEquals("1900abcd", Vtx.id(" 1900ABCD ")); for (s in listOf(null, "", "1900abc", "1900abcg", "ffffffff", "00000000", "0x190072")) assertNull(Vtx.id(s))
        assertEquals(0x1900a1b2, Vtx("a", "1900a1b2", 5839).number); assertEquals(-2, Vtx("a", "fffffffe", 5839).number)
    }
    @Test fun theIdOfRealGoggles() {   // read by listening: only this VTX gets it, the app's own ID for binding stays
        val p = Profiles(me = "19123456").bound("1900aaaa", 5805, "1900bbbb"); assertEquals("1900bbbb", p.now.goggles); assertEquals("19123456", p.me); assertEquals(5805, p.now.channel)
        val q = p.bound("1900a1b2", 5839, "1900bbbb"); assertEquals("1900bbbb", q.now.goggles); assertEquals("My VTX", q.now.name); assertEquals(p.list.size, q.list.size)
    }
    @Test fun usualIds() { assertTrue(Vtx.usual("1900a1b2")); assertTrue(Vtx.usual("1d00abcd")); assertTrue(!Vtx.usual("0919abcd")) }
    @Test fun names() {
        assertEquals(24, Vtx.name("x".repeat(99))!!.length); assertNull(Vtx.name(" \t\n")); assertEquals("a".repeat(23), Vtx.name("a".repeat(23) + "\uD83D\uDE00"))
    }
    @Test fun channels() {
        for (s in listOf(null, "", "[]", "{", "[{\"mhz\":5735}]", "[{\"mhz\":5660,\"extra\":true}]")) assertEquals(Channel.BUILT_IN, Channel.parse(s))
        val l = Channel.parse("""[{"mhz":5839,"extra":false},{"mhz":5735,"extra":false},{"mhz":5660,"extra":true}]""")
        assertEquals(listOf(5660, 5735, 5839), l.map { it.mhz })
        assertEquals(listOf(5735, 5839), Channel.offered(l, false, 5839).map { it.mhz }); assertEquals(3, Channel.offered(l, true, 5839).size)
        assertEquals(3, Channel.offered(l, false, 5660).size)              // the one in use stays visible
    }
    @Test fun olderDataBelongsToTheOldId() {
        val p = Profiles.parse("""{"selected":"1900abcd","list":[{"name":"a","id":"1900abcd","channel":5805},{"name":"b","id":"1900abce","channel":5805,"goggles":"junk"}]}""")
        assertEquals(listOf("1900c3d4", "1900c3d4"), p.list.map { it.goggles }); assertNull(p.me)
        for (m in listOf("null", "7", "\"\"", "\"ffffffff\"")) assertNull(Profiles.parse("""{"me":$m,"list":[{"id":"1900abcd"}]}""").me)
    }
    @Test fun aNewAppIdLeavesSavedVtxsAlone() {
        val p = two.copy(me = "19111111").copy(me = "19222222")
        assertEquals(listOf("1900c3d4", "19a4c25e"), p.list.map { it.goggles })
        assertEquals(listOf("19222222", "19a4c25e"), p.paired("1900a1b2", "19222222").list.map { it.goggles }); assertEquals(1, p.paired("1900a1b2", "19222222").selected)
    }
    @Test fun randomIds() {
        val r = java.util.Random(1); val l = List(20000) { Vtx.random(r) }
        assertTrue(l.all { Vtx.id(it) == it && it.startsWith("19") && it != Vtx.OLD }); assertTrue(l.toSet().size > 19900); assertEquals(0x1900c3d4, Vtx.number(Vtx.OLD))
    }
}
