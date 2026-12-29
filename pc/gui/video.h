// SPDX-License-Identifier: GPL-2.0-only
// The picture of the desktop window: HEVC to YUV in a thread (libavcodec), YUV to the screen by the graphics card, the flight controller's OSD on top.
#pragma once
#include <QImage>
#include <QMutex>
#include <QOpenGLBuffer>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPainter>
#include <QTimer>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
}
struct Yuv { int w = 0, h = 0; bool full = false; std::vector<uint8_t> p[3]; };   // 4:2:0, 8 bit, no padding

// put() comes from the receiver's thread and never waits; a picture that is late is dropped, not queued up for the screen.
class Decoder {
public:
  std::function<void()> fresh;                                                  // from the decoder's thread: take() has something
  std::atomic<int> shown{0}, failed{0}, skipped{0};
  Decoder() : t_([this] { run(); }) {}
  ~Decoder() { stop(); }
  void stop() { if (!t_.joinable()) return; { std::lock_guard l(m_); end_ = true; } c_.notify_all(); t_.join(); }
  void put(const uint8_t *d, size_t n, bool key, bool conf) {
    std::lock_guard l(m_); if (conf) { sets_.assign(d, d + n); return; }
    // 60 pictures = 1 s [G]: so far behind it is better to start again at a whole picture than to run after it.
    if (q_.size() > 60) { skipped += int(q_.size()); q_.clear(); wait_ = true; }
    if (wait_ && !key) { skipped++; return; } wait_ = false;
    std::vector<uint8_t> b; if (key) b = sets_; b.insert(b.end(), d, d + n); q_.push_back(std::move(b)); c_.notify_one();
  }
  void clear() { std::lock_guard l(m_); q_.clear(); sets_.clear(); wait_ = reset_ = true; c_.notify_one(); }
  bool take(Yuv &o) { std::lock_guard l(om_); if (!have_) return false; std::swap(o, out_); have_ = false; return true; }
private:
  std::mutex m_, om_; std::condition_variable c_; std::deque<std::vector<uint8_t>> q_; std::vector<uint8_t> sets_; bool end_ = false, wait_ = true, reset_ = false; Yuv out_; bool have_ = false; std::thread t_;
  static AVCodecContext *open() {
    const AVCodec *k = avcodec_find_decoder(AV_CODEC_ID_HEVC); if (!k) return nullptr; AVCodecContext *x = avcodec_alloc_context3(k); if (!x) return nullptr;
    // One thread, low delay: more threads would hold back a picture each. Damaged pictures are shown: in flight a bad picture is better than none.
    x->thread_count = 1; x->flags |= AV_CODEC_FLAG_LOW_DELAY | AV_CODEC_FLAG_OUTPUT_CORRUPT; if (avcodec_open2(x, k, nullptr) < 0) avcodec_free_context(&x); return x;
  }
  void run() {
    av_log_set_level(AV_LOG_QUIET); AVCodecContext *x = open(); AVPacket *k = av_packet_alloc(); AVFrame *f = av_frame_alloc(); Yuv y;
    for (;;) {
      std::vector<uint8_t> b; bool rs; { std::unique_lock l(m_); c_.wait(l, [&] { return end_ || reset_ || !q_.empty(); }); if (end_) break; rs = reset_; reset_ = false; if (!q_.empty()) { b = std::move(q_.front()); q_.pop_front(); } }
      if (rs && x) avcodec_flush_buffers(x); if (b.empty() || !x) { failed += !x; continue; }
      if (av_new_packet(k, int(b.size())) < 0) continue; std::copy(b.begin(), b.end(), k->data);
      if (avcodec_send_packet(x, k) < 0) failed++; av_packet_unref(k);
      while (avcodec_receive_frame(x, f) >= 0) {
        // 4096: a guard against sizes from a damaged stream [G].
        if ((f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) && f->width > 0 && f->width <= 4096 && f->height > 0 && f->height <= 4096) {
          y.w = f->width; y.h = f->height; y.full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
          for (int i = 0; i < 3; i++) { const int w = i ? (y.w + 1) / 2 : y.w, h = i ? (y.h + 1) / 2 : y.h; y.p[i].resize(size_t(w) * size_t(h)); av_image_copy_plane(y.p[i].data(), w, f->data[i], f->linesize[i], w, h); }
          { std::lock_guard l(om_); std::swap(out_, y); have_ = true; } shown++; if (fresh) fresh();
        } else failed++;
        av_frame_unref(f);
      }
    }
    av_frame_free(&f); av_packet_free(&k); avcodec_free_context(&x);
  }
};

class VideoView : public QOpenGLWidget, protected QOpenGLFunctions {
public:
  Decoder dec; std::function<void()> doubleClick;
  explicit VideoView(const QImage &font, QWidget *p = nullptr) : QOpenGLWidget(p), font_(font) {
    dec.fresh = [this] { QMetaObject::invokeMethod(this, [this] { update(); }, Qt::QueuedConnection); };
    connect(&blink_, &QTimer::timeout, this, [this] { on_ = !on_; update(); }); setMinimumSize(320, 180); setMouseTracking(true);
  }
  ~VideoView() override { dec.stop(); makeCurrent(); if (tex_[0]) glDeleteTextures(4, tex_); vb_.destroy(); delete pr_; pr_ = nullptr; doneCurrent(); }
  void osd(std::vector<uint16_t> s) {                                            // version, columns, rows, cells
    if (s.size() < 3 || !s[1] || !s[2] || s.size() != 3 + size_t(s[1]) * s[2]) return; cells_ = std::move(s); bool b = false; for (size_t i = 3; i < cells_.size(); i++) b |= (cells_[i] & 0x8000) != 0;
    // 400 ms: blink rate of the OSD [G].
    if (b != blink_.isActive()) { b ? blink_.start(400) : blink_.stop(); on_ = true; } update();
  }
  void wipe() { dec.clear(); cells_.clear(); blink_.stop(); pic_ = {}; update(); }   // nothing running: no old picture that looks live
  bool has() const { return pic_.w > 0; }
  bool showOsd = true; QString hint, debug; void setOsdFont(const QImage &f) { font_ = f; seen_ = 0; update(); }
protected:
  void mouseDoubleClickEvent(QMouseEvent *) override { if (doubleClick) doubleClick(); }
  void initializeGL() override {
    initializeOpenGLFunctions(); delete pr_; pr_ = new QOpenGLShaderProgram; const bool es = context()->isOpenGLES(); const QByteArray head = es ? "precision mediump float;\n" : "";
    pr_->addShaderFromSourceCode(QOpenGLShader::Vertex, "attribute vec2 p; attribute vec2 t; varying vec2 c; void main() { c = t; gl_Position = vec4(p, 0.0, 1.0); }");
    // 0.50196 = 128 / 255. The other numbers are those of BT.709; limited range is stretched first (0.0627 = 16 / 255, 1.1644 = 255 / 219).
    pr_->addShaderFromSourceCode(QOpenGLShader::Fragment, head + "varying vec2 c; uniform sampler2D a, b, d; uniform float full; void main() { if (full > 1.5) { gl_FragColor = texture2D(a, c); return; } float y = texture2D(a, c).r; vec2 u = vec2(texture2D(b, c).r, texture2D(d, c).r) - 0.50196;"
      "if (full < 0.5) { y = (y - 0.0627) * 1.1644; u *= 1.1384; } gl_FragColor = vec4(y + 1.5748 * u.y, y - 0.1873 * u.x - 0.4681 * u.y, y + 1.8556 * u.x, 1.0); }");   // BT.709
    pr_->bindAttributeLocation("p", 0); pr_->bindAttributeLocation("t", 1); pr_->link(); glGenTextures(4, tex_); tw_ = th_ = 0; over_ = {}; if (!vb_.isCreated()) vb_.create();
  }
  void paintGL() override {
    const bool nu = dec.take(pic_); const qreal r = devicePixelRatioF(); const int W = int(width() * r), H = int(height() * r); glViewport(0, 0, W, H); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    QRectF to(rect());
    if (pic_.w > 0) {
      to = fit(QSizeF(pic_.w, pic_.h)); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); const bool size = pic_.w != tw_ || pic_.h != th_;
      for (int i = 0; i < 3; i++) { glActiveTexture(GLenum(GL_TEXTURE0 + i)); glBindTexture(GL_TEXTURE_2D, tex_[i]); const int w = i ? (pic_.w + 1) / 2 : pic_.w, h = i ? (pic_.h + 1) / 2 : pic_.h;
        if (size) { for (GLenum k : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, k, GL_LINEAR); for (GLenum k : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, k, GL_CLAMP_TO_EDGE); glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, pic_.p[i].data()); }
        else if (nu) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_LUMINANCE, GL_UNSIGNED_BYTE, pic_.p[i].data()); }
      tw_ = pic_.w; th_ = pic_.h; glDisable(GL_BLEND); draw(float(to.width() / width()), float(to.height() / height()), pic_.full ? 1.f : 0.f);
    }
    overlay(to);
  }
private:
  void draw(float x, float y, float mode) {
    const float v[] = {-x, -y, 0, 1, x, -y, 1, 1, -x, y, 0, 0, x, y, 1, 0}; glDisable(GL_DEPTH_TEST); pr_->bind(); pr_->setUniformValue("a", 0); pr_->setUniformValue("b", 1); pr_->setUniformValue("d", 2); pr_->setUniformValue("full", mode);
    vb_.bind(); vb_.allocate(v, sizeof v); pr_->enableAttributeArray(0); pr_->enableAttributeArray(1); pr_->setAttributeBuffer(0, GL_FLOAT, 0, 2, 16); pr_->setAttributeBuffer(1, GL_FLOAT, 8, 2, 16); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    pr_->disableAttributeArray(0); pr_->disableAttributeArray(1); vb_.release(); pr_->release(); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, 0);
  }
  // OSD and texts: painted into an image, only when they change, and laid over the picture as a texture
  void overlay(const QRectF &to) {
    const qreal r = devicePixelRatioF(); const QSize px = size() * r; const bool cells = showOsd && cells_.size() > 3 && !font_.isNull(); if (!cells && hint.isEmpty() && debug.isEmpty()) return;
    // The last bit is always set, so the value is never 0, which stands for "nothing painted yet".
    const quint64 now = qHashMulti(0, px.width(), px.height(), to.width(), to.height(), hint, debug, on_, cells ? qHashRange(cells_.begin(), cells_.end()) : 0) | 1;
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tex_[3]);
    if (now != seen_ || over_.size() != px) {
      const bool size = over_.size() != px; if (size) over_ = QImage(px, QImage::Format_RGBA8888_Premultiplied); over_.setDevicePixelRatio(r); over_.fill(Qt::transparent); paint(to, cells); seen_ = now; glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      if (size) { for (GLenum k : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, k, GL_LINEAR); for (GLenum k : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, k, GL_CLAMP_TO_EDGE); }
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, px.width(), px.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, over_.constBits());
    }
    glEnable(GL_BLEND); glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE); draw(1, 1, 2.f); glDisable(GL_BLEND);
  }
  void paint(const QRectF &to, bool cells) {
    QPainter g(&over_); g.setRenderHint(QPainter::SmoothPixmapTransform);
    if (cells) {
      const int C = cells_[1], R = cells_[2], gw = font_.width() / 16, gh = font_.height() / 32;
      // 0x1ff character, 0x8000 blinking: see native/avatar/osd.h. 0 and 32 are empty.
      for (int y = 0; y < R; y++) for (int x = 0; x < C; x++) { const int v = cells_[size_t(3 + y * C + x)], n = v & 0x1ff; if (n == 0 || n == 32 || ((v & 0x8000) && !on_)) continue;
        g.drawImage(QRectF(to.x() + to.width() * x / C, to.y() + to.height() * y / R, to.width() / C, to.height() / R), font_, QRectF(n % 16 * gw, n / 16 * gh, gw, gh)); }
    }
    if (!debug.isEmpty()) {                                                      // the receiver's numbers, top left
      QFont f("monospace"); f.setStyleHint(QFont::Monospace); f.setPointSizeF(9); g.setFont(f); const QRectF b = g.boundingRect(QRectF(rect()).adjusted(16, 14, -8, -8), Qt::AlignLeft | Qt::AlignTop, debug); g.setPen(Qt::NoPen); g.setBrush(QColor(0, 0, 0, 150)); g.drawRect(b.adjusted(-8, -6, 8, 6)); g.setPen(QColor(0xdf, 0xe6, 0xe8)); g.drawText(b, Qt::AlignLeft | Qt::AlignTop, debug);
    }
    if (!hint.isEmpty()) {                                                       // what to do, or what is wrong
      QFont f = font(); f.setPointSizeF(pic_.w ? 12 : 15); g.setFont(f); const QRectF in = QRectF(rect()).adjusted(40, 24, -40, -24); const int fl = Qt::TextWordWrap | Qt::AlignHCenter | (pic_.w ? Qt::AlignTop : Qt::AlignVCenter);
      const QRectF b = g.boundingRect(in, fl, hint); if (pic_.w) { g.setPen(Qt::NoPen); g.setBrush(QColor(0, 0, 0, 170)); g.drawRect(b.adjusted(-14, -8, 14, 8)); } g.setPen(QColor(0xdf, 0xe6, 0xe8)); g.drawText(in, fl, hint);
    }
  }
  QRectF fit(QSizeF s) const { s.scale(QSizeF(size()), Qt::KeepAspectRatio); return {(width() - s.width()) / 2, (height() - s.height()) / 2, s.width(), s.height()}; }
  QImage font_; Yuv pic_; std::vector<uint16_t> cells_; QTimer blink_; bool on_ = true; QOpenGLShaderProgram *pr_ = nullptr; QOpenGLBuffer vb_; GLuint tex_[4] = {}; QImage over_; quint64 seen_ = 0; int tw_ = 0, th_ = 0;
};
