package com.avatardroid.app

import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale
import java.util.Random

/** A channel the receiver can use; [extra] ones are shown only after a switch. */
data class Channel(val mhz: Int, val extra: Boolean) {
    companion object {
        // The first four were tried or are the usual ones, see native/avatar/chanplan.h.
        val BUILT_IN = listOf(5735, 5770, 5805, 5839).map { Channel(it, false) } + listOf(5695, 5700, 5745, 5878).map { Channel(it, true) }

        /** What the receiver says it can do (a list of {mhz, extra}); the built-in list if that cannot be read. */
        fun parse(json: String?): List<Channel> = runCatching {
            val a = JSONArray(json!!)
            (0 until a.length()).map { a.getJSONObject(it) }.map { Channel(it.getInt("mhz"), it.getBoolean("extra")) }.distinctBy { it.mhz }.sortedBy { it.mhz }
        }.getOrNull()?.takeIf { l -> l.any { !it.extra } } ?: BUILT_IN

        /** What to offer: the normal ones, the extra ones if switched on, and always [now], the one in use. */
        fun offered(all: List<Channel>, extra: Boolean, now: Int) = all.filter { !it.extra || extra || it.mhz == now }
    }
}

/** A saved VTX: its name here, its ID (8 hex digits), the channel to call it on, and the goggles ID it was bound with: it answers only that one. */
data class Vtx(val name: String, val id: String, val channel: Int, val goggles: String = OLD) {
    companion object {
        const val LONGEST = 24
        /** The goggles ID of every version before the app had its own. */
        const val OLD = "1900c3d4"
        /** The ID as it is stored, or null if it is none (all ones or zeros means "any VTX", not one of them). */
        fun id(s: String?): String? = s?.trim()?.lowercase()?.takeIf { Regex("[0-9a-f]{8}").matches(it) && it != "ffffffff" && it != "00000000" }
        fun number(id: String) = id.toLong(16).toInt()
        /** A new goggles ID: 19 as real ones, the rest by chance. */
        fun random(r: Random): String { while (true) { val s = "19%06x".format(Locale.ROOT, r.nextInt(1 shl 24)); if (s != OLD && s != "19000000" && s != "19ffffff") return s } }
        /** Goggles take only IDs that start so; another one was perhaps read wrongly. */
        fun usual(id: String) = id.startsWith("19") || id.startsWith("1d")
        /** The name in one short line, or null if nothing is left. */
        fun name(s: String?): String? = s?.replace(Regex("[\\p{Cntrl}\\s]+"), " ")?.trim()?.let { if (it.length <= LONGEST) it else it.substring(0, if (it[LONGEST - 1].isHighSurrogate()) LONGEST - 1 else LONGEST).trim() }?.takeIf { it.isNotEmpty() }
    }
    /** The IDs as the receiver takes them. */
    val number: Int get() = number(id)
    val gogglesNumber: Int get() = number(goggles)
}

/** The saved VTXs, never empty, and which one is chosen. Every change gives a new object. No Android here: tested on the PC. */
data class Profiles(val list: List<Vtx> = listOf(FIRST), val selected: Int = 0, val extra: Boolean = false, val me: String? = null) {   // me: the goggles ID for the next binding, null until one is made
    val now: Vtx get() = list[selected]

    fun select(i: Int) = if (i in list.indices) copy(selected = i) else this
    fun channel(mhz: Int) = change(now.copy(channel = mhz))
    fun rename(name: String) = Vtx.name(name)?.let { change(now.copy(name = it)) } ?: this
    /** Without the chosen one; the last one stays. */
    fun delete(): Profiles { if (list.size < 2) return this; val l = list - now; return copy(list = l, selected = selected.coerceAtMost(l.size - 1)) }
    /** After binding: the VTX is chosen, and added if it is new. One that is known keeps its name. */
    fun bound(id: String, mhz: Int, goggles: String): Profiles {
        val i = list.indexOfFirst { it.id == id }
        return if (i >= 0) paired(id, goggles).select(i).channel(mhz) else copy(list = list + Vtx(freeName(), id, mhz, goggles), selected = list.size)
    }
    /** A known VTX has taken another goggles ID: true at once, whether the user then chooses it or not. */
    fun paired(id: String, goggles: String) = copy(list = list.map { if (it.id == id) it.copy(goggles = goggles) else it })
    fun nameOf(id: String) = list.firstOrNull { it.id == id }?.name ?: "VTX $id"

    private fun change(v: Vtx) = copy(list = list.mapIndexed { i, o -> if (i == selected) v else o })
    private fun freeName() = generateSequence(list.size + 1) { it + 1 }.map { "VTX $it" }.first { n -> list.none { it.name == n } }

    fun toJson(): String = JSONObject().put("selected", now.id).put("extra", extra).put("me", me)
        .put("list", JSONArray().also { a -> list.forEach { a.put(JSONObject().put("name", it.name).put("id", it.id).put("channel", it.channel).put("goggles", it.goggles)) } }).toString()

    companion object {
        const val CHANNEL = 5839
        val FIRST = Vtx("My VTX", "1900a1b2", CHANNEL)

        /** Reads what [toJson] wrote. Damaged entries are left out, wrong fields repaired; with nothing usable it is the first start again. */
        fun parse(json: String?): Profiles = runCatching {
            val o = JSONObject(json!!); val a = o.optJSONArray("list") ?: JSONArray()
            val l = (0 until a.length()).mapNotNull { a.optJSONObject(it) }.mapNotNull { v ->
                val id = Vtx.id(v.optString("id")) ?: return@mapNotNull null
                // 5650 to 5925 MHz: outside of it is no channel of these VTXs, so the value is damaged.
                Vtx(Vtx.name(v.optString("name")) ?: "VTX $id", id, v.optInt("channel").takeIf { it in 5650..5925 } ?: CHANNEL, Vtx.id(v.optString("goggles")) ?: Vtx.OLD)
            }.distinctBy { it.id }.ifEmpty { listOf(FIRST) }
            Profiles(l, l.indexOfFirst { it.id == o.optString("selected") }.coerceAtLeast(0), o.optBoolean("extra"), Vtx.id(o.optString("me")))
        }.getOrDefault(Profiles())
    }
}
