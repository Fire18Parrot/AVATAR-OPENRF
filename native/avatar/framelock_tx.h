// SPDX-License-Identifier: GPL-2.0-only
// Host side of framelock8822c.S: 819 us captures armed on a steerable schedule (see the .S header).
// The chip program (framelocktx8822c.S) and this frame come from the wifi-sdr project; the sending part was added here.
// Times are in fifths of a microsecond because the chip's clock register counts whole ones and 7163.08 us needs a finer step.
// Labels: [M] measured, [C] read from code, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX).
#pragma once
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <optional>
#include "bulkin88xx.h"
#include "c2h88xx.h"
#include "cpu8822c.h"
#include "framelocktx8822c.h"
#include "la88xx.h"
#include "session.h"
#include "stream_cu.h"
namespace avrx {
struct Shot {
  uint32_t n = 0, arm5 = 0, corr = 0, skipped = 0;   // arm5: fifths of a us on the chip's clock
  int parity = 0;
  float ship_us[2] = {0, 0}, end_us = 0;             // shipping time of each half; end of shipping after arming
  std::vector<uint64_t> w;                           // 16384 LA words
};
class FrameLock {
  using S = wsdr::Stream8822c;
  static constexpr size_t kTrl = S::kPrefix + S::kSegBHead + 24, kBank = S::kBankBytes;
  wsdr::Session &s; wsdr::LaRingCfg lc; std::vector<uint32_t> ival;
public:
  // 0x1F0: a mailbox register that nothing else uses in this mode, so the PC can talk to the running program through it. A write must read back.
  // 4 ms: about half a frame, so that sending never falls into the first capture.
  static constexpr uint16_t kCorrReg = 0x1F0; uint32_t tx_period5 = 0;   // >0: release one queued packet per period (first slot 4 ms after the first capture)
  // no_cca: record at once, without waiting for a WiFi packet. rate_sel 2 = 20 MS/s.
  FrameLock(wsdr::Session &s_, int igi, std::vector<uint32_t> iv) : s(s_), ival(std::move(iv)) { lc.rate_sel = 2; lc.igi = igi; lc.no_cca = true; lc.filter_rx = false; }
  // on_shot: return false to stop. correction(): a word for kCorrReg, or 0 for none.
  std::string run(const std::function<bool(Shot &&)> &on_shot, const std::function<uint32_t()> &correction, const std::function<int()> &gain = {}) {
    using namespace wsdr; Reg &r = s.reg(); La8822c la(r); Cpu8822c cpu(r); InOrderReader rd(s.handle(), s.context(), 192);
    std::optional<C2hRxPath> rx; std::string err; std::optional<uint32_t> old;
    // Where the two halves of the capture lie: as the chip's CPU sees them, and as its DMA does.
    static constexpr uint32_t bank_cpu[2] = {0xB87A0000u, 0xB87B0000u}, sa[2] = {0x20000u, 0x10000u}, sb[2] = {0x16000u, 0x06000u};
    // Bit 31: "owned by the hardware", bits 0-13: the length [Realtek's descriptor].
    auto desc = [](size_t n) { return uint32_t(n & 0x3fff) | 0x80000000u; };
    try {
      old = r.r32(kCorrReg); r.w32(kCorrReg, 0x01000000); if (r.r32(kCorrReg) != 0x01000000) throw std::runtime_error("REG 0x1F0 is not writable: no steering");
      // First the receive path, then the program, then the capture unit: the program sets up the send queue it is started with, and the capture must
      // find it
      // running. The gain is read back because later changes keep the other bits of the register.
      rx.emplace(r); cpu.load(framelocktx8822c_bin, framelocktx8822c_bin_len); rx->apply(true); la.configure(lc); const uint32_t igi0 = r.r32(0x1D70);
      uint32_t trl[(24 + kTrl) / 4] = {desc(kTrl), 0, 0x10000000u}; r.sram_write(0x18701000u, trl, sizeof trl);
      // 4096 = 819.2 us, the whole ring; 2048 = its first half. 10 less and 10 more = 2 us of margin each [G]. FL_READY: for experiments.
      // The numbers of the fields are listed at the top of framelocktx8822c.S.
      // 0x0522 = 0x10 holds the send queue; the program opens it for one packet at a time.
      uint32_t st[32] = {}; st[6] = 4096 - 10; st[7] = std::getenv("FL_READY") ? std::atoi(std::getenv("FL_READY")) : 2048 + 10; st[11] = 0x01000000; st[24] = tx_period5 != 0; st[28] = tx_period5; if (tx_period5) r.w8(0x0522, 0x10);
      // 1 to 4: room for a pattern in the chip program.
      cpu.dmem_write(0x8000, st, sizeof st); if (ival.empty() || ival.size() > 4) throw std::runtime_error("1 to 4 intervals"); uint32_t iv[8] = {}; std::copy(ival.begin(), ival.end(), iv); cpu.dmem_write(0x8200, iv, sizeof iv);
      uint32_t rec[2][32] = {};
      // Order of the pieces: the middle parts first, the trailer last. It carries the heads of both segments, which have to be saved before they are
      // overwritten.
      for (int b = 0; b < 2; b++) { rec[b][0] = bank_cpu[b]; rec[b][1] = bank_cpu[b] + S::kSegB;
        for (int k = 0; k < S::kChunks; k++) { const size_t d = S::kChunkOff[k] - 24; rec[b][2 + 3 * k] = bank_cpu[b] + uint32_t(d);
          rec[b][3 + 3 * k] = c2h_request(d < S::kSegB ? sa[b] + uint32_t(d) : sb[b] + uint32_t(d - S::kSegB)); rec[b][4 + 3 * k] = desc(S::kChunkLen[k]); } }
      cpu.dmem_write(0x8100, rec, sizeof rec); rd.start(); rd.drain(30); cpu.start();
      for (uint32_t seq = 0;;) {
        Shot sh; sh.n = seq / 2; sh.w.resize(2 * kBank / 8);
        for (int b = 0; b < 2; b++, seq++) for (int part = 0; part <= S::kChunks;) {
          // 300 ms without a packet: the chip has stopped. Captures come every 5 ms or so [G].
          InOrderReader::Done d; if (!rd.next(d, 300)) throw std::runtime_error("no packet (bank " + std::to_string(seq) + " part " + std::to_string(part) + ")");
          if (d.status != LIBUSB_TRANSFER_COMPLETED) throw std::runtime_error("bulk-IN status " + std::to_string(d.status));
          // Bit 4 of byte 11 marks our own packets; anything else is received WiFi.
          if (d.len < 24 || !(d.data[11] & 0x10)) { rd.release(); continue; }
          const bool t = part == S::kChunks; const size_t n = t ? kTrl : S::kChunkLen[part]; auto *o = reinterpret_cast<uint8_t *>(sh.w.data()) + b * kBank; uint32_t h; std::memcpy(&h, d.data, 4);
          if (size_t(d.len) != n + 24 || h != desc(n)) throw std::runtime_error("framing (bank " + std::to_string(seq) + " part " + std::to_string(part) + " len " + std::to_string(d.len) + ")");
          if (!t) std::memcpy(o + S::kChunkOff[part], d.data + 24, n);
          else { std::memcpy(o, d.data + 24, S::kPrefix); std::memcpy(o + S::kSegB, d.data + 24 + S::kPrefix, S::kSegBHead);
            uint32_t w[6]; std::memcpy(w, d.data + 24 + S::kPrefix + S::kSegBHead, sizeof w); if (w[0] != seq) throw std::runtime_error("trailer sequence");
            sh.arm5 = w[1]; sh.ship_us[b] = int32_t(w[3] - w[2]) / 5.f; sh.end_us = int32_t(w[3] - w[1]) / 5.f; sh.corr = w[4]; sh.skipped = w[5] >> 4; sh.parity = (w[5] >> 2) & 3; }
          rd.release(); part++;
        }
        // The correction goes out only after the capture has been handed on, never while its halves are on their way.
        if (!on_shot(std::move(sh))) break;
        if (const uint32_t c = correction()) r.w32(kCorrReg, c);
        // The same gain for both antennas, one byte each.
        if (const int g = gain ? gain() : 0) { lc.igi = g; r.w32(0x1D70, (igi0 & ~0x7F7Fu) | uint32_t(g) * 0x101u); }
      }
    } catch (const std::exception &e) { err = e.what();
      // What the chip was doing when it failed; it cannot be asked once the session is closed.
      try { char b[400]; const uint32_t now = r.r32(0x568) * 5, c2h = r.r32(0x294), la0 = r.r32(0x7c0); cpu.halt(); uint32_t d[24]; cpu.dmem_read(0x8000, d, sizeof d);
        std::snprintf(b, sizeof b, " [now5 %u c2h %08x la %08x magic %08x seq %u la_on %u next %u stop %u armed %u arm5 %u allow %u skipped %u shipped %u]", now, c2h, la0, d[0], d[1], d[3], d[4], d[5], d[12], d[13], d[14], d[15], d[16]); err += b; } catch (...) {} }
    try { cpu.halt(); } catch (...) {}
    try { if (tx_period5) r.w8(0x0522, 0x10); } catch (...) {}   // the send queue stays closed, also if the CPU could not be stopped. Closing the session does not power the chip off; the next open() sets it up anew
    rd.stop(); la.restore(); if (rx) rx->restore();
    try { if (old) r.w32(kCorrReg, *old); } catch (...) {}
    return err;
  }
};
} // namespace avrx
