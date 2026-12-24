// ============================================================================
//  PC-8801mkIISR のディスクユニット(PC-80S31 相当): サブ Z80 + 8255 + μPD765A
//   ・サブ Z80: 4MHz。0000h〜1FFFh に DISK.ROM(8KB。2KB の ROM なら残りは FFh)、2000h〜3FFFh は FFh、
//     4000h〜7FFFh に RAM 16KB
//     (8000h〜FFFFh は 0000h〜7FFFh と同じ)。I/O は F8h(読むと TC / 書くとモーター)、
//     FAh = FDC の状態、FBh = FDC のデータ、FCh〜FFh = サブ側の 8255。
//   ・8255 のたすき掛け: 本体 PB → サブ PA、サブ PB → 本体 PA、
//     本体 PC 上位4bit → サブ PC 下位4bit、サブ PC 上位4bit → 本体 PC 下位4bit。
//   ・同期: 本体が 8255(FCh〜FFh)を読み書きするときは、その前にサブを本体の今の時刻
//     (行の中のクロック位置)まで進める。行の終わりでもサブを行の終わりまで進める。
//     サブが本体より先に進むことはない(最後の1バイトを出してすぐ 8255 を初期化する
//     Thexder のローダーなどで、本体が合図を取りこぼさない)。
//     サブがポート C を何度読んでも何も変わらない(本体からの指示待ち)ときは、
//     本体が 8255 に書くまで止めておく(処理の節約)。ただし本体も 8255 を読み続けている
//     (お互いに相手を待っている)ときは止めない: サブの待ちには時間切れで抜けるものがある。
//   ・FDC の割込みは NOP(データバス 00h)として受ける: HALT を抜けて割込み禁止にするだけ。
//   ・2026-12-23: サブの Z80 も本体と同じ z80core のループ(IRAM)で動かす(前は z80core をもう 1 つ、フラッシュに
//     作っていた)。64 クロックごとに FDC の割込みを見る区切りも、ループの中で行う(z80core_config.h)。
// ============================================================================
#ifdef ARDUINO
#pragma GCC optimize("O3")
#endif
#include "pc88_internal.h"
#include "z80core.h"
#include <stdio.h>
#include <string.h>

static z80_t   sub;
static PC88_DRAM bool present;
static uint8_t *romImg;
static uint8_t romFF[0x400];
static uint8_t sink[0x400];

struct Pio { uint8_t a, b, c; uint8_t inA, inB, inC; };
static PC88_DRAM Pio     pm, ps;
static PC88_DRAM int     subCycles;
static PC88_DRAM bool    subSleep;
static PC88_DRAM int     samePolls;
static PC88_DRAM uint8_t lastSubPCIn;
static PC88_DRAM int     mainPolls;
#define MAIN_POLL_WAKE 4

static void subMap() {
  for (unsigned p = 0; p < 64; p++) {
    const unsigned q = p & 31;
    if (q < 16) {
      sub.rd[p] = PC88_MAP_MEM(p, q < 8 ? romImg + (q << 10) : romFF);
      sub.wr[p] = PC88_MAP_MEM(p, sink);
    } else sub.rd[p] = sub.wr[p] = PC88_MAP_MEM(p, pc88.mem.subram + ((q - 16) << 10));
  }
}

static inline uint8_t rot4(uint8_t v) { return (uint8_t)((v << 4) | (v >> 4)); }
static inline uint8_t pioReadA(const Pio &me, const Pio &o) { return (uint8_t)((o.b & me.inA) | (me.a & ~me.inA)); }
static inline uint8_t pioReadB(const Pio &me, const Pio &o) { return (uint8_t)((o.a & me.inB) | (me.b & ~me.inB)); }
static inline uint8_t pioReadC(const Pio &me, const Pio &o) { return (uint8_t)((rot4(o.c) & me.inC) | (me.c & ~me.inC)); }
static void PC88_FAST pioControl(Pio &p, uint8_t v) {
  if (v & 0x80) {
    p.inA = (v & 0x10) ? 0xFF : 0x00;
    p.inB = (v & 0x02) ? 0xFF : 0x00;
    p.inC = (uint8_t)(((v & 0x08) ? 0xF0 : 0x00) | ((v & 0x01) ? 0x0F : 0x00));
    p.a = p.b = p.c = 0;
  } else {
    int bit = (v >> 1) & 7;
    if (v & 1) p.c |= (uint8_t)(1 << bit); else p.c &= (uint8_t)~(1 << bit);
  }
}

static uint8_t PC88_FAST subIn(struct z80 *z, uint16_t port) {
  switch (port & 0xFF) {
    case 0xFE: {
      const uint8_t v = pioReadC(ps, pm);
      if (v == lastSubPCIn) samePolls++; else { samePolls = 0; lastSubPCIn = v; }
      return v;
    }
    case 0xFA: return upd765ReadStatus();
    case 0xFB: return upd765ReadData();
    case 0xFC: return pioReadA(ps, pm);
    case 0xFD: return pioReadB(ps, pm);
    case 0xF8: upd765TC(); return 0xFF;
    default: return 0xFF;
  }
}
static void PC88_FAST subOut(struct z80 *z, uint16_t port, uint8_t v) {
  switch (port & 0xFF) {
    case 0xFF: pioControl(ps, v); break;
    case 0xFD: ps.b = v; break;
    case 0xFB: upd765WriteData(v); break;
    case 0xFC: ps.a = v; break;
    case 0xFE: ps.c = v; break;
    default: break;
  }
}

void pc88SubIrq(struct z80 *z) { z80core_int(z, z->im == 1 ? 0xFF : 0x00); }

static inline void syncSub(int target) {
  if (subCycles < target) subCycles = target - z80core_run(&sub, target - subCycles);
}

uint8_t PC88_FAST pc88PioRead(int port) {
  if (!present) return 0xFF;
  switch (port) {
    case 0xFC: case 0xFD: case 0xFE: {
      if (subSleep) { if (++mainPolls > MAIN_POLL_WAKE) { subSleep = false; subCycles = pc88LineCycle(); } }
      else { mainPolls++; syncSub(pc88LineCycle()); }
      return port == 0xFE ? pioReadC(pm, ps) : port == 0xFC ? pioReadA(pm, ps) : pioReadB(pm, ps);
    }
    default: return 0xFF;
  }
}

void PC88_FAST pc88PioWrite(int port, uint8_t v) {
  if (!present) return;
  if (subSleep) { subSleep = false; subCycles = pc88LineCycle(); }
  else syncSub(pc88LineCycle());
  switch (port) {
    case 0xFC: pm.a = v; break;
    case 0xFD: pm.b = v; break;
    case 0xFE: pm.c = v; break;
    case 0xFF: pioControl(pm, v); break;
    default: return;
  }
  samePolls = 0;
  mainPolls = 0;
}

void PC88_FAST pc88DiskLine() {
  if (!present) return;
  if (pc88_fdc_busy) upd765Tick(80);
  if (subSleep) { subCycles = 0; mainPolls = 0; return; }
  syncSub(PC88_CYCLES_PER_LINE);
  subCycles -= PC88_CYCLES_PER_LINE;
  if (samePolls > 64 && mainPolls <= MAIN_POLL_WAKE && !pc88_fdc_irq && (upd765ReadStatus() & 0xF0) == 0x80) subSleep = true;
  mainPolls = 0;
}

void pc88DiskInit() {
  present = pc88.mem.diskrom != nullptr;
  if (present) {
    romImg = pc88.mem.diskImg ? pc88.mem.diskImg : pc88.mem.diskrom;
    if (romImg != pc88.mem.diskrom) memcpy(romImg, pc88.mem.diskrom, 0x2000);
    memset(romFF, 0xFF, sizeof(romFF));
  }
  upd765Init(pc88.mem.drives, pc88.mem.numDrives);
}

void pc88DiskReset() {
  if (!present) return;
  z80core_init(&sub);
  subMap();
  sub.in = subIn;
  sub.out = subOut;
  sub.slice = 64;
  pioControl(pm, 0x9B);
  pioControl(ps, 0x9B);
  subCycles = 0; subSleep = false; samePolls = 0; lastSubPCIn = 0; mainPolls = 0;
  upd765Reset();
}
