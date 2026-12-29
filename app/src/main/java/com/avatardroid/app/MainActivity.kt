package com.avatardroid.app

import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.text.InputFilter
import android.text.InputType
import android.view.Gravity
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView
import org.json.JSONObject
import java.io.File
import java.security.SecureRandom
import java.util.UUID
import java.util.concurrent.Executors

/** One screen: the picture, a line of numbers over it, and a menu (tap the picture) with start/stop, the saved VTXs, binding and the VTX's settings. */
class MainActivity : Activity(), SurfaceHolder.Callback {
    private enum class Run { STOPPED, RADIO, REPLAY }
    /** What the radio is started for: one VTX, or with [bind] any VTX in bind mode, or with [listen] only to read the IDs of the user's goggles and VTX. [goggles]: the ID we call ourselves. */
    private data class Target(val vtx: Int, val channel: Int, val bind: Boolean, val goggles: String, val listen: Boolean = false)
    private val ui = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()          // the native calls that wait, in order
    private lateinit var usb: UsbManager
    private val recorder get() = recorderOrNull ?: Recorder(applicationContext.contentResolver).also { recorderOrNull = it; video.recorder = it }
    private var conn: UsbDeviceConnection? = null                      // worker thread only
    private var run = Run.STOPPED
    private var note = ""                                              // what to tell the user while stopped
    private var target: Target? = null                                 // of the running radio
    private var asked: Target? = null                                  // waits for Android's question about the adapter
    private var token = ""                                             // of that question: other apps can send us the broadcast, but do not know it
    @Volatile private var session = 0                                  // counts starts and stops: what an older one still has to say is ignored
    private var up = false                                             // the status is about this start, not the one before
    private var visible = false
    private val channels by lazy { Channel.parse(runCatching { Native.channels() }.getOrNull()) }
    private var profiles = Profiles()
    private var bindChannel = Profiles.CHANNEL
    private val dialogs = ArrayList<Dialog>()
    private var waiting: AlertDialog? = null; private var sure: Dialog? = null; private var step = "a"; private var answered = false; private var touched = false; private lateinit var waitText: TextView; private lateinit var waitTime: TextView; private var readyAt = 0L

    private lateinit var root: FrameLayout
    private lateinit var power: SeekBar; private lateinit var powerName: TextView; private lateinit var more: Switch; private lateinit var osd: OsdView; private lateinit var showOsd: Switch
    private lateinit var picture: SurfaceView
    private lateinit var cover: View
    private lateinit var over: FrameLayout
    private lateinit var restart: Button
    private lateinit var vtx: Button
    private lateinit var vtxId: TextView
    private lateinit var channel: Button
    private lateinit var appId: Button
    private lateinit var numbers: TextView
    private lateinit var warning: TextView
    private lateinit var menu: View
    private lateinit var state: TextView
    private lateinit var start: Button
    private lateinit var replay: Button
    private lateinit var record: Button; private lateinit var recordNote: TextView
    private lateinit var answer: TextView
    private lateinit var details: TextView
    private lateinit var copyLog: Button; private lateinit var delayButton: Button; private lateinit var summary: TextView; private var delayText = ""; private var loggedAt = 0L
    private lateinit var markButton: Button; private lateinit var weakButton: Button
    private val settings = ArrayList<SettingRow>()
    private lateinit var advice: TextView
    private var before = 0                                             // pictures shown before this start
    private var fitted = 1280 to 720; private var edge = 0
    private var lastGot = 0L; private var lastLost = 0L; private var loss = 0.0
    private var lastShown = 0; private var lastAt = 0L; private var shownFps = 0f

    override fun onCreate(saved: Bundle?) {
        super.onCreate(saved)
        usb = getSystemService(Context.USB_SERVICE) as UsbManager
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val dir = File(filesDir, "radio").apply { mkdirs() }
        for (n in listOf("tables.bin", "beacons.bin", "commands.bin")) assets.open(n).use { i -> File(dir, n).outputStream().use { i.copyTo(it) } }
        val cores = Runtime.getRuntime().availableProcessors()
        Native.create(dir.path, (cores - 2).coerceIn(2, 6), video)
        profiles = Profiles.parse(runCatching { store().getString("profiles", null) }.getOrNull())
        if (profiles.me == null) store().edit().putString("profiles", profiles.copy(me = Vtx.random(SecureRandom())).also { profiles = it }.toJson()).apply()
        setContentView(build())
        picture.holder.addCallback(this)
        val f = IntentFilter(PERMISSION).apply { addAction(UsbManager.ACTION_USB_DEVICE_DETACHED) }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(usbEvents, f, RECEIVER_NOT_EXPORTED) else @Suppress("UnspecifiedRegisterReceiverFlag") registerReceiver(usbEvents, f)
        ui.post(poll); ui.post(osdPoll)
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0 && intent.getBooleanExtra("replay", false)) startReplay()     // for tests, debug builds only: adb shell am start ... --ez replay true
    }

    override fun onDestroy() {
        ui.removeCallbacks(poll); ui.removeCallbacks(osdPoll); unregisterReceiver(usbEvents); dialogs.toList().forEach { it.dismiss() }
        worker.execute { Native.stop(); conn?.close(); conn = null }
        worker.shutdown()
        super.onDestroy()
    }

    /** Out of sight the app must not go on sending. */
    override fun onStop() { super.onStop(); visible = false; stopAll(if (asked != null) "" else if (run == Run.STOPPED) note else if (saving()) HALF else "Stopped while the app was in the background.") }
    override fun onStart() { super.onStart(); visible = true }

    override fun onWindowFocusChanged(has: Boolean) {
        super.onWindowFocusChanged(has)
        if (has && Build.VERSION.SDK_INT >= 30) window.insetsController?.apply {
            systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE; hide(WindowInsets.Type.systemBars())
        }
    }

    // ---- start and stop ----
    // 0bda:a81a = RTL8812EU.
    private fun adapter(): UsbDevice? = usb.deviceList.values.firstOrNull { (it.vendorId == 0x0bda && it.productId == 0xa81a) || isBu(it) }
    private fun isBu(d: UsbDevice) = d.vendorId == 0x2357 && d.productId == 0x0115        // TP-Link Archer T4U v3, RTL8812BU: experimental

    /** Only from a tap on a start button (or Android's answer to it). */
    private fun startRadio(t: Target) {
        if (!visible || run != Run.STOPPED) return
        if (channels.none { it.mhz == t.channel }) return refuse(t, "The receiver cannot use ${t.channel} MHz. Choose another channel.")
        val d = adapter() ?: return refuse(t, "No adapter found. Plug it in with a USB OTG cable.")
        if (isBu(d) && t.bind) return refuse(t, "Binding does not work with this adapter yet. Choose \"Use my goggles' ID\" instead.")
        // [M] the only channel tried with this adapter, see docs/RTL8812BU.md.
        if (isBu(d) && t.channel != 5878) return refuse(t, "This adapter only works on 5878 MHz so far. It is under Channel, with \"Extra channels\" switched on.")
        if (!usb.hasPermission(d)) {
            asked = t; token = UUID.randomUUID().toString(); note = "Allow access to the adapter, then the link starts."
            usb.requestPermission(d, PendingIntent.getBroadcast(this, 0, Intent(PERMISSION).setPackage(packageName).putExtra("token", token),
                PendingIntent.FLAG_UPDATE_CURRENT or if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0))
            return refresh()
        }
        launch(t, isBu(d)) { usb.openDevice(d)?.also { conn = it }?.fileDescriptor }
    }

    private fun launch(t: Target, bu: Boolean, open: () -> Int?) {
        begin(Run.RADIO); target = t; val n = session
        if (t.bind) showWaiting() else if (t.listen) showListening()
        worker.execute {
            if (n != session) return@execute                            // stopped again before it began
            val fd = open(); val ok = fd != null && Native.startRadio(fd, t.channel, t.vtx, t.bind, Vtx.number(t.goggles), t.listen, bu)
            if (!ok) { conn?.close(); conn = null }
            val error = if (ok) "" else runCatching { JSONObject(Native.status()).optString("error") }.getOrDefault("").replaceFirstChar { it.uppercase() }
            ui.postDelayed({ if (n == session) { if (ok) { up = true; before = video.shown.get() } else fail(if (fd != null && error != "") error else if (fd == null) "Android could not open the adapter. Plug it in again." else "The receiver did not start. Try again."); refresh() } }, if (ok) 200 else 0)
        }
        refresh()
    }

    private fun begin(r: Run) { video.fresh(); delayText = ""; run = r; note = ""; asked = null; target = null; session++; up = false; readyAt = 0; step = "a"; answered = false; touched = false; cover.visibility = View.VISIBLE }

    /** The start did not happen. After the bind dialog the menu's line is easily missed, so say it in a dialog. */
    private fun refuse(t: Target, why: String) { note = why; if (t.bind || t.listen) ask(if (t.bind) "Binding did not start" else "Listening did not start", why).setPositiveButton("Close", null).open(); refresh() }

    /** The running radio ended by itself. */
    private fun fail(why: String) { if (target?.bind == true) bindFailed(if (saving()) "${why.trimEnd('.')}. $HALF" else why) else if (target?.listen == true) listenFailed(why) else stopAll(why) }

    private fun chosen() = profiles.now.let { Target(it.number, it.channel, false, it.goggles) }

    private fun recording() = File(getExternalFilesDir(null), "replay.u64")

    private fun startReplay() {
        if (!recording().exists()) { note = "No recording: copy one to ${recording().path}"; return refresh() }
        begin(Run.REPLAY)
        val n = session
        worker.execute { if (n != session) return@execute; Native.startReplay(recording().path, true); ui.postDelayed({ if (n == session) up = true }, 200) }
        refresh()
    }

    private fun stopAll(why: String) {
        run = Run.STOPPED; note = why; target = null; asked = null; session++; up = false
        closeWaiting()
        worker.execute { recorder.stop(); Native.stop(); conn?.close(); conn = null }
        refresh()
    }

    private val usbEvents = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            if (i.action == PERMISSION) {
                if (token.isEmpty() || i.getStringExtra("token") != token) return
                val t = asked; asked = null; token = ""
                if (t == null) return                                   // the app was left or something else was started meanwhile
                if (adapter()?.let { usb.hasPermission(it) } != true) refuse(t, "Access to the adapter was refused.") else startRadio(t)
            }
            else if (run == Run.RADIO && adapter() == null) fail("The adapter was unplugged.")
        }
    }

    // ---- the saved VTXs ----
    private fun store() = getSharedPreferences("vtx", Context.MODE_PRIVATE)
    private fun save(p: Profiles) { profiles = p; store().edit().putString("profiles", p.toJson()).apply(); refresh() }

    private fun ask(title: String, message: String? = null) = AlertDialog.Builder(this).setTitle(title).setMessage(message)
    private fun AlertDialog.Builder.open(): AlertDialog = create().also { d -> dialogs += d; d.setOnDismissListener { dialogs -= d }; d.show() }

    private fun chooseVtx() {
        ask("Choose the VTX").setSingleChoiceItems(profiles.list.map { "${it.name}\n${it.channel} MHz, ID ${it.id}" }.toTypedArray(), profiles.selected) { d, i -> d.dismiss(); save(profiles.select(i)) }
            .setNegativeButton("Cancel", null).open()
    }

    private fun chooseChannel(now: Int, picked: (Int) -> kotlin.Unit) {
        val group = RadioGroup(this); lateinit var d: Dialog
        fun fill() {
            group.removeAllViews()
            for (c in Channel.offered(channels, profiles.extra, now)) group.addView(RadioButton(this).apply {
                text = if (c.extra) "${c.mhz} MHz (extra)" else "${c.mhz} MHz"; textSize = 16f; minHeight = dp(48); id = c.mhz; isChecked = c.mhz == now
                setOnClickListener { d.dismiss(); picked(c.mhz) } }, RadioGroup.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        }
        fill()
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; setPadding(dp(20), dp(8), dp(20), 0); addView(group)
            addView(Switch(context).apply { text = "Extra channels"; textSize = 16f; minHeight = dp(48); setPadding(dp(4), 0, 0, 0); isChecked = profiles.extra; setOnCheckedChangeListener { _, on -> save(profiles.copy(extra = on)); fill() } }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
            addView(text(13f, SOFT).apply { setPadding(dp(4), 0, 0, 0); text = "These are restricted or shared with radar in many countries. Check your local rules." })
        }
        d = ask("Choose the channel").setView(ScrollView(this).apply { addView(box) }).setNegativeButton("Cancel", null).open()
    }

    /** Asks for a name in one line; [done] gets it cleaned, or null if it was left empty or the question was closed. */
    private fun askName(title: String, message: String?, old: String, no: String?, done: (String?) -> kotlin.Unit) {
        val field = EditText(this).apply { setText(old); setSelectAllOnFocus(true); isSingleLine = true; contentDescription = "Name of the VTX"; inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
            filters = arrayOf(InputFilter.LengthFilter(Vtx.LONGEST)); imeOptions = EditorInfo.IME_ACTION_DONE or EditorInfo.IME_FLAG_NO_EXTRACT_UI }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(22), dp(8), dp(22), 0); if (message != null) addView(text(14f, SOFT).apply { text = message }); addView(field, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT)) }
        val b = ask(title).setView(ScrollView(this).apply { addView(box) }).setPositiveButton("Save") { _, _ -> done(Vtx.name(field.text.toString())) }
        if (no != null) b.setNegativeButton(no, null)
        val d = b.open()
        field.setOnEditorActionListener { _, a, _ -> if (a == EditorInfo.IME_ACTION_DONE) { d.getButton(AlertDialog.BUTTON_POSITIVE).performClick(); true } else false }
    }

    private fun rename() = askName("Rename the VTX", null, profiles.now.name, "Cancel") { if (it != null) save(profiles.rename(it)) }

    private fun delete() {
        val v = profiles.now
        when {
            profiles.list.size < 2 -> ask("Delete the VTX", "This is the only saved VTX, so it stays. Bind another one first.").setPositiveButton("Close", null).open()
            run == Run.RADIO -> ask("Delete the VTX", "Press Stop first.").setPositiveButton("Close", null).open()
            else -> ask("Delete ${v.name}?", "To use it again you have to bind it again. The VTX itself is not changed.").setPositiveButton("Delete") { _, _ -> if (profiles.now == v) save(profiles.delete()) }.setNegativeButton("Cancel", null).open()
        }
    }

    // ---- the app's own ID ----
    private fun chooseAppId() {
        ask("App ID ${profiles.me}", "VTXs you bind from now on will answer this ID. The saved ones keep the ID they were bound with, so a change does not affect them.\n\nTo use a VTX with your goggles as well, close this and choose \"Use my goggles' ID\".")
            .setPositiveButton("New random ID") { _, _ -> save(profiles.copy(me = Vtx.random(SecureRandom()))) }.setNeutralButton("Enter an ID") { _, _ -> enterAppId() }.setNegativeButton("Close", null).open()
    }

    private fun enterAppId() {
        val field = EditText(this).apply { setText(profiles.me); setSelectAllOnFocus(true); isSingleLine = true; contentDescription = "App ID, 8 hex digits"; typeface = Typeface.MONOSPACE
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            filters = arrayOf(InputFilter.LengthFilter(8)); imeOptions = EditorInfo.IME_ACTION_DONE or EditorInfo.IME_FLAG_NO_EXTRACT_UI }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(22), dp(8), dp(22), 0); addView(text(14f, SOFT).apply { text = "8 digits, 0-9 and a-f. IDs of real goggles normally start with 19." }); addView(field, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT)) }
        val d = ask("Enter an ID").setView(ScrollView(this).apply { addView(box) }).setPositiveButton("Save", null).setNegativeButton("Cancel", null).open()
        d.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener { val id = Vtx.id(field.text.toString()); if (id == null) field.error = "Not a usable ID" else { save(profiles.copy(me = id)); d.dismiss() } }   // stays open until it is right
        field.setOnEditorActionListener { _, a, _ -> if (a == EditorInfo.IME_ACTION_DONE) { d.getButton(AlertDialog.BUTTON_POSITIVE).performClick(); true } else false }
    }

    // ---- the ID of the user's own goggles: the VTX answers both, nothing is bound again ----
    private fun askListen() {
        bindChannel = profiles.now.channel
        val pick = button("", SLATE) {}
        fun say() { pick.text = "Channel: $bindChannel MHz  \u25BE"; pick.contentDescription = "Channel $bindChannel megahertz, change" }
        say(); pick.setOnClickListener { chooseChannel(bindChannel) { bindChannel = it; say() } }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; setPadding(dp(24), dp(8), dp(24), dp(4))
            fun add(v: View, top: Int) = addView(v, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(top) })
            add(text(13f, SOFT).apply { text = "For your own goggles only. The app takes their ID, so your VTX answers both and nothing has to be bound again. The app only listens and sends nothing." }, 0)
            add(text(15f).apply { text = "1. Goggles and VTX on, VTX with antenna and fan. Wait for the picture in the goggles." }, 8)
            add(text(15f).apply { text = "2. Choose the channel the goggles use." }, 8); add(pick, 6)
            add(text(15f).apply { text = "3. Press Start here and wait about 40 seconds." }, 8)
            if (run != Run.STOPPED) add(text(13f, SOFT).apply { text = "Start stops what is running now." }, 6)
        }
        ask("Use my goggles' ID").setView(ScrollView(this).apply { addView(box) }).setPositiveButton("Start") { _, _ -> startListen() }.setNegativeButton("Cancel", null).open()
    }

    private fun startListen() { if (run != Run.STOPPED) stopAll(""); startRadio(Target(-1, bindChannel, false, profiles.me ?: Vtx.OLD, true)) }

    private fun showListening() {
        waitText = text(16f).apply { accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE; text = "Starting the adapter, about 40 seconds." }; waitTime = text(26f).apply { typeface = Typeface.DEFAULT_BOLD; visibility = View.GONE }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(24), dp(10), dp(24), dp(4)); addView(waitText); addView(waitTime) }
        waiting = ask("Listening on $bindChannel MHz").setView(ScrollView(this).apply { addView(box) }).setCancelable(false).setNegativeButton("Cancel") { _, _ -> if (target?.listen == true) stopAll("") }.open()
    }

    private fun watchListen(s: JSONObject, st: String) {
        val g = Vtx.id(s.optString("heard_goggles")); val v = Vtx.id(s.optString("heard_vtx")); val ch = target?.channel ?: return
        if (g != null && v != null) {
            stopAll("Goggles off, then press Start."); val known = profiles.list.any { it.id == v }; save(profiles.bound(v, ch, g))
            val done = "Found your goggles (ID $g) and your VTX (ID $v). Switch the goggles off, then press Start. Your goggles will still work with this VTX."
            if (known) ask("Goggles found", done).setPositiveButton("Close", null).open()
            else askName("Goggles found", "$done\n\nGive the VTX a name.", profiles.now.name, null) { n -> val i = profiles.list.indexOfFirst { it.id == v }; if (n != null && i >= 0) save(profiles.select(i).rename(n)) }
            return
        }
        if (st == "stopped" && readyAt != 0L) return listenFailed("The receiver stopped.")
        val now = System.currentTimeMillis(); if (st == "listening" && readyAt == 0L) readyAt = now
        // 60 s for switching goggles and VTX on [G].
        val left = if (readyAt == 0L) 60 else 60 - ((now - readyAt) / 1000).toInt()
        if (left <= 0) return listenFailed(if (g != null) "The goggles were heard, but they are not linked with a VTX. Switch the VTX on and wait for the picture in the goggles." else "No goggles heard on $ch MHz. Are they on, close to the adapter and on this channel?")
        waitText.text = if (readyAt == 0L) "Starting the adapter, about 40 seconds." else if (g != null) "Goggles heard. Now switch the VTX on." else "Listening for your goggles."
        waitTime.visibility = if (readyAt == 0L) View.GONE else View.VISIBLE; waitTime.text = "$left s"; waitTime.contentDescription = "$left seconds left"
    }

    private fun listenFailed(why: String) {
        stopAll("The goggles' ID was not read.")
        ask("The goggles' ID was not read", why).setPositiveButton("Try again") { _, _ -> startListen() }.setNegativeButton("Close", null).open()
    }

    // ---- binding ----
    private fun askBind() {
        bindChannel = profiles.now.channel
        val pick = button("", SLATE) {}
        fun say() { pick.text = "Channel: $bindChannel MHz  \u25BE"; pick.contentDescription = "Channel $bindChannel megahertz, change" }
        say(); pick.setOnClickListener { chooseChannel(bindChannel) { bindChannel = it; say() } }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; setPadding(dp(24), dp(8), dp(24), dp(4))
            fun add(v: View, top: Int) = addView(v, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(top) })
            add(text(13f, AMBER).apply { text = "The VTX remembers one ID. After binding it answers this app (ID ${profiles.me}) and no longer the goggles, until you bind it to them again. If you have goggles, use \"Use my goggles' ID\" instead." }, 0)
            add(text(15f).apply { text = "1. VTX on, with antenna and fan. Goggles off." }, 8)
            add(text(15f).apply { text = "2. Choose the channel." }, 8); add(pick, 6)
            add(text(15f).apply { text = "3. Press Start here and wait about 40 seconds." }, 8)
            add(text(15f).apply { text = "4. When the app says so, press the bind button on the VTX." }, 8)
            if (run != Run.STOPPED) add(text(13f, SOFT).apply { text = "Start stops what is running now." }, 6)
        }
        ask("Bind new VTX").setView(ScrollView(this).apply { addView(box) }).setPositiveButton("Start") { _, _ -> startBind() }.setNegativeButton("Cancel", null).open()
    }

    private fun closeWaiting() { sure?.dismiss(); sure = null; waiting?.dismiss(); waiting = null }

    private fun startBind() { if (run != Run.STOPPED) stopAll(""); startRadio(Target(-1, bindChannel, true, profiles.me ?: Vtx.OLD)) }

    private fun showWaiting() {
        waitText = text(16f).apply { accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE }; waitTime = text(26f).apply { typeface = Typeface.DEFAULT_BOLD }
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(24), dp(10), dp(24), dp(4)); addView(waitText); addView(waitTime) }
        waiting = ask("Bind new VTX, $bindChannel MHz").setView(ScrollView(this).apply { addView(box) }).setCancelable(false).setNegativeButton("Cancel", null).open()
            .also { it.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener { cancelBind() } }        // this one does not close the dialog by itself
    }

    /** From step c on the VTX has taken our ID but may not have saved it yet. */
    private fun saving() = target?.bind == true && touched

    private fun cancelBind() {
        if (!saving()) return stopAll("Binding was cancelled.")
        sure = ask("Cancel now?", "The VTX is just changing its pairing. If you cancel or switch it off now, you may have to bind it again.")
            .setPositiveButton("Go on binding", null).setNegativeButton("Cancel binding") { _, _ -> if (target?.bind == true) stopAll(HALF) }.open()
    }

    private fun watchBind(s: JSONObject, st: String) {
        when (s.optString("bind")) {
            "found" -> return found(Vtx.id(s.optString("found")))
            "failed", "partial" -> return bindFailed(when (s.optString("bind_note")) {
                "no_reply" -> "No VTX answered."
                "two_vtx" -> "Two VTXs answered. Switch the other one off."
                else -> if (!answered && s.optString("bind_note") != "lost" && s.optString("bind_step") <= "a") "No VTX answered." else UNFINISHED
            })
        }
        val now = SystemClock.elapsedRealtime(); val at = s.optString("bind_step").ifEmpty { "a" }
        if (up && st == "linking" && (readyAt == 0L || (at != "a" && !answered))) readyAt = now      // of the button, then of the pairing, which may go back to a
        step = at; if (at != "a") answered = true; if (at >= "c") touched = true; val button = !answered
        val left = if (readyAt == 0L) BIND else (if (button) BIND else PAIRING) - (now - readyAt)
        // 10 s more than shown: the receiver's own end comes with a better reason.
        if (left < -10_000) return bindFailed(if (button) "No VTX answered." else UNFINISHED)   // the receiver normally ends it itself
        val t = when {
            readyAt == 0L -> "Starting the adapter, about 35 seconds. Do not press the button on the VTX yet."
            button -> "Now press the bind button on the VTX."
            step == "a" -> "The VTX went quiet, calling it again. Leave it on and stay in the app."
            step <= "c" -> "The VTX has answered. Leave it on and stay in the app."
            else -> "The VTX is saving the pairing. Leave it on and stay in the app until this is done."
        }
        if (waitText.text.toString() != t) waitText.text = t
        waitTime.visibility = if (readyAt == 0L || !button) View.GONE else View.VISIBLE
        val sec = (left.coerceAtLeast(0) + 999) / 1000; waitTime.text = "$sec s"; waitTime.contentDescription = "$sec seconds left"
    }

    /** The radio goes on with this VTX. An ID the goggles would not take is saved only if the user says so. */
    private fun found(id: String?) {
        if (id == null) return bindFailed("A VTX answered, but its ID could not be read.")
        val ch = target?.channel ?: return
        val g = target?.goggles ?: return
        closeWaiting(); target = Target(Vtx.number(id), ch, false, g)
        if (Vtx.usual(id)) return keep(id, ch, g)
        ask("Unusual VTX ID", "The ID is $id. Avatar VTX IDs normally start with 19 or 1d, so it may have been read wrongly. Save it?").setCancelable(false)
            .setPositiveButton("Save anyway") { _, _ -> keep(id, ch, g) }.setNegativeButton("Do not save") { _, _ -> stopAll("The VTX was not saved.") }.open()
    }

    /** Saved at once, under a made-up name, so that it is not lost if the question for the name is closed. */
    private fun keep(id: String, ch: Int, g: String) {
        val old = profiles.list.firstOrNull { it.id == id }
        if (old != null) {
            save(profiles.paired(id, g))                                // it answers only this ID from now on
            ask("VTX already saved", "This VTX is already saved as \"${old.name}\" (ID $id). Select it, on $ch MHz?").setCancelable(false)
                .setPositiveButton("Select it") { _, _ -> save(profiles.bound(id, ch, g)) }.setNegativeButton("Stop") { _, _ -> stopAll("") }.open(); return
        }
        save(profiles.bound(id, ch, g))
        askName("VTX bound", "ID $id, $ch MHz. Give it a name.", profiles.now.name, null) { n -> val i = profiles.list.indexOfFirst { it.id == id }; if (n != null && i >= 0) save(profiles.select(i).rename(n)) }
    }

    private fun bindFailed(why: String) {
        stopAll("Binding did not work.")
        ask("Binding did not work", "${why.trimEnd('.')}.\n\nWhat to try:\n\u2022 VTX on, with antenna, close to the adapter.\n\u2022 All goggles off.\n\u2022 Press the bind button only when the app says so.\n\u2022 Another channel.\n\u2022 Switch the VTX off and on, unplug the adapter and plug it in again.")
            .setPositiveButton("Try again") { _, _ -> startBind() }.setNegativeButton("Close", null).open()
    }

    // ---- the numbers, twice a second ----
    // Twice a second is enough to read; the OSD has its own, faster turn.
    private val poll = object : Runnable { override fun run() { refresh(); ui.postDelayed(this, 500) } }

    private var osdOld = false; private var osdCount = 0; private var osdAt = 0L       // no OSD data for 3 s while on the radio: hide it, old values mislead
    private val osdPoll = object : Runnable { override fun run() { if (run != Run.STOPPED) osd.update(); osd.visibility = if (run != Run.STOPPED && showOsd.isChecked && !osdOld) View.VISIBLE else View.GONE; ui.postDelayed(this, 40) } }

    /** Writes the captured weak blocks to Download, for work on the decoder. */
    private fun saveWeak() = kotlin.concurrent.thread {
        val say = runCatching {
            val data = Native.weak() ?: return@runCatching "No weak signal was captured in this run."
            val at = java.text.SimpleDateFormat("HHmmss", java.util.Locale.US).format(java.util.Date()); val name = "t4u-weak-$at.bin"
            val u = contentResolver.insert(android.provider.MediaStore.Downloads.EXTERNAL_CONTENT_URI, android.content.ContentValues().apply { put(android.provider.MediaStore.Downloads.DISPLAY_NAME, name); put(android.provider.MediaStore.Downloads.MIME_TYPE, "application/octet-stream") }) ?: error("no file")
            contentResolver.openOutputStream(u)!!.use { it.write(data) }; "Saved in Download: $name, %.0f MB".format(data.size / 1e6)
        }.getOrElse { "Could not save the sample: ${it.message}" }
        runOnUiThread { android.widget.Toast.makeText(this, say, android.widget.Toast.LENGTH_LONG).show() }
    }

    /** Marks a spot in the log while walking: volume down, or the button in the menu. */
    private var noise = 0.0; private var weakAt = 0L; private var marks = 0; private var markSession = -1
    private fun mark(): Boolean {
        val s = runCatching { JSONObject(Native.status()) }.getOrNull() ?: return false; if (run != Run.RADIO || s.optString("chip") != "RTL8812BU") return false
        if (markSession != session) { markSession = session; marks = 0 }; marks++
        Native.note("MARK %d: signal %s, error %.1f dB, gain %d, lost %.1f %% in the last second, %.0f pictures a second".format(marks, SignalWord.of(noise, loss, s.optBoolean("more")), noise, s.optInt("gain"), loss, shownFps))
        android.widget.Toast.makeText(this, "Mark $marks", android.widget.Toast.LENGTH_SHORT).show(); return true
    }
    // Held down, the key counts once.
    override fun onKeyDown(code: Int, event: android.view.KeyEvent): Boolean = if (code == android.view.KeyEvent.KEYCODE_VOLUME_DOWN && (event.repeatCount > 0 && run == Run.RADIO || mark())) true else super.onKeyDown(code, event)

    private fun refresh() {
        val s = runCatching { JSONObject(Native.status()) }.getOrNull() ?: return; val st = s.optString("state"); val tel = s.optJSONObject("tel")?.takeIf { it.length() > 0 }
        val now = System.currentTimeMillis(); val n = video.shown.get()
        // 950 ms: a little under a second, since the turns come every 500 ms and never exactly.
        if (now - lastAt > 950) { shownFps = if (lastAt == 0L) 0f else (n - lastShown) * 1000f / (now - lastAt); lastAt = now; lastShown = n
            val got = s.optLong("got"); val lost = s.optLong("lost"); val g = got - lastGot; val l = lost - lastLost        // of the last second
            loss = if (g >= 0 && l >= 0 && g + l > 0) 100.0 * l / (g + l) else 0.0; lastGot = got; lastLost = lost
            if (s.optString("chip") == "RTL8812BU") { val e = s.optDouble("evm", 0.0); if (s.optBoolean("link") && e < 0 && n > 0) { noise = if (noise == 0.0) e else noise * .5 + e * .5; if (SignalWord.weak(noise, loss, s.optBoolean("more"))) weakAt = now } else { noise = 0.0 } } }
        if (up && run != Run.STOPPED && st == "error") return fail(s.optString("error").replaceFirstChar { it.uppercase() })
        if (up && target?.bind == true) { val at = session; watchBind(s, st); if (at != session || target?.bind != true) return } else if (target?.bind == true) watchBind(JSONObject(), "")
        if (up && target?.listen == true) { watchListen(s, st); if (target?.listen != true) return }
        if (video.size != fitted) { fitted = video.size; fit() }
        cover.visibility = if (run != Run.STOPPED && (!up || n == before)) View.VISIBLE else View.GONE       // not the last picture of another VTX
        val oc = s.optInt("osd_frames"); val nowMs = android.os.SystemClock.elapsedRealtime(); if (oc != osdCount) { osdCount = oc; osdAt = nowMs }; osdOld = run != Run.REPLAY && nowMs - osdAt > 3000
        val link = s.optBoolean("link"); val mbit = s.optDouble("mbit"); val age = s.optLong("tel_age", -1)
        numbers.visibility = if (run == Run.STOPPED || (showOsd.isChecked && osd.busy && !osdOld && cover.visibility != View.VISIBLE && menu.visibility != View.VISIBLE)) View.GONE else View.VISIBLE   // it would cover the OSD's lowest row
        numbers.text = buildString {
            if (run == Run.REPLAY) append("REPLAY   ")
            append("%.0f fps   %.1f Mbit/s   lost %.1f %%".format(shownFps, mbit, loss))
            if (noise < 0) append("   signal " + SignalWord.of(noise, loss, s.optBoolean("more")))
            if (tel != null) append("   VTX %.1f V   %.0f °C".format(tel.optDouble("volt"), tel.optDouble("temp")))
            if (tel != null && age > 5000) append(" (${age / 1000} s ago)")
        }
        val hot = tel != null && age in 0..10000 && tel.optDouble("temp") >= HOT
        val problem = if (up && !s.isNull("problem")) s.optString("problem") else ""
        val name = if (target?.bind == true) "a new VTX" else profiles.nameOf("%08x".format(target?.vtx ?: 0))
        val warn = when {
            run == Run.STOPPED -> ""
            hot -> "VTX HOT: %.0f °C. Check its fan or switch it off.".format(tel!!.optDouble("temp"))
            run != Run.STOPPED && problem.isNotEmpty() && problem != "no_signal" -> PROBLEMS[problem] ?: "The VTX is received, but its signal cannot be decoded."
            // 1200 packets = about 9 s, 600 (below) = about 4 s: one packet in 7.163 ms. .05 Mbit/s: a picture has more [G].
            run == Run.RADIO && link && mbit < 0.05 && s.optLong("captures") > 0 && s.optInt("sent") > 1200 && s.optLong("pictures") == 0L -> "Linked, but the VTX sends no picture. Switch the VTX off and on."
            run == Run.RADIO && target?.bind != true && !link && s.optInt("sent") > 600 -> "No signal from $name on ${target?.channel} MHz, trying again."
            run == Run.RADIO && s.optString("chip") == "RTL8812BU" && now - weakAt < 3000 -> "WEAK SIGNAL: turn back"
            // 190 captures a second [M]: more work than all threads together have time for.
            run == Run.RADIO && s.optLong("dropped") > 200 && s.optInt("cost_us") > 0 && s.optInt("cost_us") * 190.0 / 1e6 > s.optInt("threads") -> "This phone is too slow for the full link."
            else -> ""
        }
        warning.text = warn; warning.visibility = if (warn.isEmpty()) View.GONE else View.VISIBLE
        state.text = when {
            run == Run.REPLAY -> "Playing a recording"
            run == Run.RADIO && link -> "Linked to $name"
            run == Run.RADIO && st == "linking" -> "Calling $name"
            run == Run.RADIO && st == "listening" -> "Listening for your goggles"
            run == Run.RADIO && st == "checking" -> "Checking that your goggles are off"
            run == Run.RADIO -> "Starting the adapter, about 35 s"
            note.isNotEmpty() -> note
            else -> "Ready"
        }
        advice.visibility = if (run == Run.STOPPED) View.VISIBLE else View.GONE
        (over.layoutParams as FrameLayout.LayoutParams).let { val m = if (menu.visibility == View.VISIBLE) dp(MENU) + edge else 0; if (it.rightMargin != m) { it.rightMargin = m; over.layoutParams = it } }
        val v = profiles.now; val t = target
        advice.text = "Before you start: goggles off, VTX with antenna and fan. The app sends near ${v.channel} MHz${if (power.progress == 0) ", at the adapter's lowest power" else ", ${power.progress * 2} dB above the adapter's lowest power"}. Starting takes about 40 seconds."
        vtx.text = "VTX: ${v.name}  \u25BE"; vtx.contentDescription = "VTX ${v.name}, change"; vtxId.text = "ID ${v.id}, bound to ${v.goggles}"; appId.text = "App ID: ${profiles.me}  \u25BE"; appId.contentDescription = "App ID ${profiles.me}, change"
        channel.text = "Channel: ${v.channel} MHz  \u25BE"; channel.contentDescription = "Channel ${v.channel} megahertz, change"
        restart.visibility = if (run == Run.RADIO && t != null && !t.bind && !t.listen && t != chosen() && dialogs.isEmpty()) View.VISIBLE else View.GONE
        restart.text = "Restart with ${v.name}, ${v.channel} MHz"
        start.text = if (run == Run.STOPPED) "Start" else "Stop"
        replay.visibility = if (run == Run.STOPPED && recording().exists()) View.VISIBLE else View.GONE
        val can = run == Run.RADIO && link && s.optString("cmd_state") != "sending"
        val t4u = s.optString("chip") == "RTL8812BU"; settings.forEach { it.enable(can && !t4u) }; copyLog.visibility = if (t4u) View.VISIBLE else View.GONE
        if (t4u && run == Run.RADIO && link && now - loggedAt > 10000) { loggedAt = now; val (mean, most) = video.delay(); Native.note("screen: %.0f shown a second, picture to screen %.1f ms (most %.0f), decoder %s, restarts %d, display %.0f Hz".format(shownFps, mean, most, video.decoder, video.restarts.get(), windowManager.defaultDisplay.refreshRate) + phone()) }
        delayButton.visibility = if (t4u && run == Run.RADIO && link) View.VISIBLE else View.GONE; markButton.visibility = delayButton.visibility; weakButton.visibility = copyLog.visibility; summary.visibility = copyLog.visibility
        if (t4u) summary.text = "This run: %d:%02d linked, link lost %d times (longest %.1f s), picture froze %d times (longest %d ms), adapter restarted %d times, VTX called again %d times".format(s.optInt("run_s") / 60, s.optInt("run_s") % 60, s.optInt("losses"), s.optInt("longest_ms") / 1000.0, video.freezes, video.longestFreeze, s.optInt("restarts"), s.optInt("relinks")) + (if (delayText.isEmpty()) "" else "\n$delayText")
        if (t4u && run == Run.RADIO && s.optInt("power_max") > 0) powerName.text = "Adapter power  +%.0f dB, limit +%.0f dB".format(s.optInt("power") / 4.0, s.optInt("power_max") / 4.0) + if ((power.progress * 8).coerceAtMost(s.optInt("power_max")) != s.optInt("power")) "\nStop and Start to use +${power.progress * 2} dB" else ""
        record.visibility = if (run == Run.STOPPED) View.GONE else View.VISIBLE
        record.text = if (recorder.on) "Stop recording  %d:%02d".format(recorder.seconds / 60, recorder.seconds % 60) else "Record"
        recordNote.text = when { recorder.error.isNotEmpty() -> recorder.error; recorder.files > 0 -> "Saved in the gallery, Movies/AvatarDROID."; else -> "" }
        recordNote.visibility = if (recordNote.text.isEmpty()) View.GONE else View.VISIBLE
        answer.text = when (s.optString("cmd_state")) {
            "sending" -> "Sending ${label(s.optString("cmd"))}"
            "done" -> "The VTX took ${label(s.optString("cmd"))}"
            "failed" -> "No answer from the VTX to ${label(s.optString("cmd"))}. Try again."
            else -> if (t4u) "VTX settings do not work with this adapter yet." else if (can) "The VTX keeps these after it is switched off." else "Available while linked."
        }
        details.text = buildString {
            append("blocks/s ${s.optInt("blocks")} of ${s.optInt("captures")} captures, dropped ${s.optLong("dropped")}\n")
            append("signal ${s.optInt("level")}, gain ${s.optInt("gain")}, error %.1f dB\n".format(s.optDouble("evm")))
            append("processing ${"%.1f".format(s.optInt("cost_us") / 1000.0)} ms a capture on ${s.optInt("threads")} threads\n")
            append("packets sent ${s.optInt("sent")}, slots missed ${s.optInt("missed")}, longest wait ${s.optInt("stall_us") / 1000} ms, links again ${s.optInt("relinks")}\n")
            if (Log.isLoggable(TAG, Log.DEBUG)) Log.d(TAG, s.toString())
            append("OSD frames ${s.optInt("osd_frames")}, bad ${s.optInt("osd_bad")}\n")
            append("adapter power ${s.optInt("power")} of ${s.optInt("power_max")} (0.25 dB each)\n")
            append("decoder ${video.decoder.ifEmpty { "none yet" }}, restarts ${video.restarts.get()}\n")
            append("picture ${video.size.first}x${video.size.second}, ${if (run == Run.RADIO) "channel ${s.optInt("channel")}, VTX ${s.optString("vtx")}" else "no radio"}")
            if (tel != null) append("\nVTX SNR ${tel.optDouble("snr")}, errors ${tel.optInt("err")}, ${if (tel.optInt("standby") == 1) "standby" else "full power"}, ${if (tel.optInt("armed") == 1) "armed" else "disarmed"}")
        }
    }

    private fun label(c: String) = settings.firstNotNullOfOrNull { it.describe(c) } ?: "the test"

    // ---- the screen ----
    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()
    private fun text(size: Float, colour: Int = Color.WHITE) = TextView(this).apply { textSize = size; setTextColor(colour) }

    private fun build(): View {
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK); defaultFocusHighlightEnabled = false }
        picture = SurfaceView(this)
        root.addView(picture, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT, Gravity.CENTER))
        root.addOnLayoutChangeListener { _, l, t, r, b, ol, ot, or, ob -> if (r - l != or - ol || b - t != ob - ot) root.post { fit() } }
        osd = OsdView(this); root.addView(osd, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT, Gravity.CENTER))
        cover = View(this).apply { setBackgroundColor(Color.BLACK); visibility = View.GONE }
        root.addView(cover, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        over = FrameLayout(this)                                       // beside the menu, not under it
        root.addView(over, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        numbers = text(13f).apply { typeface = Typeface.MONOSPACE; setPadding(dp(10), dp(5), dp(10), dp(5)); setBackgroundColor(0x99000000.toInt()) }
        over.addView(numbers, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply { bottomMargin = dp(8) })
        warning = text(17f).apply { setPadding(dp(16), dp(8), dp(16), dp(8)); setBackgroundColor(0xEEB3261E.toInt()); visibility = View.GONE }
        over.addView(warning, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.CENTER_HORIZONTAL).apply { topMargin = dp(12) })
        menu = panel()
        root.addView(menu, FrameLayout.LayoutParams(dp(MENU), MATCH_PARENT, Gravity.END))
        root.setOnApplyWindowInsetsListener { _, i ->                  // keep the menu clear of the camera hole
            edge = i.displayCutout?.safeInsetRight ?: 0; menu.setPadding(0, 0, edge, 0); menu.layoutParams = menu.layoutParams.apply { width = dp(MENU) + edge }; over.setPadding(i.displayCutout?.safeInsetLeft ?: 0, 0, 0, 0); refresh(); i }
        root.contentDescription = "Picture. Tap to show or hide the menu."
        root.setOnClickListener { menu.visibility = if (menu.visibility == View.VISIBLE) View.GONE else View.VISIBLE; refresh() }
        return root
    }

    /** The stream's shape, as large as fits. */
    private fun fit() {
        val w = root.width; val h = root.height; val (a, b) = fitted; val lp = picture.layoutParams; if (w == 0 || h == 0) return
        if (w * b > h * a) { lp.height = h; lp.width = h * a / b } else { lp.width = w; lp.height = w * b / a }
        picture.layoutParams = lp; osd.layoutParams = osd.layoutParams.also { it.width = lp.width; it.height = lp.height }
    }

    /** Steps of 2 dB above the adapter's lowest power; the engine stops at the adapter's calibrated level. */
    // 8 steps of .25 dB = 2 dB.
    private fun setPower(p: Int) { store().edit().putInt("power", p).apply(); Native.power(p * 8); powerName.text = if (p == 0) "Adapter power  lowest" else "Adapter power  +${p * 2} dB" }

    private fun button(t: String, colour: Int, click: () -> kotlin.Unit) = Button(this).apply {
        text = t; isAllCaps = false; textSize = 16f; setTextColor(Color.WHITE); stateListAnimator = null
        background = GradientDrawable().apply { cornerRadius = dp(8).toFloat(); setColor(colour) }; setOnClickListener { click() }
    }

    private fun panel(): View {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(18), dp(16), dp(18), dp(16)) }
        fun add(v: View, top: Int) = box.addView(v, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(top) })
        state = text(18f).apply { typeface = Typeface.DEFAULT_BOLD }; add(state, 0)
        advice = text(13f, SOFT); add(advice, 6)
        start = button("Start", 0xFF1E8A7C.toInt()) { if (run == Run.STOPPED) startRadio(chosen()) else stopAll("") }; add(start, 12)
        restart = button("", 0xFF1E8A7C.toInt()) { stopAll(""); startRadio(chosen()) }; add(restart, 8)
        record = button("Record", SLATE) { if (recorder.on) worker.execute { recorder.stop() } else recorder.start(); refresh() }; add(record, 8)
        recordNote = text(12f, SOFT); add(recordNote, 2)
        replay = button("Play the recording", SLATE) { startReplay() }; add(replay, 8)
        vtx = button("", SLATE) { chooseVtx() }; add(vtx, 18)
        vtxId = text(12f, SOFT).apply { setPadding(dp(4), 0, 0, 0) }; add(vtxId, 4)
        channel = button("", SLATE) { chooseChannel(profiles.now.channel) { save(profiles.channel(it)) } }; add(channel, 8)
        add(LinearLayout(this).apply {
            addView(button("Rename", SLATE) { rename() }.apply { contentDescription = "Rename this VTX" }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(button("Delete", SLATE) { delete() }.apply { contentDescription = "Delete this VTX" }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { leftMargin = dp(8) })
        }, 8)
        add(button("Use my goggles' ID", SLATE) { askListen() }, 8)
        add(button("Bind new VTX", SLATE) { askBind() }, 8)
        appId = button("", SLATE) { chooseAppId() }; add(appId, 8)
        add(text(16f).apply { text = "Link"; typeface = Typeface.DEFAULT_BOLD }, 18)
        powerName = text(14f); add(powerName, 8)
        power = SeekBar(this).apply { max = POWER_STEPS; progress = store().getInt("power", 0).coerceIn(0, POWER_STEPS); contentDescription = "Adapter power"
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(b: SeekBar, p: Int, user: Boolean) { if (user) setPower(p) }
                override fun onStartTrackingTouch(b: SeekBar) {}
                override fun onStopTrackingTouch(b: SeekBar) {}
            }) }; add(power, 0)
        add(text(12f, SOFT).apply { text = "More power helps the VTX hear the app from further away. It does not improve the picture. Use only what your local rules allow." }, 0)
        more = Switch(this).apply { text = "More video data (experimental)"; setTextColor(Color.WHITE); isChecked = store().getBoolean("more", false); setOnCheckedChangeListener { _, on -> store().edit().putBoolean("more", on).apply(); Native.quality(on) } }; add(more, 10)
        add(text(12f, SOFT).apply { text = "RTL8812EU: 3-4 Mbit/s, a sharper picture with fewer frames a second, and it may drop out. Archer T4U: automatic, the sharper picture only while the signal is strong. If the picture does not come back after a break, switch the VTX off and on." }, 0)
        setPower(power.progress); Native.quality(more.isChecked)
        showOsd = Switch(this).apply { text = "Flight controller OSD"; setTextColor(Color.WHITE); isChecked = store().getBoolean("osd", true); setOnCheckedChangeListener { _, on -> store().edit().putBoolean("osd", on).apply() } }; add(showOsd, 14)
        fun part(t: String, note: String, vararg rows: SettingRow) {
            add(text(16f).apply { text = t; typeface = Typeface.DEFAULT_BOLD }, 18); if (note.isNotEmpty()) add(text(12f, SOFT).apply { text = note }, 2)
            for (r in rows) { settings += r; add(r.view, 8) }
        }
        fun numbers(l: Iterable<Int>, name: (Int) -> String = { "$it" }) = l.map { "$it" to name(it) }
        fun names(vararg l: String) = l.mapIndexed { i, n -> "$i" to n }
        val shutter = listOf(0, 60, 80, 100, 120, 160, 200, 240, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400, 8000)
        val iso = listOf(0, 100, 200, 400, 800, 1600, 3200, 6400, 8000, 10000, 12800, 16000, 20000, 25600, 51200)
        part("VTX: picture and power", "The VTX keeps these. The picture stops for 5 to 15 seconds when its size changes. More VTX power gives more range and heat: use only what your local rules allow, and full power without standby only with cooling.",
            SettingRow("Picture", "res", listOf("720:60" to "720p 60", "720:100" to "720p 100", "1080:60" to "1080p 60", "1080:100" to "1080p 100")),
            SettingRow("VTX power", "txp", listOf("10" to "25 mW", "19" to "200 mW", "21" to "350 mW", "23" to "500 mW", "24" to "700 mW")),
            SettingRow("Standby until armed", "standby", listOf("1" to "on, low power", "0" to "off, full power"), 0))
        part("VTX: camera", "The app cannot read what the VTX has now. The sliders start at the factory's values.",
            SettingRow("Scene", "1", names("day", "race", "night")),
            SettingRow("Exposure", "2", numbers(listOf(-10, -7, -3, 0, 3, 7, 10)) { "%+.1f EV".format(it / 10f) }, 3),
            SettingRow("Saturation", "3", numbers(1..10), 4), SettingRow("Sharpness", "4", numbers(1..10), 4),
            SettingRow("White balance", "5", numbers(listOf(0, 3000, 4000, 5000, 5600, 6500, 7500)) { if (it == 0) "automatic" else "$it K" }),
            SettingRow("Noise reduction 3D", "27", names("off", "low", "mid", "high"), 2), SettingRow("Noise reduction 2D", "28", names("off", "low", "mid", "high"), 2),
            SettingRow("Rotation", "6", numbers(listOf(0, 180)) { "$it\u00b0" }), SettingRow("Shape", "7", names("4:3", "16:9", "4:3 full"), 1),
            SettingRow("Anti-flicker", "31", names("off", "on")))
        part("VTX: shutter and ISO", "Only for VTXs with a suitable camera. The V2 1S stores these, but the picture does not change.",
            SettingRow("Shutter", "19", numbers(shutter) { if (it == 0) "automatic" else "1/$it s" }),
            SettingRow("ISO mode", "29", names("highest ISO", "fixed ISO")), SettingRow("ISO", "20", numbers(iso) { if (it == 0) "automatic" else "$it" }))
        part("VTX: its own recording", "Recording into the VTX's own memory.",
            SettingRow("Record", "vtxrec", listOf("9" to "start", "10" to "stop")), SettingRow("Overwrite old files", "11", names("off", "on")),
            SettingRow("File length", "22", numbers(listOf(5, 10, 30, 255)) { if (it == 255) "one file" else "$it min" }),
            SettingRow("Stabilisation", "21", names("off", "on")), SettingRow("Recorded saturation", "25", numbers(1..10), 4), SettingRow("Recorded sharpness", "26", numbers(1..10), 4))
        answer = text(13f, SOFT); add(answer, 8)
        add(text(16f).apply { text = "Details"; typeface = Typeface.DEFAULT_BOLD }, 18)
        summary = text(13f); add(summary, 4)
        delayButton = button("Measure delay", SLATE) { measureDelay() }; add(delayButton, 8)
        markButton = button("Mark this spot (or volume down)", SLATE) { mark() }; add(markButton, 8)
        copyLog = button("Copy log", SLATE) { getSystemService(android.content.ClipboardManager::class.java).setPrimaryClip(android.content.ClipData.newPlainText("log", "AvatarDROID ${packageManager.getPackageInfo(packageName, 0).versionName}, RTL8812BU, ${Build.MODEL}, Android ${Build.VERSION.RELEASE}\n" + summary.text + "\n" + Native.log().takeLast(250000))); note = "Log copied."; refresh() }; add(copyLog, 8)
        weakButton = button("Save weak signal sample", SLATE) { saveWeak() }; add(weakButton, 8)
        details = text(12f, SOFT); add(details, 4)
        return ScrollView(this).apply { setBackgroundColor(0xE610202B.toInt()); isClickable = true; defaultFocusHighlightEnabled = false; addView(box) }
    }

    /** A setting of the VTX: a slider and a button that sends it. What the VTX has now cannot be read, so it starts at the usual value. [values]: what is sent, and its name. */
    private inner class SettingRow(val title: String, val command: String, private val values: List<Pair<String, String>>, start: Int = 0) {
        private val name = text(14f); private val bar = SeekBar(this@MainActivity); private val send = button("Set", SLATE) { if (!Native.command(sent(values[bar.progress].first))) answer.text = "Not sent: the link is busy."; refresh() }
        private fun sent(v: String) = if (command == "vtxrec") "$v:0" else "$command:$v"
        val view = LinearLayout(this@MainActivity).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(LinearLayout(context).apply { orientation = LinearLayout.VERTICAL; addView(name); addView(bar, LinearLayout.LayoutParams(MATCH_PARENT, dp(36))) }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(send, LinearLayout.LayoutParams(dp(64), dp(44)))
        }
        init {
            bar.max = values.size - 1; bar.progress = start; bar.contentDescription = title; say()
            bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(b: SeekBar, p: Int, user: Boolean) = say()
                override fun onStartTrackingTouch(b: SeekBar) {}
                override fun onStopTrackingTouch(b: SeekBar) {}
            })
        }
        /** "sharpness 4" for the command "4:4"; null if it is not one of this setting's. */
        fun describe(c: String) = values.firstOrNull { sent(it.first) == c }?.let { "${title.replaceFirstChar(Char::lowercase)} ${it.second}" }
        private fun say() { name.text = "$title  ${values[bar.progress].second}" }
        fun enable(on: Boolean) { send.isEnabled = on; send.alpha = if (on) 1f else .4f }
    }

    /** Heat and battery, for the log: a hot phone slows down. */
    private fun phone(): String {
        val b = registerReceiver(null, android.content.IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        return ", phone %.1f °C, heat level %d, battery %d %%".format((b?.getIntExtra("temperature", 0) ?: 0) / 10.0, getSystemService(android.os.PowerManager::class.java).currentThermalStatus, b?.getIntExtra("level", 0) ?: 0)
    }

    // ---- the delay from the camera to this screen: DelayTest ----
    private var measuring = false
    private fun measureDelay() {
        if (measuring) return; measuring = true; val at = session; val samples = java.util.Collections.synchronizedList(ArrayList<DelayTest.Sample>()); val edges = ArrayList<DelayTest.Edge>()
        val flash = text(20f).apply { setBackgroundColor(Color.BLACK); gravity = Gravity.CENTER; setPadding(dp(40), dp(20), dp(40), dp(20)) }; root.addView(flash, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        val t = android.os.HandlerThread("delay").apply { start() }; val h = android.os.Handler(t.looper); val bmp = android.graphics.Bitmap.createBitmap(64, 36, android.graphics.Bitmap.Config.ARGB_8888); val px = IntArray(64 * 36); var on = true; var bad = 0
        fun end(say: String) { on = false; measuring = false; t.quitSafely(); root.removeView(flash); delayText = say; Native.note(say); refresh() }
        flash.setOnClickListener { if (on) end("delay test stopped") }
        // one look after the other, beside the picture's way to the screen and never in it
        fun look() { if (!on) return; val now = System.nanoTime() / 1e6
            try { android.view.PixelCopy.request(picture, bmp, { r -> if (r == android.view.PixelCopy.SUCCESS) { bmp.getPixels(px, 0, 64, 0, 0, 64, 36); samples.add(DelayTest.Sample(now, DelayTest.fields(px, 64, 36))) } else bad++; h.postDelayed({ look() }, 1) }, h) } catch (e: IllegalArgumentException) { bad++; h.postDelayed({ look() }, 50) } }
        fun change(left: Int) { if (!on) return; if (session != at) return end("delay test stopped")
            if (left == 0) { val r = DelayTest.evaluate(synchronized(samples) { samples.toList() }, edges);
            // Smallest and largest are shown as well: a single typical value would hide how much it varies.
            val m = r.ms.sorted()
                return end(if (r.why.isNotEmpty()) "Delay not measured: ${r.why} (${samples.size} looks, $bad failed)" else "Camera to screen: %.0f ms typical (%.0f to %.0f, %d changes, %d looks, contrast %.0f, display %.0f Hz)".format(r.typical, m.first(), m.last(), m.size, samples.size, r.contrast, windowManager.defaultDisplay.refreshRate)) }
            // 0 to 90 ms by chance: with a fixed time the changes would always meet the camera's pictures at the same moment.
            android.view.Choreographer.getInstance().postFrameCallback { f -> if (on) { val white = edges.size % 2 == 0; flash.setBackgroundColor(if (white) Color.WHITE else Color.BLACK); edges += DelayTest.Edge(f / 1e6, white); ui.postDelayed({ change(left - 1) }, 560L + (0..90).random()) } } }
        // 26 changes of about .6 s are the 16 s in the text.
        fun count(k: Int) { if (!on) return; if (k > 0) { flash.text = "Hold the drone's camera about a hand's width from the middle of this screen, and keep it still. The screen flashes for 16 seconds.\n\nStarting in $k. Tap to stop."; ui.postDelayed({ count(k - 1) }, 1000) } else { flash.text = ""; h.post { look() }; ui.postDelayed({ change(26) }, 400) } }
        count(6)
    }

    // ---- the picture's surface ----
    override fun surfaceCreated(h: SurfaceHolder) = video.attach(h.surface)
    override fun surfaceChanged(h: SurfaceHolder, f: Int, w: Int, hh: Int) {}
    override fun surfaceDestroyed(h: SurfaceHolder) = video.detach()

    companion object {
        private const val PERMISSION = "com.avatardroid.app.USB_PERMISSION"
        private const val MENU = 340                                    // dp
        private const val TAG = "AvatarStat"
        // 80 degrees [G]: warns early, before the VTX protects itself.
        private const val HOT = 80.0
        private const val POWER_STEPS = 9                               // of 2 dB: up to 18 dB, the calibrated level of the adapter this was made with
        private const val BIND = 60_000L                                // ms for the button on the VTX
        private const val PAIRING = 120_000L                            // ms for the steps after it
        private const val HALF = "Binding was interrupted. If the VTX no longer links, bind it again."
        private const val UNFINISHED = "The VTX answered, but the pairing did not finish. Leave it on and close to the adapter."
        private const val SLATE = 0xFF33434E.toInt(); private const val SOFT = 0xFFB8C4CC.toInt(); private const val AMBER = 0xFFFFC46B.toInt()
        /** Codes of the status field "problem": a signal is there, but no picture can be made of it. */
        private val PROBLEMS = mapOf(
            "no_sync" to "There is a signal, but not one the app knows. Another device may be sending on this channel.",
            "modulation" to "The VTX is received, but it does not send to us. Switch it off and on, or bind it again.",
            "no_decode" to "The VTX is received, but too weakly or with interference.",
            "bandwidth_40" to "The VTX sends 40 MHz wide. The app can only read 20 MHz.",
            "bandwidth_10" to "The VTX sends 10 MHz wide. The app can only read 20 MHz.",
            "no_video" to "Linked, but the VTX sends no picture. Switch the VTX off and on.")
        private var recorderOrNull: Recorder? = null
        private val video = VideoOut()                                  // one per process, as the native receiver is
    }
}
