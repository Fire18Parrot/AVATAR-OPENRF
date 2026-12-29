// SPDX-License-Identifier: GPL-2.0-only
#pragma once
static const char *kStyle = R"(
QMainWindow, QWidget#side, QWidget#page, QScrollArea, QTabWidget::pane { background: #20282b; border: 0; }
QWidget { color: #dfe6e8; } QLabel#soft { color: #9fb0b5; } QLabel#warn { color: #ffb454; } QLabel#head { font-weight: 600; }
QPushButton { background: #35434a; border: 0; border-radius: 4px; padding: 8px 12px; } QPushButton:hover { background: #41525a; } QPushButton:disabled { color: #74858b; background: #2a3438; }
QPushButton#go { background: #1e8a7c; color: white; font-weight: 600; } QPushButton#go:hover { background: #239c8d; } QPushButton:focus, QComboBox:focus, QLineEdit:focus { border: 1px solid #58c9ba; }
QComboBox, QLineEdit { background: #161c1e; border: 1px solid #3a484e; border-radius: 3px; padding: 5px 8px; } QComboBox QAbstractItemView { background: #161c1e; selection-background-color: #1e8a7c; }
QComboBox:disabled, QCheckBox:disabled, QLineEdit:disabled, QWidget#page:disabled QLabel { color: #74858b; }
QTabBar::tab { background: #20282b; color: #9fb0b5; padding: 9px 16px; } QTabBar::tab:selected { color: #dfe6e8; border-bottom: 2px solid #1e8a7c; }
QWidget#bar { background: #161c1e; } QToolTip { color: #dfe6e8; background: #161c1e; border: 1px solid #3a484e; }
)";

class Window : public QMainWindow {
  Settings set_; QSettings own_{QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/avatar-openrx/window.ini", QSettings::IniFormat};   // own_: only the window's
  QComboBox *font_; QCheckBox *debug_; QString assets_, status_; Recorder rec_; std::unique_ptr<avrx::Engine> eng_; std::thread closing_; bool busy_ = false, quit_ = false, bind_ = false, hear_ = false, radio_ = false, ready_ = false; int osdv_ = -1; QString note_, vtx_;
  VideoView *view_; QWidget *side_, *bar_; QPushButton *go_, *hearb_, *bindb_, *recb_, *full_; QComboBox *chan_; QCheckBox *more_, *second_, *auto_, *osd_; QSlider *power_; QLabel *powerl_, *vtxl_, *usb_, *answer_, *left_, *right_, *recl_; QPushButton *allow_; QLineEdit *gog_, *vid_; QTabWidget *tabs_; QWidget *vtxpage_;
  QString later_; QTimer tick_, osdt_; std::vector<std::pair<QString, QString>> todo_;          // settings waiting to be sent: name, value
  struct Label { QString cmd, title; std::vector<std::pair<QString, QString>> v; }; std::vector<Label> labels_;
  static QLabel *text(const QString &t, const char *n = "") { auto *l = new QLabel(t); l->setObjectName(n); l->setWordWrap(true); return l; }
  static QString name(const QString &cmd, const std::vector<Label> &all) { const QString k = cmd.section(':', 0, 0), v = cmd.section(':', 1); for (auto &l : all) if (l.cmd == k) { for (auto &x : l.v) if (x.first == v) return l.title + ": " + x.second; return l.title + ": " + v; } return cmd; }
public:
  explicit Window(const QString &assets) : assets_(assets) {
    set_.load(); setWindowTitle("AVATAR-OPENRX"); setStyleSheet(kStyle); auto *root = new QWidget; auto *col = new QVBoxLayout(root); col->setContentsMargins(0, 0, 0, 0); col->setSpacing(0); auto *row = new QHBoxLayout; row->setSpacing(0);
    view_ = new VideoView(QImage()); view_->doubleClick = [this] { fullscreen(); }; row->addWidget(view_, 1); side_ = side(); loadFont(own_.value("font").toString()); row->addWidget(side_); col->addLayout(row, 1); bar_ = bar(); col->addWidget(bar_); setCentralWidget(root);
    auto key = [&](const QKeySequence &k, auto f) { connect(new QShortcut(k, this), &QShortcut::activated, this, f); };
    key(Qt::Key_F3, [this] { debug_->toggle(); }); key(Qt::Key_F11, [this] { fullscreen(); }); key(Qt::Key_Escape, [this] { if (isFullScreen()) fullscreen(); }); key(QKeySequence("Ctrl+R"), [this] { if (recb_->isEnabled()) record(); });
    // 250 ms for text, 50 ms for the OSD [G]: the OSD is watched while flying, the text is not.
    connect(&tick_, &QTimer::timeout, this, [this] { refresh(); }); tick_.start(250); connect(&osdt_, &QTimer::timeout, this, [this] { if (!eng_ || busy_) return; auto s = eng_->osd(osdv_); if (!s.empty()) { osdv_ = s[0]; view_->osd(std::move(s)); } }); osdt_.start(50); refresh();
  }
  ~Window() override { if (closing_.joinable()) closing_.join(); if (eng_) eng_->stop(); }
  void tab(int i) { tabs_->setCurrentIndex(i); } void later(const QString &s) { later_ = s; }
  VideoView *view() { return view_; } QString lastStatus() const { return status_; }

  void start(bool bind, bool hear = false) {                                     // hear: only listens, for the IDs of the user's goggles and VTX
    if (eng_ || busy_) return; const Usb u = adapters(); if (!u.first) { note_ = "No RTL8812EU adapter found. Plug it in, then press Start."; return refresh(); } if (!u.allowed) { note_ = "This user may not use the adapter yet. Press “Allow use of the adapter”."; return refresh(); }
    if (!bind && !hear && set_.vtx.isEmpty()) { note_ = "Press “Use my goggles' ID” or “Bind a VTX” first."; return refresh(); }
    make(); avrx::RadioTarget t; t.channel_mhz = set_.channel; t.goggles = set_.goggles.toUInt(nullptr, 16); if (!bind && !hear) t.vtx = set_.vtx.toUInt(nullptr, 16); t.bind = bind; t.listen = hear; t.second = set_.second && !bind && !hear; bind_ = bind; hear_ = hear; radio_ = true; vtx_ = set_.vtx;
    eng_->power(set_.power); eng_->quality(set_.more); if (!eng_->start_radio(-1, t)) return fail(); if (set_.record && !bind && !hear) record(); refresh();
  }
  void replay(const QString &file, bool loop) { make(); radio_ = bind_ = hear_ = false; if (!eng_->start_replay(QFile::encodeName(file).toStdString(), loop)) return fail(); refresh(); }
  void stop(const QString &why = {}) {                                           // the engine needs up to a few seconds: not in the window's thread
    // First the recording: the file must be closed even if the receiver hangs while stopping.
    if (!eng_ || busy_) return; note_ = why; busy_ = true; todo_.clear(); rec_.stop(); if (closing_.joinable()) closing_.join();
    closing_ = std::thread([this] { eng_->stop(); QMetaObject::invokeMethod(this, [this] { done(); }, Qt::QueuedConnection); }); refresh();
  }
protected:
  bool eventFilter(QObject *o, QEvent *e) override { if (e->type() == QEvent::Wheel) { e->ignore(); return true; } return QMainWindow::eventFilter(o, e); }   // the wheel scrolls the page, it never changes a value
  void closeEvent(QCloseEvent *e) override {
    if (!eng_) return e->accept(); e->ignore(); if (bind_ && !quit_ && QMessageBox::question(this, "Binding is running", "If you stop now, the VTX may have to be bound again. Stop anyway?") != QMessageBox::Yes) return; quit_ = true; stop();
  }
private:
  void make() {
    if (closing_.joinable()) closing_.join(); note_.clear(); status_.clear(); osdv_ = -1; ready_ = begun_ = false; view_->wipe(); const std::string a = QFile::encodeName(assets_).toStdString();
    // 4: threads of the decoder [G].
    eng_ = std::make_unique<avrx::Engine>(avrx::EngineConfig{a + "/tables.bin", a + "/beacons.bin", a + "/commands.bin", 4}, avrx::EngineOut{[this](const uint8_t *d, size_t n, bool k, bool c) { rec_.put(d, n, k, c); view_->dec.put(d, n, k, c); }, [](const std::string &s) { std::fprintf(stderr, "%s\n", s.c_str()); }});
  }
  void fail() { note_ = json()["error"].toString("The receiver did not start."); eng_.reset(); view_->wipe(); refresh(); }
  void done() { if (closing_.joinable()) closing_.join(); status_ = QString::fromStdString(eng_->status()); eng_.reset(); busy_ = bind_ = hear_ = false; view_->wipe(); if (quit_) { close(); return; } refresh(); }
  QJsonObject json() { status_ = QString::fromStdString(eng_->status()); return QJsonDocument::fromJson(status_.toUtf8()).object(); }
  void fullscreen() { const bool f = !isFullScreen(); side_->setVisible(!f); bar_->setVisible(!f); f ? showFullScreen() : showNormal(); }
  void record() {
    if (rec_.on()) { rec_.stop(); return refresh(); } QString d = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation); if (d.isEmpty() || !QDir().mkpath(d)) d = QDir::homePath(); rec_.start(d + "/avatar-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss")); refresh();
  }
  void send(const QString &cmd, const QString &val) { for (auto &t : todo_) if (t.first == cmd) { t.second = val; return; } todo_.emplace_back(cmd, val); }
#include "panel.h"
};
