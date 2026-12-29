// Part of class Window: four times a second, what the receiver says becomes text and enabled buttons.
  int hot_ = 0; bool begun_ = false; qint64 readyAt_ = 0;
  static QString upper(QString e) { if (!e.isEmpty()) e[0] = e[0].toUpper(); return e; }
  void askHear() {
    if (eng_) return; QMessageBox b(this); b.setWindowTitle("Use my goggles' ID"); b.setText("The program takes the ID of your own goggles. Your VTX then answers both, and nothing has to be bound again."); b.setInformativeText(QString("Switch your goggles and your VTX on, on %1 MHz, and wait for the picture in the goggles. The VTX needs its antenna and a fan.\n\nThe program only listens and sends nothing. The adapter may need about 40 seconds to start. Use this only with your own goggles.").arg(set_.channel));
    auto *go = b.addButton("Start listening", QMessageBox::AcceptRole); b.addButton(QMessageBox::Cancel); b.exec(); if (b.clickedButton() == go) { readyAt_ = 0; start(false, true); }
  }
  void heard(const QJsonObject &s) {
    set_.goggles = s["heard_goggles"].toString(); set_.vtx = vtx_ = s["heard_vtx"].toString(); set_.save(); gog_->setText(set_.goggles); vid_->setText(set_.vtx); stop(QString("Found your goggles (%1) and your VTX (%2).\nSwitch the goggles off, then press Start.").arg(set_.goggles, set_.vtx));
  }
  void askBind() {
    if (eng_) return; QMessageBox b(this); b.setWindowTitle("Bind a VTX"); b.setText("This binds a VTX to this program. It then no longer answers its goggles until you bind them again."); b.setInformativeText(QString("Channel %1 MHz. VTX on, with antenna and fan, close to the adapter. All goggles off.\n\nThe adapter needs about 40 seconds to start. Press the bind button on the VTX only when the window says so.").arg(set_.channel));
    auto *go = b.addButton("Start binding", QMessageBox::AcceptRole); b.addButton(QMessageBox::Cancel); b.exec(); if (b.clickedButton() == go) { readyAt_ = 0; start(true); }
  }
  void allow() {
    if (QMessageBox::question(this, "Allow use of the adapter", "This adds the file /etc/udev/rules.d/60-avatar-openrx.rules, so that logged-in users may use the RTL8812EU, RTL8812CU and RTL8822CU without root. The system asks for an administrator's password. Go on?") != QMessageBox::Yes) return;
    auto *p = new QProcess(this); connect(p, &QProcess::errorOccurred, this, [this, p] { note_ = "pkexec is missing. Use “avatar-openrx permission” in a terminal instead."; p->deleteLater(); }); connect(p, &QProcess::finished, this, [this, p](int c) { note_ = c ? "The rule was not added." : "Done. Unplug the adapter and plug it in again."; p->deleteLater(); });
    p->start("pkexec", {"sh", "-c", QString("printf '%s\\n' '%1' > /etc/udev/rules.d/60-avatar-openrx.rules && udevadm control --reload").arg(kRule)});
  }
  void bound(const QJsonObject &s) {                                             // saved at once; the receiver goes on with this VTX
    const QString id = s["found"].toString(); if (id.size() != 8) return stop("A VTX answered, but its ID could not be read. Bind again."); bind_ = false;
    // 19 and 1d [M: the IDs seen so far]. A guess about all others, so it only asks.
    if (!id.startsWith("19") && !id.startsWith("1d") && QMessageBox::question(this, "Unusual VTX ID", QString("The ID is %1. Avatar VTX IDs normally start with 19 or 1d, so it may have been read wrongly. Save it?").arg(id)) != QMessageBox::Yes) return stop("The VTX was not saved.");
    set_.vtx = vtx_ = id; set_.save(); vid_->setText(id); note_.clear();
  }
  static QString problem(const QString &p) {
    if (p == "no_sync") return "There is a signal, but not one this program knows. Another device may be sending on this channel."; if (p == "modulation") return "The VTX is received, but it does not send to us. Switch it off and on, or bind it again."; if (p == "no_decode") return "The VTX is received, but too weakly or with interference.";
    if (p == "bandwidth_40" || p == "bandwidth_10") return QString("The VTX sends %1 MHz wide. This program can only read 20 MHz.").arg(p.right(2)); if (p == "no_video") return "Linked, but the VTX sends no picture. Switch the VTX off and on."; return "The VTX is received, but its signal cannot be decoded.";
  }
  // Everything the receiver knows, for tuning antennas and settings. Losses and decoder failures are counted since the start.
  static QString details(const QJsonObject &s, const QJsonObject &t) {
    auto n = [](const QJsonObject &o, const char *k, int d = 0) { return QString::number(o[k].toDouble(), 'f', d); }; QStringList l; auto add = [&](const char *k, const QString &v) { l << QString(k).leftJustified(11) + v; }; const double k = s["kurt"].toDouble();
    add("state", QString(s["state"] == "replay" ? "recording" : s["link"].toBool() ? "linked" : "calling the VTX") + (s["locked"].toBool() ? ", in step" : "") + (s["sharing"].toBool() ? ", adapters share the blocks" : "")); add("channel", n(s, "channel") + " MHz   VTX " + s["vtx"].toString());
    add("video", n(s, "width") + " x " + n(s, "height") + "   " + n(s, "fps") + " fps   " + n(s, "mbit", 2) + " Mbit/s" + (k < .9 ? "" : k < 1.2 ? "   QPSK" : k < 1.39 ? "   16QAM" : "   64QAM")); add("blocks", n(s, "blocks") + " of " + n(s, "captures") + " captures/s   lost " + n(s, "lost") + " of " + QString::number(s["lost"].toDouble() + s["got"].toDouble(), 'f', 0));
    add("adapter 1", (s["chip"].toString().isEmpty() ? "" : s["chip"].toString() + "   ") + "EVM " + n(s, "evm", 1) + " dB   level " + n(s, "level") + "   gain " + n(s, "gain")); if (s.contains("rx2")) add("adapter 2", s["rx2_state"] != "listening" ? s["rx2_state"].toString() : s["rx2"].toString() + "   EVM " + n(s, "rx2_evm", 1) + " dB   level " + n(s, "rx2_level") + "   gain " + n(s, "rx2_gain"));
    add("sending", "power " + n(s, "power") + " of " + n(s, "power_max") + "   packets " + n(s, "sent") + "   relinks " + n(s, "relinks")); add("computing", QString::number(s["cost_us"].toDouble() / 1000, 'f', 1) + " ms a capture   too late " + n(s, "dropped"));
    if (!t.isEmpty()) { QStringList a; for (const auto &x : t["agc"].toArray()) a << QString::number(x.toInt()); add("VTX", n(t, "volt", 2) + " V   " + n(t, "temp", 1) + " C   " + (t["standby"].toInt() ? "standby" : "full power") + (t["armed"].toInt() ? "   armed" : "   disarmed")); add("VTX hears", "SNR " + n(t, "snr", 1) + "   errors " + n(t, "err") + "   gain " + a.join(' ')); add("telemetry", n(s, "tel_age") + " ms old"); }
    add("OSD", n(s, "osd_frames") + " messages   damaged " + n(s, "osd_bad")); return l.join('\n');
  }
  void refresh() {
    static int n = 0; static Usb usb; if (n++ % 8 == 0) usb = adapters(); const bool up = eng_ && !busy_; const QJsonObject s = up ? json() : QJsonObject(); const QString st = s["state"].toString(), pr = s["problem"].toString(); const bool link = s["link"].toBool(); const QJsonObject tel = s["tel"].toObject(); QString h = note_;
    if (up && st != "stopped") begun_ = true;                                     // the receiver's thread needs a moment to begin
    if (up && hear_ && s["heard_vtx"].toString().size() == 8) return heard(s);
    if (up && (st == "error" || (st == "stopped" && begun_))) { const QString e = upper(s["error"].toString()); return stop(bind_ ? "Binding did not work. " + e : e.isEmpty() ? radio_ ? "The receiver stopped." : "End of the recording." : e); }
    // 60 s [G]: how long the window waits for the button; the time counts from when the radio is ready, not from the click.
    if (up && bind_) { const QString b = s["bind"].toString(), step = s["bind_step"].toString("a"); if (st == "linking" && !readyAt_) readyAt_ = QDateTime::currentMSecsSinceEpoch();
      if (b == "found") { bound(s); return; } if (b == "failed") return stop("Binding did not work. " + s["bind_note"].toString() + "\nIs the VTX on, with its antenna, close to the adapter? Are all goggles off? Switch the VTX off and on, then try again.");
      const int left = int(std::max<qint64>(0, 60 - (QDateTime::currentMSecsSinceEpoch() - readyAt_) / 1000)); h = !readyAt_ ? "Starting the adapter, about 40 seconds.\nDo not press the button on the VTX yet." : step == "a" ? QString("Now press the bind button on the VTX. %1 s").arg(left) : step <= "c" ? "The VTX has answered. Leave it on." : "The VTX is saving the pairing. Leave it on until this is done.";
    } else if (up && hear_) { if (st == "listening" && !readyAt_) readyAt_ = QDateTime::currentMSecsSinceEpoch(); const bool g = s.contains("heard_goggles"); const int left = readyAt_ ? int(60 - (QDateTime::currentMSecsSinceEpoch() - readyAt_) / 1000) : 60;
      if (left <= 0) return stop(g ? "The goggles were heard, but they are not linked with a VTX. Switch the VTX on, wait for the picture in the goggles, then try again." : QString("No goggles heard on %1 MHz. Are they on, close to the adapter and on this channel?").arg(set_.channel));
      h = !readyAt_ ? "Starting the adapter, about 40 seconds." : g ? QString("Goggles heard. Now switch the VTX on. %1 s").arg(left) : QString("Listening for your goggles on %1 MHz. %2 s").arg(set_.channel).arg(left);
    } else if (up && radio_) {
      // 85 degrees, and more than four looks (1 s) in a row [G]: a single wrong value should not alarm anybody.
      const double t = tel["temp"].toDouble(); hot_ = t >= 85 ? hot_ + 1 : 0; ready_ |= st == "linking";
      if (hot_ > 4) h = QString("VTX hot: %1 °C. Check its fan or switch it off.").arg(t, 0, 'f', 0); else if (st == "checking") h = "Checking that your goggles are off."; else if (!ready_) h = "Starting the adapter, about 40 seconds."; else if (rec_.bad()) h = "Recording failed. Is the disk full?"; else if (!pr.isEmpty() && pr != "no_signal") h = problem(pr);
      // 600 packets: about 4 s of calling (one packet in 7.163 ms).
      else if (!link && s["sent"].toInt() > 600) h = QString("No signal from VTX %1 on %2 MHz, trying again.").arg(vtx_).arg(set_.channel); else if (!link || !view_->has()) h = "Calling the VTX.";
    } else if (busy_) h = "Stopping."; else if (!eng_ && h.isEmpty()) h = !usb.first ? "Plug in the RTL8812EU adapter." : !usb.allowed ? "Press “Allow use of the adapter” first." : set_.vtx.isEmpty() ? "Have Avatar goggles? Press “Use my goggles' ID”.\nNo goggles? Press “Bind a VTX”." : "Press Start to watch.\nThis transmits: VTX with antenna and fan, goggles off.";
    if (h != view_->hint) { view_->hint = h; view_->update(); }
    // settings of the VTX, one after the other
    const QString cs = s["cmd_state"].toString(), cmd = s["cmd"].toString(); const bool can = up && radio_ && !bind_ && link && !tel.isEmpty(); vtxpage_->setEnabled(can); if (!can) todo_.clear(); else if (!later_.isEmpty()) { send(later_.section(':', 0, 0), later_.section(':', 1)); later_.clear(); }
    // One at a time: the receiver holds only one command until the VTX has answered it.
    if (can && cs != "sending" && !todo_.empty()) { const auto t = todo_.front(); todo_.erase(todo_.begin()); const QString w = t.first == "vtxrec" ? t.second + ":0" : t.first + ":" + t.second; if (!eng_->command(w.toStdString())) note_ = "Not sent: " + name(t.first + ":" + t.second, labels_); }
    const QString shown = name(cmd == "9:0" || cmd == "10:0" ? "vtxrec:" + cmd.section(':', 0, 0) : cmd, labels_); answer_->setText(!can ? "Available while linked" : cs == "sending" ? "Sending " + shown : cs == "done" ? "The VTX took " + shown : cs == "failed" ? "No answer to " + shown + ". Try again." : "Linked, ready");
    // buttons
    const bool idle = !eng_; go_->setText(idle ? "Start" : busy_ ? "Stopping" : "Stop"); go_->setEnabled(!busy_); bindb_->setEnabled(idle); hearb_->setEnabled(idle); chan_->setEnabled(idle); second_->setEnabled(idle); gog_->setEnabled(idle); vid_->setEnabled(idle); recb_->setEnabled(up && !bind_ && !hear_); allow_->setVisible(usb.first && !usb.allowed);
    recb_->setText(rec_.on() ? QString("Stop recording  %1:%2").arg(rec_.seconds() / 60).arg(rec_.seconds() % 60, 2, 10, QChar('0')) : "Record"); const bool files = rec_.files() > 0; recl_->setVisible(files); if (files) recl_->setText(QString(rec_.bad() ? "Recording failed: %1" : rec_.on() ? "Recording to %1" : "Saved in %1").arg(QDir::toNativeSeparators(rec_.on() ? rec_.base() + ".mkv" : QFileInfo(rec_.base()).path())));
    vtxl_->setText(set_.vtx.isEmpty() ? "No VTX chosen yet" : "VTX " + set_.vtx); usb_->setText(!usb.first ? "No RTL8812EU plugged in." : QString("RTL8812EU found%1").arg(usb.second ? ", and a second adapter." : ".")); second_->setText(usb.second || !set_.second ? "Use a second adapter too" : "Use a second adapter too (none plugged in)");
    if (debug_->isChecked()) { const QString t = up ? details(s, tel) : QString(); if (t != view_->debug) { view_->debug = t; view_->update(); } }
    // numbers
    if (!up || !ready_ && radio_) { left_->setText(idle ? "Stopped" : busy_ ? "Stopping" : st == "listening" ? "Listening, nothing is sent" : "Starting"); right_->clear(); return; }
    QStringList l; l << (radio_ ? link ? "Linked" : "Not linked" : "Recording played back") << QString("%1 fps").arg(s["fps"].toDouble(), 0, 'f', 0) << QString("%1 Mbit/s").arg(s["mbit"].toDouble(), 0, 'f', 1); if (s["width"].toInt()) l << QString("%1 × %2").arg(s["width"].toInt()).arg(s["height"].toInt());
    if (radio_) l << QString("quality %1 dB").arg(-s["evm"].toDouble(), 0, 'f', 0); if (!tel.isEmpty()) l << QString("%1 V").arg(tel["volt"].toDouble(), 0, 'f', 1) << QString("%1 °C").arg(tel["temp"].toDouble(), 0, 'f', 0) << (tel["standby"].toInt() ? "standby" : "full power"); left_->setText(l.join("     "));
    if (s.contains("rx2")) { const double a = s["had_first"].toDouble(), b = s["had_second"].toDouble(), c = s["had_both"].toDouble(), d = s["had_none"].toDouble(), t = std::max(1., a + b + c + d); right_->setText(s["rx2_state"].toString() == "listening" ? QString("only first %1 %   only %2 %3 %   both %4 %   lost %5 %").arg(100 * a / t, 0, 'f', 0).arg(s["rx2"].toString()).arg(100 * b / t, 0, 'f', 0).arg(100 * c / t, 0, 'f', 0).arg(100 * d / t, 0, 'f', 1) : "second adapter: " + s["rx2_state"].toString()); } else right_->clear();
  }
