/* SNES Recomp Studio: 65816 interpreter. Runs code the recompiler did not
 * see (and code in RAM), and interrupts. */
#include "snes.h"
#include "snesrt.h"
#include "snesops.h"
#include <stdio.h>

Cpu cpu;

enum {
    M_IMP, M_ACC, M_IMMM, M_IMMX, M_IMM8, M_DP, M_DPX, M_DPY, M_IDP, M_IDPL, M_IDPX, M_IDPY, M_IDPLY,
    M_ABS, M_ABSX, M_ABSY, M_LONG, M_LONGX, M_SR, M_SRY, M_SPECIAL
};
static uint8_t MODE[256];

static void build_modes(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    for (int i = 0; i < 256; i++) MODE[i] = M_SPECIAL;
    /* the ALU group: ORA AND EOR ADC STA LDA CMP SBC */
    for (int row = 0; row < 16; row++) {
        const int base = row << 4;
        if (row & 1) {
            MODE[base | 1] = M_IDPY; MODE[base | 2] = M_IDP; MODE[base | 3] = M_SRY; MODE[base | 5] = M_DPX;
            MODE[base | 7] = M_IDPLY; MODE[base | 9] = M_ABSY; MODE[base | 0xd] = M_ABSX; MODE[base | 0xf] = M_LONGX;
        } else {
            MODE[base | 1] = M_IDPX; MODE[base | 3] = M_SR; MODE[base | 5] = M_DP; MODE[base | 7] = M_IDPL;
            MODE[base | 9] = M_IMMM; MODE[base | 0xd] = M_ABS; MODE[base | 0xf] = M_LONG;
        }
    }
    MODE[0x89] = M_IMMM; /* BIT # */
    /* shifts / inc / dec / tsb / trb / bit / stz / ldx / ldy / stx / sty / cpx / cpy */
    const struct { uint8_t op, mode; } t[] = {
        {0x06, M_DP}, {0x0e, M_ABS}, {0x16, M_DPX}, {0x1e, M_ABSX}, {0x26, M_DP}, {0x2e, M_ABS}, {0x36, M_DPX}, {0x3e, M_ABSX},
        {0x46, M_DP}, {0x4e, M_ABS}, {0x56, M_DPX}, {0x5e, M_ABSX}, {0x66, M_DP}, {0x6e, M_ABS}, {0x76, M_DPX}, {0x7e, M_ABSX},
        {0xc6, M_DP}, {0xce, M_ABS}, {0xd6, M_DPX}, {0xde, M_ABSX}, {0xe6, M_DP}, {0xee, M_ABS}, {0xf6, M_DPX}, {0xfe, M_ABSX},
        {0x04, M_DP}, {0x0c, M_ABS}, {0x14, M_DP}, {0x1c, M_ABS},
        {0x24, M_DP}, {0x2c, M_ABS}, {0x34, M_DPX}, {0x3c, M_ABSX},
        {0x64, M_DP}, {0x74, M_DPX}, {0x9c, M_ABS}, {0x9e, M_ABSX},
        {0xa0, M_IMMX}, {0xa4, M_DP}, {0xb4, M_DPX}, {0xac, M_ABS}, {0xbc, M_ABSX},
        {0xa2, M_IMMX}, {0xa6, M_DP}, {0xb6, M_DPY}, {0xae, M_ABS}, {0xbe, M_ABSY},
        {0x84, M_DP}, {0x94, M_DPX}, {0x8c, M_ABS}, {0x86, M_DP}, {0x96, M_DPY}, {0x8e, M_ABS},
        {0xc0, M_IMMX}, {0xc4, M_DP}, {0xcc, M_ABS}, {0xe0, M_IMMX}, {0xe4, M_DP}, {0xec, M_ABS},
        {0x0a, M_ACC}, {0x2a, M_ACC}, {0x4a, M_ACC}, {0x6a, M_ACC}, {0x1a, M_ACC}, {0x3a, M_ACC},
        {0xc2, M_IMM8}, {0xe2, M_IMM8},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) MODE[t[i].op] = t[i].mode;
}

static inline uint8_t fetch8(void) { const uint8_t v = RD8(((uint32_t)cpu.pb << 16) | cpu.pc); cpu.pc++; g_open_bus = v; return v; }
static inline uint16_t fetch16(void) { const uint8_t lo = fetch8(); return (uint16_t)(lo | (fetch8() << 8)); }
static inline uint32_t fetch24(void) { const uint16_t lo = fetch16(); return lo | ((uint32_t)fetch8() << 16); }

static uint32_t ea_of(int mode, int* wrap16) {
    *wrap16 = 0;
    switch (mode) {
    case M_DP: *wrap16 = 1; return ea_dp(fetch8());
    case M_DPX: *wrap16 = 1; return ea_dpi(fetch8(), cpu.x);
    case M_DPY: *wrap16 = 1; return ea_dpi(fetch8(), cpu.y);
    case M_IDP: return ea_idp(fetch8());
    case M_IDPL: return ea_idpl(fetch8());
    case M_IDPX: return ea_idpx(fetch8());
    case M_IDPY: return ea_idpy(fetch8());
    case M_IDPLY: return ea_idply(fetch8());
    case M_ABS: return ea_abs(fetch16());
    case M_ABSX: return ea_absi(fetch16(), cpu.x);
    case M_ABSY: return ea_absi(fetch16(), cpu.y);
    case M_LONG: return fetch24();
    case M_LONGX: return ea_longx(fetch24());
    case M_SR: *wrap16 = 1; return ea_sr(fetch8());
    case M_SRY: return ea_sry(fetch8());
    default: return 0;
    }
}
#define dp_base ea_dp
static inline uint16_t rd_w(uint32_t ea, int wrap16, int wide) {
    if (!wide) return RD8(ea);
    if (wrap16) { const uint8_t lo = RD8(ea); return (uint16_t)(lo | (RD8((uint16_t)(ea + 1)) << 8)); }
    return RD16(ea);
}
static inline void wr_w(uint32_t ea, int wrap16, int wide, uint16_t v) {
    if (!wide) { WR8(ea, (uint8_t)v); return; }
    WR8(ea, (uint8_t)v);
    WR8(wrap16 ? (uint16_t)(ea + 1) : (ea + 1) & 0xffffff, (uint8_t)(v >> 8));
}

void snes_irq_enter(uint16_t vector_native, uint16_t vector_emu) {
    cpu.waiting = 0;
    IO(2);
    if (!cpu.e) PUSH8(cpu.pb);
    PUSH16(cpu.pc);
    PUSH8((uint8_t)(cpu.e ? (P_GET() & ~0x10) : P_GET()));
    cpu.i = 1;
    cpu.dec = 0;
    cpu.pb = 0;
    cpu.pc = RD16(cpu.e ? vector_emu : vector_native);
}
void snes_brk(void) {
    if (!cpu.e) PUSH8(cpu.pb);
    PUSH16(cpu.pc);
    PUSH8((uint8_t)(cpu.e ? (P_GET() | 0x10) : P_GET()));
    cpu.i = 1; cpu.dec = 0; cpu.pb = 0;
    cpu.pc = RD16(cpu.e ? 0xfffe : 0xffe6);
}
void snes_cop(void) {
    if (!cpu.e) PUSH8(cpu.pb);
    PUSH16(cpu.pc);
    PUSH8(P_GET());
    cpu.i = 1; cpu.dec = 0; cpu.pb = 0;
    cpu.pc = RD16(cpu.e ? 0xfff4 : 0xffe4);
}

void snes_cpu_reset(void) {
    build_modes();
    cpu.e = 1; cpu.mf = 1; cpu.xf = 1; cpu.i = 1; cpu.dec = 0;
    cpu.d = 0; cpu.db = 0; cpu.pb = 0; cpu.s = 0x01ff;
    cpu.x &= 0xff; cpu.y &= 0xff;
    cpu.waiting = 0; cpu.stopped = 0;
    cpu.pc = RD16(0xfffc);
}

static inline int branch(int cond) {
    const int8_t d = (int8_t)fetch8();
    if (!cond) return 0;
    IO(1);
    const uint16_t t = (uint16_t)(cpu.pc + d);
    if (cpu.e && ((t ^ cpu.pc) & 0xff00)) IO(1);
    cpu.pc = t;
    return 1;
}

/* Run one instruction. Returns 1 when the flow changes (branch taken, jump,
 * call, return, interrupt, mode change), so the dispatcher can look up a block. */
int snes_interp_step(void) {
    const uint8_t op = fetch8();
    const int mode = MODE[op];
    const int wm = !cpu.mf, wx = !cpu.xf; /* 16-bit accumulator / index */
    int w16 = 0;
    uint32_t ea = 0;
    uint16_t v = 0;
    /* ALU group */
    if (op != 0x89 && ((op & 0x03) == 0x01 || ((op & 0x0f) == 0x03) || ((op & 0x0f) == 0x07) || ((op & 0x0f) == 0x0f) || ((op & 0x1f) == 0x12))) {
        const int grp = op >> 5;
        if (mode == M_IMMM) v = wm ? fetch16() : fetch8();
        else {
            ea = ea_of(mode, &w16);
            if (grp != 4) v = rd_w(ea, w16, wm);
        }
        switch (grp) {
        case 0: if (wm) { cpu.a |= v; SETNZ16(cpu.a); } else { SET_A8(A8 | v); SETNZ8(A8); } break;
        case 1: if (wm) { cpu.a &= v; SETNZ16(cpu.a); } else { SET_A8(A8 & v); SETNZ8(A8); } break;
        case 2: if (wm) { cpu.a ^= v; SETNZ16(cpu.a); } else { SET_A8(A8 ^ v); SETNZ8(A8); } break;
        case 3: if (wm) cpu.a = adc16(cpu.a, v); else SET_A8(adc8(A8, (uint8_t)v)); break;
        case 4: wr_w(ea, w16, wm, cpu.a); break;
        case 5: if (wm) { cpu.a = v; SETNZ16(v); } else { SET_A8(v); SETNZ8(v); } break;
        case 6: if (wm) cmp16(cpu.a, v); else cmp8(A8, (uint8_t)v); break;
        case 7: if (wm) cpu.a = sbc16(cpu.a, v); else SET_A8(sbc8(A8, (uint8_t)v)); break;
        }
        return 0;
    }
#define RMW(F8, F16) do { \
        if (mode == M_ACC) { IO(1); if (wm) cpu.a = F16(cpu.a); else SET_A8(F8(A8)); } \
        else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1); v = wm ? F16(v) : F8((uint8_t)v); wr_w(ea, w16, wm, v); } \
    } while (0)
    switch (op) {
    /* shifts and rotates, inc/dec */
    case 0x06: case 0x0e: case 0x16: case 0x1e: case 0x0a: {
        if (mode == M_ACC) { IO(1); if (wm) { cpu.c = cpu.a >> 15; cpu.a <<= 1; SETNZ16(cpu.a); } else { cpu.c = A8 >> 7; SET_A8(A8 << 1); SETNZ8(A8); } }
        else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1);
            if (wm) { cpu.c = v >> 15; v <<= 1; SETNZ16(v); } else { cpu.c = (v >> 7) & 1; v = (uint8_t)(v << 1); SETNZ8(v); }
            wr_w(ea, w16, wm, v); }
        return 0;
    }
    case 0x46: case 0x4e: case 0x56: case 0x5e: case 0x4a:
        if (mode == M_ACC) { IO(1); if (wm) { cpu.c = cpu.a & 1; cpu.a >>= 1; SETNZ16(cpu.a); } else { cpu.c = A8 & 1; SET_A8(A8 >> 1); SETNZ8(A8); } }
        else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1);
            cpu.c = v & 1; v >>= 1; if (wm) SETNZ16(v); else SETNZ8(v);
            wr_w(ea, w16, wm, v); }
        return 0;
    case 0x26: case 0x2e: case 0x36: case 0x3e: case 0x2a: {
        if (mode == M_ACC) { IO(1); v = cpu.a; } else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1); }
        const uint8_t c = cpu.c;
        if (wm) { cpu.c = v >> 15; v = (uint16_t)((v << 1) | c); SETNZ16(v); } else { cpu.c = (v >> 7) & 1; v = (uint8_t)((v << 1) | c); SETNZ8(v); }
        if (mode == M_ACC) { if (wm) cpu.a = v; else SET_A8(v); } else wr_w(ea, w16, wm, v);
        return 0;
    }
    case 0x66: case 0x6e: case 0x76: case 0x7e: case 0x6a: {
        if (mode == M_ACC) { IO(1); v = wm ? cpu.a : A8; } else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1); }
        const uint8_t c = cpu.c;
        cpu.c = v & 1;
        if (wm) { v = (uint16_t)((v >> 1) | (c << 15)); SETNZ16(v); } else { v = (uint8_t)((v >> 1) | (c << 7)); SETNZ8(v); }
        if (mode == M_ACC) { if (wm) cpu.a = v; else SET_A8(v); } else wr_w(ea, w16, wm, v);
        return 0;
    }
    case 0xe6: case 0xee: case 0xf6: case 0xfe: case 0x1a:
        if (mode == M_ACC) { IO(1); if (wm) { cpu.a++; SETNZ16(cpu.a); } else { SET_A8(A8 + 1); SETNZ8(A8); } }
        else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1); v++; if (wm) SETNZ16(v); else SETNZ8(v); wr_w(ea, w16, wm, v); }
        return 0;
    case 0xc6: case 0xce: case 0xd6: case 0xde: case 0x3a:
        if (mode == M_ACC) { IO(1); if (wm) { cpu.a--; SETNZ16(cpu.a); } else { SET_A8(A8 - 1); SETNZ8(A8); } }
        else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1); v--; if (wm) SETNZ16(v); else SETNZ8(v); wr_w(ea, w16, wm, v); }
        return 0;
    case 0x04: case 0x0c: /* TSB */
        ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1);
        cpu.z = ((wm ? cpu.a : A8) & v) == 0; v |= (wm ? cpu.a : A8); wr_w(ea, w16, wm, v);
        return 0;
    case 0x14: case 0x1c: /* TRB */
        ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm); IO(1);
        cpu.z = ((wm ? cpu.a : A8) & v) == 0; v &= (uint16_t)~(wm ? cpu.a : A8); wr_w(ea, w16, wm, v);
        return 0;
    case 0x24: case 0x2c: case 0x34: case 0x3c:
        ea = ea_of(mode, &w16); v = rd_w(ea, w16, wm);
        if (wm) { cpu.z = (cpu.a & v) == 0; cpu.n = v & 0x8000; cpu.v = (v >> 14) & 1; }
        else { cpu.z = (A8 & v) == 0; cpu.n = v & 0x80; cpu.v = (v >> 6) & 1; }
        return 0;
    case 0x89: v = wm ? fetch16() : fetch8(); cpu.z = ((wm ? cpu.a : A8) & v) == 0; return 0;
    case 0x64: case 0x74: case 0x9c: case 0x9e: ea = ea_of(mode, &w16); wr_w(ea, w16, wm, 0); return 0;
    /* index loads, stores, compares */
    case 0xa0: case 0xa4: case 0xb4: case 0xac: case 0xbc:
        if (mode == M_IMMX) v = wx ? fetch16() : fetch8(); else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wx); }
        cpu.y = v; if (wx) SETNZ16(v); else SETNZ8(v); return 0;
    case 0xa2: case 0xa6: case 0xb6: case 0xae: case 0xbe:
        if (mode == M_IMMX) v = wx ? fetch16() : fetch8(); else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wx); }
        cpu.x = v; if (wx) SETNZ16(v); else SETNZ8(v); return 0;
    case 0x84: case 0x94: case 0x8c: ea = ea_of(mode, &w16); wr_w(ea, w16, wx, cpu.y); return 0;
    case 0x86: case 0x96: case 0x8e: ea = ea_of(mode, &w16); wr_w(ea, w16, wx, cpu.x); return 0;
    case 0xc0: case 0xc4: case 0xcc:
        if (mode == M_IMMX) v = wx ? fetch16() : fetch8(); else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wx); }
        if (wx) cmp16(cpu.y, v); else cmp8((uint8_t)cpu.y, (uint8_t)v); return 0;
    case 0xe0: case 0xe4: case 0xec:
        if (mode == M_IMMX) v = wx ? fetch16() : fetch8(); else { ea = ea_of(mode, &w16); v = rd_w(ea, w16, wx); }
        if (wx) cmp16(cpu.x, v); else cmp8((uint8_t)cpu.x, (uint8_t)v); return 0;
    /* register to register */
    case 0xaa: IO(1); if (wx) { cpu.x = cpu.a; SETNZ16(cpu.x); } else { cpu.x = A8; SETNZ8(cpu.x); } return 0;
    case 0xa8: IO(1); if (wx) { cpu.y = cpu.a; SETNZ16(cpu.y); } else { cpu.y = A8; SETNZ8(cpu.y); } return 0;
    case 0x8a: IO(1); if (wm) { cpu.a = cpu.x; SETNZ16(cpu.a); } else { SET_A8(cpu.x); SETNZ8(cpu.x); } return 0;
    case 0x98: IO(1); if (wm) { cpu.a = cpu.y; SETNZ16(cpu.a); } else { SET_A8(cpu.y); SETNZ8(cpu.y); } return 0;
    case 0x9b: IO(1); cpu.y = cpu.x; if (wx) SETNZ16(cpu.y); else SETNZ8(cpu.y); return 0;
    case 0xbb: IO(1); cpu.x = cpu.y; if (wx) SETNZ16(cpu.x); else SETNZ8(cpu.x); return 0;
    case 0xba: IO(1); if (wx) { cpu.x = cpu.s; SETNZ16(cpu.x); } else { cpu.x = cpu.s & 0xff; SETNZ8(cpu.x); } return 0;
    case 0x9a: IO(1); cpu.s = cpu.e ? (uint16_t)(0x100 | (cpu.x & 0xff)) : cpu.x; return 0;
    case 0x5b: IO(1); cpu.d = cpu.a; SETNZ16(cpu.d); return 0;
    case 0x7b: IO(1); cpu.a = cpu.d; SETNZ16(cpu.a); return 0;
    case 0x1b: IO(1); cpu.s = cpu.e ? (uint16_t)(0x100 | (cpu.a & 0xff)) : cpu.a; return 0;
    case 0x3b: IO(1); cpu.a = cpu.s; SETNZ16(cpu.a); return 0;
    case 0xeb: IO(2); cpu.a = (uint16_t)((cpu.a >> 8) | (cpu.a << 8)); SETNZ8(cpu.a); return 0;
    case 0xe8: IO(1); cpu.x++; if (wx) SETNZ16(cpu.x); else { cpu.x &= 0xff; SETNZ8(cpu.x); } return 0;
    case 0xc8: IO(1); cpu.y++; if (wx) SETNZ16(cpu.y); else { cpu.y &= 0xff; SETNZ8(cpu.y); } return 0;
    case 0xca: IO(1); cpu.x--; if (wx) SETNZ16(cpu.x); else { cpu.x &= 0xff; SETNZ8(cpu.x); } return 0;
    case 0x88: IO(1); cpu.y--; if (wx) SETNZ16(cpu.y); else { cpu.y &= 0xff; SETNZ8(cpu.y); } return 0;
    /* flags */
    case 0x18: IO(1); cpu.c = 0; return 0;
    case 0x38: IO(1); cpu.c = 1; return 0;
    case 0x58: IO(1); cpu.i = 0; return 1;
    case 0x78: IO(1); cpu.i = 1; return 0;
    case 0xb8: IO(1); cpu.v = 0; return 0;
    case 0xd8: IO(1); cpu.dec = 0; return 0;
    case 0xf8: IO(1); cpu.dec = 1; return 0;
    case 0xc2: { const uint8_t m = fetch8(); IO(1); P_SET((uint8_t)(P_GET() & ~m)); return 1; }
    case 0xe2: { const uint8_t m = fetch8(); IO(1); P_SET((uint8_t)(P_GET() | m)); return 1; }
    case 0xfb: { IO(1); const uint8_t c = cpu.c; cpu.c = cpu.e; cpu.e = c;
        if (cpu.e) { cpu.mf = 1; cpu.xf = 1; cpu.s = (uint16_t)(0x100 | (cpu.s & 0xff)); snes_index_width(); }
        return 1; }
    /* stack */
    case 0x48: IO(1); if (wm) PUSH16(cpu.a); else PUSH8(A8); return 0;
    case 0xda: IO(1); if (wx) PUSH16(cpu.x); else PUSH8((uint8_t)cpu.x); return 0;
    case 0x5a: IO(1); if (wx) PUSH16(cpu.y); else PUSH8((uint8_t)cpu.y); return 0;
    case 0x08: IO(1); PUSH8(P_GET()); return 0;
    case 0x8b: IO(1); PUSH8(cpu.db); return 0;
    case 0x4b: IO(1); PUSH8(cpu.pb); return 0;
    case 0x0b: IO(1); PUSH16(cpu.d); return 0;
    case 0x68: IO(2); if (wm) { cpu.a = PULL16(); SETNZ16(cpu.a); } else { SET_A8(PULL8()); SETNZ8(A8); } return 0;
    case 0xfa: IO(2); if (wx) { cpu.x = PULL16(); SETNZ16(cpu.x); } else { cpu.x = PULL8(); SETNZ8(cpu.x); } return 0;
    case 0x7a: IO(2); if (wx) { cpu.y = PULL16(); SETNZ16(cpu.y); } else { cpu.y = PULL8(); SETNZ8(cpu.y); } return 0;
    case 0x28: IO(2); P_SET(PULL8()); return 1;
    case 0xab: IO(2); cpu.db = PULL8(); SETNZ8(cpu.db); return 0;
    case 0x2b: IO(2); cpu.d = PULL16(); SETNZ16(cpu.d); return 0;
    case 0xf4: { const uint16_t w = fetch16(); PUSH16(w); return 0; }                                /* PEA */
    case 0xd4: { const uint16_t a = dp_base(fetch8()); PUSH16(rd16_bank0(a)); return 0; }           /* PEI */
    case 0x62: { const uint16_t w = fetch16(); IO(1); PUSH16((uint16_t)(cpu.pc + w)); return 0; }   /* PER */
    /* flow */
    case 0x10: return branch(!cpu.n);
    case 0x30: return branch(cpu.n != 0);
    case 0x50: return branch(!cpu.v);
    case 0x70: return branch(cpu.v);
    case 0x90: return branch(!cpu.c);
    case 0xb0: return branch(cpu.c);
    case 0xd0: return branch(!cpu.z);
    case 0xf0: return branch(cpu.z);
    case 0x80: return branch(1);
    case 0x82: { const uint16_t d = fetch16(); IO(1); cpu.pc = (uint16_t)(cpu.pc + d); return 1; }
    case 0x4c: cpu.pc = fetch16(); return 1;
    case 0x5c: { const uint32_t t = fetch24(); cpu.pc = (uint16_t)t; cpu.pb = (uint8_t)(t >> 16); return 1; }
    case 0x6c: { const uint16_t a = fetch16(); cpu.pc = rd16_bank0(a); return 1; }
    case 0x7c: { const uint16_t a = fetch16(); IO(1); cpu.pc = RD16B(((uint32_t)cpu.pb << 16) | (uint16_t)(a + cpu.x)); return 1; }
    case 0xdc: { const uint16_t a = fetch16(); const uint32_t t = rd24_bank0(a); cpu.pc = (uint16_t)t; cpu.pb = (uint8_t)(t >> 16); return 1; }
    case 0x20: { const uint16_t t = fetch16(); IO(1); PUSH16((uint16_t)(cpu.pc - 1)); cpu.pc = t; return 1; }
    case 0xfc: { const uint16_t a = fetch16(); PUSH16((uint16_t)(cpu.pc - 1)); IO(1); cpu.pc = RD16B(((uint32_t)cpu.pb << 16) | (uint16_t)(a + cpu.x)); return 1; }
    case 0x22: { const uint16_t lo = fetch16(); PUSH8(cpu.pb); IO(1); const uint8_t bank = fetch8(); PUSH16((uint16_t)(cpu.pc - 1)); cpu.pc = lo; cpu.pb = bank; return 1; }
    case 0x60: IO(3); cpu.pc = (uint16_t)(PULL16() + 1); return 1;
    case 0x6b: IO(2); cpu.pc = (uint16_t)(PULL16() + 1); cpu.pb = PULL8(); return 1;
    case 0x40: IO(2); P_SET(PULL8()); cpu.pc = PULL16(); if (!cpu.e) cpu.pb = PULL8(); return 1;
    case 0x00: fetch8(); snes_brk(); return 1;
    case 0x02: fetch8(); snes_cop(); return 1;
    case 0x42: fetch8(); return 0; /* WDM */
    case 0xea: IO(1); return 0;
    case 0xcb: IO(2); cpu.waiting = 1; return 1;
    case 0xdb: IO(2); cpu.stopped = 1; return 1;
    /* block moves: one byte per step, repeating the instruction until A wraps */
    case 0x54: case 0x44: {
        const uint8_t dst = fetch8(), src = fetch8();
        cpu.db = dst;
        WR8(((uint32_t)dst << 16) | cpu.y, RD8(((uint32_t)src << 16) | cpu.x));
        IO(2);
        if (op == 0x54) { cpu.x++; cpu.y++; } else { cpu.x--; cpu.y--; }
        snes_index_width();
        if (cpu.a-- != 0) { cpu.pc = (uint16_t)(cpu.pc - 3); return 0; }
        return 0;
    }
    default:
        break;
    }
    {
        static int told = 0;
        if (told++ < 8) fprintf(stderr, "[SNESRS] unhandled opcode $%02X at %02X:%04X\n", op, cpu.pb, (uint16_t)(cpu.pc - 1));
    }
    return 0;
#undef RMW
}
