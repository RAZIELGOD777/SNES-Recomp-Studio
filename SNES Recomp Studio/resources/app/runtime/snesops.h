/* SNES Recomp Studio: effective-address helpers shared by the interpreter and
 * recompiled code (same bus accesses and internal cycles in both). */
#ifndef SNESRS_SNESOPS_H
#define SNESRS_SNESOPS_H
#include "snes.h"

static inline uint16_t ea_dp(uint8_t n) { if (cpu.d & 0xff) IO(1); return (uint16_t)(cpu.d + n); }
static inline uint16_t ea_dpi(uint8_t n, uint16_t idx) {
    if (cpu.d & 0xff) IO(1);
    IO(1);
    if (cpu.e && !(cpu.d & 0xff)) return (uint16_t)(cpu.d | (uint8_t)(n + idx));
    return (uint16_t)(cpu.d + n + idx);
}
static inline uint16_t rd16_bank0(uint16_t a) { const uint8_t lo = RD8(a); return (uint16_t)(lo | (RD8((uint16_t)(a + 1)) << 8)); }
static inline uint32_t rd24_bank0(uint16_t a) { const uint16_t lo = rd16_bank0(a); return lo | ((uint32_t)RD8((uint16_t)(a + 2)) << 16); }
static inline uint32_t ea_idp(uint8_t n) { return (((uint32_t)cpu.db << 16) + rd16_bank0(ea_dp(n))) & 0xffffff; }
static inline uint32_t ea_idpl(uint8_t n) { return rd24_bank0(ea_dp(n)); }
static inline uint32_t ea_idpx(uint8_t n) { return (((uint32_t)cpu.db << 16) + rd16_bank0(ea_dpi(n, cpu.x))) & 0xffffff; }
static inline uint32_t ea_idpy(uint8_t n) {
    const uint32_t b = ((uint32_t)cpu.db << 16) + rd16_bank0(ea_dp(n));
    if (!cpu.xf || ((b & 0xff) + (cpu.y & 0xff)) > 0xff) IO(1);
    return (b + cpu.y) & 0xffffff;
}
static inline uint32_t ea_idply(uint8_t n) { return (ea_idpl(n) + cpu.y) & 0xffffff; }
static inline uint32_t ea_abs(uint16_t a) { return ((uint32_t)cpu.db << 16) | a; }
static inline uint32_t ea_absi(uint16_t a, uint16_t idx) {
    const uint32_t b = ((uint32_t)cpu.db << 16) | a;
    if (!cpu.xf || ((b & 0xff) + (idx & 0xff)) > 0xff) IO(1);
    return (b + idx) & 0xffffff;
}
static inline uint32_t ea_longx(uint32_t a) { return (a + cpu.x) & 0xffffff; }
static inline uint16_t ea_sr(uint8_t n) { IO(1); return (uint16_t)(cpu.s + n); }
static inline uint32_t ea_sry(uint8_t n) { IO(1); const uint16_t p = rd16_bank0((uint16_t)(cpu.s + n)); IO(1); return ((((uint32_t)cpu.db << 16) + p) + cpu.y) & 0xffffff; }
/* 16-bit data: the second byte wraps in bank 0 for direct page / stack modes */
static inline uint16_t rdw(uint32_t ea, int wrap16) {
    if (wrap16) { const uint8_t lo = RD8(ea); return (uint16_t)(lo | (RD8((uint16_t)(ea + 1)) << 8)); }
    return RD16(ea);
}
static inline uint16_t rdwo(uint32_t ea, uint8_t ob) { const uint8_t lo = snes_rd8o(ea, ob); return (uint16_t)(lo | (snes_rd8o(ea + 1, lo) << 8)); }
static inline void wrw(uint32_t ea, int wrap16, uint16_t v) {
    WR8(ea, (uint8_t)v);
    WR8(wrap16 ? (uint16_t)(ea + 1) : (ea + 1) & 0xffffff, (uint8_t)(v >> 8));
}
static inline uint8_t rol8(uint8_t v) { const uint8_t c = cpu.c; cpu.c = v >> 7; return (uint8_t)((v << 1) | c); }
static inline uint8_t ror8(uint8_t v) { const uint8_t c = cpu.c; cpu.c = v & 1; return (uint8_t)((v >> 1) | (c << 7)); }
static inline uint16_t rol16(uint16_t v) { const uint8_t c = cpu.c; cpu.c = v >> 15; v = (uint16_t)((v << 1) | c); SETNZ16(v); return v; }
static inline uint16_t ror16(uint16_t v) { const uint8_t c = cpu.c; cpu.c = v & 1; v = (uint16_t)((v >> 1) | (c << 15)); SETNZ16(v); return v; }
#define CUT(next_pc) do { cpu.pc = (uint16_t)(next_pc); snes_was_cut = 1; return 0; } while (0)
#endif
