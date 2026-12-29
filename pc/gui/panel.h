// Part of class Window: the side panel, the VTX's settings and what the receiver reports.
  QWidget *page(QVBoxLayout *&l) { auto *w = new QWidget; w->setObjectName("page"); l = new QVBoxLayout(w); l->setContentsMargins(16, 14, 16, 14); l->setSpacing(9); return w; }
  QWidget *scroll(QWidget *w) { auto *s = new QScrollArea; s->setWidgetResizable(true); s->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); s->setWidget(w); return s; }
  QWidget *side() {
    auto *w = new QWidget; w->setObjectName("side"); w->setFixedWidth(340); auto *o = new QVBoxLayout(w); o->setContentsMargins(0, 0, 0, 0); QVBoxLayout *l; tabs_ = new QTabWidget; tabs_->tabBar()->setDrawBase(false); tabs_->addTab(scroll(page(l)), "Receiver");
    go_ = new QPushButton("Start"); go_->setObjectName("go"); connect(go_, &QPushButton::clicked, this, [this] { if (eng_) stop(); else start(false); }); l->addWidget(go_);
    auto *h = new QHBoxLayout; recb_ = new QPushButton("Record"); recb_->setToolTip("Ctrl+R"); connect(recb_, &QPushButton::clicked, this, [this] { record(); }); full_ = new QPushButton("Full screen"); full_->setToolTip("F11 or double click, Esc to leave"); connect(full_, &QPushButton::clicked, this, [this] { fullscreen(); }); h->addWidget(recb_); h->addWidget(full_); l->addLayout(h); l->addWidget(recl_ = text("", "soft"));
    l->addWidget(vtxl_ = text("", "head")); hearb_ = new QPushButton("Use my goggles' ID"); hearb_->setToolTip("For people with Avatar goggles: the VTX answers this program and the goggles, without binding again"); connect(hearb_, &QPushButton::clicked, this, [this] { askHear(); }); l->addWidget(hearb_); bindb_ = new QPushButton("Bind a VTX"); bindb_->setToolTip("For people without goggles"); connect(bindb_, &QPushButton::clicked, this, [this] { askBind(); }); l->addWidget(bindb_);
    l->addWidget(text("Channel", "soft")); chan_ = new QComboBox; for (auto &c : avrx::channels()) chan_->addItem(QString("%1 MHz%2").arg(c.channel_mhz).arg(c.extra ? " (check local rules)" : ""), c.channel_mhz); chan_->setCurrentIndex(chan_->findData(set_.channel)); connect(chan_, &QComboBox::activated, this, [this] { set_.channel = chan_->currentData().toInt(); set_.save(); }); l->addWidget(chan_);
    // 0 .. 72: the adapter's power table, a quarter dB a step; 72 is the calibrated level.
    l->addWidget(powerl_ = text("", "soft")); power_ = new QSlider(Qt::Horizontal); power_->setRange(0, 72); power_->setValue(set_.power); connect(power_, &QSlider::valueChanged, this, [this](int v) { set_.power = v; powerText(); if (eng_ && !busy_) eng_->power(v); }); connect(power_, &QSlider::sliderReleased, this, [this] { set_.save(); }); l->addWidget(power_); powerText();
    auto box = [&](const QString &t, bool &b, auto f) { auto *k = new QCheckBox(t); k->setChecked(b); connect(k, &QCheckBox::toggled, this, [this, &b, f](bool v) { b = v; set_.save(); f(v); }); l->addWidget(k); return k; };
    more_ = box("Ask for more video data (less range)", set_.more, [this](bool v) { if (eng_ && !busy_) eng_->quality(v); }); second_ = box("Use a second adapter too", set_.second, [](bool) {}); second_->setToolTip("Another RTL8812EU, an RTL8812CU or an RTL8822CU. It only listens; its WiFi is off meanwhile."); auto_ = box("Record from the start", set_.record, [](bool) {});
    auto own = [&](const QString &t, const char *k, bool def, auto f) { auto *b = new QCheckBox(t); b->setChecked(own_.value(k, def).toBool()); f(b->isChecked()); connect(b, &QCheckBox::toggled, this, [this, k, f](bool v) { own_.setValue(k, v); f(v); refresh(); }); l->addWidget(b); return b; };
    osd_ = own("Show the flight controller's OSD", "osd", true, [this](bool v) { view_->showOsd = v; view_->update(); });
    auto *fr = new QHBoxLayout; fr->addWidget(text("OSD font", "soft")); font_ = new QComboBox; font_->setFixedWidth(200); connect(font_, &QComboBox::activated, this, [this](int i) { chooseFont(i); }); fr->addWidget(font_); l->addLayout(fr);
    debug_ = own("Show receiver details over the picture (F3)", "debug", false, [this](bool v) { if (!v) { view_->debug.clear(); view_->update(); } });
    l->addWidget(usb_ = text("", "soft")); allow_ = new QPushButton("Allow use of the adapter"); connect(allow_, &QPushButton::clicked, this, [this] { allow(); }); l->addWidget(allow_);
    // 8 hex digits: an ID has 32 bits.
    l->addWidget(text("Our goggles ID and the VTX ID", "soft")); gog_ = new QLineEdit(set_.goggles); vid_ = new QLineEdit(set_.vtx); auto *ids = new QHBoxLayout; for (QLineEdit *e : {gog_, vid_}) { e->setMaxLength(8); ids->addWidget(e); connect(e, &QLineEdit::editingFinished, this, [this] { static const QRegularExpression r("^[0-9a-f]{8}$"); if (r.match(gog_->text()).hasMatch()) set_.goggles = gog_->text(); if (r.match(vid_->text()).hasMatch()) set_.vtx = vid_->text(); set_.save(); gog_->setText(set_.goggles); vid_->setText(set_.vtx); }); } l->addLayout(ids); l->addStretch(1);
    vtxpage_ = page(l); vtxRows(l); tabs_->addTab(scroll(vtxpage_), "VTX settings"); o->addWidget(tabs_); noWheel(w); return w;
  }
  void noWheel(QWidget *w) { for (auto *c : w->findChildren<QComboBox *>()) c->installEventFilter(this); for (auto *c : w->findChildren<QSlider *>()) c->installEventFilter(this); }
  QWidget *bar() { auto *w = new QWidget; w->setObjectName("bar"); auto *h = new QHBoxLayout(w); h->setContentsMargins(14, 7, 14, 7); left_ = new QLabel; right_ = new QLabel; right_->setObjectName("soft"); h->addWidget(left_); h->addStretch(1); h->addWidget(right_); return w; }
  void powerText() { powerl_->setText(set_.power ? QString("Adapter power: %1 dB above the lowest").arg(set_.power * 0.25, 0, 'f', 1) : "Adapter power: lowest"); }

  using V = std::vector<std::pair<QString, QString>>;
  static V names(std::initializer_list<const char *> n) { V v; int i = 0; for (auto *s : n) v.emplace_back(QString::number(i++), s); return v; }
  template <class F> static V nums(std::initializer_list<int> n, F f) { V v; for (int i : n) v.emplace_back(QString::number(i), f(i)); return v; }
  void list(QVBoxLayout *l, const QString &title, const QString &cmd, V v) {
    labels_.push_back({cmd, title, v}); auto *h = new QHBoxLayout; h->addWidget(new QLabel(title), 1); auto *c = new QComboBox; c->setFixedWidth(150); c->setPlaceholderText("choose"); for (auto &x : v) c->addItem(x.second, x.first); c->setCurrentIndex(-1); h->addWidget(c); l->addLayout(h);
    connect(c, &QComboBox::activated, this, [this, c, cmd] { const QString x = c->currentData().toString();
      // 19 = 200 mW: from here on the VTX needs moving air.
      if (((cmd == "txp" && x.toInt() >= 19) || (cmd == "standby" && x == "0")) && QMessageBox::question(this, "More heat", "This makes the VTX hotter. Use it only with a fan or in flight, and only as strong as your local rules allow. Send it?") != QMessageBox::Yes) { c->setCurrentIndex(-1); return; } send(cmd, x); });
  }
  void slide(QVBoxLayout *l, const QString &title, const QString &cmd, V v, int at) {
    labels_.push_back({cmd, title, v}); auto *h = new QHBoxLayout; auto *t = new QLabel(title); auto *n = new QLabel("not known"); n->setObjectName("soft"); h->addWidget(t, 1); h->addWidget(n); l->addLayout(h); auto *s = new QSlider(Qt::Horizontal); s->setRange(0, int(v.size()) - 1); s->setValue(at); s->setPageStep(1); l->addWidget(s);
    connect(s, &QSlider::valueChanged, this, [this, s, n, v, cmd](int i) { n->setText(v[size_t(i)].second); if (!s->isSliderDown()) send(cmd, v[size_t(i)].first); }); connect(s, &QSlider::sliderReleased, this, [this, s, v, cmd] { send(cmd, v[size_t(s->value())].first); });
  }
  void vtxRows(QVBoxLayout *l) {
    l->addWidget(answer_ = text("", "head")); l->addWidget(text("The VTX keeps these. It does not tell its present values.", "soft")); auto plain = [](int i) { return QString::number(i); };
    auto part = [&](const char *t) { l->addSpacing(8); l->addWidget(text(t, "head")); };
    // The commands' names and values are explained in native/tools/mkcmd_extra.cpp and in "avatar-openrx settings".
    part("Picture and power"); list(l, "Picture", "res", {{"720:60", "720p 60"}, {"720:100", "720p 100"}, {"1080:60", "1080p 60"}, {"1080:100", "1080p 100"}}); list(l, "VTX power", "txp", {{"10", "25 mW"}, {"19", "200 mW"}, {"21", "350 mW"}, {"23", "500 mW"}, {"24", "700 mW"}}); list(l, "Standby until armed", "standby", {{"1", "on, low power"}, {"0", "off, full power"}});
    part("Camera"); list(l, "Scene", "1", names({"day", "race", "night"})); slide(l, "Exposure", "2", nums({-10, -7, -3, 0, 3, 7, 10}, [](int i) { return QString::asprintf("%+.1f EV", i / 10.); }), 3); slide(l, "Saturation", "3", nums({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, plain), 4); slide(l, "Sharpness", "4", nums({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, plain), 4);
    list(l, "White balance", "5", nums({0, 3000, 4000, 5000, 5600, 6500, 7500}, [](int i) { return i ? QString("%1 K").arg(i) : QString("automatic"); })); list(l, "Noise reduction 3D", "27", names({"off", "low", "mid", "high"})); list(l, "Noise reduction 2D", "28", names({"off", "low", "mid", "high"}));
    list(l, "Rotation", "6", nums({0, 180}, [](int i) { return QString("%1°").arg(i); })); list(l, "Shape", "7", names({"4:3", "16:9", "4:3 full"})); list(l, "Anti-flicker", "31", names({"off", "on"}));
    part("Shutter and ISO"); l->addWidget(text("The V2 1S stores these, but its picture does not change.", "soft")); list(l, "Shutter", "19", nums({0, 60, 80, 100, 120, 160, 200, 240, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400, 8000}, [](int i) { return i ? QString("1/%1 s").arg(i) : QString("automatic"); }));
    list(l, "ISO mode", "29", names({"highest ISO", "fixed ISO"})); list(l, "ISO", "20", nums({0, 100, 200, 400, 800, 1600, 3200, 6400, 8000, 10000, 12800, 16000, 20000, 25600, 51200}, [](int i) { return i ? QString::number(i) : QString("automatic"); }));
    part("Recording inside the VTX"); list(l, "Record", "vtxrec", {{"9", "start"}, {"10", "stop"}}); list(l, "Overwrite old files", "11", names({"off", "on"})); list(l, "File length", "22", nums({5, 10, 30, 255}, [](int i) { return i == 255 ? QString("one file") : QString("%1 min").arg(i); })); list(l, "Stabilisation", "21", names({"off", "on"}));
    slide(l, "Recorded saturation", "25", nums({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, plain), 4); slide(l, "Recorded sharpness", "26", nums({1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, plain), 4); l->addStretch(1);
  }
  // OSD font: 0 the built-in one, 1 the last file, then "Open a file"
  void loadFont(const QString &file) {
    QString why; QImage f; if (!file.isEmpty()) f = osdFont(file, why); const bool ok = !f.isNull(); if (!file.isEmpty() && !ok) QTimer::singleShot(0, this, [this, why, file] { QMessageBox::warning(this, "OSD font", QFileInfo(file).fileName() + ": " + why); }); if (ok) own_.setValue("lastfont", file);
    if (!ok && !file.isEmpty() && font_->count()) return fontList(own_.value("font").toString()); if (!ok) { QString w; f = osdFont(assets_ + "/osd/BTFL_000.bmp", w); } own_.setValue("font", ok ? file : QString()); view_->setOsdFont(f); fontList(ok ? file : QString());
  }
  void fontList(const QString &now) { font_->clear(); font_->addItem("Betaflight (built in)", QString()); const QString last = own_.value("lastfont").toString(); if (!last.isEmpty()) font_->addItem(QFileInfo(last).fileName(), last); font_->addItem("Open a file", "?"); font_->setCurrentIndex(now.isEmpty() || last.isEmpty() ? 0 : 1); font_->setToolTip(now); }
  void chooseFont(int i) {
    const QString d = font_->itemData(i).toString(); if (d != "?") return loadFont(d); const QString f = QFileDialog::getOpenFileName(this, "OSD font", QFileInfo(own_.value("lastfont").toString()).path(), "OSD fonts (*.png *.bmp *.mcm)"); if (f.isEmpty()) fontList(own_.value("font").toString()); else loadFont(f);
  }
#include "live.h"
