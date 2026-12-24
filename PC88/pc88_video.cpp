// ============================================================================
//  PC-8801mkIISR 表示: μPD3301(CRTC)+ μPD8257(DMAC)のテキストと GVRAM の合成
//  出力は 640×200(1 行 = 2 ラスタ)。テキストは各文字行の先頭で DMA ch2 から 1 行分読む。
//
//  2026-12-23 変わったところだけ描く: 前は 1 行(640 ドット)単位で、変わっていれば行全体を作り直していた。
//  いまは横 32 ドット(4 桁)を 1 つの単位(以下「組」。1 行 = 20 組)にして、次のどれかに当たる組だけを描く。
//   ・GVRAM の中身が変わった(pc88_gv_bits。同じ値を書いただけなら印は付かない)
//   ・テキストの文字・色・装飾が変わった(文字行ごとに版の番号 ver を持ち、前の版との違いを組ごとのビットで覚える)
//   ・色の変わったパレットを使っている
//  画面の設定(ポート 30h / 31h / 53h、CRTC、カーソル)が変わった行は全部の組を描く。
//  VGA の行には、グラフィックとテキストを重ね終わった値を 1 語につき 1 回だけ書く(2 回に分けて書くと、その間に
//  VGA がその行を読んだときに、テキスト(黒のマスクなど)の無い行が 1 フレームだけ見える。Ys2 のオープニングの横筋)。
// ============================================================================
#ifdef ARDUINO
#pragma GCC optimize("O3")
#endif
#include "pc88_internal.h"
#include <string.h>

static uint8_t palNative[8];
static PC88_DRAM uint32_t textW[8];
static uint8_t bgNative;
static uint8_t blackNative;
static PC88_DRAM uint16_t pairW[64];

static PC88_DRAM uint32_t shownSet[PC88_SCREEN_H];
static PC88_DRAM uint32_t shownText[PC88_SCREEN_H];
static PC88_DRAM uint8_t  shownUse[PC88_SCREEN_H];
static PC88_DRAM uint32_t palChanged;
#ifndef ARDUINO
uint32_t pc88LinesDrawn;
uint32_t pc88GroupsDrawn;
#endif

enum { CELL_SEMI = 0x0800, CELL_OVER = 0x1000, CELL_UNDER = 0x2000, CELL_REV = 0x4000, CELL_BLINK = 0x8000 };
struct TextRow {
  uint32_t ver, prev;
  uint32_t chgAny, chgVis;
  uint32_t vis;
  uint32_t blink;
  uint8_t  raw[120];
  uint16_t cell[80];
  uint8_t  h, attrNum, attrMode, phase;
  uint8_t  inColor, inDeco, outColor, outDeco;
};
static const int TEXT_ROWS = 26;
static PC88_DRAM TextRow textRow[TEXT_ROWS];
static uint32_t verCount;
static uint8_t  glyphBlank[256];
static int      curRow;
static bool     textOn;
static uint16_t dmaPtr;
static int      dmaLeft;

enum { MODE_COLOR, MODE_OTHER, MODE_BLACK };
static PC88_DRAM struct {
  uint32_t set;
  uint32_t ver;
  uint32_t gmask;
  int      next;
  int      top;
  int      lim;
  const TextRow *row;
  const uint16_t *cell;
  uint8_t  mode;
  bool     always;
  bool     anyCell;
  bool     blinkOn;
} cur;
PC88_DRAM uint8_t pc88_vid_flags = PC88_VID_ALL;
#define CUR_ON    0x100
#define CUR_BLOCK 0x080

static struct { uint32_t k0, k1; uint16_t id; } setTab[4];
static uint16_t setCount, setNext;
static uint32_t settingId(uint32_t k0, uint32_t k1) {
  for (int i = 0; i < 4; i++) if (setTab[i].id && setTab[i].k0 == k0 && setTab[i].k1 == k1) return setTab[i].id;
  if (setCount == 0xFFFF) {
    memset(setTab, 0, sizeof(setTab));
    memset(shownSet, 0, sizeof(shownSet));
    setCount = 0;
  }
  setTab[setNext].k0 = k0; setTab[setNext].k1 = k1; setTab[setNext].id = ++setCount;
  setNext = (setNext + 1) & 3;
  return setCount;
}

static void paletteChanged() {
  Pc88State &s = pc88;
  for (int i = 0; i < 8; i++) {
    const uint8_t p = pc88NativeColor(s.pal[i][1], s.pal[i][2], s.pal[i][0]);
    if (p != palNative[i]) palChanged |= 1u << i;
    palNative[i] = p;
    textW[i] = pc88NativeColor((i & 2) ? 7 : 0, (i & 4) ? 7 : 0, (i & 1) ? 7 : 0) * 0x01010101u;
  }
  if (palChanged) for (int i = 0; i < 64; i++) pairW[i] = (uint16_t)(palNative[i & 7] | (palNative[i >> 3] << 8));
  const uint8_t bgn = pc88NativeColor(s.bg[1], s.bg[2], s.bg[0]);
  if (bgn != bgNative) pc88_vid_flags |= PC88_VID_ALL;
  bgNative = bgn;
  blackNative = pc88NativeColor(0, 0, 0);
  s.palDirty = false;
}

enum { CMD_NONE = 0xFF, CMD_RESET = 0, CMD_CURSOR = 4 };
static uint8_t  carryColor = 0xE8, carryDeco = 0;

static void crtcApplyParams() {
  Pc88Crtc &c = pc88.crtc;
  c.h = (c.param[0] & 0x7F) + 2; if (c.h > 80) c.h = 80;
  c.blink = c.param[1] >> 6;
  c.l = (c.param[1] & 0x3F) + 1;
  c.skipLine = (c.param[2] & 0x80) != 0;
  c.cursorMode = (c.param[2] >> 5) & 3;
  c.r = (c.param[2] & 0x1F) + 1;
  c.v = (c.param[3] >> 5) + 1;
  c.z = (c.param[3] & 0x1F) + 2;
  c.attrMode = c.param[4] >> 5;
  c.attrNum = (c.attrMode == 1) ? 0 : (c.param[4] & 0x1F) + 1;
  if (c.attrNum > 20) c.attrNum = 20;
}

uint8_t pc88CrtcRead(int port) {
  Pc88Crtc &c = pc88.crtc;
  if (port == 0x51) {
    uint8_t v = (uint8_t)(c.status | (c.ve ? 0x10 : 0));
    c.status &= 0x10;
    return v;
  }
  return 0x00;
}

void pc88CrtcWrite(int port, uint8_t v) {
  Pc88Crtc &c = pc88.crtc;
  pc88_vid_flags |= PC88_VID_SET;
  if (port == 0x51) {
    switch (v >> 5) {
      case 0: c.cmd = CMD_RESET; c.pcnt = 0; c.ve = false; carryColor = 0xE8; carryDeco = 0; break;
      case 1: c.ve = true; c.reverse = (v & 1) != 0; c.cmd = CMD_NONE; break;
      case 2: c.intMask = v & 3; if (!(v & 1)) { c.status = 0; c.ve = false; } c.cmd = CMD_NONE; break;
      case 4: c.cursorOn = (v & 1) != 0; c.cmd = CMD_CURSOR; c.pcnt = 0; break;
      case 5: c.status &= (uint8_t)~0x06; c.cmd = CMD_NONE; break;
      default: c.cmd = CMD_NONE; break;
    }
    return;
  }
  if (c.cmd == CMD_RESET) {
    if (c.pcnt < 5) c.param[c.pcnt++] = v;
    if (c.pcnt == 5) { crtcApplyParams(); c.cmd = CMD_NONE; }
  } else if (c.cmd == CMD_CURSOR) {
    if (c.pcnt == 0) c.curX = v; else c.curY = v;
    if (++c.pcnt >= 2) c.cmd = CMD_NONE;
  }
}

uint8_t pc88DmacRead(int port) {
  Pc88Dmac &d = pc88.dmac;
  if (port == 0x68) { uint8_t v = d.status; d.status &= 0xF0; return v; }
  int ch = (port - 0x60) >> 1;
  uint16_t w = (port & 1) ? d.count[ch] : d.addr[ch];
  uint8_t v = d.ff ? (uint8_t)(w >> 8) : (uint8_t)w;
  d.ff = !d.ff;
  return v;
}

void pc88DmacWrite(int port, uint8_t v) {
  Pc88Dmac &d = pc88.dmac;
  if (port == 0x68) { d.mode = v; d.ff = false; return; }
  int ch = (port - 0x60) >> 1;
  uint16_t &w = (port & 1) ? d.count[ch] : d.addr[ch];
  if (!d.ff) w = (uint16_t)((w & 0xFF00) | v); else w = (uint16_t)((w & 0x00FF) | (v << 8));
  d.ff = !d.ff;
  if ((d.mode & 0x80) && ch == 2) { d.addr[3] = d.addr[2]; d.count[3] = d.count[2]; }
}

static inline uint8_t dmaByte(uint16_t a) {
  Pc88State &s = pc88;
  if (s.highSpeed) return a >= 0xF000 ? s.mem.tvram[a & 0xFFF] : 0xFF;
  return s.mem.ram[a >> 12][a & 0xFFF];
}
static inline const uint8_t *dmaBlock(uint16_t a, int n) {
  Pc88State &s = pc88;
  if ((a & 3) || (a & 0xFFF) + n > 0x1000) return nullptr;
  if (s.highSpeed) return a >= 0xF000 ? s.mem.tvram + (a & 0xFFF) : nullptr;
  return s.mem.ram[a >> 12] + (a & 0xFFF);
}

static inline bool cellVisible(uint32_t c) {
  return (c & (CELL_OVER | CELL_UNDER | CELL_REV)) || ((c & CELL_SEMI) ? (c & 0xFF) != 0 : !glyphBlank[c & 0xFF]);
}

static void expandRow(const TextRow &w, uint16_t *cell, bool all, uint8_t *outColor, uint8_t *outDeco) {
  uint8_t color = w.inColor, deco = w.inDeco;
  const uint8_t *attr = w.raw + w.h;
  uint32_t mark[4] = { 0, 0, 0, 0 };
  const bool none = w.attrMode == 1, mono = w.attrMode != 2;
  if (none) { color = 0xE0; deco = 0; }
  else {
    for (int i = 0; i < w.attrNum; i++) { int col = attr[i * 2] & 0x7F; mark[col >> 5] |= 1u << (col & 31); }
    deco &= (uint8_t)~0x30;
  }
  uint32_t flags = 0;
  bool secret = false, fresh = true;
  const uint8_t *val = attr + 1;
  for (int x = 0; x < 80; x++) {
    if (mark[x >> 5] & (1u << (x & 31))) {
      const uint8_t v = *val;
      val += 2;
      if (mono) { deco = v; color = (uint8_t)(0xE0 | ((v & 0x80) ? 0x10 : 0)); }
      else if (v & 0x08) color = v;
      else deco = v;
      fresh = true;
    }
    if (fresh) {
      fresh = false;
      flags = ((uint32_t)(color >> 5) << 8) | ((color & 0x10) ? CELL_SEMI : 0) | ((deco & 0x10) ? CELL_OVER : 0) |
              ((deco & 0x20) ? CELL_UNDER : 0) | ((deco & 0x04) ? CELL_REV : 0) | ((deco & 0x02) ? CELL_BLINK : 0);
      secret = (deco & 0x01) != 0;
    }
    if (x < w.h) cell[x] = (uint16_t)(secret ? flags | CELL_SEMI : flags | w.raw[x]);
    else cell[x] = (uint16_t)(all ? (secret ? flags | CELL_SEMI : flags) : (flags & 0x0700) | CELL_SEMI);
  }
  if (none) { color = w.inColor; deco = w.inDeco; }
  *outColor = color;
  *outDeco = deco;
}

static void parseRow(TextRow &w) {
  uint16_t cell[80];
  expandRow(w, cell, false, &w.outColor, &w.outDeco);
  uint32_t chgAny = 0, chgVis = 0, vis = 0, blink = 0;
  for (int x = 0; x < 80; x++) {
    const uint32_t c = cell[x], o = w.cell[x], g = 1u << (x >> 2);
    const bool v = cellVisible(c);
    if (v) vis |= g;
    if (c & CELL_BLINK) blink |= g;
    if (c != o) { chgAny |= g; if (v || cellVisible(o)) chgVis |= g; }
  }
  w.vis = vis;
  w.blink = blink;
  if (!w.ver) chgAny = chgVis = 0xFFFFF;
  if (chgAny) {
    memcpy(w.cell, cell, sizeof(cell));
    w.prev = w.ver;
    w.ver = ++verCount;
    w.chgAny = chgAny;
    w.chgVis = chgVis;
  }
}

static void rowBlink(TextRow &w, bool phase, uint32_t verBefore) {
  if (w.phase == (uint8_t)phase) return;
  w.phase = phase;
  if (!w.blink) return;
  if (w.ver == verBefore) { w.prev = w.ver; w.ver = ++verCount; w.chgAny = w.chgVis = 0; }
  w.chgAny |= w.blink;
  w.chgVis |= w.blink;
}

static void fetchRow(int k) {
  Pc88Crtc &c = pc88.crtc;
  const int need = c.h + c.attrNum * 2;
  if (dmaLeft < need) {
    textOn = false;
    c.status |= 0x08;
    return;
  }
  TextRow &w = textRow[k < TEXT_ROWS ? k : TEXT_ROWS - 1];
  const uint32_t verBefore = w.ver;
  bool same = w.ver && w.h == c.h && w.attrNum == c.attrNum && w.attrMode == c.attrMode && w.inColor == carryColor && w.inDeco == carryDeco;
  const uint8_t *src = dmaBlock(dmaPtr, need);
  if (src) {
    const uint32_t *a = (const uint32_t *)src;
    uint32_t *b = (uint32_t *)w.raw;
    uint32_t diff = 0;
    const int n = need >> 2, rest = need & 3;
    for (int i = 0; i < n; i++) { const uint32_t v = a[i]; diff |= v ^ b[i]; b[i] = v; }
    for (int i = n * 4; i < n * 4 + rest; i++) { diff |= src[i] ^ w.raw[i]; w.raw[i] = src[i]; }
    if (diff) same = false;
  } else {
    for (int i = 0; i < need; i++) { const uint8_t v = dmaByte((uint16_t)(dmaPtr + i)); if (v != w.raw[i]) { w.raw[i] = v; same = false; } }
  }
  dmaPtr = (uint16_t)(dmaPtr + need);
  dmaLeft -= need;
  if (!same) {
    w.h = (uint8_t)c.h; w.attrNum = (uint8_t)c.attrNum; w.attrMode = c.attrMode;
    w.inColor = carryColor; w.inDeco = carryDeco;
    parseRow(w);
  }
  rowBlink(w, cur.blinkOn, verBefore);
  carryColor = w.outColor;
  carryDeco = w.outDeco;
}

static volatile bool redrawAll = true;
void pc88VideoInvalidate() { redrawAll = true; }

void pc88VideoFrameStart() {
  Pc88State &s = pc88;
  Pc88Crtc &c = s.crtc;
  textOn = c.ve && (s.dmac.mode & 0x04) && !(s.p53 & 1);
  dmaPtr = s.dmac.addr[2];
  dmaLeft = (s.dmac.count[2] & 0x3FFF) + 1;
  curRow = -1;
  const int ras = c.l * c.r;
  s.dispLines = ras >= PC88_DISPLAY_LINES * 2 ? PC88_DISPLAY_LINES : ras < 2 ? 1 : ras / 2;
  palChanged = 0;
  if (s.palDirty) paletteChanged();
  if (redrawAll) { redrawAll = false; pc88_vid_flags |= PC88_VID_ALL; }
  pc88_vid_flags |= PC88_VID_SET;
  cur.next = 0;
}

static void __attribute__((noinline)) videoRow(int y) {
  Pc88State &s = pc88;
  Pc88Crtc &c = s.crtc;
  static uint32_t setId;
  static bool cursorPhase, mono400;
  static uint8_t mode;
  if (pc88_vid_flags) {
    if (pc88_vid_flags & PC88_VID_ALL) memset(setTab, 0, sizeof(setTab));
    pc88_vid_flags = 0;
    const bool gOn = (s.p31 & 0x08) != 0, gColor = (s.p31 & 0x10) != 0;
    setId = settingId((s.p30 & 1) | ((uint32_t)(s.p31 & 0x19) << 1) | ((uint32_t)s.p53 << 8) | ((uint32_t)c.r << 16) |
                      ((uint32_t)c.reverse << 22) | ((uint32_t)c.attrMode << 23) | ((uint32_t)c.skipLine << 26), (uint32_t)c.h);
    mode = gOn && gColor && (s.p30 & 1) && !c.reverse ? MODE_COLOR : MODE_OTHER;
    mono400 = gOn && !gColor && !(s.p31 & 0x01);
    cur.anyCell = c.reverse || (gOn && !gColor && c.attrMode == 2);
    cur.gmask = gOn ? 0xFFFFF : 0;
    const uint32_t period = (uint32_t)(c.blink + 1) * 16;
    cursorPhase = (c.cursorMode & 1) ? ((s.frame / period) & 1) == 0 : true;
    cur.blinkOn = ((s.frame / (period * 2)) & 1) == 0;
  }
  if (y >= s.dispLines) {
    cur.set = settingId(0xFFFFFFFFu, 0) << 16;
    cur.ver = 0;
    cur.gmask = 0;
    cur.next = PC88_SCREEN_H;
    cur.row = nullptr;
    cur.mode = MODE_BLACK;
    cur.always = false;
    return;
  }
  const int r = c.r < 2 ? 2 : c.r, row = y * 2 / r;
  bool text = textOn && row < c.l && !(c.skipLine && (row & 1));
  const int dmaRow = c.skipLine ? row >> 1 : row;
  if (text) {
    while (curRow < dmaRow && textOn) fetchRow(++curRow);
    text = textOn && curRow == dmaRow;
  }
  TextRow *w = text ? &textRow[dmaRow < TEXT_ROWS ? dmaRow : TEXT_ROWS - 1] : nullptr;
  if (w) rowBlink(*w, cur.blinkOn, w->ver);
  cur.row = w;
  cur.ver = w ? w->ver : 0;
  cur.top = row * r;
  const bool mixed = w && w->h != c.h;
  cur.mode = mixed ? (uint8_t)MODE_OTHER : mode;
  cur.always = mono400 || mixed;
  cur.lim = !w ? 0 : c.reverse || (c.cursorOn && row == c.curY) ? c.h : w->h;
  cur.cell = w ? w->cell : nullptr;
  if (w && cur.lim > w->h) { static uint16_t more[80]; uint8_t x, d; expandRow(*w, more, true, &x, &d); cur.cell = more; }
  const int next = ((row + 1) * r + 1) >> 1;
  cur.next = next < s.dispLines ? next : s.dispLines;
  cur.set = setId << 16;
  if (w && c.cursorOn && cursorPhase && row == c.curY && c.curX < c.h) cur.set |= CUR_ON | ((c.cursorMode & 2) ? CUR_BLOCK : 0) | c.curX;
}

static PC88_DRAM uint32_t spair[256];
static PC88_DRAM uint32_t mask4[16];
static PC88_DRAM uint8_t  fontRam[256 * 8];
static uint8_t dbl4[16];

static void buildTables() {
  static const int ord[4] = { 2, 3, 0, 1 };
  for (int n = 0; n < 16; n++) {
    uint32_t m = 0;
    uint8_t d = 0;
    for (int k = 0; k < 4; k++)
      if ((n >> (3 - k)) & 1) { m |= 0xFFu << (ord[k] * 8); d |= (uint8_t)(0xC0 >> (k * 2)); }
    mask4[n] = m; dbl4[n] = d;
  }
  for (int v = 0; v < 256; v++) {
    uint32_t w = 0;
    for (int j = 0; j < 4; j++) w |= (uint32_t)(((v >> (7 - 2 * j)) & 1) | (((v >> (6 - 2 * j)) & 1) << 3)) << (8 * j);
    spair[v] = w;
  }
}

static void loadFont() {
  const uint8_t *f = pc88.mem.kanji1 ? pc88.mem.kanji1 + 0x1000 : nullptr;
  if (f) memcpy(fontRam, f, sizeof(fontRam)); else memset(fontRam, 0, sizeof(fontRam));
  for (int ch = 0; ch < 256; ch++) {
    uint8_t any = 0;
    for (int k = 0; k < 8; k++) any |= fontRam[ch * 8 + k];
    glyphBlank[ch] = any ? 0 : 1;
  }
}

static inline void colorDots(uint32_t w, uint32_t *d0, uint32_t *d1) {
  const uint32_t i = spair[w & 0xFF] | (spair[(w >> 8) & 0xFF] << 1) | (spair[(w >> 16) & 0xFF] << 2);
  *d0 = pairW[(i >> 8) & 63] | ((uint32_t)pairW[i & 63] << 16);
  *d1 = pairW[i >> 24] | ((uint32_t)pairW[(i >> 16) & 63] << 16);
}

struct TileLine {
  const uint8_t *font;
  uint32_t br;
  uint32_t lines;
};
static inline TileLine tileLine(int y) {
  const int lc = y * 2 - cur.top, r = pc88.crtc.r, fl = lc >> 1;
  TileLine t;
  t.font = fl < 8 ? fontRam + fl : nullptr;
  t.br = fl >= 8 ? 3 : (uint32_t)(fl >> 1);
  t.lines = (lc == 0 ? CELL_OVER : 0) | (lc == r - 1 || lc + 1 == r - 1 ? CELL_UNDER : 0);
  return t;
}
static inline uint32_t tileDots(uint32_t c, const TileLine &t) {
  uint32_t v;
  if (c & CELL_SEMI) v = ((c >> t.br) & 1 ? 0xF0 : 0) | ((c >> (t.br + 4)) & 1 ? 0x0F : 0);
  else v = t.font ? t.font[(c & 0xFF) * 8] : 0;
  if (c & 0xF000) {
    if ((c & CELL_BLINK) && !cur.blinkOn) v = 0;
    if (c & t.lines) v = 0xFF;
    if (c & CELL_REV) v ^= 0xFF;
  }
  return v;
}
static inline int topBit(uint32_t m) { return 31 - __builtin_clz(m); }

static uint32_t PC88_FAST colorsOf(uint32_t orw, uint32_t andw) {
  uint32_t m = 0xFF;
  static PC88_DRAM const uint8_t set[3] = { 0xAA, 0xCC, 0xF0 };
  for (int i = 0; i < 3; i++, orw >>= 8, andw >>= 8) {
    if (!(orw & 0xFF)) m &= (uint32_t)~set[i];
    if ((andw & 0xFF) == 0xFF) m &= set[i];
  }
  return m;
}
static uint32_t PC88_FAST palGroups(const uint32_t *g, uint32_t *use) {
  uint32_t mask = 0, all = 0;
  for (int k = 0; k < 20; k++, g += 4) {
    uint32_t lo = 0, hi = 0;
    for (int i = 0; i < 4; i++) {
      const uint32_t w = g[i], b = w & 0xFF, r = (w >> 8) & 0xFF, gr = ((w >> 16) & 0xFF) * 0x01010101u;
      const uint32_t t = (0xFF & ~(b | r)) | ((b & ~r) << 8) | ((r & ~b) << 16) | ((b & r) << 24);
      lo |= t & ~gr;
      hi |= t & gr;
    }
    uint32_t u = 0;
    for (int i = 0; i < 4; i++) { if ((lo >> (8 * i)) & 0xFF) u |= 1u << i; if ((hi >> (8 * i)) & 0xFF) u |= 16u << i; }
    all |= u;
    if (u & palChanged) mask |= 1u << k;
  }
  *use = all;
  return mask;
}

static void PC88_FAST drawColor(int y, uint32_t mask) {
  const uint32_t *const g = pc88.mem.gvram + y * 80;
  uint32_t *const d = (uint32_t *)pc88_rows[y];
  uint32_t orw = 0, andw = 0xFFFFFFFFu;
  const uint32_t vis = cur.row ? cur.row->vis : 0;
  TileLine t;
  if (vis & mask) t = tileLine(y);
  do {
    const int k = topBit(mask);
    mask ^= 1u << k;
    const uint32_t *s = g + k * 4;
    uint32_t *o = d + k * 8;
    if (!((vis >> k) & 1)) {
      for (int i = 0; i < 4; i++, o += 2) {
        const uint32_t w = s[i];
        uint32_t d0, d1;
        orw |= w; andw &= w;
        colorDots(w, &d0, &d1);
        o[0] = d0; o[1] = d1;
      }
    } else {
      const uint16_t *c = cur.row->cell + k * 4;
      for (int i = 0; i < 4; i++, o += 2) {
        const uint32_t w = s[i], ch = c[i], v = tileDots(ch, t);
        uint32_t d0, d1;
        orw |= w; andw &= w;
        colorDots(w, &d0, &d1);
        if (v) {
          const uint32_t tc = textW[(ch >> 8) & 7], m0 = mask4[v >> 4], m1 = mask4[v & 15];
          d0 ^= (d0 ^ tc) & m0;
          d1 ^= (d1 ^ tc) & m1;
        }
        o[0] = d0; o[1] = d1;
      }
    }
  } while (mask);
  shownUse[y] |= (uint8_t)colorsOf(orw, andw);
}

static void __attribute__((noinline)) drawOther(int y, uint32_t mask) {
  Pc88State &s = pc88;
  Pc88Crtc &c = s.crtc;
  uint32_t *const d = (uint32_t *)pc88_rows[y];
  const uint32_t black = blackNative * 0x01010101u, bg = bgNative * 0x01010101u;
  if (cur.mode == MODE_BLACK) { for (int i = 0; i < PC88_SCREEN_W / 4; i++) d[i] = black; return; }
  const bool gOn = (s.p31 & 0x08) != 0, gColor = (s.p31 & 0x10) != 0, col80 = (s.p30 & 1) != 0;
  const TextRow *w = cur.row;
  const bool attrColor = w && c.attrMode == 2;
  TileLine t = {};
  if (w) t = tileLine(y);
  const int curCol = (cur.set & CUR_ON) ? (int)(cur.set & 0x7F) : -1, lc = y * 2 - cur.top;
  const uint32_t curXor = (cur.set & CUR_BLOCK) || lc >= c.r - 2 ? 0xFF : 0, rev = c.reverse ? 0xFF : 0;
  int line = y;
  uint32_t planes = ((s.p53 & 0x02) ? 0 : 0x0000FF) | ((s.p53 & 0x04) ? 0 : 0x00FF00) | ((s.p53 & 0x08) ? 0 : 0xFF0000);
  if (gOn && !gColor && !(s.p31 & 0x01)) {
    line = y * 2;
    if (line < 200) planes &= 0x0000FF; else { line -= 200; planes &= 0x00FF00; }
  }
  const uint32_t *const g = s.mem.gvram + line * 80;
  uint32_t orw = 0, andw = 0xFFFFFFFFu;
  do {
    const int k = topBit(mask);
    mask ^= 1u << k;
    uint32_t out[8];
    for (int i = 0; i < 4; i++) {
      const int col = k * 4 + i;
      uint32_t d0 = black, d1 = black;
      if (gOn && gColor) {
        orw |= g[col]; andw &= g[col];
        colorDots(g[col], &d0, &d1);
      } else if (gOn) {
        const uint32_t v = g[col] & planes, dots = (v | (v >> 8) | (v >> 16)) & 0xFF;
        const uint32_t fg = attrColor ? textW[(cur.cell[col80 ? col : (col & ~1)] >> 8) & 7] : textW[7];
        const uint32_t m0 = mask4[dots >> 4], m1 = mask4[dots & 15];
        d0 = bg ^ ((bg ^ fg) & m0);
        d1 = bg ^ ((bg ^ fg) & m1);
      }
      if (w) {
        const int cc = col80 ? col : (col & ~1);
        uint32_t v = 0;
        if (cc < cur.lim) {
          const uint32_t ch = cur.cell[cc];
          if (cc == curCol) {
            v = tileDots(ch & ~(uint32_t)(CELL_BLINK | CELL_REV | CELL_OVER | CELL_UNDER), t) ^ curXor;
            if (ch & t.lines) v = 0xFF;
            if (ch & CELL_REV) v ^= 0xFF;
          } else v = tileDots(ch, t);
          v ^= rev;
          if (!col80) v = dbl4[(col & 1) ? (v & 15) : (v >> 4)];
          const uint32_t tc = textW[(ch >> 8) & 7], m0 = mask4[v >> 4], m1 = mask4[v & 15];
          d0 ^= (d0 ^ tc) & m0;
          d1 ^= (d1 ^ tc) & m1;
        }
      }
      out[i * 2] = d0; out[i * 2 + 1] = d1;
    }
    for (int i = 0; i < 8; i++) d[k * 8 + i] = out[i];
  } while (mask);
  if (gOn && gColor) shownUse[y] |= (uint8_t)colorsOf(orw, andw);
}

static void PC88_FAST drawLine(int y, uint32_t m) {
  const uint32_t ALL = 0xFFFFF, set = cur.set, was = shownSet[y];
  uint32_t mask = m;
  if (was != set) {
    if ((was ^ set) >> 16) mask = ALL;
    else {
      if (was & CUR_ON) mask |= 1u << ((was & 0x7F) >> 2);
      if (set & CUR_ON) mask |= 1u << ((set & 0x7F) >> 2);
    }
  }
  if (shownText[y] != cur.ver && mask != ALL) {
    const TextRow *w = cur.row;
    if (!w || shownText[y] != w->prev) mask = ALL;
    else {
      mask |= cur.anyCell ? w->chgAny : w->chgVis;
      if (set & CUR_ON) mask |= w->chgAny & (1u << ((set & 0x7F) >> 2));
    }
  }
  if (mask == ALL) shownUse[y] = 0;
  else if (shownUse[y] & palChanged) {
    uint32_t use;
    mask |= palGroups(pc88.mem.gvram + y * 80, &use);
    shownUse[y] = (uint8_t)use;
  }
  shownSet[y] = cur.always ? 0 : set;
  shownText[y] = cur.ver;
  if (!mask) return;
#ifndef ARDUINO
  pc88LinesDrawn++; pc88GroupsDrawn += (uint32_t)__builtin_popcount(mask);
#endif
  if (cur.mode == MODE_COLOR && !(set & CUR_ON)) drawColor(y, mask);
  else drawOther(y, mask);
}

void PC88_FAST pc88RenderLine(int y) {
  if (pc88_vid_flags || y >= cur.next) videoRow(y);
  const uint32_t n = (uint32_t)y * 20, sh = n & 31;
  uint32_t *b = pc88_gv_bits + (n >> 5);
  uint32_t m = (b[0] >> sh) & 0xFFFFF;
  if (m) b[0] ^= m << sh;
  if (sh > 12) {
    const uint32_t m2 = b[1] & ((1u << (sh - 12)) - 1);
    if (m2) { b[1] ^= m2; m |= m2 << (32 - sh); }
  }
  m &= cur.gmask;
  if (!m && shownSet[y] == cur.set && shownText[y] == cur.ver && !(shownUse[y] & palChanged)) return;
  drawLine(y, m);
}

void pc88VideoReset() {
  Pc88State &s = pc88;
  memset(&s.crtc, 0, sizeof(s.crtc));
  memset(&s.dmac, 0, sizeof(s.dmac));
  static const uint8_t def[5] = { 0xCE, 0x98, 0x6F, 0x58, 0x53 };
  memcpy(s.crtc.param, def, 5);
  crtcApplyParams();
  s.crtc.cmd = CMD_NONE;
  curRow = -1;
  textOn = false;
  carryColor = 0xE8; carryDeco = 0;
  buildTables();
  loadFont();
  for (int i = 0; i < TEXT_ROWS; i++) textRow[i].ver = 0;
  paletteChanged();
  redrawAll = true;
}
