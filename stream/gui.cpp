// SPDX-License-Identifier: GPL-2.0-only
// The window of avatar-stream: chooses what the goggles show and runs avatar-stream-tx, which does the radio work. The radio takes about 40 s to start, so it keeps running while the picture changes.
// avatar-stream-gui [--tx PROGRAM] [--dir STREAM_DIR] [--source card|screen|FILE] [--start] [--bind] [--then SECONDS SOURCE] [--shot FILE.png SECONDS]     (--then: changes the picture later; --shot: saves the window as a picture, then quits; for tests)
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QStandardPaths>
#include <QStyle>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>
#include <csignal>
#include <functional>
#include <sys/prctl.h>
#include <unistd.h>
// 40 s [M]: the adapter's start; only the bar needs it.
static constexpr int W = 1280, H = 720, SIZE = W * H * 3 / 2, FPS = 30, START_S = 40;
static const char *kStyle = R"(
QMainWindow, QWidget#side { background: #20282b; border: 0; }
QWidget { color: #dfe6e8; } QLabel#soft { color: #9fb0b5; } QLabel#warn { color: #ffb454; } QLabel#head { font-weight: 600; } QLabel#state { font-size: 15pt; font-weight: 600; }
QPushButton { background: #35434a; border: 1px solid transparent; border-radius: 4px; padding: 8px 12px; } QPushButton:hover { background: #41525a; } QPushButton:checked { border-color: #58c9ba; } QPushButton:disabled { color: #74858b; background: #2a3438; }
QPushButton#go { background: #1e8a7c; color: white; font-weight: 600; } QPushButton#go:hover { background: #239c8d; } QPushButton:focus, QLineEdit:focus, QDoubleSpinBox:focus { border: 1px solid #58c9ba; }
QLineEdit, QDoubleSpinBox { background: #161c1e; border: 1px solid #3a484e; border-radius: 3px; padding: 5px 8px; } QLineEdit:disabled, QDoubleSpinBox:disabled, QCheckBox:disabled { color: #74858b; }
QProgressBar { background: #161c1e; border: 0; border-radius: 2px; max-height: 4px; } QProgressBar::chunk { background: #1e8a7c; border-radius: 2px; }
QWidget#bar { background: #161c1e; } QToolTip { color: #dfe6e8; background: #161c1e; border: 1px solid #3a484e; }
)";

// 66, 129, 25 ...: BT.601 in 1/256 steps, limited range.
static QByteArray toYuv(const QImage &im) {   // 1280x720 -> I420, BT.601, as ffmpeg makes it from pictures
  const QImage q = im.convertToFormat(QImage::Format_RGB32); QByteArray o(SIZE, 0); auto *y = reinterpret_cast<uchar *>(o.data()), *u = y + W * H, *v = u + W * H / 4;
  for (int r = 0; r < H; r++) { auto *p = reinterpret_cast<const QRgb *>(q.constScanLine(r)); for (int c = 0; c < W; c++) { const int R = qRed(p[c]), G = qGreen(p[c]), B = qBlue(p[c]); y[r * W + c] = uchar(16 + (66 * R + 129 * G + 25 * B + 128) / 256);
      if (!(r & 1) && !(c & 1)) { u[r / 2 * (W / 2) + c / 2] = uchar(128 + (-38 * R - 74 * G + 112 * B) / 256); v[r / 2 * (W / 2) + c / 2] = uchar(128 + (112 * R - 94 * G - 18 * B) / 256); } } }
  return o;
}
static QImage fromYuv(const QByteArray &f) {   // half size, for the preview
  QImage o(W / 2, H / 2, QImage::Format_RGB32); auto *y = reinterpret_cast<const uchar *>(f.constData()), *u = y + W * H, *v = u + W * H / 4; auto cl = [](int x) { return x < 0 ? 0 : x > 255 ? 255 : x; };
  for (int r = 0; r < H / 2; r++) { auto *p = reinterpret_cast<QRgb *>(o.scanLine(r)); for (int c = 0; c < W / 2; c++) { const int Y = 298 * (y[2 * r * W + 2 * c] - 16) + 128, U = u[r * (W / 2) + c] - 128, V = v[r * (W / 2) + c] - 128; p[c] = qRgb(cl((Y + 409 * V) >> 8), cl((Y - 100 * U - 208 * V) >> 8), cl((Y + 516 * U) >> 8)); } }
  return o;
}
static void fish(QPainter &p, double x, double y, double t) {   // swims to the right; t in seconds
  p.save(); p.translate(x, y); const double w = std::sin(t * 9); QPainterPath tail; tail.moveTo(-70, 0); tail.quadTo(-110, 14 * w, -140, -46 + 22 * w); tail.quadTo(-118, 22 * w, -140, 46 + 22 * w); tail.quadTo(-110, 14 * w, -70, 0); p.setPen(Qt::NoPen); p.setBrush(QColor("#d9722b")); p.drawPath(tail);
  QPainterPath fin; fin.moveTo(-40, -30); fin.quadTo(-10, -78, 34, -32); p.drawPath(fin); QPainterPath body; body.moveTo(-84, 0); body.cubicTo(-40, -58, 50, -56, 96, 0); body.cubicTo(50, 52, -40, 50, -84, 0); QLinearGradient g(0, -45, 0, 45); g.setColorAt(0, QColor("#f08c3a")); g.setColorAt(1, QColor("#ffd9a0")); p.setBrush(g); p.drawPath(body);
  p.setClipPath(body); p.setBrush(QColor("#fff4e2")); p.drawEllipse(QPointF(18, 0), 9, 60); p.drawEllipse(QPointF(-40, 0), 7, 60); p.setClipping(false); QPainterPath side; side.moveTo(-6, 8); side.quadTo(-34, 16 + 10 * w, -30, 32 + 8 * w); side.quadTo(-8, 28, 8, 12); p.setBrush(QColor("#d9722b")); p.drawPath(side);
  p.setBrush(Qt::white); p.drawEllipse(QPointF(62, -11), 10, 10); p.setBrush(QColor("#161c1e")); p.drawEllipse(QPointF(65, -11), 5.5, 5.5); p.setBrush(Qt::NoBrush); p.setPen(QPen(QColor("#b2561c"), 3, Qt::SolidLine, Qt::RoundCap)); p.drawArc(QRectF(66, -8, 26, 20), 200 * 16, 80 * 16); p.restore();
}
static QImage card(double t) {   // the test card: bars, sharpness, a clock to see the delay with, a fish to see stutter with
  QImage o(W, H, QImage::Format_RGB32); o.fill(QColor("#20282b")); QPainter p(&o); p.setRenderHint(QPainter::Antialiasing); const char *c[] = {"#dfe6e8", "#d8c62a", "#2ac7c0", "#35b548", "#c040b8", "#cc3a3a", "#3a55cc"};
  // Bars as on a usual test card, the exact colours are a matter of taste. The grey steps show whether dark and bright are cut off.
  for (int i = 0; i < 7; i++) p.fillRect(i * W / 7, 0, W / 7 + 1, 300, QColor(c[i])); for (int i = 0; i < 16; i++) p.fillRect(i * W / 16, 300, W / 16, 60, QColor(i * 17, i * 17, i * 17));
  p.setPen(Qt::white); QFont f = p.font(); f.setPixelSize(64); f.setBold(true); p.setFont(f); p.drawText(QRect(0, 375, W, 90), Qt::AlignCenter, "AVATAR-OPENRF"); f.setPixelSize(80); p.setFont(f); p.drawText(QRect(0, 470, W, 100), Qt::AlignCenter, QTime::currentTime().toString("HH:mm:ss"));
  fish(p, std::fmod(t * 180, W + 320.) - 140, 632 + 10 * std::sin(t * 2), t); p.setPen(QPen(QColor("#1e8a7c"), 6)); p.drawRect(3, 3, W - 6, H - 6); return o;
}
struct Preview : QWidget {
  QImage im; std::function<void(QString)> dropped; Preview() { setMinimumSize(480, 270); setAcceptDrops(true); setAccessibleName("Preview of the picture that is sent"); }
  void paintEvent(QPaintEvent *) override { QPainter p(this); p.fillRect(rect(), QColor("#0c1011")); if (im.isNull()) return; p.setRenderHint(QPainter::SmoothPixmapTransform); const QSize s = im.size().scaled(size(), Qt::KeepAspectRatio); p.drawImage(QRect(QPoint((width() - s.width()) / 2, (height() - s.height()) / 2), s), im); }
  void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls() && e->mimeData()->urls().first().isLocalFile()) e->acceptProposedAction(); }
  void dropEvent(QDropEvent *e) override { if (dropped) dropped(e->mimeData()->urls().first().toLocalFile()); }
};

class Window : public QMainWindow {
  enum State { Off, Starting, Waiting, Sending, Stopping } st_ = Off; QString dir_, prog_, conf_ = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/avatar-stream.json", last_, note_, stats_, what_ = "card";
  QProcess *tx_ = nullptr, *src_ = nullptr; QByteArray in_, still_, line_; QTimer beat_, tick_; QElapsedTimer since_, frames_; long nframe_ = 0, skipped_ = 0, beats_ = 0; bool binding_ = false, wantBind_ = false, quit_ = false;
  Preview *view_; QPushButton *go_, *card_, *file_, *screen_, *bind_; QCheckBox *again_; QLabel *state_, *hint_, *source_, *bar_; QLineEdit *vtx_, *gog_; QDoubleSpinBox *temp_; QProgressBar *prog;
  static QLabel *text(const QString &t, const char *n = "") { auto *l = new QLabel(t); l->setObjectName(n); l->setWordWrap(true); return l; }
  static QPushButton *button(const QString &t, const QString &tip = {}) { auto *b = new QPushButton(t); b->setToolTip(tip); return b; }
  // Otherwise the radio would go on sending when the window has been killed.
  static void leash(QProcess *p) { p->setChildProcessModifier([] { prctl(PR_SET_PDEATHSIG, SIGTERM); }); }   // nothing goes on sending if this window crashes
public:
  Window(const QString &dir, const QString &prog) : dir_(dir), prog_(prog) {
    setWindowTitle("AVATAR-OPENRF transmitter"); setStyleSheet(kStyle); auto *root = new QWidget; auto *col = new QVBoxLayout(root); col->setContentsMargins(0, 0, 0, 0); col->setSpacing(0); auto *row = new QHBoxLayout; row->setSpacing(0);
    view_ = new Preview; view_->dropped = [this](const QString &f) { show(f); }; row->addWidget(view_, 1); auto *side = new QWidget; side->setObjectName("side"); side->setFixedWidth(340); auto *s = new QVBoxLayout(side); s->setContentsMargins(18, 16, 18, 14); s->setSpacing(8);
    s->addWidget(state_ = text("", "state")); s->addWidget(hint_ = text("", "soft")); hint_->setMinimumHeight(54); hint_->setAlignment(Qt::AlignTop); s->addWidget(this->prog = new QProgressBar); this->prog->setTextVisible(false); { auto z = this->prog->sizePolicy(); z.setRetainSizeWhenHidden(true); this->prog->setSizePolicy(z); } this->prog->setRange(0, START_S * 10);
    s->addWidget(go_ = button("Start sending")); go_->setObjectName("go");
    s->addSpacing(10); s->addWidget(text("Show on the goggles", "head")); auto *g = new QHBoxLayout; g->addWidget(card_ = button("Test card")); g->addWidget(file_ = button("File ...", "A picture or a video. You can also drop it on the preview.")); g->addWidget(screen_ = button("Screen")); s->addLayout(g); for (auto *b : {card_, file_, screen_}) b->setCheckable(true);
    s->addWidget(source_ = text("", "soft")); s->addWidget(again_ = new QCheckBox("Ask again which screen")); again_->setToolTip("Otherwise the screen you chose last is used.");
    s->addSpacing(10); s->addWidget(text("Your own goggles and VTX", "head")); auto *ids = new QHBoxLayout; auto id = [&](const char *n, QLineEdit *&e) { auto *c = new QVBoxLayout; auto *l = text(n, "soft"); c->addWidget(l); c->addWidget(e = new QLineEdit); l->setBuddy(e); e->setMaxLength(8); e->setPlaceholderText("8 characters"); e->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-9a-fA-F]{0,8}"), e)); ids->addLayout(c); }; id("Goggles ID", gog_); id("VTX ID", vtx_); s->addLayout(ids);
    // -40 .. 299: from 300 on the goggles show 50.00 [C]. 69.42: see video.h.
    s->addWidget(bind_ = button("Bind goggles", "Only the goggles with the ID above are answered.")); auto *t = new QHBoxLayout; t->addWidget(text("VTX temperature shown", "soft"), 1); t->addWidget(temp_ = new QDoubleSpinBox); temp_->setRange(-40, 299); temp_->setValue(69.42); temp_->setSuffix(" °C"); s->addLayout(t);
    s->addStretch(1); s->addWidget(text("Switch the real VTX off first. Use it on a desk only, never while someone is flying nearby. The picture is not encrypted.", "warn")); row->addWidget(side); col->addLayout(row, 1);
    auto *b = new QWidget; b->setObjectName("bar"); auto *bl = new QHBoxLayout(b); bl->setContentsMargins(14, 7, 14, 7); bl->addWidget(bar_ = text("", "soft")); col->addWidget(b); setCentralWidget(root); resize(1120, 640);
    QFile f(conf_); if (f.open(QIODevice::ReadOnly)) { const auto o = QJsonDocument::fromJson(f.readAll()).object(); vtx_->setText(o["vtx"].toString()); gog_->setText(o["goggles"].toString()); if (o.contains("temp")) temp_->setValue(o["temp"].toDouble()); }
    connect(go_, &QPushButton::clicked, this, [this] { st_ == Off ? start() : stop(); }); connect(card_, &QPushButton::clicked, this, [this] { show("card"); }); connect(screen_, &QPushButton::clicked, this, [this] { show("screen"); }); connect(bind_, &QPushButton::clicked, this, [this] { bind(); });
    connect(file_, &QPushButton::clicked, this, [this] { const QString n = QFileDialog::getOpenFileName(this, "Picture or video", {}, "Pictures and videos (*.png *.jpg *.jpeg *.bmp *.webp *.tif *.tiff *.mp4 *.mkv *.mov *.webm *.avi *.ts *.hevc);;All files (*)"); if (n.isEmpty()) refresh(); else show(n); });
    // The card is drawn for every second picture only, to save processor time.
    beat_.setTimerType(Qt::PreciseTimer); connect(&beat_, &QTimer::timeout, this, [this] { if (what_ == "card" && beats_++ % 2 == 0) still_ = toYuv(card(frames_.elapsed() / 1000.)); if (!still_.isEmpty()) frame(still_); }); connect(&tick_, &QTimer::timeout, this, [this] { refresh(); }); tick_.start(250); frames_.start(); show("card");
  }
  void show(const QString &w) {   // what the goggles see from now on; the radio is not touched
    // 1 s for ffmpeg to end: the old source must not write into the new picture.
    if (src_) { src_->disconnect(this); src_->kill(); src_->waitForFinished(1000); src_->deleteLater(); src_ = nullptr; } in_.clear(); still_.clear(); beat_.stop(); beats_ = 0; what_ = w; note_.clear();
    if (w == "card") { beat_.start(1000 / FPS); refresh(); return; }
    static const QStringList pic = {"png", "jpg", "jpeg", "bmp", "webp", "tif", "tiff"}; const bool still = pic.contains(QFileInfo(w).suffix().toLower()); const QString vf = QString("scale=1280:720:force_original_aspect_ratio=decrease,pad=1280:720:(ow-iw)/2:(oh-ih)/2,setsar=1,%1format=yuv420p").arg(still ? QString() : QString("fps=%1,").arg(FPS));
    src_ = new QProcess(this); leash(src_); auto e = QProcessEnvironment::systemEnvironment(); e.insert("FPS", QString::number(FPS)); if (w == "screen" && again_->isChecked()) e.insert("NEW", "1"); src_->setProcessEnvironment(e);
    connect(src_, &QProcess::readyReadStandardOutput, this, [this, still] { in_ += src_->readAllStandardOutput(); while (in_.size() >= SIZE) { const QByteArray f = in_.left(SIZE); in_.remove(0, SIZE); if (still) { still_ = f; beat_.start(1000 / FPS); } else frame(f); } });
    connect(src_, &QProcess::finished, this, [this, still](int code) { const QString err = QString::fromUtf8(src_->readAllStandardError()).trimmed().section('\n', -1); src_->deleteLater(); src_ = nullptr; if (still && !still_.isEmpty()) return; const QString was = what_; again_->setChecked(false); show("card"); note_ = was == "screen" ? "The screen could not be shown" : "This file could not be shown"; if (!err.isEmpty()) note_ += ": " + err.left(160); else if (code) note_ += QString(" (code %1)").arg(code); refresh(); });
    connect(src_, &QProcess::errorOccurred, this, [this, w](QProcess::ProcessError x) { if (x != QProcess::FailedToStart) return; src_->deleteLater(); src_ = nullptr; show("card"); note_ = (w == "screen" ? "python3" : "ffmpeg") + QString(" is missing, please install it."); refresh(); });
    if (w == "screen") src_->start("python3", {dir_ + "/screen.py"}); else src_->start("ffmpeg", QStringList{"-v", "error", "-nostdin"} + (still ? QStringList{} : QStringList{"-re", "-stream_loop", "-1"}) + QStringList{"-i", QFileInfo(w).absoluteFilePath(), "-an", "-vf", vf} + (still ? QStringList{"-frames:v", "1"} : QStringList{}) + QStringList{"-f", "rawvideo", "-"}); refresh();
  }
  void bind() {
    if (binding_ || wantBind_) { wantBind_ = false; if (binding_ && tx_) ::kill(pid_t(tx_->processId()), SIGUSR2); binding_ = false; refresh(); return; }
    if (st_ == Off) start(); if (st_ == Starting) wantBind_ = true; else if (st_ == Waiting || st_ == Sending) sendBind(); refresh();
  }
  bool allowed() {   // may we open the adapter? If not, offer to add the rule for it
    const QDir d("/sys/bus/usb/devices"); auto rd = [&](const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString(); }; bool any = false;
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) { const QString p = d.filePath(e) + "/"; if (rd(p + "idVendor") != "0bda" || rd(p + "idProduct") != "a81a") continue; any = true;
      if (!::access(QString("/dev/bus/usb/%1/%2").arg(rd(p + "busnum").toInt(), 3, 10, QChar('0')).arg(rd(p + "devnum").toInt(), 3, 10, QChar('0')).toLatin1(), W_OK)) return true; }
    if (!any) { note_ = "No RTL8812EU adapter found. Plug it in and try again."; return false; }
    if (QMessageBox::question(this, "Allow use of the adapter", "This adds the file /etc/udev/rules.d/60-avatar-openrx.rules, so that logged-in users may use the RTL8812EU, RTL8812CU and RTL8822CU without root. The system asks for an administrator's password. Go on?") != QMessageBox::Yes) { note_ = "No permission to use the adapter."; return false; }
    auto *p = new QProcess(this); connect(p, &QProcess::errorOccurred, this, [this, p] { note_ = "pkexec is missing. The README shows the rule to add by hand."; p->deleteLater(); refresh(); }); connect(p, &QProcess::finished, this, [this, p](int c) { note_ = c ? "The rule was not added." : "Done. Unplug the adapter, plug it in again, then press Start."; p->deleteLater(); refresh(); });
    // Root rights for this one file only, asked by the desktop's own dialog.
    p->start("pkexec", {"sh", "-c", QString("printf '%s\\n' '%1' > /etc/udev/rules.d/60-avatar-openrx.rules && udevadm control --reload").arg("SUBSYSTEM==\"usb\", ATTR{idVendor}==\"0bda\", ATTR{idProduct}==\"a81a|c812|c82c\", TAG+=\"uaccess\"")}); note_ = "Waiting for the password ..."; return false;
  }
  void start() {
    note_.clear(); stats_.clear(); if (vtx_->text().size() != 8 || gog_->text().size() != 8) { note_ = "Enter both IDs first. Each has 8 characters, 0-9 and a-f."; (gog_->text().size() != 8 ? gog_ : vtx_)->setFocus(); refresh(); return; }
    if (prog_.endsWith("avatar-stream-tx") && !allowed()) { refresh(); return; }
    if (!QFileInfo(prog_).isExecutable()) { note_ = "avatar-stream-tx is not built yet, see the README."; refresh(); return; }
    QFile f(conf_); QDir().mkpath(QFileInfo(conf_).path()); if (f.open(QIODevice::WriteOnly)) { f.setPermissions(QFile::ReadOwner | QFile::WriteOwner); f.write(QJsonDocument(QJsonObject{{"vtx", vtx_->text().toLower()}, {"goggles", gog_->text().toLower()}, {"temp", temp_->value()}}).toJson(QJsonDocument::Compact)); }
    tx_ = new QProcess(this); leash(tx_); tx_->setProcessChannelMode(QProcess::MergedChannels); auto e = QProcessEnvironment::systemEnvironment(); e.insert("FPS", QString::number(FPS)); e.insert("TEMP_C", QString::number(temp_->value())); tx_->setProcessEnvironment(e); line_.clear(); last_.clear(); st_ = Starting; since_.start(); binding_ = false; nframe_ = skipped_ = 0;
    connect(tx_, &QProcess::readyReadStandardOutput, this, [this] { line_ += tx_->readAllStandardOutput(); for (qsizetype n; (n = line_.indexOf('\n')) >= 0; line_.remove(0, n + 1)) heard(QString::fromUtf8(line_.left(n)).trimmed()); });
    connect(tx_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus how) { const bool fine = st_ == Stopping || (code == 0 && how == QProcess::NormalExit); if (!fine) note_ = "The radio stopped: " + (last_.isEmpty() ? QString("code %1").arg(code) : last_.left(200)); tx_->deleteLater(); tx_ = nullptr; st_ = Off; binding_ = wantBind_ = false; refresh(); if (quit_) close(); });
    tx_->start(prog_, {"-v", vtx_->text(), "-g", gog_->text(), dir_ + "/assets"}); refresh();
  }
  // When it is stopped while starting, the adapter cannot be interrupted, so it is only ended by force after a while.
  void stop() { if (!tx_) return; const bool early = st_ == Starting; st_ = Stopping; binding_ = wantBind_ = false; ::kill(pid_t(tx_->processId()), SIGINT); auto *p = tx_; QTimer::singleShot(early ? 1500 : 5000, p, [p] { p->kill(); }); refresh(); }
private:
  void sendBind() { wantBind_ = false; binding_ = true; ::kill(pid_t(tx_->processId()), SIGUSR1); }
  void frame(const QByteArray &f) {
    // 2 * SIZE: more waiting would only be delay on the goggles. Every third picture in the preview.
    if (tx_ && st_ != Stopping) { if (tx_->bytesToWrite() < 2 * SIZE) tx_->write(f); else skipped_++; } if (nframe_++ % 3 == 0) { view_->im = fromYuv(f); view_->update(); }
  }
  void heard(const QString &l) {
    if (st_ == Stopping || l.isEmpty()) return;
    if (l == "READY") { st_ = Waiting; if (wantBind_) sendBind(); } else if (l.endsWith("s  VIDEO")) st_ = Sending; else if (l.endsWith("s  silent")) { if (st_ == Sending) st_ = Waiting; } else if (l.contains("PAIRED with")) binding_ = false; else if (l.contains(" live: ")) stats_ = l.section(" live: ", 1);
    else if (!l.startsWith("{\"ev\"") && !l.contains("devourer") && !l.contains("beacon:")) last_ = l; refresh();
  }
  void refresh() {
    static const char *n[] = {"Not sending", "Starting the radio", "Waiting for the goggles", "On the goggles", "Stopping"}; const double t = st_ == Starting ? since_.elapsed() / 1000. : 0; state_->setText(binding_ ? "Binding" : n[st_]);
    QString h = !note_.isEmpty() ? note_ : binding_ ? "Press the bind button on the goggles now." : st_ == Off ? "Set the goggles to 5839 MHz and plug in the RTL8812EU." : st_ == Starting ? (t > START_S + 20 ? QString("This takes unusually long. Is the adapter plugged in?") : QString("About %1 s left.").arg(std::max(1, int(START_S - t)))) + (wantBind_ ? " Binding starts after that." : "") : st_ == Waiting ? "They must be on, at 5839 MHz, and know this VTX ID. If they do not, bind them." : st_ == Sending ? "You can change the picture at any time." : "";
    hint_->setText(h); hint_->setObjectName(note_.isEmpty() ? "soft" : "warn"); hint_->style()->unpolish(hint_); hint_->style()->polish(hint_); prog->setVisible(st_ == Starting); prog->setValue(std::min(START_S * 10, int(t * 10))); go_->setText(st_ == Off ? "Start sending" : st_ == Starting ? "Cancel" : "Stop"); go_->setEnabled(st_ != Stopping);
    card_->setChecked(what_ == "card"); screen_->setChecked(what_ == "screen"); const bool file = what_ != "card" && what_ != "screen"; file_->setChecked(file); source_->setText(file ? QFontMetrics(source_->font()).elidedText(QFileInfo(what_).fileName(), Qt::ElideMiddle, 290) : what_ == "screen" ? "Everything on that screen is sent unencrypted." : "Bars, a clock and a fish, to check the link."); source_->setToolTip(file ? what_ : QString());
    bind_->setText(binding_ || wantBind_ ? "Cancel binding" : "Bind goggles"); bind_->setEnabled(st_ != Stopping); for (QWidget *w : {(QWidget *)vtx_, (QWidget *)gog_, (QWidget *)temp_}) w->setEnabled(st_ == Off);
    QString b = "5839 MHz, 1280x720, 30 pictures/s"; if (st_ == Sending && !stats_.isEmpty()) b += "     " + stats_; if (skipped_) b += QString("     %1 pictures skipped here").arg(skipped_); bar_->setText(b);
  }
  // The window closes only when the radio has been switched off in order.
  void closeEvent(QCloseEvent *e) override { if (src_) { src_->disconnect(this); src_->kill(); src_->waitForFinished(500); } if (tx_) { quit_ = true; if (st_ != Stopping) stop(); e->ignore(); return; } e->accept(); QTimer::singleShot(0, qApp, &QCoreApplication::quit); }
};

int main(int argc, char **argv) {
  QApplication a(argc, argv); a.setApplicationName("avatar-stream"); a.setQuitOnLastWindowClosed(false); const QStringList v = a.arguments(); auto opt = [&](const char *n, const QString &d) { const auto i = v.indexOf(n); return i >= 0 && i + 1 < v.size() ? v[i + 1] : d; };
  const QString own = QCoreApplication::applicationDirPath(); QString dir = own + "/../stream"; if (!QFile::exists(dir + "/assets")) dir = own; Window w(QDir(opt("--dir", dir)).absolutePath(), opt("--tx", own + "/avatar-stream-tx")); static_cast<QWidget &>(w).show();
  if (const QString s = opt("--source", ""); !s.isEmpty()) w.show(s); if (v.contains("--start")) w.start(); if (v.contains("--bind")) w.bind();
  for (qsizetype i = 0; i + 2 < v.size(); i++) if (v[i] == "--then") QTimer::singleShot(int(v[i + 1].toDouble() * 1000), &w, [&w, f = v[i + 2]] { w.show(f); });
  if (const auto i = v.indexOf("--shot"); i >= 0 && i + 2 < v.size()) QTimer::singleShot(int(v[i + 2].toDouble() * 1000), &w, [&w, f = v[i + 1]] { w.grab().save(f); w.close(); });
  return a.exec();
}
