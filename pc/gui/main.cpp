// SPDX-License-Identifier: GPL-2.0-only
// The desktop window: picture, OSD, recording, binding and the VTX's settings. The receiver itself is native/avatar/engine.h, as in the phone app.
// avatar-openrx-gui [--assets DIR] [--replay CAPTURE [--loop]] [--start | --ids] [--tab N] [--set NAME:VALUE] [--shot FILE.png SECONDS]     (--set: a VTX setting, sent once linked; --shot: saves the window as a picture, then quits; for tests)
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QFileDialog>
#include <QFileInfo>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSlider>
#include <QStandardPaths>
#include <QTabWidget>
#include <QVBoxLayout>
#include <clocale>
#include <unistd.h>
#include "engine.h"
#include "mkv.h"
#include "font.h"
#include "video.h"

struct Settings {                                                               // the same file as the terminal version's
  int channel = 5839, power = 0; QString vtx, goggles; bool more = false, record = false, second = false; QString file;
  void load() {
    const QString d = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/avatar-openrx"; QDir().mkpath(d); file = d + "/settings"; QFile f(file); static const QRegularExpression id("^[0-9a-f]{8}$");
    if (f.open(QIODevice::ReadOnly)) for (const QString &l : QString::fromUtf8(f.readAll()).split('\n')) { const QString k = l.section('=', 0, 0), v = l.section('=', 1);
      if (k == "CHANNEL" && avrx::find_channel(v.toInt())) channel = v.toInt(); else if (k == "POWER") power = std::clamp(v.toInt(), 0, 72); else if (k == "VTX" && id.match(v).hasMatch()) vtx = v; else if (k == "GOGGLES" && id.match(v).hasMatch()) goggles = v;
      else if (k == "MORE") more = v == "1"; else if (k == "RECORD") record = v == "1"; else if (k == "SECOND") second = v == "1"; }
    // 19: how the known IDs begin [M]. The rest is chance, so two people do not get the same.
    if (goggles.isEmpty()) { goggles = "19" + QString("%1").arg(QRandomGenerator::system()->bounded(1u << 24), 6, 16, QChar('0')); save(); }
  }
  bool save() const { QFile f(file); if (!f.open(QIODevice::WriteOnly)) return false; return f.write(QString("CHANNEL=%1\nVTX=%2\nGOGGLES=%3\nPOWER=%4\nMORE=%5\nRECORD=%6\nSECOND=%7\n").arg(channel).arg(vtx, goggles).arg(power).arg(int(more)).arg(int(record)).arg(int(second)).toUtf8()) > 0; }
};

class Recorder {                                                                // a new file starts when the picture size changes
  std::mutex m_; avrx::MkvWriter w_; std::vector<uint8_t> sets_; QString base_; int files_ = 0; bool on_ = false, bad_ = false; std::atomic<int64_t> t0_{0};
  static int64_t now() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
public:
  void put(const uint8_t *d, size_t n, bool key, bool conf) {
    std::lock_guard l(m_); if (conf) { sets_.assign(d, d + n); return; } if (!on_ || bad_) return;
    // A Matroska file holds one set of parameters, so a new picture size needs a new file.
    if (key && (!w_.active() || w_.sets() != sets_)) { w_.close(); int w = 0, h = 0; avrx::sets_size(sets_, w, h); QString p; do p = base_ + (files_ ? QString("-%1").arg(files_ + 1) : QString()) + ".mkv"; while (QFile::exists(p) && ++files_ < 1000); files_++; bad_ = !w_.open(QFile::encodeName(p).toStdString(), sets_, w, h); if (!t0_) t0_ = now(); }
    if (w_.active() && !w_.add(d, n, key, now())) { bad_ = true; w_.close(); }
  }
  void start(const QString &b) { std::lock_guard l(m_); base_ = b; files_ = 0; bad_ = false; on_ = true; t0_ = 0; }
  void stop() { std::lock_guard l(m_); on_ = false; w_.close(); }
  bool on() { std::lock_guard l(m_); return on_; } bool bad() { std::lock_guard l(m_); return bad_; } int files() { std::lock_guard l(m_); return files_; }
  int seconds() const { const int64_t t = t0_; return t ? int((now() - t) / 1000) : 0; } QString base() { std::lock_guard l(m_); return base_; }
};

// a81a = RTL8812EU, c812 = RTL8812CU, c82c = RTL8822CU. uaccess: whoever sits at the computer, not everybody.
static const char *kRule = "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"0bda\", ATTR{idProduct}==\"a81a|c812|c82c\", TAG+=\"uaccess\"";
struct Usb { int first = 0, second = 0; bool allowed = true; };                 // adapters plugged in; allowed: we may open them
static Usb adapters() {
  Usb u; const QDir d("/sys/bus/usb/devices"); auto rd = [&](const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString(); };
  for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) { const QString p = d.filePath(e) + "/"; if (rd(p + "idVendor") != "0bda") continue; const QString i = rd(p + "idProduct"); const bool a = i == "a81a", b = i == "c812" || i == "c82c"; if (!a && !b) continue;
    (u.first && a ? u.second : a ? u.first : u.second)++; const QString n = QString("/dev/bus/usb/%1/%2").arg(rd(p + "busnum").toInt(), 3, 10, QChar('0')).arg(rd(p + "devnum").toInt(), 3, 10, QChar('0')); if (a && ::access(n.toLatin1(), W_OK)) u.allowed = false; }
  return u;
}

#include "window.h"

int main(int c, char **v) {
  // "C": numbers in files and commands need a point, whatever the desktop's language is.
  QApplication app(c, v); std::setlocale(LC_NUMERIC, "C"); app.setStyle("Fusion");                       // the same look everywhere
  { QPalette p; const QColor bg(0x20, 0x28, 0x2b), in(0x16, 0x1c, 0x1e), fg(0xdf, 0xe6, 0xe8), ac(0x1e, 0x8a, 0x7c); for (auto r : {QPalette::Window, QPalette::Button}) p.setColor(r, bg); for (auto r : {QPalette::Base, QPalette::AlternateBase, QPalette::ToolTipBase}) p.setColor(r, in); for (auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::ToolTipText}) p.setColor(r, fg);
    p.setColor(QPalette::Highlight, ac); p.setColor(QPalette::HighlightedText, Qt::white); p.setColor(QPalette::Light, QColor(0x41, 0x52, 0x5a)); p.setColor(QPalette::Mid, QColor(0x35, 0x43, 0x4a)); p.setColor(QPalette::Dark, in); app.setPalette(p); }
  app.setApplicationName("AVATAR-OPENRX"); app.setDesktopFileName("avatar-openrx"); const QStringList a = app.arguments();
  auto opt = [&](const char *n, int k = 1) { const int i = int(a.indexOf(n)); return i > 0 && i + k < a.size() ? a[i + k] : QString(); };
  QString as = opt("--assets"); if (as.isEmpty()) as = QCoreApplication::applicationDirPath() + "/../share/avatar-openrx";
  Window w(as); w.resize(1180, 680); w.show(); if (!opt("--replay").isEmpty()) w.replay(opt("--replay"), a.contains("--loop")); else if (a.contains("--start")) w.start(false); else if (a.contains("--ids")) w.start(false, true);
  if (!opt("--tab").isEmpty()) w.tab(opt("--tab").toInt()); if (!opt("--set").isEmpty()) w.later(opt("--set"));
  if (!opt("--shot").isEmpty()) QTimer::singleShot(std::max(1, opt("--shot", 2).toInt()) * 1000, &w, [&] { w.grab().save(opt("--shot")); std::printf("%s\n", w.lastStatus().toUtf8().constData()); std::printf("decoded %d, failed %d, skipped %d\n", int(w.view()->dec.shown), int(w.view()->dec.failed), int(w.view()->dec.skipped)); w.close(); });
  return app.exec();
}
