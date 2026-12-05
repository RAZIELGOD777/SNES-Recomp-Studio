/* SNES Recomp Studio: the Super FX (GSU) coprocessor of Star Fox, Yoshi's
 * Island, Doom, Vortex, Stunt Race FX, Dirt Trax FX...
 *
 * The SNES starts it by writing R15's high byte ($301F); it runs until STOP.
 * Here it runs at once, inside that write (in slices when a program runs
 * long), and the SNES sees it stopped the next time it looks at SFR.
 * Memory as the GSU sees it: banks 00-3F ROM in 32 KB halves (LoROM), 40-5F
 * ROM in 64 KB banks, 70-71 the cartridge RAM (cart.sram). PLOT draws into
 * that RAM as SNES tiles (2, 4 or 8 bits per pixel). */
#include "snes.h"
#include "snesrt.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    uint16_t r[16];
    /* SFR */
    uint8_t z, cy, s, ov, g, alt1, alt2, b, irq;
    uint8_t pbr, rombr, rambr, cfgr, scbr, clsr, scmr, bramr;
    uint16_t cbr;
    uint8_t colr, por;
    uint8_t sreg, dreg;
    uint8_t pipe, r15mod;
    uint8_t rombuf;
    uint16_t ramaddr; /* the last RAM word address (SBK) */
    uint8_t cache[512];
    uint8_t valid[32];
} Gsu;
static Gsu g;
int snes_superfx;

/* ------------------------------------------------------------ memory ---- */
static inline uint32_t rom_mirror(uint32_t off) { return cart.rom_size ? off % cart.rom_size : 0; }
static inline uint8_t ram_rd(uint32_t a) { return cart.sram_size ? cart.sram[a % cart.sram_size] : 0; }
static inline void ram_wr(uint32_t a, uint8_t v) { if (cart.sram_size) cart.sram[a % cart.sram_size] = v; }

static uint8_t bus_read(uint32_t a) {
    const uint8_t bank = (uint8_t)(a >> 16) & 0x7f;
    const uint16_t addr = (uint16_t)a;
    if (bank < 0x40) return cart.rom[rom_mirror(((uint32_t)(bank & 0x3f) << 15) | (addr & 0x7fff))];
    if (bank < 0x60) return cart.rom[rom_mirror(((uint32_t)(bank & 0x1f) << 16) | addr)];
    if (bank >= 0x70 && bank <= 0x71) return ram_rd(((uint32_t)(bank & 1) << 16) | addr);
    return 0;
}

/* code goes through the 512-byte cache when it lies inside it */
static void cache_flush(void) { memset(g.valid, 0, sizeof(g.valid)); }
static uint8_t fetch(uint16_t pc) {
    const uint16_t off = (uint16_t)(pc - g.cbr);
    if (off < 512) {
        const int line = off >> 4;
        if (!g.valid[line]) {
            const uint16_t base = (uint16_t)(g.cbr + (line << 4));
            for (int i = 0; i < 16; i++) g.cache[(line << 4) + i] = bus_read(((uint32_t)g.pbr << 16) | (uint16_t)(base + i));
            g.valid[line] = 1;
        }
        return g.cache[off];
    }
    return bus_read(((uint32_t)g.pbr << 16) | pc);
}

static inline uint8_t ram8(uint16_t a) { return ram_rd(((uint32_t)g.rambr << 16) | a); }
static inline void wram8(uint16_t a, uint8_t v) { ram_wr(((uint32_t)g.rambr << 16) | a, v); }
static inline uint16_t ram16(uint16_t a) { g.ramaddr = a; return (uint16_t)(ram8(a) | (ram8(a ^ 1) << 8)); }
static inline void wram16(uint16_t a, uint16_t v) { g.ramaddr = a; wram8(a, (uint8_t)v); wram8(a ^ 1, (uint8_t)(v >> 8)); }

static inline void setr(int n, uint16_t v) {
    g.r[n] = v;
    if (n == 14) g.rombuf = bus_read(((uint32_t)g.rombr << 16) | v);
    else if (n == 15) g.r15mod = 1;
}
#define SR (g.r[g.sreg])
static inline void setdr(uint16_t v) { setr(g.dreg, v); }
static inline void flags_sz(uint16_t v) { g.s = (v & 0x8000) != 0; g.z = v == 0; }
static inline void reset_prefix(void) { g.alt1 = g.alt2 = 0; g.b = 0; g.sreg = g.dreg = 0; }

/* the pipeline: the byte after the one executing is already fetched */
static inline uint8_t pipe_next(void) {
    const uint8_t v = g.pipe;
    g.r[15]++;
    g.pipe = fetch(g.r[15]);
    g.r15mod = 0;
    return v;
}

/* ------------------------------------------------------------ pixels ---- */
static int bpp(void) { const int md = g.scmr & 3; return md == 0 ? 2 : md == 3 ? 8 : 4; }
static uint32_t tile_addr(uint8_t x, uint8_t y) {
    const int ht = (g.por & 0x10) ? 3 : (((g.scmr >> 2) & 1) | ((g.scmr >> 4) & 2));
    uint32_t cn;
    switch (ht) {
    case 0: cn = ((x & 0xf8) << 1) + ((y & 0xf8) >> 3); break;
    case 1: cn = ((x & 0xf8) << 1) + ((x & 0xf8) >> 1) + ((y & 0xf8) >> 3); break;
    case 2: cn = ((x & 0xf8) << 1) + (x & 0xf8) + ((y & 0xf8) >> 3); break;
    default: cn = ((y & 0x80) << 2) + ((x & 0x80) << 1) + ((y & 0x78) << 1) + ((x & 0x78) >> 3); break;
    }
    return (uint32_t)g.scbr * 1024u + cn * (uint32_t)(bpp() * 8) + (uint32_t)(y & 7) * 2;
}
static inline uint8_t color_of(uint8_t src) {
    if (g.por & 0x04) return (uint8_t)((g.colr & 0xf0) | (src >> 4));
    if (g.por & 0x08) return (uint8_t)((g.colr & 0xf0) | (src & 0x0f));
    return src;
}
static void plot(uint8_t x, uint8_t y) {
    uint8_t c = g.colr;
    const int md = g.scmr & 3;
    if ((g.por & 0x02) && md != 3) { if ((x ^ y) & 1) c >>= 4; c &= 0x0f; }
    if (!(g.por & 0x01)) {
        if (md == 3) { if (g.por & 0x08) { if (!(c & 0x0f)) return; } else if (!c) return; }
        else if (!(c & 0x0f)) return;
    }
    const uint32_t base = tile_addr(x, y);
    const uint8_t bit = (uint8_t)(0x80 >> (x & 7));
    const int n = bpp();
    for (int p = 0; p < n; p++) {
        const uint32_t a = base + ((p >> 1) << 4) + (p & 1);
        uint8_t v = ram_rd(a);
        if ((c >> p) & 1) v |= bit; else v &= (uint8_t)~bit;
        ram_wr(a, v);
    }
}
static uint8_t rpix(uint8_t x, uint8_t y) {
    const uint32_t base = tile_addr(x, y);
    const int sh = 7 - (x & 7);
    uint8_t c = 0;
    for (int p = 0; p < bpp(); p++) c |= (uint8_t)(((ram_rd(base + ((p >> 1) << 4) + (p & 1)) >> sh) & 1) << p);
    return c;
}

/* ------------------------------------------------------------ the CPU ---- */
void snes_cart_irq(int on);

static void op_stop(void) {
    if (!(g.cfgr & 0x80)) { g.irq = 1; snes_cart_irq(1); }
    g.g = 0;
    g.pipe = 0x01;
    reset_prefix();
}

/* one instruction; returns 0 once stopped */
static int step(void) {
    const uint8_t op = g.pipe;
    g.pipe = fetch(g.r[15]);
    g.r15mod = 0;
    const int alt = (g.alt2 << 1) | g.alt1;
    const int n = op & 15;
    switch (op >> 4) {
    case 0x0:
        switch (op) {
        case 0x00: op_stop(); return 0;
        case 0x01: reset_prefix(); break;
        case 0x02: if (g.cbr != (g.r[15] & 0xfff0)) { g.cbr = g.r[15] & 0xfff0; cache_flush(); } reset_prefix(); break;
        case 0x03: { const uint16_t s = SR; g.cy = s & 1; const uint16_t r = s >> 1; setdr(r); flags_sz(r); reset_prefix(); break; }
        case 0x04: { const uint16_t s = SR; const uint16_t r = (uint16_t)((s << 1) | g.cy); g.cy = s >> 15; setdr(r); flags_sz(r); reset_prefix(); break; }
        default: {
            const int8_t e = (int8_t)pipe_next();
            int c = 0;
            switch (op) {
            case 0x05: c = 1; break;
            case 0x06: c = (g.s ^ g.ov) == 0; break;
            case 0x07: c = (g.s ^ g.ov) != 0; break;
            case 0x08: c = !g.z; break;
            case 0x09: c = g.z; break;
            case 0x0a: c = !g.s; break;
            case 0x0b: c = g.s; break;
            case 0x0c: c = !g.cy; break;
            case 0x0d: c = g.cy; break;
            case 0x0e: c = !g.ov; break;
            case 0x0f: c = g.ov; break;
            }
            if (c) { g.r[15] = (uint16_t)(g.r[15] + e); g.r15mod = 1; }
            break;
        }
        }
        break;
    case 0x1:
        if (!g.b) g.dreg = (uint8_t)n;
        else { setr(n, SR); reset_prefix(); }
        break;
    case 0x2: g.sreg = g.dreg = (uint8_t)n; g.b = 1; break;
    case 0x3:
        if (n <= 11) { if (g.alt1) { g.ramaddr = g.r[n]; wram8(g.r[n], (uint8_t)SR); } else wram16(g.r[n], SR); reset_prefix(); }
        else if (n == 12) { g.r[12]--; flags_sz(g.r[12]); if (!g.z) { g.r[15] = g.r[13]; g.r15mod = 1; } reset_prefix(); }
        else if (n == 13) { g.b = 0; g.alt1 = 1; }
        else if (n == 14) { g.b = 0; g.alt2 = 1; }
        else { g.b = 0; g.alt1 = g.alt2 = 1; }
        break;
    case 0x4:
        if (n <= 11) { uint16_t v; if (g.alt1) { g.ramaddr = g.r[n]; v = ram8(g.r[n]); } else v = ram16(g.r[n]); setdr(v); reset_prefix(); }
        else if (n == 12) {
            if (!g.alt1) { plot((uint8_t)g.r[1], (uint8_t)g.r[2]); g.r[1]++; }
            else { const uint8_t c = rpix((uint8_t)g.r[1], (uint8_t)g.r[2]); setdr(c); flags_sz(c); }
            reset_prefix();
        } else if (n == 13) { const uint16_t s = SR; const uint16_t r = (uint16_t)((s >> 8) | (s << 8)); setdr(r); flags_sz(r); reset_prefix(); }
        else if (n == 14) { if (!g.alt1) g.colr = color_of((uint8_t)SR); else g.por = (uint8_t)SR; reset_prefix(); }
        else { const uint16_t r = (uint16_t)~SR; setdr(r); flags_sz(r); reset_prefix(); }
        break;
    case 0x5: {
        const uint16_t s = SR, x = (alt & 2) ? (uint16_t)n : g.r[n];
        const uint32_t r = (uint32_t)s + x + ((alt & 1) ? g.cy : 0);
        g.ov = ((~(s ^ x) & (x ^ r)) & 0x8000) != 0;
        g.cy = r >= 0x10000;
        setdr((uint16_t)r); flags_sz((uint16_t)r); reset_prefix();
        break;
    }
    case 0x6: {
        const uint16_t s = SR;
        const uint16_t x = (alt == 2) ? (uint16_t)n : g.r[n];
        const int32_t r = (int32_t)s - x - (alt == 1 ? !g.cy : 0);
        g.ov = (((s ^ x) & (s ^ (uint16_t)r)) & 0x8000) != 0;
        g.cy = r >= 0;
        flags_sz((uint16_t)r);
        if (alt != 3) setdr((uint16_t)r);
        reset_prefix();
        break;
    }
    case 0x7:
        if (n == 0) {
            const uint16_t r = (uint16_t)((g.r[7] & 0xff00) | (g.r[8] >> 8));
            g.ov = (r & 0xc0c0) != 0; g.s = (r & 0x8080) != 0; g.cy = (r & 0xe0e0) != 0; g.z = (r & 0xf0f0) != 0;
            setdr(r);
        } else {
            uint16_t x = (alt & 2) ? (uint16_t)n : g.r[n];
            if (alt & 1) x = (uint16_t)~x;
            const uint16_t r = SR & x;
            setdr(r); flags_sz(r);
        }
        reset_prefix();
        break;
    case 0x8: {
        const uint16_t x = (alt & 2) ? (uint16_t)n : g.r[n];
        uint16_t r;
        if (alt & 1) r = (uint16_t)((uint8_t)SR * (uint8_t)x);
        else r = (uint16_t)((int8_t)SR * (int8_t)x);
        setdr(r); flags_sz(r); reset_prefix();
        break;
    }
    case 0x9:
        switch (op) {
        case 0x90: wram16(g.ramaddr, SR); reset_prefix(); break;
        case 0x91: case 0x92: case 0x93: case 0x94: setr(11, (uint16_t)(g.r[15] + n)); reset_prefix(); break;
        case 0x95: { const uint16_t r = (uint16_t)(int16_t)(int8_t)SR; setdr(r); flags_sz(r); reset_prefix(); break; }
        case 0x96: {
            const uint16_t s = SR; g.cy = s & 1;
            uint16_t r = (uint16_t)((int16_t)s >> 1);
            if (g.alt1) r = (uint16_t)(r + ((uint32_t)(s + 1) >> 16));
            setdr(r); flags_sz(r); reset_prefix();
            break;
        }
        case 0x97: { const uint16_t s = SR; const uint16_t r = (uint16_t)((g.cy << 15) | (s >> 1)); g.cy = s & 1; setdr(r); flags_sz(r); reset_prefix(); break; }
        case 0x9e: { const uint16_t r = SR & 0xff; setdr(r); g.s = (r & 0x80) != 0; g.z = r == 0; reset_prefix(); break; }
        case 0x9f: {
            const int32_t r = (int32_t)(int16_t)SR * (int16_t)g.r[6];
            if (g.alt1) setr(4, (uint16_t)r);
            const uint16_t hi = (uint16_t)((uint32_t)r >> 16);
            setdr(hi); g.cy = ((uint32_t)r >> 15) & 1; flags_sz(hi); reset_prefix();
            break;
        }
        default: /* 98-9D: JMP / LJMP */
            if (!g.alt1) { g.r[15] = g.r[n]; g.r15mod = 1; }
            else { g.pbr = (uint8_t)(g.r[n] & 0x7f); g.r[15] = SR; g.r15mod = 1; g.cbr = g.r[15] & 0xfff0; cache_flush(); }
            reset_prefix();
            break;
        }
        break;
    case 0xa: {
        const uint8_t imm = pipe_next();
        if (alt == 1) setr(n, ram16((uint16_t)(imm << 1)));
        else if (alt == 2) wram16((uint16_t)(imm << 1), g.r[n]);
        else setr(n, (uint16_t)(int16_t)(int8_t)imm);
        reset_prefix();
        break;
    }
    case 0xb:
        if (!g.b) g.sreg = (uint8_t)n;
        else {
            const uint16_t v = g.r[n];
            setdr(v); g.ov = (v & 0x80) != 0; g.s = (v & 0x8000) != 0; g.z = v == 0;
            reset_prefix();
        }
        break;
    case 0xc:
        if (n == 0) { const uint16_t r = SR >> 8; setdr(r); g.s = (r & 0x80) != 0; g.z = r == 0; }
        else {
            const uint16_t x = (alt & 2) ? (uint16_t)n : g.r[n];
            const uint16_t r = (alt & 1) ? (SR ^ x) : (SR | x);
            setdr(r); flags_sz(r);
        }
        reset_prefix();
        break;
    case 0xd:
        if (n < 15) { setr(n, (uint16_t)(g.r[n] + 1)); flags_sz(g.r[n]); }
        else if (alt == 2) g.rambr = (uint8_t)(SR & 1);
        else if (alt == 3) g.rombr = (uint8_t)(SR & 0x7f);
        else g.colr = color_of(g.rombuf);
        reset_prefix();
        break;
    case 0xe:
        if (n < 15) { setr(n, (uint16_t)(g.r[n] - 1)); flags_sz(g.r[n]); }
        else {
            const uint8_t b = g.rombuf;
            uint16_t r;
            if (alt == 0) r = b;
            else if (alt == 1) r = (uint16_t)((b << 8) | (SR & 0xff));
            else if (alt == 2) r = (uint16_t)((SR & 0xff00) | b);
            else r = (uint16_t)(int16_t)(int8_t)b;
            setdr(r);
        }
        reset_prefix();
        break;
    case 0xf: {
        const uint8_t lo = pipe_next(), hi = pipe_next();
        const uint16_t v = (uint16_t)(lo | (hi << 8));
        if (alt == 1) setr(n, ram16(v));
        else if (alt == 2) wram16(v, g.r[n]);
        else setr(n, v);
        reset_prefix();
        break;
    }
    }
    if (!g.r15mod) g.r[15]++;
    return 1;
}

/* run until STOP or a budget runs out (it then goes on next time the SNES looks) */
static void run(uint32_t budget) {
    while (g.g && budget--) if (!step()) break;
}
static void go(void) {
    g.g = 1;
    run(40000000u);
}

/* ---------------------------------------------------------- SNES side ---- */
static uint16_t sfr(void) {
    return (uint16_t)((g.z << 1) | (g.cy << 2) | (g.s << 3) | (g.ov << 4) | (g.g << 5) |
                      (g.alt1 << 8) | (g.alt2 << 9) | (g.b << 12) | (g.irq << 15));
}

uint8_t superfx_read(uint16_t a) {
    if (a >= 0x3100 && a < 0x3300) return g.cache[(a - 0x3100 + g.cbr) & 0x1ff];
    if (a >= 0x3300) return 0;
    a = (uint16_t)(0x3000 | (a & 0xff));
    if (a < 0x3020) return (uint8_t)(g.r[(a >> 1) & 15] >> ((a & 1) * 8));
    switch (a) {
    case 0x3030: if (g.g) run(4000000u); return (uint8_t)sfr();
    case 0x3031: { const uint8_t v = (uint8_t)(sfr() >> 8); g.irq = 0; snes_cart_irq(0); return v; }
    case 0x3034: return g.pbr;
    case 0x3036: return g.rombr;
    case 0x303b: return 0x04;
    case 0x303c: return g.rambr;
    case 0x303e: return (uint8_t)g.cbr;
    case 0x303f: return (uint8_t)(g.cbr >> 8);
    }
    return 0;
}

void superfx_write(uint16_t a, uint8_t v) {
    if (a >= 0x3100 && a < 0x3300) {
        const uint16_t off = (uint16_t)((a - 0x3100 + g.cbr) & 0x1ff);
        g.cache[off] = v;
        if ((a & 15) == 15) g.valid[off >> 4] = 1;
        return;
    }
    if (a >= 0x3300) return;
    a = (uint16_t)(0x3000 | (a & 0xff));
    if (a < 0x3020) {
        const int n = (a >> 1) & 15;
        if (a & 1) g.r[n] = (uint16_t)((g.r[n] & 0xff) | (v << 8));
        else g.r[n] = (uint16_t)((g.r[n] & 0xff00) | v);
        if (n == 14) g.rombuf = bus_read(((uint32_t)g.rombr << 16) | g.r[14]);
        if (a == 0x301f) go();
        return;
    }
    switch (a) {
    case 0x3030: {
        const int was = g.g;
        g.z = (v >> 1) & 1; g.cy = (v >> 2) & 1; g.s = (v >> 3) & 1; g.ov = (v >> 4) & 1; g.g = (v >> 5) & 1;
        if (was && !g.g) { g.cbr = 0; cache_flush(); }
        else if (!was && g.g) go();
        break;
    }
    case 0x3031: g.alt1 = v & 1; g.alt2 = (v >> 1) & 1; g.b = (v >> 4) & 1; g.irq = (v >> 7) & 1; break;
    case 0x3033: g.bramr = v & 1; break;
    case 0x3034: g.pbr = v & 0x7f; cache_flush(); break;
    case 0x3037: g.cfgr = v; break;
    case 0x3038: g.scbr = v; break;
    case 0x3039: g.clsr = v & 1; break;
    case 0x303a: g.scmr = v; break;
    }
}

void superfx_reset(void) {
    memset(&g, 0, sizeof(g));
    g.pipe = 0x01;
}
