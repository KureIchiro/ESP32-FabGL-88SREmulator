// ============================================================================
//  PC-8801mkIISR 本体: メモリの切り替え、I/O、割込み、カレンダ、OPN のタイマー
// ============================================================================
#ifdef ARDUINO
#pragma GCC optimize("O3")
#endif
#include "pc88_internal.h"
#include "z80core.h"
#include <string.h>

Pc88State pc88;
volatile uint8_t pc88_key[16];
z80_t cpu;
#ifndef ARDUINO
int pc88_line_now;
#endif
static PC88_DRAM int lineCycles = PC88_CYCLES_PER_LINE;
static uint8_t romFF[0x400];

static inline uint8_t *ramPtr(uint32_t a) { return pc88.mem.ram[(a >> 12) & 15] + (a & 0xFFF); }

static inline void mapTouched(unsigned a, unsigned b) {
  uint32_t *h = (uint32_t *)(void *)cpu.code_hi;
  for (unsigned i = a >> 2; i < b >> 2; i++) h[i] = 0;
  if ((unsigned)(cpu.code_at - a) < b - a) cpu.map_changed = 1;
}
static inline void mapCut(unsigned p, bool on) {
  const uint8_t m = (uint8_t)(1u << (p & 7));
  if (on) cpu.cut[p >> 3] |= m; else cpu.cut[p >> 3] &= (uint8_t)~m;
}
static inline void mapRd4(unsigned p, intptr_t v) { intptr_t *t = &cpu.rd[p]; t[0] = v; t[1] = v; t[2] = v; t[3] = v; }
static inline void mapWr4(unsigned p, intptr_t v) { intptr_t *t = &cpu.wr[p]; t[0] = v; t[1] = v; t[2] = v; t[3] = v; }
static inline intptr_t ramMap(unsigned p) { return PC88_MAP_MEM(p, pc88.mem.ram[p >> 2]); }

static PC88_DRAM uint8_t mapLow = 0xFF, mapExt = 0xFF, mapHigh = 0xFF;
static PC88_DRAM int     mapWin = -1;

static inline intptr_t romMap(uint8_t which, unsigned p) { (void)p; return PC88_MAP_MEM(0, which == 1 ? pc88.mem.n80rom : pc88.mem.n88rom); }
static void updateLow() {
  Pc88State &s = pc88;
  const uint8_t low = (s.p31 & 0x02) ? 0 : (s.p31 & 0x04) ? 1 : 2;
  if (low != mapLow) {
    mapLow = low;
    for (unsigned p = 0; p < 24; p += 4) mapRd4(p, low == 0 ? ramMap(p) : romMap(low, p));
    if (low == 1 && !s.mem.n80rom) for (unsigned p = 0; p < 24; p++) cpu.rd[p] = PC88_MAP_MEM(p, romFF);
    mapCut(24, low == 2);
    mapTouched(0, 32);
  }
  const uint8_t ext = low < 2 ? low : (s.p71 & 1) ? 2 : (uint8_t)(4 + (s.p32 & 3));
  if (ext != mapExt) {
    mapExt = ext;
    uint8_t *e = ext >= 4 ? s.mem.n88ext[ext - 4] : nullptr;
    if ((ext == 1 && !s.mem.n80rom) || (ext >= 4 && !e)) for (unsigned p = 24; p < 32; p++) cpu.rd[p] = PC88_MAP_MEM(p, romFF);
    else for (unsigned p = 24; p < 32; p += 4) mapRd4(p, ext == 0 ? ramMap(p) : ext < 4 ? romMap(ext, p) : PC88_MAP_MEM(24, e));
    mapTouched(24, 32);
  }
}

static uint8_t PC88_FAST winRead(uint32_t a) { return *ramPtr((((uint32_t)pc88.p70 << 8) + (a & 0x3FF)) & 0xFFFF); }
static void    PC88_FAST winWrite(uint32_t a, uint32_t v) { *ramPtr((((uint32_t)pc88.p70 << 8) + (a & 0x3FF)) & 0xFFFF) = (uint8_t)v; }
static void PC88_FAST updateWindow() {
  Pc88State &s = pc88;
  const int win = (s.p31 & 0x06) ? 0x180 : s.p70;
  if (win == mapWin) return;
  if ((win ^ mapWin) & 0x100) {
    mapCut(33, win < 0x100);
    mapTouched(32, 48);
  } else {
    cpu.code_hi[32] = 0;
    if (cpu.code_at == 32) cpu.map_changed = 1;
  }
  mapWin = win;
  const uint32_t a = (uint32_t)(win & 0xFF) << 8, e = (a + 0x3FF) & 0xFFFF;
  if (ramPtr(e) == ramPtr(a) + 0x3FF) cpu.rd[32] = cpu.wr[32] = PC88_MAP_MEM(32, ramPtr(a));
  else { cpu.rd[32] = PC88_MAP_FN(winRead); cpu.wr[32] = PC88_MAP_FN(winWrite); }
}

PC88_DRAM uint32_t pc88_gv_bits[0x4000 / 4 / 32];
static PC88_DRAM struct {
  uint32_t *mem;
  uint32_t latch;
  uint32_t k1, k3;
  uint32_t inv;
  uint32_t plane;
} gv;
static inline void gvPut(uint32_t off, uint32_t old, uint32_t w) {
  if (w == old) return;
  gv.mem[off] = w;
  pc88_gv_bits[off >> 7] |= 1u << ((off >> 2) & 31);
}
static uint8_t PC88_FAST gvAluRead(uint32_t a) {
  const uint32_t w = gv.mem[a & 0x3FFF], x = w ^ gv.inv;
  gv.latch = w;
  return (uint8_t)(x & (x >> 8) & (x >> 16));
}
static void PC88_FAST gvAluWrite(uint32_t a, uint32_t v) {
  const uint32_t off = a & 0x3FFF, w = gv.mem[off], d = v * 0x010101u;
  gvPut(off, w, (w | (d & gv.k1)) ^ (d & gv.k3));
}
static void PC88_FAST gvAluWrite1(uint32_t a, uint32_t v) {
  const uint32_t off = a & 0x3FFF;
  gvPut(off, gv.mem[off], gv.latch);
}
static void PC88_FAST gvAluWrite2(uint32_t a, uint32_t v) {
  const uint32_t off = a & 0x3FFF, w = gv.mem[off];
  gvPut(off, w, (w & 0xFFFF00) | ((gv.latch >> 8) & 0xFF));
}
static void PC88_FAST gvAluWrite3(uint32_t a, uint32_t v) {
  const uint32_t off = a & 0x3FFF, w = gv.mem[off];
  gvPut(off, w, (w & 0xFF00FF) | ((gv.latch & 0xFF) << 8));
}
static uint8_t PC88_FAST gvPlaneRead(uint32_t a) { return ((const uint8_t *)&gv.mem[a & 0x3FFF])[gv.plane]; }
static void PC88_FAST gvPlaneWrite(uint32_t a, uint32_t v) {
  const uint32_t off = a & 0x3FFF;
  uint8_t *p = (uint8_t *)&gv.mem[off] + gv.plane;
  if (*p == v) return;
  *p = (uint8_t)v;
  pc88_gv_bits[off >> 7] |= 1u << ((off >> 2) & 31);
}
static void PC88_FAST aluOpChanged() {
  uint32_t k1 = 0, k3 = 0;
  for (int i = 0; i < 3; i++) {
    const uint32_t op = (pc88.p34 >> i) & 0x11, ff = 0xFFu << (8 * i);
    if (!(op & 0x10)) k1 |= ff;
    if (op == 0x00 || op == 0x10) k3 |= ff;
  }
  gv.k1 = k1; gv.k3 = k3;
}

static void PC88_FAST updateHigh() {
  Pc88State &s = pc88;
  uint8_t m;
  if (s.p32 & 0x40) {
    s.vramSel = 3;
    m = (s.p35 & 0x80) ? (uint8_t)(8 + ((s.p35 >> 4) & 3)) : 3;
  } else m = (uint8_t)s.vramSel;
  if (m == 3 && s.highSpeed && !(s.p32 & 0x10)) m = 4;
  if (m == mapHigh) return;
  mapHigh = m;
  if (m == 3 || m == 4) {
    for (unsigned p = 48; p < 64; p += 4) {
      const intptr_t v = m == 4 && p == 60 ? PC88_MAP_MEM(60, s.mem.tvram) : ramMap(p);
      mapRd4(p, v); mapWr4(p, v);
    }
  } else {
    intptr_t r, w;
    if (m < 3) { gv.plane = m; r = PC88_MAP_FN(gvPlaneRead); w = PC88_MAP_FN(gvPlaneWrite); }
    else {
      r = PC88_MAP_FN(gvAluRead);
      w = m == 8 ? PC88_MAP_FN(gvAluWrite) : m == 9 ? PC88_MAP_FN(gvAluWrite1) : m == 10 ? PC88_MAP_FN(gvAluWrite2) : PC88_MAP_FN(gvAluWrite3);
    }
    for (unsigned p = 48; p < 64; p += 4) { mapRd4(p, r); mapWr4(p, w); }
  }
  mapTouched(48, 64);
}

static void mapInit() {
  mapLow = mapExt = mapHigh = 0xFF; mapWin = 0x200;
  mapCut(32, true); mapCut(33, true); mapCut(48, true);
  for (unsigned p = 0; p < 48; p += 4) { mapWr4(p, ramMap(p)); if (p >= 32) mapRd4(p, ramMap(p)); }
  updateLow(); updateWindow(); updateHigh();
  mapTouched(0, 64);
}

static inline bool levelEnabled(int l) {
  switch (l) {
    case 0: return (pc88.irqMaskE6 & 4) != 0;
    case 1: return (pc88.irqMaskE6 & 2) != 0;
    case 2: return (pc88.irqMaskE6 & 1) != 0;
    case 4: return !(pc88.p32 & 0x80);
    default: return false;
  }
}
static inline void request(int l) { if (levelEnabled(l)) pc88.irqReq |= (uint8_t)(1 << l); }

static inline uint8_t opnFlags(const Pc88State &s) {
  return (uint8_t)(((s.opnTimer.status & 3) | s.opnStatus) & s.opnStMask);
}
static inline bool opnIrq(const Pc88State &s) {
#if PC88_OPNA
  return (opnFlags(s) & s.opnReg29 & 0x1F) != 0;
#else
  return ym2203TimerIrq(s.opnTimer);
#endif
}
static void opnIrqUpdate(Pc88State &s) {
  if (opnIrq(s)) request(4); else s.irqReq &= (uint8_t)~0x10;
}

#if PC88_OPNA
static void opnSetStatus(Pc88State &s, uint8_t bits) {
  if (!(s.opnStatus & bits)) { s.opnStatus |= (uint8_t)(bits & s.opnStMask); opnIrqUpdate(s); }
}
static void adpcmStepAddr(Pc88State &s, bool write) {
  auto &a = s.adpcm;
  a.memaddr += 1u << a.gran;
  if (a.memaddr == a.stop) { opnSetStatus(s, 0x04); s.opnStatusNext = 0x04; a.memaddr &= 0x3FFFFF; }
  if (a.memaddr == a.limit) a.memaddr = 0;
  if (write || a.memaddr < a.stop) opnSetStatus(s, 0x08);
}
static uint8_t adpcmReadRam(Pc88State &s) {
  auto &a = s.adpcm;
  uint8_t v = s.mem.adpcmRam ? s.mem.adpcmRam[(a.memaddr >> a.gran) & (PC88_ADPCM_RAM_SIZE - 1)] : 0xFF;
  adpcmStepAddr(s, false);
  return v;
}
static int64_t adpcmLength(const Pc88State &s) {
  const auto &a = s.adpcm;
  uint32_t span = a.stop > a.start ? a.stop - a.start : (a.limit - a.start) + a.stop;
  return (int64_t)((span >> a.gran) * 2) * 72 * 65536;
}
static void adpcmWrite(Pc88State &s, uint8_t r, uint8_t v) {
  auto &a = s.adpcm;
  a.reg[r & 15] = v;
  switch (r) {
    case 0x00:
      if ((v & 0x80) && !a.play) {
        a.play = true;
        a.memaddr = a.start;
        a.remain = adpcmLength(s);
      }
      if (v & 1) a.play = false;
      a.ctl1 = v;
      break;
    case 0x01: a.ctl2 = v; a.gran = (v & 2) ? 1 : 4; break;
    case 0x02: case 0x03: a.start = (uint32_t)(a.reg[3] * 256 + a.reg[2]) << 6; a.memaddr = a.start; break;
    case 0x04: case 0x05: a.stop = (uint32_t)(a.reg[5] * 256 + a.reg[4] + 1) << 6; break;
    case 0x08:
      if ((a.ctl1 & 0x60) == 0x60) {
        if (s.mem.adpcmRam) s.mem.adpcmRam[(a.memaddr >> a.gran) & (PC88_ADPCM_RAM_SIZE - 1)] = v;
        adpcmStepAddr(s, true);
      }
      break;
    case 0x09: case 0x0A: { uint16_t d = (uint16_t)(a.reg[10] * 256 + a.reg[9]); a.deltaN = d < 256 ? 256 : d; break; }
    case 0x0C: case 0x0D: a.limit = (uint32_t)(a.reg[13] * 256 + a.reg[12] + 1) << 6; break;
    case 0x10:
      if (v & 0x80) s.opnStatus = 0;
      else s.opnStMask = (uint8_t)~(v & 0x1F);
      opnIrqUpdate(s);
      break;
    default: break;
  }
}
static void __attribute__((noinline)) adpcmLine(Pc88State &s) {
  auto &a = s.adpcm;
  a.remain -= (int64_t)a.deltaN * PC88_CYCLES_PER_LINE;
  if (a.remain > 0) return;
  if (a.ctl1 & 0x10) { a.remain += adpcmLength(s); if (a.remain <= 0) a.remain = 1; a.memaddr = a.start; }
  else { a.play = false; a.memaddr = a.stop & 0x3FFFFF; if (a.memaddr == a.limit) a.memaddr = 0; }
  opnSetStatus(s, 0x04);
}
static void opnaReset(Pc88State &s) {
  s.opnAddrHi = 0;
  s.opnReg29 = 0x1F;
  s.opnStMask = (uint8_t)~0x1C;
  s.opnStatus = s.opnStatusNext = 0;
  memset(&s.adpcm, 0, sizeof(s.adpcm));
  for (int r = 0; r <= 0x10; r++) if (r != 0x07 && r != 0x0E && r != 0x0F) adpcmWrite(s, (uint8_t)r, 0);
  s.opnStMask = (uint8_t)~0x1C;
  s.opnStatus = 0;
}
#endif

int PC88_FAST pc88IrqTake(void) {
  Pc88State &s = pc88;
  const uint32_t r = s.irqReq & ((1u << s.levelLimit) - 1);
  if (!r || !s.canInt) return -1;
  int l = 0;
  while (!((r >> l) & 1)) l++;
  s.irqReq &= (uint8_t)~(1 << l);
  s.canInt = false;
  return l * 2;
}

static struct { uint8_t cmd, din, mode; uint64_t sr; bool cdo, stb, clk; } cal;
static struct { int year, mon, day, wday, hour, min, sec; } now = { 2026, 10, 9, 5, 12, 0, 0 };
static uint32_t calFrames;
static PC88_DRAM uint8_t in40;
static void in40Update() {
  const Pc88State &s = pc88;
  in40 = (uint8_t)(0xC0 | (s.vrtc ? 0x20 : 0) | (cal.cdo ? 0x10 : 0) | (s.cfg.diskBoot && s.mem.diskrom ? 0 : 0x08) | 0x04);
}
static inline uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static inline int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static void calTick() {
  static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
  if (++calFrames * 1000u < 55416u) return;
  calFrames = 0;
  if (++now.sec < 60) return;
  now.sec = 0;
  if (++now.min < 60) return;
  now.min = 0;
  if (++now.hour < 24) return;
  now.hour = 0;
  now.wday = (now.wday + 1) % 7;
  int md = mdays[now.mon - 1] + (now.mon == 2 && (now.year % 4) == 0);
  if (++now.day <= md) return;
  now.day = 1;
  if (++now.mon <= 12) return;
  now.mon = 1;
  now.year++;
}
static void calStrobe() {
  cal.mode = cal.cmd;
  switch (cal.cmd) {
    case 2:
      now.sec = unbcd((uint8_t)cal.sr); now.min = unbcd((uint8_t)(cal.sr >> 8)); now.hour = unbcd((uint8_t)(cal.sr >> 16));
      now.day = unbcd((uint8_t)(cal.sr >> 24)); now.wday = (int)((cal.sr >> 32) & 15); now.mon = (int)((cal.sr >> 36) & 15);
      if (now.mon < 1 || now.mon > 12) now.mon = 1;
      break;
    case 3:
      cal.sr = (uint64_t)bcd(now.sec) | ((uint64_t)bcd(now.min) << 8) | ((uint64_t)bcd(now.hour) << 16) |
               ((uint64_t)bcd(now.day) << 24) | ((uint64_t)(now.wday & 15) << 32) | ((uint64_t)(now.mon & 15) << 36);
      cal.cdo = cal.sr & 1;
      break;
    default: break;
  }
}
static void calClock() {
  if (cal.mode != 1) return;
  cal.sr = (cal.sr >> 1) | ((uint64_t)(cal.din & 1) << 39);
  cal.cdo = cal.sr & 1;
}

static uint8_t __attribute__((noinline)) inOther(uint8_t p) {
  Pc88State &s = pc88;
  switch (p) {
    case 0x20: case 0x22: case 0x24: case 0x26: case 0x28: case 0x2A: case 0x2C: case 0x2E: return 0x00;
    case 0x21: case 0x23: case 0x25: case 0x27: case 0x29: case 0x2B: case 0x2D: case 0x2F: return 0x85;
    case 0x30: return s.dip30;
    case 0x31: return s.dip31;
    case 0x32: return s.p32;
#if PC88_OPNA
    case 0x44: return (uint8_t)(opnFlags(s) & 3);
#else
    case 0x44: return (uint8_t)(s.opnTimer.status & 3);
#endif
    case 0x45:
#if PC88_OPNA
      if (s.opnAddr == 0xFF) return 0x01;
#endif
      return s.opnAddr < 14 ? s.ssgShadow[s.opnAddr] : s.opnAddr < 0x10 ? pc88SsgRead(s.opnAddr) : 0x00;
#if PC88_OPNA
    case 0x46: {
      uint8_t r = (uint8_t)((((s.opnTimer.status & 3) | s.opnStatus | 0x08) & s.opnStMask) | (s.adpcm.play ? 0x20 : 0));
      if (s.opnStatusNext) { s.opnStatus |= (uint8_t)(s.opnStatusNext & s.opnStMask); s.opnStatusNext = 0; opnIrqUpdate(s); }
      return r;
    }
    case 0x47:
      if (s.opnAddrHi == 0x08) {
        uint8_t r = s.adpcm.rdBuf[0];
        s.adpcm.rdBuf[0] = s.adpcm.rdBuf[1];
        if ((s.adpcm.ctl1 & 0x60) == 0x20) s.adpcm.rdBuf[1] = adpcmReadRam(s);
        return r;
      }
      return 0x00;
#endif
    case 0x50: case 0x51: return pc88CrtcRead(p);
    case 0x5C: return (uint8_t)(0xF8 | (s.vramSel < 3 ? 1 << s.vramSel : 0));
    case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67: case 0x68:
      return pc88DmacRead(p);
    case 0x6E: return s.cfg.cpu8MHz ? 0x7F : 0xFF;
    case 0x70: return s.p70;
    case 0x71: return s.p71;
    case 0xE8: return s.mem.kanji1 ? s.mem.kanji1[(uint32_t)s.kanjiAddr * 2 + 1] : 0xFF;
    case 0xE9: return s.mem.kanji1 ? s.mem.kanji1[(uint32_t)s.kanjiAddr * 2] : 0xFF;
    case 0xEC: return s.mem.kanji2 ? s.mem.kanji2[(uint32_t)s.kanjiAddr * 2 + 1] : 0xFF;
    case 0xED: return s.mem.kanji2 ? s.mem.kanji2[(uint32_t)s.kanjiAddr * 2] : 0xFF;
    default: return 0xFF;
  }
}
uint8_t PC88_FAST pc88In(struct z80 *z, uint16_t port) {
  const uint32_t p = port & 0xFF;
  if (p >= 0xFC) return pc88PioRead((int)p);
  if (p < 0x10) return p < 0x0C ? pc88_key[p] : 0xFF;
  if (p == 0x40) return in40;
  return inOther((uint8_t)p);
}

static void __attribute__((noinline)) outOther(uint8_t p, uint8_t v) {
  Pc88State &s = pc88;
  switch (p) {
    case 0x10: cal.cmd = v & 7; cal.din = (v >> 3) & 1; break;
    case 0x30: s.p30 = v; pc88_vid_flags |= PC88_VID_SET; break;
    case 0x31: s.p31 = v; pc88_vid_flags |= PC88_VID_SET; updateLow(); updateWindow(); break;
    case 0x32: {
      uint8_t old = s.p32;
      s.p32 = v;
      if ((old ^ v) & 0x20) s.palDirty = true;
      if ((old & 0x80) && !(v & 0x80) && opnIrq(s)) request(4);
      updateLow(); updateHigh();
      break;
    }
    case 0x40: case 0x41: case 0x42: case 0x43: {
      uint8_t old = s.p40;
      s.p40 = v;
      if ((v & 0x02) && !(old & 0x02)) calStrobe();
      if ((v & 0x04) && !(old & 0x04)) calClock();
      in40Update();
      if ((old ^ v) & 0xA0) pc88Speaker(v);
      break;
    }
    case 0x44:
      s.opnAddr = v;
      if (v >= 0x2D && v <= 0x2F) { ym2203TimerWrite(s.opnTimer, v, 0); pc88OpnWrite(v, 0); }
      break;
    case 0x45:
      if (s.opnAddr < 0x10) s.ssgShadow[s.opnAddr] = v;
      ym2203TimerWrite(s.opnTimer, s.opnAddr, v);
      if (s.opnAddr == 0x27 && !opnIrq(s)) s.irqReq &= (uint8_t)~0x10;
#if PC88_OPNA
      if (s.opnAddr == 0x29) { s.opnReg29 = v; opnIrqUpdate(s); }
#else
      if (s.opnAddr == 0x22 || s.opnAddr == 0x29 || (s.opnAddr >= 0x10 && s.opnAddr <= 0x1F) ||
          (s.opnAddr >= 0xB4 && s.opnAddr <= 0xB6)) break;
#endif
      pc88OpnWrite(s.opnAddr, v);
      break;
#if PC88_OPNA
    case 0x46: s.opnAddrHi = v; break;
    case 0x47:
      if (s.opnAddrHi <= 0x10) adpcmWrite(s, s.opnAddrHi, v);
      if (s.opnAddrHi != 0x08) pc88OpnWrite((uint16_t)(0x100 | s.opnAddrHi), v);
      break;
#endif
    case 0x50: case 0x51: pc88CrtcWrite(p, v); break;
    case 0x52: s.p52 = v; s.bg[0] = (v & 0x10) ? 7 : 0; s.bg[1] = (v & 0x40) ? 7 : 0; s.bg[2] = (v & 0x20) ? 7 : 0; s.palDirty = true; break;
    case 0x53: s.p53 = v; pc88_vid_flags |= PC88_VID_SET; break;
    case 0x54: case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x5A: case 0x5B: {
      int n = p - 0x54;
      if (!(s.p32 & 0x20)) {
        s.pal[n][0] = (v & 1) ? 7 : 0; s.pal[n][1] = (v & 2) ? 7 : 0; s.pal[n][2] = (v & 4) ? 7 : 0;
      } else if (n == 0 && (v & 0x80)) {
        if (v & 0x40) s.bg[2] = v & 7; else { s.bg[0] = v & 7; s.bg[1] = (v >> 3) & 7; }
      } else {
        if (v & 0x40) s.pal[n][2] = v & 7; else { s.pal[n][0] = v & 7; s.pal[n][1] = (v >> 3) & 7; }
      }
      s.palDirty = true;
      break;
    }
    case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67: case 0x68:
      pc88DmacWrite(p, v);
      break;
    case 0x71: s.p71 = v; updateLow(); break;
    case 0xE4: s.levelLimit = (v & 8) ? 8 : (v & 7); s.canInt = true; break;
    case 0xE6:
      s.irqMaskE6 = v & 7;
      for (int l = 0; l < 3; l++) if (!levelEnabled(l)) s.irqReq &= (uint8_t)~(1 << l);
      break;
    case 0xE8: case 0xEC: s.kanjiAddr = (uint16_t)((s.kanjiAddr & 0xFF00) | v); break;
    case 0xE9: case 0xED: s.kanjiAddr = (uint16_t)((s.kanjiAddr & 0x00FF) | (v << 8)); break;
    default: break;
  }
}
void PC88_FAST pc88Out(struct z80 *z, uint16_t port, uint8_t v) {
  Pc88State &s = pc88;
  const uint32_t p = port & 0xFF;
  if (p >= 0xFC) { pc88PioWrite((int)p, v); return; }
  if (p - 0x5C < 4) { s.vramSel = (int)(p & 3); updateHigh(); return; }
  if (p == 0x34) { s.p34 = v; aluOpChanged(); return; }
  if (p == 0x35) {
    s.p35 = v;
    gv.inv = ((v & 1) ? 0 : 0x0000FFu) | ((v & 2) ? 0 : 0x00FF00u) | ((v & 4) ? 0 : 0xFF0000u);
    if (v & 0x80) s.vramSel = 3;
    updateHigh();
    return;
  }
  if (p == 0x70 || p == 0x78) { s.p70 = p == 0x70 ? v : (uint8_t)(s.p70 + 1); updateWindow(); return; }
  outOther((uint8_t)p, v);
}

int PC88_FAST pc88LineCycle() {
  int c = lineCycles - cpu.icount;
  if (lineCycles != PC88_CYCLES_PER_LINE) c = c * PC88_CYCLES_PER_LINE / lineCycles;
  return c < 0 ? 0 : c >= PC88_CYCLES_PER_LINE ? PC88_CYCLES_PER_LINE - 1 : c;
}

static void __attribute__((noinline)) displayEnd() {
  Pc88State &s = pc88;
  s.vrtc = true;
  request(1);
  s.frame++;
  calTick();
  in40Update();
}
static void __attribute__((noinline)) displayStart() {
  pc88.vrtc = false;
  in40Update();
  pc88VideoFrameStart();
}

static inline void opnTimerLine(Ym2203Timer &t) {
  if (!(t.ctrl & 3)) return;
  const uint32_t step = (uint32_t)((uint64_t)1290 * PC88_CPU_CLOCK / 16000000u), rest = (uint32_t)((uint64_t)1290 * PC88_CPU_CLOCK % 16000000u);
  uint32_t f = t.frac + rest;
  int32_t clocks = (int32_t)step;
  if (f >= 16000000u) { f -= 16000000u; clocks++; }
  t.frac = f;
  if (t.ctrl & 1) { t.cntA -= clocks; if (t.cntA <= 0) ym2203TimerOver(t, 1); }
  if (t.ctrl & 2) { t.cntB -= clocks; if (t.cntB <= 0) ym2203TimerOver(t, 2); }
}

void PC88_FAST pc88RunFrame(volatile uint32_t *sndClock, volatile bool *shown) {
  Pc88State &s = pc88;
  for (int line = 0; line < PC88_LINES_PER_FRAME; line++) {
#ifndef ARDUINO
    pc88_line_now = line;
#endif
    z80core_run(&cpu, lineCycles);
    if (line == 0) displayStart();
    if (line < PC88_DISPLAY_LINES) pc88RenderLine(line);
    if (line == s.dispLines) displayEnd();
    s.rtcAcc += PC88_CYCLES_PER_LINE;
    if (s.rtcAcc >= 6656) { s.rtcAcc -= 6656; request(2); }
    opnTimerLine(s.opnTimer);
#if PC88_OPNA
    if (s.adpcm.play) adpcmLine(s);
#endif
    if (opnIrq(s)) request(4);
    pc88DiskLine();
    *sndClock += PC88_CYCLES_PER_LINE;
    if (line == PC88_DISPLAY_LINES) *shown = true;
    if (cpu.iff1) { const int v = pc88IrqTake(); if (v >= 0) z80core_int(&cpu, (uint8_t)v); }
  }
}

void pc88Init(const Pc88Memory &mem, const Pc88Config &cfg) {
  pc88.mem = mem;
  pc88.cfg = cfg;
  memset(romFF, 0xFF, sizeof(romFF));
  z80core_init(&cpu);
  cpu.in = pc88In;
  cpu.out = pc88Out;
  cpu.ei_irq = 1;
  lineCycles = cfg.cpu8MHz ? PC88_CYCLES_8MHZ : PC88_CYCLES_PER_LINE;
  for (uint32_t a = 0; a < 0x10000; a++) *ramPtr(a) = (a & 0x40) ? 0xFF : 0x00;
  *ramPtr(0xFFFF) = 0x00;
  *ramPtr(0xFF33) = 0x00;
  memset(mem.gvram, 0, 0x4000 * 4);
  gv.mem = mem.gvram;
  memset(mem.tvram, 0, 0x1000);
  pc88DiskInit();
  pc88Reset();
}

void pc88Reset() {
  Pc88State &s = pc88;
  const Pc88Config &c = s.cfg;
  s.dip30 = (uint8_t)(0xD2 | (c.mode == PC88_N ? 0 : 1) | (c.cols40 ? 0x04 : 0) | (c.rows20 ? 0x08 : 0));
  s.dip31 = (uint8_t)(0x39 | (c.mode == PC88_V2 || c.mode == PC88_V1H ? 0x40 : 0) | (c.mode == PC88_V2 ? 0 : 0x80));
  s.highSpeed = (s.dip31 & 0x40) != 0;
  s.p30 = 0; s.p31 = 0x31; s.p32 = 0x80; s.p34 = s.p35 = 0; s.p40 = 0; s.p52 = 0; s.p53 = 0;
  s.p70 = 0x80; s.p71 = 0xFF;
  s.vramSel = 3;
  for (int i = 0; i < 8; i++) { s.pal[i][0] = (i & 1) ? 7 : 0; s.pal[i][1] = (i & 2) ? 7 : 0; s.pal[i][2] = (i & 4) ? 7 : 0; }
  s.bg[0] = s.bg[1] = s.bg[2] = 0;
  s.palDirty = true;
  s.irqReq = 0; s.irqMaskE6 = 0; s.levelLimit = 0; s.canInt = true;
  s.rtcAcc = 0;
  s.vrtc = false;
  s.dispLines = PC88_DISPLAY_LINES;
  s.opnAddr = 0;
  memset(s.ssgShadow, 0, sizeof(s.ssgShadow));
  ym2203TimerReset(s.opnTimer, PC88_CPU_CLOCK);
  pc88OpnWrite(0x2D, 0);
#if PC88_OPNA
  opnaReset(s);
  pc88OpnWrite(0x29, 0x1F);
  pc88OpnWrite(0x22, 0x00);
  for (int c = 0; c < 3; c++) { pc88OpnWrite((uint16_t)(0xB4 + c), 0xC0); pc88OpnWrite((uint16_t)(0x1B4 + c), 0xC0); }
  pc88OpnWrite(0x101, 0x00);
  pc88OpnWrite(0x100, 0x01);
  for (int r = 0; r <= 0x0D; r++) if (r != 0x01 && r != 0x07 && r != 0x08) pc88OpnWrite((uint16_t)(0x100 + r), 0x00);
  pc88OpnWrite(0x10, 0xBF);
  pc88OpnWrite(0x11, 0x00);
  for (int i = 0; i < 6; i++) pc88OpnWrite((uint16_t)(0x18 + i), 0x00);
#endif
  memset(&cal, 0, sizeof(cal));
  for (int i = 0; i < 16; i++) pc88_key[i] = 0xFF;
  aluOpChanged();
  gv.inv = 0xFFFFFF;
  mapInit();
  in40Update();
  pc88VideoReset();
  pc88DiskReset();
}
