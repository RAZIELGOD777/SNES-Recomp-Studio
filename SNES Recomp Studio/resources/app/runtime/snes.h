/* SNES Recomp Studio: 65816 CPU state, bus access, and the helpers that
 * recompiled 65816 code uses. */
#ifndef SNESRS_SNES_H
#define SNESRS_SNES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t a, x, y, s, d;
    uint8_t db, pb;
    uint16_t pc;
    /* flags kept apart; n holds 0x80/0x8000-style "nonzero means set" */
    uint8_t c, z, v, i, dec, xf, mf, e;
    uint16_t n;
    uint8_t waiting, stopped;
    uint64_t cyc; /* master clocks (21.477 MHz) since power on */
} Cpu;

extern Cpu cpu;

/* 4 KB pages over the 24-bit address space: a host pointer when the page is
 * plain memory (ROM / WRAM / SRAM), else NULL (I/O). */
extern uint8_t** snes_rd_page; /* pointers: the SA-1 swaps in its own tables */
extern uint8_t** snes_wr_page;
extern const uint8_t* snes_speed; /* master clocks per access, per page */

uint8_t snes_io_read(uint32_t a);
void snes_io_write(uint32_t a, uint8_t v);

uint8_t snes_rd8(uint32_t a);
/* a read whose last bus byte before the data is known (an absolute or long operand's top byte):
 * unmapped addresses return it (open bus), as on the console */
uint8_t snes_rd8o(uint32_t a, uint8_t ob);
extern uint8_t g_open_bus;
void snes_wr8(uint32_t a, uint8_t v);
#ifdef SNESRS_GEN
/* recompiled code calls the bus out of line: much smaller code, much faster builds */
#define RD8 snes_rd8
#define WR8 snes_wr8
#else
static inline uint8_t RD8(uint32_t a) {
    a &= 0xffffff;
    cpu.cyc += snes_speed[a >> 12];
    const uint8_t* p = snes_rd_page[a >> 12];
    return p ? p[a & 0xfff] : snes_io_read(a);
}
static inline void WR8(uint32_t a, uint8_t v) {
    a &= 0xffffff;
    cpu.cyc += snes_speed[a >> 12];
    uint8_t* p = snes_wr_page[a >> 12];
    if (p) p[a & 0xfff] = v;
    else if (!snes_rd_page[a >> 12]) snes_io_write(a, v);
    /* ROM: writes are ignored */
}
#endif
/* 16-bit access: the high byte is at the next address (wrapping inside the bank or not) */
static inline uint16_t RD16(uint32_t a) { const uint8_t lo = RD8(a); return (uint16_t)(lo | (RD8(a + 1) << 8)); }
static inline uint16_t RD16B(uint32_t a) { const uint8_t lo = RD8(a); return (uint16_t)(lo | (RD8((a & 0xff0000) | ((a + 1) & 0xffff)) << 8)); }
static inline void WR16(uint32_t a, uint16_t v) { WR8(a, (uint8_t)v); WR8(a + 1, (uint8_t)(v >> 8)); }
static inline void WR16B(uint32_t a, uint16_t v) { WR8(a, (uint8_t)v); WR8((a & 0xff0000) | ((a + 1) & 0xffff), (uint8_t)(v >> 8)); }

#define IO(n) (cpu.cyc += 6 * (n))

/* status register */
static inline uint8_t P_GET(void) {
    return (uint8_t)((cpu.n ? 0x80 : 0) | (cpu.v ? 0x40 : 0) | (cpu.mf ? 0x20 : 0) | (cpu.xf ? 0x10 : 0) |
                     (cpu.dec ? 0x08 : 0) | (cpu.i ? 0x04 : 0) | (cpu.z ? 0x02 : 0) | (cpu.c ? 0x01 : 0));
}
static inline void snes_index_width(void) { if (cpu.xf) { cpu.x &= 0xff; cpu.y &= 0xff; } }
static inline void P_SET(uint8_t p) {
    cpu.n = p & 0x80; cpu.v = (p >> 6) & 1; cpu.dec = (p >> 3) & 1; cpu.i = (p >> 2) & 1; cpu.z = (p >> 1) & 1; cpu.c = p & 1;
    if (cpu.e) { cpu.mf = 1; cpu.xf = 1; }
    else { cpu.mf = (p >> 5) & 1; cpu.xf = (p >> 4) & 1; }
    snes_index_width();
}

/* stack: page 1 in emulation mode */
static inline void PUSH8(uint8_t v) {
    WR8(cpu.s, v);
    if (cpu.e) cpu.s = (uint16_t)(0x100 | ((cpu.s - 1) & 0xff)); else cpu.s--;
}
static inline uint8_t PULL8(void) {
    if (cpu.e) cpu.s = (uint16_t)(0x100 | ((cpu.s + 1) & 0xff)); else cpu.s++;
    return RD8(cpu.s);
}
static inline void PUSH16(uint16_t v) { PUSH8((uint8_t)(v >> 8)); PUSH8((uint8_t)v); }
static inline uint16_t PULL16(void) { const uint8_t lo = PULL8(); return (uint16_t)(lo | (PULL8() << 8)); }

#define SETNZ8(v) do { uint8_t _t = (uint8_t)(v); cpu.z = (_t == 0); cpu.n = _t & 0x80; } while (0)
#define SETNZ16(v) do { uint16_t _t = (uint16_t)(v); cpu.z = (_t == 0); cpu.n = _t & 0x8000; } while (0)

/* arithmetic (8 and 16 bit, binary and decimal) */
static inline uint8_t adc8(uint8_t a, uint8_t b) {
    int r;
    if (cpu.dec) {
        r = (a & 0x0f) + (b & 0x0f) + cpu.c;
        if (r > 0x09) r += 0x06;
        cpu.c = r > 0x0f;
        r = (a & 0xf0) + (b & 0xf0) + (cpu.c << 4) + (r & 0x0f);
    } else r = a + b + cpu.c;
    cpu.v = (~(a ^ b) & (a ^ r) & 0x80) != 0;
    if (cpu.dec && r > 0x9f) r += 0x60;
    cpu.c = r > 0xff;
    SETNZ8(r);
    return (uint8_t)r;
}
static inline uint16_t adc16(uint16_t a, uint16_t b) {
    int r;
    if (cpu.dec) {
        r = (a & 0x000f) + (b & 0x000f) + cpu.c;
        if (r > 0x0009) r += 0x0006;
        cpu.c = r > 0x000f;
        r = (a & 0x00f0) + (b & 0x00f0) + (cpu.c << 4) + (r & 0x000f);
        if (r > 0x009f) r += 0x0060;
        cpu.c = r > 0x00ff;
        r = (a & 0x0f00) + (b & 0x0f00) + (cpu.c << 8) + (r & 0x00ff);
        if (r > 0x09ff) r += 0x0600;
        cpu.c = r > 0x0fff;
        r = (a & 0xf000) + (b & 0xf000) + (cpu.c << 12) + (r & 0x0fff);
    } else r = a + b + cpu.c;
    cpu.v = (~(a ^ b) & (a ^ r) & 0x8000) != 0;
    if (cpu.dec && r > 0x9fff) r += 0x6000;
    cpu.c = r > 0xffff;
    SETNZ16(r);
    return (uint16_t)r;
}
static inline uint8_t sbc8(uint8_t a, uint8_t b) {
    int r;
    b = (uint8_t)~b;
    if (cpu.dec) {
        r = (a & 0x0f) + (b & 0x0f) + cpu.c;
        if (r <= 0x0f) r -= 0x06;
        cpu.c = r > 0x0f;
        r = (a & 0xf0) + (b & 0xf0) + (cpu.c << 4) + (r & 0x0f);
    } else r = a + b + cpu.c;
    cpu.v = (~(a ^ b) & (a ^ r) & 0x80) != 0;
    if (cpu.dec && r <= 0xff) r -= 0x60;
    cpu.c = r > 0xff;
    SETNZ8(r);
    return (uint8_t)r;
}
static inline uint16_t sbc16(uint16_t a, uint16_t b) {
    int r;
    b = (uint16_t)~b;
    if (cpu.dec) {
        r = (a & 0x000f) + (b & 0x000f) + cpu.c;
        if (r <= 0x000f) r -= 0x0006;
        cpu.c = r > 0x000f;
        r = (a & 0x00f0) + (b & 0x00f0) + (cpu.c << 4) + (r & 0x000f);
        if (r <= 0x00ff) r -= 0x0060;
        cpu.c = r > 0x00ff;
        r = (a & 0x0f00) + (b & 0x0f00) + (cpu.c << 8) + (r & 0x00ff);
        if (r <= 0x0fff) r -= 0x0600;
        cpu.c = r > 0x0fff;
        r = (a & 0xf000) + (b & 0xf000) + (cpu.c << 12) + (r & 0x0fff);
    } else r = a + b + cpu.c;
    cpu.v = (~(a ^ b) & (a ^ r) & 0x8000) != 0;
    if (cpu.dec && r <= 0xffff) r -= 0x6000;
    cpu.c = r > 0xffff;
    SETNZ16(r);
    return (uint16_t)r;
}
static inline void cmp8(uint8_t r, uint8_t v) { cpu.c = r >= v; SETNZ8((uint8_t)(r - v)); }
static inline void cmp16(uint16_t r, uint16_t v) { cpu.c = r >= v; SETNZ16((uint16_t)(r - v)); }

/* A as 8 or 16 bits */
#define A8 ((uint8_t)cpu.a)
#define SET_A8(v) (cpu.a = (uint16_t)((cpu.a & 0xff00) | (uint8_t)(v)))

void snes_brk(void);
void snes_cop(void);
void snes_irq_enter(uint16_t vector_native, uint16_t vector_emu);

/* recompiled blocks: key = 24-bit address | m<<24 | x<<25 | e<<26 */
typedef uint32_t (*SBlockFn)(void);
typedef struct { uint32_t key; SBlockFn fn; } SBlockEntry;
extern const SBlockEntry snesrs_blocks[];
extern const size_t snesrs_block_count;
extern const char snesrs_title[];
extern uint64_t snes_deadline;
extern int snes_was_cut;

#ifdef __cplusplus
}
#endif
#endif
