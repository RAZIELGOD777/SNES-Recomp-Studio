/* SNES Recomp Studio: the SA-1 board (Super Mario RPG, Kirby Super Star,
 * Kirby's Dream Land 3, PGA Tour 96...): a second 65816 at 10.74 MHz with
 * 2 KB of I-RAM, the BW-RAM, a ROM bank controller (Super MMC), DMA,
 * character conversion, an arithmetic unit, a bit-stream reader, a timer
 * and interrupts between the two CPUs.
 *
 * The SA-1 runs in the runtime's 65816 interpreter: its registers and its
 * own page tables are swapped in, it runs up to the main CPU's clock, and
 * they are swapped back. The main loop keeps the SNES CPU's slices short
 * on these boards so the two stay close. */
#include "snes.h"
#include "snesrt.h"
#include <stdio.h>
#include <string.h>

int snes_sa1;
extern uint8_t* g_rd_main[4096];
extern uint8_t* g_wr_main[4096];
extern uint8_t g_speed_main_slow[4096], g_speed_main_fast[4096];
void snes_cart_irq(int on);
uint16_t snes_vpos(void);
uint16_t snes_hpos(void);

static uint8_t* g_rd_sa1[4096];
static uint8_t* g_wr_sa1[4096];
static uint8_t g_speed_sa1[4096];
static uint8_t iram[0x1000]; /* 2 KB, plus the unused half of the 4 KB page */
static uint8_t g_dummy_rd[0x1000];
static Cpu sa1cpu;
static int g_on_sa1;

static struct {
    /* SNES -> SA-1 */
    uint8_t ccnt, sie, cie;
    uint16_t crv, cnv, civ;
    /* SA-1 -> SNES */
    uint8_t scnt;
    uint16_t snv, siv;
    /* flags */
    uint8_t snes_irq, snes_chdma_irq;          /* SFR bits 7 and 5 */
    uint8_t sa1_irq, sa1_timer_irq, sa1_dma_irq, sa1_nmi; /* CFR bits 7, 6, 5, 4 */
    uint8_t nmi_edge;
    /* timer */
    uint8_t tmc; uint16_t hcnt, vcnt; int timer_fired_line;
    /* MMC */
    uint8_t cxb, dxb, exb, fxb, bmaps, bmap;
    /* DMA */
    uint8_t dcnt, cdma; uint32_t sda, dda; uint16_t dtc; uint8_t bbf; uint8_t brf[16]; int cc_line; int cc1_active;
    /* math */
    uint8_t mcnt; uint16_t ma, mb; uint64_t mr; uint8_t of;
    /* bit reader */
    uint8_t vbd; uint32_t vda; int vbit;
} s;

/* ---------------------------------------------------------- memory ---- */
static inline uint32_t rom_off(uint32_t block, uint32_t off) {
    const uint32_t o = (block << 20) | off;
    return cart.rom_size ? o % cart.rom_size : 0;
}
/* ROM byte at a CPU address through the Super MMC (both CPUs see the same) */
static uint8_t* rom_ptr(uint8_t bank, uint16_t addr) {
    const uint32_t lo = ((uint32_t)(bank & 0x1f) << 15) | (addr & 0x7fff);
    if ((bank & 0x40) == 0) {
        if (addr < 0x8000) return NULL;
        switch (bank & 0xe0) {
        case 0x00: return cart.rom + rom_off((s.cxb & 0x80) ? (s.cxb & 7) : 0, lo);
        case 0x20: return cart.rom + rom_off((s.dxb & 0x80) ? (s.dxb & 7) : 1, lo);
        case 0x80: return cart.rom + rom_off((s.exb & 0x80) ? (s.exb & 7) : 2, lo);
        case 0xa0: return cart.rom + rom_off((s.fxb & 0x80) ? (s.fxb & 7) : 3, lo);
        }
        return NULL;
    }
    const uint32_t hi = ((uint32_t)(bank & 0x0f) << 16) | addr;
    switch (bank & 0xf0) {
    case 0xc0: return cart.rom + rom_off(s.cxb & 7, hi);
    case 0xd0: return cart.rom + rom_off(s.dxb & 7, hi);
    case 0xe0: return cart.rom + rom_off(s.exb & 7, hi);
    case 0xf0: return cart.rom + rom_off(s.fxb & 7, hi);
    }
    return NULL;
}
static inline uint8_t* bwram(uint32_t off) { return cart.sram + (cart.sram_size ? off % cart.sram_size : 0); }

/* build both CPUs' page tables (again when a bank register changes) */
void sa1_map_all(void) {
    for (int bank = 0; bank < 256; bank++) {
        for (int page = 0; page < 16; page++) {
            const int i = (bank << 4) | page;
            const uint16_t addr = (uint16_t)(page << 12);
            const int sys = (bank & 0x40) == 0;
            uint8_t *mr = NULL, *mw = NULL, *sr = NULL, *sw = NULL;
            int mspeed = 8;
            if (bank == 0x7e || bank == 0x7f) { mr = mw = snes_wram + ((bank & 1) << 16) + addr; sr = g_dummy_rd; }
            else if (sys) {
                if (page < 2) { mr = mw = snes_wram + addr; if (page == 0) sr = sw = iram; else sr = g_dummy_rd; }
                else if (page == 3) { mr = mw = sr = sw = iram; mspeed = 6; }
                else if (page == 2 || page == 4 || page == 5) { mspeed = 6; if (page != 2) sr = g_dummy_rd; }
                else if (page == 6 || page == 7) {
                    mr = mw = bwram((uint32_t)(s.bmaps & 0x1f) * 0x2000 + (addr - 0x6000));
                    if (!(s.bmap & 0x80)) sr = sw = bwram((uint32_t)(s.bmap & 0x7f) * 0x2000 + (addr - 0x6000));
                } else { mr = sr = rom_ptr((uint8_t)bank, addr); mspeed = 8; }
            } else if ((bank & 0xf0) == 0x40) { mr = mw = sr = sw = bwram(((uint32_t)(bank & 0x0f) << 16) | addr); }
            else if ((bank & 0xf0) == 0x60) { /* the BW-RAM as a bitmap: SA-1 only, through I/O */ }
            else if (bank >= 0xc0) { mr = sr = rom_ptr((uint8_t)bank, addr); mspeed = 6; }
            if (s.cc1_active && mr && mr >= cart.sram && mr < cart.sram + cart.sram_size) mr = NULL; /* type 1 conversion: reads through I/O */
            g_rd_main[i] = mr; g_wr_main[i] = mw;
            g_rd_sa1[i] = sr; g_wr_sa1[i] = sw;
            g_speed_main_slow[i] = (uint8_t)mspeed;
            g_speed_main_fast[i] = (uint8_t)((bank >= 0x80 && mr && !mw) ? 6 : mspeed);
            g_speed_sa1[i] = 2;
        }
    }
}

/* ----------------------------------------------------- interrupts ---- */
static void enter(uint16_t vec) {
    cpu.waiting = 0;
    IO(2);
    if (!cpu.e) PUSH8(cpu.pb);
    PUSH16(cpu.pc);
    PUSH8((uint8_t)(cpu.e ? (P_GET() & ~0x10) : P_GET()));
    cpu.i = 1; cpu.dec = 0; cpu.pb = 0;
    cpu.pc = vec;
}
static void update_snes_irq(void) {
    snes_cart_irq(((s.sie & 0x80) && s.snes_irq) || ((s.sie & 0x20) && s.snes_chdma_irq));
}
static int sa1_irq_line(void) {
    return ((s.cie & 0x80) && s.sa1_irq) || ((s.cie & 0x40) && s.sa1_timer_irq) || ((s.cie & 0x20) && s.sa1_dma_irq);
}
/* the main CPU's NMI / IRQ vectors: the SA-1 can supply them */
int sa1_snes_vector(int nmi, uint16_t* vec) {
    if (nmi && (s.scnt & 0x10)) { *vec = s.snv; return 1; }
    if (!nmi && (s.scnt & 0x40)) { *vec = s.siv; return 1; }
    return 0;
}
void sa1_snes_enter(uint16_t vec) { enter(vec); }

/* -------------------------------------------------------------- DMA ---- */
static uint8_t dma_src(uint32_t a) {
    switch (s.dcnt & 3) {
    case 0: { const uint8_t* p = rom_ptr((uint8_t)(a >> 16), (uint16_t)a); return p ? *p : 0; }
    case 1: return *bwram(a & 0xfffff);
    default: return iram[a & 0x7ff];
    }
}
static void dma_normal(void) {
    for (uint32_t k = 0; k < s.dtc; k++) {
        const uint8_t v = dma_src(s.sda + k);
        if (s.dcnt & 4) *bwram((s.dda + k) & 0xfffff) = v;
        else iram[(s.dda + k) & 0x7ff] = v;
    }
    s.sa1_dma_irq = 1;
}
static void dma_cc2(void) {
    const int cb = s.cdma & 3;
    const uint8_t* brf = &s.brf[(s.cc_line & 1) << 3];
    const int bpp = 2 << (2 - cb);
    uint32_t a = s.dda & 0x7ff;
    a &= ~((1u << (7 - cb)) - 1);
    a += (uint32_t)((s.cc_line & 8) * bpp);
    a += (uint32_t)((s.cc_line & 7) * 2);
    for (int b = 0; b < bpp; b++) {
        uint8_t out = 0;
        for (int bit = 0; bit < 8; bit++) out |= (uint8_t)(((brf[bit] >> b) & 1) << (7 - bit));
        iram[(a + ((b & 6) << 3) + (b & 1)) & 0x7ff] = out;
    }
    s.cc_line = (s.cc_line + 1) & 15;
}
/* type 1: the SNES DMA reads BW-RAM; it gets tiles converted from the bitmap there */
static uint8_t dma_cc1_read(uint32_t a) {
    const int cb = s.cdma & 3, size = (s.cdma >> 2) & 7;
    const uint32_t charmask = (1u << (6 - cb)) - 1;
    if ((a & charmask) == 0) {
        const int bpp = 2 << (2 - cb);
        const uint32_t bpl = (uint32_t)((8 << size) >> cb);
        const uint32_t bwmask = cart.sram_size - 1;
        const uint32_t tile = ((a - s.sda) & bwmask) >> (6 - cb);
        const uint32_t ty = tile >> size, tx = tile & ((1u << size) - 1);
        uint32_t bw = s.sda + ty * 8 * bpl + tx * (uint32_t)bpp;
        for (int y = 0; y < 8; y++) {
            uint64_t data = 0;
            for (int b = 0; b < bpp; b++) data |= (uint64_t)*bwram((bw + b) & bwmask) << (b << 3);
            bw += bpl;
            uint8_t out[8] = { 0 };
            for (int x = 0; x < 8; x++) {
                out[0] |= (uint8_t)((data & 1) << (7 - x)); data >>= 1;
                out[1] |= (uint8_t)((data & 1) << (7 - x)); data >>= 1;
                if (cb == 2) continue;
                out[2] |= (uint8_t)((data & 1) << (7 - x)); data >>= 1;
                out[3] |= (uint8_t)((data & 1) << (7 - x)); data >>= 1;
                if (cb == 1) continue;
                for (int p = 4; p < 8; p++) { out[p] |= (uint8_t)((data & 1) << (7 - x)); data >>= 1; }
            }
            for (int b = 0; b < bpp; b++) iram[(s.dda + (y << 1) + ((b & 6) << 3) + (b & 1)) & 0x7ff] = out[b];
        }
    }
    return iram[(s.dda + (a & charmask)) & 0x7ff];
}

/* --------------------------------------------------------- registers ---- */
static uint32_t vbits(void) {
    uint32_t v = 0;
    for (int k = 0; k < 3; k++) { const uint8_t* p = rom_ptr((uint8_t)((s.vda + k) >> 16), (uint16_t)(s.vda + k)); v |= (uint32_t)(p ? *p : 0) << (8 * k); }
    return v >> s.vbit;
}
static void vadvance(void) {
    const int len = (s.vbd & 15) ? (s.vbd & 15) : 16;
    s.vbit += len;
    s.vda += (uint32_t)(s.vbit >> 3);
    s.vbit &= 7;
}

static void reg_write(uint16_t a, uint8_t v) {
    switch (a) {
    case 0x2200: {
        const uint8_t old = s.ccnt;
        s.ccnt = v;
        if ((old & 0x20) && !(v & 0x20)) { /* reset released: start at CRV */
            memset(&sa1cpu, 0, sizeof(sa1cpu));
            sa1cpu.e = 1; sa1cpu.mf = 1; sa1cpu.xf = 1; sa1cpu.i = 1; sa1cpu.s = 0x01ff;
            sa1cpu.pc = s.crv; sa1cpu.cyc = cpu.cyc;
        }
        if (v & 0x80) s.sa1_irq = 1;
        if (v & 0x10) { s.sa1_nmi = 1; if (s.cie & 0x10) s.nmi_edge = 1; }
        break;
    }
    case 0x2201: s.sie = v; update_snes_irq(); break;
    case 0x2202: if (v & 0x80) s.snes_irq = 0; if (v & 0x20) s.snes_chdma_irq = 0; update_snes_irq(); break;
    case 0x2203: s.crv = (uint16_t)((s.crv & 0xff00) | v); break;
    case 0x2204: s.crv = (uint16_t)((s.crv & 0xff) | (v << 8)); break;
    case 0x2205: s.cnv = (uint16_t)((s.cnv & 0xff00) | v); break;
    case 0x2206: s.cnv = (uint16_t)((s.cnv & 0xff) | (v << 8)); break;
    case 0x2207: s.civ = (uint16_t)((s.civ & 0xff00) | v); break;
    case 0x2208: s.civ = (uint16_t)((s.civ & 0xff) | (v << 8)); break;
    case 0x2209: s.scnt = v; if (v & 0x80) s.snes_irq = 1; update_snes_irq(); break;
    case 0x220a: s.cie = v; break;
    case 0x220b: if (v & 0x80) s.sa1_irq = 0; if (v & 0x40) s.sa1_timer_irq = 0; if (v & 0x20) s.sa1_dma_irq = 0; if (v & 0x10) s.sa1_nmi = 0; break;
    case 0x220c: s.snv = (uint16_t)((s.snv & 0xff00) | v); break;
    case 0x220d: s.snv = (uint16_t)((s.snv & 0xff) | (v << 8)); break;
    case 0x220e: s.siv = (uint16_t)((s.siv & 0xff00) | v); break;
    case 0x220f: s.siv = (uint16_t)((s.siv & 0xff) | (v << 8)); break;
    case 0x2210: s.tmc = v; break;
    case 0x2211: s.timer_fired_line = -1; break;
    case 0x2212: s.hcnt = (uint16_t)((s.hcnt & 0x100) | v); break;
    case 0x2213: s.hcnt = (uint16_t)((s.hcnt & 0xff) | ((v & 1) << 8)); break;
    case 0x2214: s.vcnt = (uint16_t)((s.vcnt & 0x100) | v); break;
    case 0x2215: s.vcnt = (uint16_t)((s.vcnt & 0xff) | ((v & 1) << 8)); break;
    case 0x2220: s.cxb = v; sa1_map_all(); break;
    case 0x2221: s.dxb = v; sa1_map_all(); break;
    case 0x2222: s.exb = v; sa1_map_all(); break;
    case 0x2223: s.fxb = v; sa1_map_all(); break;
    case 0x2224: s.bmaps = v; sa1_map_all(); break;
    case 0x2225: s.bmap = v; sa1_map_all(); break;
    case 0x2230: s.dcnt = v; if (!(v & 0x80)) s.cc_line = 0; break;
    case 0x2231:
        s.cdma = v;
        if ((v & 0x80) && s.cc1_active) { s.cc1_active = 0; sa1_map_all(); } /* conversion done */
        break;
    case 0x2232: s.sda = (s.sda & 0xffff00) | v; break;
    case 0x2233: s.sda = (s.sda & 0xff00ff) | ((uint32_t)v << 8); break;
    case 0x2234: s.sda = (s.sda & 0x00ffff) | ((uint32_t)v << 16); break;
    case 0x2235: s.dda = (s.dda & 0xffff00) | v; break;
    case 0x2236:
        s.dda = (s.dda & 0xff00ff) | ((uint32_t)v << 8);
        if ((s.dcnt & 0x80) && !(s.dcnt & 4)) {
            if (!(s.dcnt & 0x20)) dma_normal();
            else if (s.dcnt & 0x10) { s.cc1_active = 1; s.snes_chdma_irq = 1; update_snes_irq(); sa1_map_all(); }
        }
        break;
    case 0x2237:
        s.dda = (s.dda & 0x00ffff) | ((uint32_t)v << 16);
        if ((s.dcnt & 0x80) && (s.dcnt & 4) && !(s.dcnt & 0x20)) dma_normal();
        break;
    case 0x2238: s.dtc = (uint16_t)((s.dtc & 0xff00) | v); break;
    case 0x2239: s.dtc = (uint16_t)((s.dtc & 0xff) | (v << 8)); break;
    case 0x223f: s.bbf = v; break;
    case 0x2250: s.mcnt = v; if (v & 2) s.mr = 0; break;
    case 0x2251: s.ma = (uint16_t)((s.ma & 0xff00) | v); break;
    case 0x2252: s.ma = (uint16_t)((s.ma & 0xff) | (v << 8)); break;
    case 0x2253: s.mb = (uint16_t)((s.mb & 0xff00) | v); break;
    case 0x2254:
        s.mb = (uint16_t)((s.mb & 0xff) | (v << 8));
        if (!(s.mcnt & 1)) {
            const int64_t p = (int64_t)(int16_t)s.ma * (int16_t)s.mb;
            if (!(s.mcnt & 2)) s.mr = (uint64_t)p & 0xffffffffffull;
            else { s.mr = (s.mr + (uint64_t)p); s.of = (s.mr >> 40) & 1; s.mr &= 0xffffffffffull; }
            s.mb = 0;
        } else {
            const int16_t dividend = (int16_t)s.ma; const uint16_t divisor = s.mb;
            uint16_t rem, quo;
            if (divisor) {
                rem = dividend >= 0 ? (uint16_t)(dividend % divisor) : (uint16_t)((dividend % (int32_t)divisor + divisor) % divisor);
                quo = (uint16_t)((dividend - (int32_t)rem) / (int32_t)divisor);
            } else { rem = 0; quo = 0; }
            s.mr = ((uint64_t)rem << 16) | quo;
            s.ma = 0; s.mb = 0;
        }
        break;
    case 0x2258: s.vbd = v; if (!(v & 0x80)) vadvance(); break;
    case 0x2259: s.vda = (s.vda & 0xffff00) | v; break;
    case 0x225a: s.vda = (s.vda & 0xff00ff) | ((uint32_t)v << 8); break;
    case 0x225b: s.vda = (s.vda & 0x00ffff) | ((uint32_t)v << 16); s.vbit = 0; break;
    default:
        if (a >= 0x2240 && a <= 0x224f) {
            s.brf[a & 15] = v;
            if ((a & 7) == 7 && (s.dcnt & 0xb0) == 0xa0) dma_cc2();
        }
        break;
    }
}

static uint8_t reg_read(uint16_t a) {
    switch (a) {
    case 0x2300: return (uint8_t)((s.snes_irq << 7) | (s.scnt & 0x40) | (s.snes_chdma_irq << 5) | (s.scnt & 0x10) | (s.scnt & 0x0f));
    case 0x2301: return (uint8_t)((s.sa1_irq << 7) | (s.sa1_timer_irq << 6) | (s.sa1_dma_irq << 5) | (s.sa1_nmi << 4) | (s.ccnt & 0x0f));
    case 0x2302: return (uint8_t)snes_hpos(); case 0x2303: return (uint8_t)(snes_hpos() >> 8);
    case 0x2304: return (uint8_t)snes_vpos(); case 0x2305: return (uint8_t)(snes_vpos() >> 8);
    case 0x2306: return (uint8_t)s.mr; case 0x2307: return (uint8_t)(s.mr >> 8); case 0x2308: return (uint8_t)(s.mr >> 16);
    case 0x2309: return (uint8_t)(s.mr >> 24); case 0x230a: return (uint8_t)(s.mr >> 32);
    case 0x230b: return (uint8_t)(s.of << 7);
    case 0x230c: return (uint8_t)vbits();
    case 0x230d: { const uint8_t r = (uint8_t)(vbits() >> 8); if (s.vbd & 0x80) vadvance(); return r; }
    case 0x230e: return 0x23;
    }
    return 0;
}

/* the I/O path of either CPU: returns 1 when it is ours */
int sa1_io_read(uint32_t a, uint8_t* out) {
    const uint8_t bank = (uint8_t)(a >> 16);
    const uint16_t off = (uint16_t)a;
    if ((bank & 0xf0) == 0x60 && g_on_sa1) { /* bitmap view */
        const uint32_t x = ((uint32_t)(bank & 0x0f) << 16) | off;
        if (s.bbf & 0x80) { *out = (uint8_t)((*bwram(x >> 2) >> ((x & 3) * 2)) & 3); }
        else { *out = (uint8_t)((*bwram(x >> 1) >> ((x & 1) * 4)) & 15); }
        return 1;
    }
    if (!g_on_sa1 && s.cc1_active && ((bank & 0xf0) == 0x40 || ((bank & 0x40) == 0 && off >= 0x6000 && off < 0x8000))) {
        const uint32_t x = (bank & 0x40) ? (((uint32_t)(bank & 0x0f) << 16) | off) : ((uint32_t)(s.bmaps & 0x1f) * 0x2000 + (off - 0x6000));
        *out = dma_cc1_read(x);
        return 1;
    }
    if ((bank & 0x40) == 0 && off >= 0x2200 && off < 0x2400) { *out = off >= 0x2300 ? reg_read(off) : 0; return 1; }
    if (g_on_sa1) { *out = 0; return 1; } /* the SA-1 has no PPU, APU or $42xx */
    return 0;
}
int sa1_io_write(uint32_t a, uint8_t v) {
    const uint8_t bank = (uint8_t)(a >> 16);
    const uint16_t off = (uint16_t)a;
    if ((bank & 0xf0) == 0x60 && g_on_sa1) {
        const uint32_t x = ((uint32_t)(bank & 0x0f) << 16) | off;
        if (s.bbf & 0x80) { uint8_t* p = bwram(x >> 2); const int sh = (x & 3) * 2; *p = (uint8_t)((*p & ~(3 << sh)) | ((v & 3) << sh)); }
        else { uint8_t* p = bwram(x >> 1); const int sh = (x & 1) * 4; *p = (uint8_t)((*p & ~(15 << sh)) | ((v & 15) << sh)); }
        return 1;
    }
    if ((bank & 0x40) == 0 && off >= 0x2200 && off < 0x2300) { reg_write(off, v); return 1; }
    if (g_on_sa1) return 1;
    return 0;
}

/* --------------------------------------------------------- running ---- */
static void timer_check(void) {
    if (!(s.tmc & 3)) return;
    const int line = snes_vpos();
    if (line == s.timer_fired_line) return;
    int fire = 0;
    if ((s.tmc & 3) == 3) fire = line == s.vcnt && snes_hpos() >= s.hcnt;
    else if (s.tmc & 2) fire = line == s.vcnt;
    else fire = snes_hpos() >= s.hcnt;
    if (fire) { s.timer_fired_line = line; s.sa1_timer_irq = 1; }
}

void sa1_run_to(uint64_t until) {
    if (s.ccnt & 0x60) { sa1cpu.cyc = until; return; } /* held in reset or waiting */
    if (sa1cpu.cyc >= until) return;
    const Cpu main = cpu;
    const uint8_t* speed = snes_speed;
    cpu = sa1cpu;
    snes_rd_page = g_rd_sa1; snes_wr_page = g_wr_sa1; snes_speed = g_speed_sa1;
    g_on_sa1 = 1;
    while (cpu.cyc < until) {
        timer_check();
        if (s.nmi_edge) { s.nmi_edge = 0; enter(s.cnv); }
        else if (sa1_irq_line()) {
            if (!cpu.i) enter(s.civ);
            else if (cpu.waiting) cpu.waiting = 0;
        }
        if (cpu.waiting || cpu.stopped) { cpu.cyc = until; break; }
        for (int k = 0; k < 32 && cpu.cyc < until; k++) {
            if (snes_interp_step()) break;
            if (cpu.waiting || cpu.stopped) break;
        }
    }
    g_on_sa1 = 0;
    sa1cpu = cpu;
    cpu = main;
    snes_rd_page = g_rd_main; snes_wr_page = g_wr_main; snes_speed = speed;
}

void sa1_reset(void) {
    memset(&s, 0, sizeof(s));
    s.ccnt = 0x20; /* the SA-1 starts held in reset */
    s.dxb = 1; s.exb = 2; s.fxb = 3;
    s.timer_fired_line = -1;
    memset(&sa1cpu, 0, sizeof(sa1cpu));
    memset(iram, 0, sizeof(iram));
    sa1_map_all();
}
