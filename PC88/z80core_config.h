/* z80core_config.h - PC-8801: the memory maps and I/O of the two Z80s for z80core
   2026-12-23: the Z80 of the PC-8801 and that of the disk unit run in the same loop. Their page tables (1 KB pages)
   are in z80_t: rd[] / wr[] = the memory of the page less its address, so that [address] is the byte; a negative
   entry is the function to call instead (-address of the function: GVRAM, which is stored with its three planes in
   one word, and a text window that does not lie in one piece; pc88_core.cpp). I/O goes through z->in / z->out.
   An I/O call never touches the cycles, z->irq, z->nmi, z->halted or R here. Only a change of the memory map
   under the program counter wants a look (map_changed).
   PC-8801: after EI and the next instruction the interrupt controller is asked once (pc88IrqTake: vector or -1),
   because loops such as the N88-BASIC key wait only open a short EI .. DI window and the line-end check may never hit it.
   Disk unit: its runs are cut into slices of 64 cycles; at the end of each the interrupt of the FDC is looked at
   (pc88_disk.cpp). */
#ifndef Z80CORE_CONFIG_H
#define Z80CORE_CONFIG_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
struct z80;
typedef uint8_t (*pc88_rd_fn)(uint32_t a);
typedef void (*pc88_wr_fn)(uint32_t a, uint32_t v);
#define PC88_MAP_MEM(p, m) ((intptr_t)(m) - ((intptr_t)(p) << 10))
#define PC88_MAP_FN(f) (-(intptr_t)(f))
int pc88IrqTake(void);
extern uint8_t pc88_fdc_irq;
void pc88SubIrq(struct z80 *z);
#ifdef __cplusplus
}
#endif

#define Z80CORE_FIELDS \
  intptr_t rd[64], wr[64];         \
  int32_t slice, left, part;       \
  uint8_t ei_irq;                  \
  uint8_t cut[8];

#define Z80CORE_CODE_BITS 10
#define Z80CORE_CODE_PAGES 64
#define Z80CORE_CODE_BASE(a) ({ const intptr_t pc_ = z->rd[a]; pc_ > 0 ? (const uint8_t *)pc_ : (const uint8_t *)0; })
#define Z80CORE_CODE_CUT(a) ((z->cut[(a) >> 3] >> ((a) & 7)) & 1)
#define Z80CORE_CODE_FORGET() ((void)0)

#define Z80CORE_RD(a) ({ const intptr_t pr_ = z->rd[(a) >> 10]; \
  __builtin_expect(pr_ > 0, 1) ? ((const uint8_t *)pr_)[a] : ((pc88_rd_fn)(-pr_))(a); })
#define Z80CORE_WR(a, v) do { const intptr_t pw_ = z->wr[(a) >> 10]; \
  if (__builtin_expect(pw_ > 0, 1)) ((uint8_t *)pw_)[a] = (v); else ((pc88_wr_fn)(-pw_))((a), (v)); } while (0)
#define Z80CORE_IO_LOOP 1
#define Z80CORE_IN(p) ({ Z80CORE_SYNC_OUT_MEM(); z->in(z, (p)); })
#define Z80CORE_OUT(p, v) do { Z80CORE_SYNC_OUT_MEM(); z->out(z, (p), (v)); if (z->map_changed) Z80CORE_EV(); } while (0)
#define Z80CORE_EI() (z->irq = z->ei_irq)
#define Z80CORE_IRQ_ACK() ({ z->irq = 0; pc88IrqTake(); })

#define Z80CORE_SLICE 1
#define Z80CORE_SLICE_END() do { \
  if (z->iff1 && pc88_fdc_irq) { \
    if (z->im == 0) z->halted = z->iff1 = z->iff2 = 0;        \
    else { Z80CORE_SLICE_OUT(); pc88SubIrq(z); Z80CORE_SLICE_IN(); } \
  } } while (0)

#endif
