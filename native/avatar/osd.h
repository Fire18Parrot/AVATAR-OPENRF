// SPDX-License-Identifier: GPL-2.0-only
// The flight controller's OSD, from the messages 0x42 of the VTX (fpv_sky_service), up to 172 bytes each: a stream of MSP frames cut anywhere.
// The VTX passes most frames of the flight controller on as they are, but NOT the OSD (MSP_DISPLAYPORT, 182): it collects the texts and sends one MSP v2 frame per screen, when it is complete
// (mspFcProcessReply, 0x16532-0x16994):   $ X >  0  182 0  length (2)  |  53, a counter, 0, then for each text: length of this record, row, column, attribute, text  |  CRC-8 DVB-S2
// The original $M> frames are understood too.
#pragma once
// Addresses are those of fpv_sky_service in the VTX's firmware 39.44.18 [C]. The MSP frames and the DisplayPort commands 0 to 5 are Betaflight's.
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <vector>
namespace avrx {
class Osd {
public:
  // the largest grid of MSP DisplayPort
  static constexpr int kCols = 60, kRows = 22;
  // 1 s [G]: the VTX sends several screens a second
  void feed(const uint8_t *d, size_t n, int64_t ms = 0) { if (b_.empty()) since_ = ms; else if (ms - since_ > 1000) { b_.erase(b_.begin()); parse(); since_ = ms; } b_.insert(b_.end(), d, d + n); const size_t k = b_.size(); parse(); if (b_.size() != k) since_ = ms; }   // ms: time; a frame that takes more than a second has a damaged length
  void reset() { std::lock_guard l(m_); b_.clear(); vtx_ = false; draw_ = {}; shown_ = {}; mode_ = -1; cols_ = 30; rows_ = 16; version_++; frames_ = 0; bad_ = 0; }
  // version, columns, rows, then the cells row by row: character | page << 8 | blink << 15 (0 or 32: nothing). Empty if nothing changed since that version.
  std::vector<uint16_t> screen(int known) const {
    std::lock_guard l(m_); if (known == version_) return {}; std::vector<uint16_t> r{uint16_t(version_), uint16_t(cols_), uint16_t(rows_)};
    for (int y = 0; y < rows_; y++) for (int x = 0; x < cols_; x++) r.push_back(shown_[size_t(y * kCols + x)]); return r; }
  int frames() const { std::lock_guard l(m_); return frames_; }   // MSP frames with a correct checksum
  int bad() const { std::lock_guard l(m_); return bad_; }
private:
  using Screen = std::array<uint16_t, kCols * kRows>;
  mutable std::mutex m_; Screen draw_{}, shown_{}; int cols_ = 30, rows_ = 16, mode_ = -1, frames_ = 0, bad_ = 0; uint16_t version_ = 1;
  static constexpr size_t kMax = 4096;                                         // the VTX's buffer
  std::vector<uint8_t> b_, p_; int64_t since_ = 0; bool vtx_ = false;   // vtx_: screens come packed by the VTX, whose grid is 53 x 20
  // d5: CRC-8/DVB-S2, as MSP v2 wants it
  static uint8_t crc(uint8_t c, uint8_t b) { c ^= b; for (int i = 0; i < 8; i++) c = uint8_t(c & 128 ? c << 1 ^ 0xd5 : c << 1); return c; }
  // After a wrong checksum the search goes on right behind that frame's '$': a lost message must not cost the next frame too.
  void parse() {
    size_t i = 0; const size_t e = b_.size();
    while (i < e) {
      const uint8_t *q = &b_[i]; const size_t n = e - i; if (q[0] != '$') { i++; continue; } if (n < 3) break;
      const bool v2 = q[1] == 'X'; if ((!v2 && q[1] != 'M') || (q[2] != '<' && q[2] != '>')) { i++; continue; } const size_t h = v2 ? 8 : 5; if (n < h) break;
      const size_t len = v2 ? q[6] | q[7] << 8 : q[3]; if (len > kMax) { i++; continue; } if (n < h + len + 1) break;
      uint8_t c = 0; for (size_t k = 3; k < h + len; k++) c = v2 ? crc(c, q[k]) : uint8_t(c ^ q[k]);
      std::lock_guard l(m_); if (c != q[h + len]) { bad_++; i++; continue; }
      frames_++; p_.assign(q + h, q + h + len); if ((v2 ? q[4] | q[5] << 8 : q[4]) == 182 && len) { if (v2) packed(); else port(); } i += h + len + 1;
    }
    b_.erase(b_.begin(), b_.begin() + long(i));
  }
  // & 3: the font page, 0x40: blinking (Betaflight's attribute byte)
  void text(int y, int x, int attr, const uint8_t *t, size_t n) { if (y >= kRows) return; const uint16_t a = uint16_t((attr & 3) << 8 | (attr & 0x40) << 9); for (size_t k = 0; k < n && t[k] && x + int(k) < kCols; k++) draw_[size_t(y * kCols + x) + k] = uint16_t(t[k] | a); }
  void packed() { vtx_ = true; draw_ = {}; for (size_t i = 3; i + 4 <= p_.size();) { const size_t n = p_[i]; if (n < 4 || i + n > p_.size()) break; text(p_[i + 1], p_[i + 2], p_[i + 3], &p_[i] + 4, n - 4); i += n; } show(); }   // the whole screen, every time
  void port() {
    switch (p_[0]) {
      case 1: draw_ = {}; show(); break;                                         // release: the flight controller gives the screen back
      case 2: draw_ = {}; break;                                                 // clear
      case 3: if (p_.size() > 4) text(p_[1], p_[2], p_[3], &p_[4], p_.size() - 4); break;
      case 4: show(); break;                                                     // the screen is complete
      case 5: if (p_.size() >= 3) mode_ = p_[2]; break;                          // 0: 30 x 16, 1: 50 x 18, 2: 30 x 16, 3: 60 x 22
      default: break;                                                            // 0: heartbeat
    }
  }
  void show() {
    int x1 = 0, y1 = 0; for (int y = 0; y < kRows; y++) for (int x = 0; x < kCols; x++) if (draw_[size_t(y * kCols + x)] & 0x3ff) { x1 = std::max(x1, x); y1 = std::max(y1, y); }
    static constexpr int size[4][2] = {{30, 16}, {50, 18}, {53, 20}, {60, 22}};  // the smallest usual grid that everything so far fits in; the VTX's own is 53 x 20
    int c = cols_, r = rows_; if (mode_ == 1 || mode_ == 3) { c = std::max(c, size[mode_][0]); r = std::max(r, size[mode_][1]); }
    for (auto &g : size) if (!(vtx_ && g[0] == 50) && x1 < g[0] && y1 < g[1]) { if (g[0] > c || g[1] > r) { c = std::max(c, g[0]); r = std::max(r, g[1]); } break; }
    if (c == cols_ && r == rows_ && draw_ == shown_) return;
    cols_ = c; rows_ = r; shown_ = draw_; version_++;
  }
};
} // namespace avrx
