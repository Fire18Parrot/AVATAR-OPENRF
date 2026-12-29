// SPDX-License-Identifier: GPL-2.0-only
// OSD fonts, all turned into one image of 16 x 32 characters. Understood: pictures with 16 characters a row (HDZero, AvatarDROID: 256 or 512 characters), pictures with 256 or 512 characters
// below each other (one column a page, up to four), and Betaflight's analog .mcm files. Characters are 2:3. Grey 7f7f7f is transparent.
#pragma once
#include <QFile>
#include <QImage>
#include <QPainter>
#include <cmath>
static QImage osdFont(const QString &file, QString &why) {
  constexpr int C = 16, R = 32; QImage o; int have = 0;
  // Sizes and coding of the .mcm format: those of the MAX7456 chip (a character takes 64 bytes, 54 of them picture).
  if (file.endsWith(".mcm", Qt::CaseInsensitive)) {                              // text: "MAX7456", then 64 lines of 8 bits a character, 12 x 18 points of 2 bits
    QFile f(file); if (!f.open(QIODevice::ReadOnly) || f.size() > 4000000) { why = "The file cannot be read."; return {}; } const QList<QByteArray> l = f.readAll().split('\n'); if (l[0].trimmed() != "MAX7456") { why = "This is not a Betaflight font file."; return {}; }
    have = int(std::min<qsizetype>(512, (l.size() - 1) / 64)); if (have < 256) { why = "The font file is not complete."; return {}; } o = QImage(12 * C, 18 * R, QImage::Format_ARGB32); o.fill(Qt::transparent);
    for (int n = 0; n < have; n++) for (int b = 0; b < 54; b++) { const QByteArray t = l[1 + n * 64 + b].trimmed(); if (t.size() != 8) { why = "The font file is damaged."; return {}; }
      // Second bit 0 = opaque, first bit = white or black; everything else is transparent.
      for (int k = 0; k < 4; k++) if (t[2 * k + 1] == '0') o.setPixel(n % C * 12 + b % 3 * 4 + k, n / C * 18 + b / 3, t[2 * k] == '1' ? 0xffffffff : 0xff000000); }
  } else {
    QImage i(file); if (i.isNull()) { why = "This is not a picture or .mcm file."; return {}; } i = i.convertToFormat(QImage::Format_ARGB32); const double q = double(i.height()) / i.width(); int cols = 0, rows = 0;
    // 1.5: the characters are 2:3. 2 % [G]: room for pictures that were scaled a little.
    for (auto [c, r] : {std::pair{16, 32}, {16, 16}, {1, 256}, {1, 512}, {2, 256}, {3, 256}, {4, 256}}) if (i.width() % c == 0 && i.height() % r == 0 && std::abs(q / (1.5 * r / c) - 1) < 0.02) { cols = c; rows = r; }
    if (!cols) { why = QString("%1 × %2 points do not fit a font: 16 × 32 or 16 × 16 characters, or 256 below each other, each 2:3.").arg(i.width()).arg(i.height()); return {}; }
    for (int y = 0; y < i.height(); y++) { auto *p = reinterpret_cast<QRgb *>(i.scanLine(y)); for (int x = 0; x < i.width(); x++) if ((p[x] & 0xffffff) == 0x7f7f7f) p[x] = 0; }
    const int w = i.width() / cols, h = i.height() / rows; have = std::min(512, cols * rows); if (cols == C && rows == R) o = i; else { o = QImage(w * C, h * R, QImage::Format_ARGB32); o.fill(Qt::transparent);
      for (int n = 0; n < have; n++) { const int c = cols == C ? n % C : n / rows, r = cols == C ? n / C : n % rows; for (int y = 0; y < h; y++) std::memcpy(o.scanLine(n / C * h + y) + n % C * w * 4, i.constScanLine(r * h + y) + c * w * 4, size_t(w) * 4); } }
  }
  if (have < 512) { const int half = o.height() / 2; for (int y = 0; y < half; y++) std::memcpy(o.scanLine(half + y), o.constScanLine(y), size_t(o.bytesPerLine())); }   // no second page: the first again
  return o.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}
