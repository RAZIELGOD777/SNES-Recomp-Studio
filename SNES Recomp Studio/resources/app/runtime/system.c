/* SNES Recomp Studio: cartridge, memory map, CPU-side I/O ($42xx/$43xx),
 * DMA/HDMA, timing, interrupts and the frame loop that runs recompiled
 * blocks (or the interpreter for code no block covers). */
#include "snes.h"
#include "snesrt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Cart cart;
extern int snes_superfx;
extern int snes_dsp1, snes_dsp1_map;
static int snes_dsp4; /* the DSP-4: the DSP-1's ports, its own commands */
void dsp4_write(int dr, uint8_t v);
uint8_t dsp4_read(int dr);
void dsp4_reset(void);
extern int snes_obc1;
extern int snes_cx4;
extern int snes_sdd1;
extern int snes_dsp2;
extern int snes_st010;
int st010_is(uint32_t a);
uint8_t st010_read(uint32_t a);
void st010_write(uint32_t a, uint8_t v);
void st010_reset(void);
int dsp2_is(uint32_t a);
void dsp2_write(uint8_t v);
uint8_t dsp2_read(void);
void dsp2_reset(void);
extern uint8_t sdd1_r4800, sdd1_r4801, sdd1_mmc[4];
int sdd1_dma_start(int ch, uint32_t src);
uint8_t sdd1_dma_byte(void);
void sdd1_dma_end(int ch);
int sdd1_io_read(uint16_t a, uint8_t* v);
int sdd1_io_write(uint16_t a, uint8_t v);
void sdd1_reset(void);
uint8_t cx4_read(uint16_t a);
void cx4_write(uint16_t a, uint8_t v);
void cx4_reset(void);
uint8_t obc1_read(uint16_t a);
void obc1_write(uint16_t a, uint8_t v);
void obc1_reset(void);
int dsp1_which(uint32_t a);
uint8_t dsp1_read(int which);
void dsp1_write(int which, uint8_t v);
void dsp1_reset(void);
uint8_t superfx_read(uint16_t a);
void superfx_write(uint16_t a, uint8_t v);
void superfx_reset(void);
extern int snes_sa1;
void sa1_map_all(void);
void sa1_reset(void);
void sa1_run_to(uint64_t until);
int sa1_io_read(uint32_t a, uint8_t* out);
int sa1_io_write(uint32_t a, uint8_t v);
int sa1_snes_vector(int nmi, uint16_t* vec);
void sa1_snes_enter(uint16_t vec);
uint8_t snes_wram[0x20000];
uint16_t snes_pad[2];
int snes_interp_only;
uint64_t snes_stat_blocks, snes_stat_interp;
uint64_t snes_deadline;
int snes_was_cut;

uint8_t* g_rd_main[4096];
uint8_t* g_wr_main[4096];
uint8_t** snes_rd_page = g_rd_main;
uint8_t** snes_wr_page = g_wr_main;
uint8_t g_speed_main_slow[4096], g_speed_main_fast[4096];
#define g_speed_slow g_speed_main_slow
#define g_speed_fast g_speed_main_fast
const uint8_t* snes_speed = g_speed_slow;

static char g_rom_path[1024];

uint8_t snes_rd8(uint32_t a) { return RD8(a); }
uint8_t snes_rd8o(uint32_t a, uint8_t ob) {
    a &= 0xffffff;
    const uint8_t* p = snes_rd_page[a >> 12];
    if (p) { cpu.cyc += snes_speed[a >> 12]; return p[a & 0xfff]; }
    g_open_bus = ob;
    return RD8(a);
}
void snes_wr8(uint32_t a, uint8_t v) { WR8(a, v); }

/* ------------------------------------------------------------- cart ---- */
static uint32_t mirror(uint32_t addr, uint32_t size) {
    if (!size) return 0;
    uint32_t base = 0, mask = 1u << 24;
    while (addr >= size) {
        while (!(addr & mask)) mask >>= 1;
        addr -= mask;
        if (size > mask) { size -= mask; base += mask; }
        mask >>= 1;
    }
    return base + addr;
}

static int header_score(const uint8_t* rom, uint32_t size, uint32_t at, int want_mode) {
    if (at + 0x40 > size) return -100;
    const uint8_t* h = rom + at;
    int score = 0;
    const uint16_t reset = (uint16_t)(h[0x3c] | (h[0x3d] << 8));
    const uint16_t chk = (uint16_t)(h[0x1e] | (h[0x1f] << 8)), cmpl = (uint16_t)(h[0x1c] | (h[0x1d] << 8));
    if ((uint16_t)(chk + cmpl) == 0xffff) score += 4;
    const uint8_t mode = h[0x15] & ~0x10;
    if (mode == want_mode) score += 3;
    if (reset < 0x8000) return -100;
    score += 1;
    /* the first instruction at reset */
    uint32_t r = (want_mode == 0x20) ? ((at & ~0x7fffu) | (reset & 0x7fff)) : ((at & ~0xffffu) | reset);
    if (r < size) {
        const uint8_t op = rom[r];
        if (op == 0x78 || op == 0x18 || op == 0x38 || op == 0x9c || op == 0x4c || op == 0x5c || op == 0xc2 || op == 0xe2 || op == 0xa9 || op == 0xa2) score += 3;
        if (op == 0x00 || op == 0xff || op == 0xdb) score -= 4;
    }
    for (int i = 0; i < 21; i++) if (h[i] < 0x20 || h[i] > 0x7e) { score -= 1; break; }
    return score;
}

int snes_cart_load(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[SNESRS] cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* buf = (uint8_t*)malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); fprintf(stderr, "[SNESRS] cannot read %s\n", path); return 0; }
    fclose(f);
    uint32_t skip = (n % 1024 == 512) ? 512 : 0; /* copier header */
    cart.rom = buf + skip;
    cart.rom_size = (uint32_t)(n - skip);
    const int lo = header_score(cart.rom, cart.rom_size, 0x7fc0, 0x20);
    const int hi = header_score(cart.rom, cart.rom_size, 0xffc0, 0x21);
    const int ex = header_score(cart.rom, cart.rom_size, 0x40ffc0, 0x25);
    uint32_t hdr = 0x7fc0;
    cart.hirom = 0; cart.exhirom = 0;
    if (ex > lo && ex > hi && ex >= 4) { cart.exhirom = 1; cart.hirom = 1; hdr = 0x40ffc0; }
    else if (hi > lo) { cart.hirom = 1; hdr = 0xffc0; }
    /* Super FX boards are LoROM (a 2 MB one can look HiROM to the scores) */
    /* SA-1 boards: LoROM through the Super MMC */
    if (cart.rom_size > 0x7fd6 && (cart.rom[0x7fd6] == 0x34 || cart.rom[0x7fd6] == 0x35) && lo >= 0) { cart.hirom = 0; cart.exhirom = 0; hdr = 0x7fc0; }
    /* S-DD1 boards: LoROM, banks C0-FF through its bank controller */
    if (cart.rom_size > 0x7fd6 && (cart.rom[0x7fd6] == 0x43 || cart.rom[0x7fd6] == 0x45) && (cart.rom[0x7fd5] & 0xef) == 0x22) { cart.hirom = 0; cart.exhirom = 0; hdr = 0x7fc0; }
    if (cart.rom_size > 0x7fd6 && cart.rom[0x7fd6] >= 0x13 && cart.rom[0x7fd6] <= 0x1a && lo >= 0) { cart.hirom = 0; cart.exhirom = 0; hdr = 0x7fc0; }
    const uint8_t* h = cart.rom + hdr;
    memcpy(cart.title, h, 21);
    cart.title[21] = 0;
    for (int i = 20; i >= 0 && cart.title[i] == ' '; i--) cart.title[i] = 0;
    cart.fastrom = (h[0x15] & 0x10) != 0;
    const uint8_t chip = h[0x16];
    const uint8_t ramsz = h[0x18];
    cart.sram_size = (ramsz && ramsz <= 8) ? (1024u << ramsz) : 0;
    cart.region_pal = h[0x19] >= 0x02 && h[0x19] <= 0x0c;
    snes_superfx = chip >= 0x13 && chip <= 0x1a;
    if (snes_superfx) { cart.sram_size = 0x20000; fprintf(stderr, "[SNESRS] Super FX game: the GSU runs in the runtime\n"); }
    else if (chip == 0x34 || chip == 0x35) {
        snes_sa1 = 1;
        if (cart.sram_size < 0x800) cart.sram_size = 0x800;
        fprintf(stderr, "[SNESRS] SA-1 game: the second CPU runs in the runtime\n");
    }
    else if ((chip & 0xf0) == 0x30) fprintf(stderr, "[SNESRS] this game uses an SA-1 board this runtime does not know\n");
    else if (chip >= 0x03 && chip <= 0x05) {
        if (!strncmp(cart.title, "DUNGEON MASTER", 14)) { snes_dsp2 = 1; fprintf(stderr, "[SNESRS] DSP-2 game: the chip runs in the runtime\n"); }
        else if (!strncmp(cart.title, "TOP GEAR 3000", 13)) {
            snes_dsp1 = 1; snes_dsp4 = 1;
            snes_dsp1_map = cart.hirom ? 2 : cart.rom_size > 0x100000 ? 1 : 0;
            fprintf(stderr, "[SNESRS] DSP-4 game: the chip runs in the runtime\n");
        }
        else if (!strncmp(cart.title, "PLANETS CHAMP", 13) || !strncmp(cart.title, "SD\xb6\xde\xdd\xc0\xde\xd1", 7))
            fprintf(stderr, "[SNESRS] this game uses a DSP-2/3/4 chip, which is not supported yet\n");
        else {
            snes_dsp1 = 1;
            snes_dsp1_map = cart.hirom ? 2 : cart.rom_size > 0x100000 ? 1 : 0;
            fprintf(stderr, "[SNESRS] DSP-1 game: the math chip runs in the runtime\n");
        }
    }
    else if (chip == 0xf6 && !cart.hirom && cart.rom[hdr + 0x17] != 0x09) {
        snes_st010 = 1;
        cart.sram_size = 0x1000;
        fprintf(stderr, "[SNESRS] ST010 game: the chip runs in the runtime\n");
    }
    else if (chip == 0xf3 && !cart.hirom) {
        snes_cx4 = 1;
        fprintf(stderr, "[SNESRS] Cx4 game: the chip runs in the runtime\n");
    }
    else if (chip == 0x25 && !cart.hirom) {
        snes_obc1 = 1;
        if (cart.sram_size < 0x2000) cart.sram_size = 0x2000;
        fprintf(stderr, "[SNESRS] OBC-1 game: the sprite helper runs in the runtime\n");
    }
    else if ((chip == 0x43 || chip == 0x45) && !cart.hirom) {
        snes_sdd1 = 1;
        fprintf(stderr, "[SNESRS] S-DD1 game: the decompressor runs in the runtime\n");
    }
    else if ((chip & 0xf0) == 0x40) fprintf(stderr, "[SNESRS] this game uses the S-DD1 chip, which is not supported yet\n");
    cart.sram = (uint8_t*)calloc(1, cart.sram_size ? cart.sram_size : 1);
    fprintf(stderr, "[SNESRS] \"%s\": %s, %u KB ROM, %u KB SRAM%s\n", cart.title, cart.exhirom ? "ExHiROM" : cart.hirom ? "HiROM" : "LoROM",
            cart.rom_size / 1024, cart.sram_size / 1024, cart.fastrom ? ", FastROM" : "");
    return 1;
}

static void map_page(int bank, int page, uint8_t* rd, uint8_t* wr, int slow_speed, int fast_speed) {
    const int i = (bank << 4) | page;
    g_rd_main[i] = rd;
    g_wr_main[i] = wr;
    g_speed_slow[i] = (uint8_t)slow_speed;
    g_speed_fast[i] = (uint8_t)fast_speed;
}

static void map_superfx(void) {
    for (int bank = 0; bank < 256; bank++) {
        for (int page = 0; page < 16; page++) {
            const uint32_t addr = (uint32_t)page << 12;
            const int b = bank & 0x7f, sys = b < 0x40;
            uint8_t* rd = NULL; uint8_t* wr = NULL;
            if (bank == 0x7e || bank == 0x7f) rd = wr = snes_wram + ((bank & 1) << 16) + addr;
            else if (sys && page < 2) rd = wr = snes_wram + addr;
            else if (sys && (page == 6 || page == 7)) rd = wr = cart.sram + (addr - 0x6000);
            else if (sys && page >= 8) rd = cart.rom + mirror(((uint32_t)(b & 0x3f) << 15) | (addr & 0x7fff), cart.rom_size);
            else if (b >= 0x40 && b < 0x60) rd = cart.rom + mirror(((uint32_t)(b & 0x1f) << 16) | addr, cart.rom_size);
            else if (b == 0x70 || b == 0x71) rd = wr = cart.sram + ((uint32_t)(b & 1) << 16) + addr;
            map_page(bank, page, rd, wr, 8, (bank >= 0x80 && rd && !wr) ? 6 : 8);
        }
    }
}

static void map_sdd1(void) {
    for (int bank = 0; bank < 256; bank++) {
        for (int page = 0; page < 16; page++) {
            const uint32_t addr = (uint32_t)page << 12;
            const int sys = (bank & 0x40) == 0;
            uint8_t* rd = NULL; uint8_t* wr = NULL;
            if (bank == 0x7e || bank == 0x7f) rd = wr = snes_wram + ((bank & 1) << 16) + addr;
            else if (sys && page < 2) rd = wr = snes_wram + addr;
            else if (sys && page >= 8) {
                int b = bank;
                if ((b & 0x20) && (sdd1_mmc[(b & 0x80) ? 3 : 1] & 0x80)) b &= ~0x20;
                rd = cart.rom + mirror(((uint32_t)(b & 0x3f) << 15) | (addr & 0x7fff), cart.rom_size);
            } else if (sys && (page == 6 || page == 7) && cart.sram_size) rd = wr = cart.sram + ((addr - 0x6000) % cart.sram_size);
            else if ((bank & 0x7f) >= 0x70 && (bank & 0x7f) < 0x7e && !sys && cart.sram_size) rd = wr = cart.sram + ((((bank & 0x0f) << 15) | (addr & 0x7fff)) % cart.sram_size);
            else if (bank >= 0xc0) rd = cart.rom + mirror(((uint32_t)(sdd1_mmc[(bank >> 4) & 3] & 0xf) << 20) | ((uint32_t)(bank & 0x0f) << 16) | addr, cart.rom_size);
            map_page(bank, page, rd, wr, 8, (bank >= 0x80 && rd && !wr) ? 6 : 8);
        }
    }
}

void snes_map_memory(void) {
    if (snes_superfx) { map_superfx(); return; }
    if (snes_sdd1) { map_sdd1(); return; }
    if (snes_sa1) { sa1_map_all(); return; }
    for (int bank = 0; bank < 256; bank++) {
        const int fastbank = bank >= 0x80;
        for (int page = 0; page < 16; page++) {
            const uint32_t addr = (uint32_t)page << 12;
            uint8_t* rd = NULL;
            uint8_t* wr = NULL;
            int speed = 8;
            const int sys = (bank & 0x40) == 0; /* banks 00-3F, 80-BF */
            if (bank == 0x7e || bank == 0x7f) {
                rd = wr = snes_wram + ((bank & 1) << 16) + addr;
            } else if (sys && page < 2) {
                rd = wr = snes_wram + addr;
            } else if (sys && page >= 2 && page < 6) {
                speed = (page == 4) ? 6 : 6; /* $2000-$5FFF: I/O */
            } else {
                /* ROM / SRAM */
                uint32_t off = 0xffffffffu;
                if (!cart.hirom) {
                    if (page >= 8) off = ((bank & 0x7f) * 0x8000u) + (addr - 0x8000);
                    else if ((bank & 0x7f) >= 0x70 && (bank & 0x7f) <= 0x7d && cart.sram_size) {
                        rd = wr = cart.sram + mirror(((bank & 0x0f) * 0x8000u + addr), cart.sram_size);
                        rd = wr = cart.sram + (((bank & 0x0f) * 0x8000u + addr) % cart.sram_size);
                    } else if (!sys && (bank & 0x7f) < 0x70) off = ((bank & 0x7f) * 0x8000u) + addr;
                } else {
                    if (sys && (page == 6 || page == 7)) {
                        if ((bank & 0x7f) >= 0x20 && cart.sram_size)
                            rd = wr = cart.sram + ((((bank & 0x1f) * 0x2000u) + (addr - 0x6000)) % cart.sram_size);
                    } else if (!sys || page >= 8) {
                        off = ((bank & 0x3f) * 0x10000u) + addr;
                        if (cart.exhirom && !(bank & 0x80)) off += 0x400000;
                    }
                }
                if (off != 0xffffffffu && cart.rom_size) {
                    if (cart.sram_size && rd) {}
                    else rd = cart.rom + mirror(off, cart.rom_size);
                }
            }
            const int fast = (fastbank && page >= 8 && rd && !wr) || (fastbank && !sys && rd && !wr);
            if (snes_dsp1 && dsp1_which(((uint32_t)bank << 16) | addr)) { rd = wr = NULL; }
            if (snes_dsp2 && dsp2_is(((uint32_t)bank << 16) | addr)) { rd = wr = NULL; }
            if (snes_st010 && st010_is(((uint32_t)bank << 16) | addr)) { rd = wr = NULL; }
            if ((snes_obc1 || snes_cx4) && sys && (page == 6 || page == 7)) { rd = wr = NULL; }
            map_page(bank, page, rd, wr, speed, fast ? 6 : speed);
        }
    }
}

/* --------------------------------------------------------- CPU I/O ---- */
static uint8_t g_nmitimen, g_wrio = 0xff, g_wrmpya = 0xff, g_wrmpyb, g_memsel;
static uint16_t g_wrdiv = 0xffff, g_rddiv, g_rdmpy, g_htime = 0x1ff, g_vtime = 0x1ff;
static uint8_t g_rdnmi, g_timeup;
uint8_t g_open_bus;
static uint16_t g_joy[4];
static uint8_t g_pad_latch;
static uint16_t g_pad_shift[2];
static uint8_t g_hdmaen;
static int g_nmi_pending, g_irq_line;
static int g_nmi_hold; /* an NMI raised by a $4200 write: taken after one more instruction */
static int g_cart_irq; /* a coprocessor's IRQ (the Super FX at STOP) */
void snes_cart_irq(int on) { g_cart_irq = on; }
static int g_autojoy_busy_until;

typedef struct {
    uint8_t dmap, bbad, a1b, dasb, nltr;
    uint16_t a1t, das, a2a;
    uint8_t unused;
    int hdma_active, do_transfer;
} Dma;
static Dma dma[8];

/* timing */
#define LINE_CLOCKS 1364
static uint64_t g_frame_base;    /* master clock at the start of line 0 */
static int g_line;               /* current line */
static int g_lines_per_frame = 262;
static int g_vdisp = 225;        /* first line of vblank */
static int g_frame_done;
static int g_line_phase;         /* 0: before hblank work this line, 1: after */
int snes_vcounter;

uint16_t snes_hpos(void) {
    const uint64_t line_start = g_frame_base + (uint64_t)g_line * LINE_CLOCKS;
    uint64_t d = cpu.cyc > line_start ? cpu.cyc - line_start : 0;
    if (d >= LINE_CLOCKS) d = LINE_CLOCKS - 1;
    return (uint16_t)(d / 4);
}
uint16_t snes_vpos(void) { return (uint16_t)g_line; }

static uint8_t bus_b_read(uint8_t reg) {
    if (reg >= 0x40 && reg < 0x80) { apu_run_to(cpu.cyc); return apu_port_read(reg & 3); }
    if (reg == 0x80) { /* WMDATA */
        extern uint32_t g_wmadd;
        const uint8_t v = snes_wram[g_wmadd & 0x1ffff];
        g_wmadd = (g_wmadd + 1) & 0x1ffff;
        return v;
    }
    if (reg < 0x40) return ppu_read(reg);
    return g_open_bus;
}
uint32_t g_wmadd;
static void bus_b_write(uint8_t reg, uint8_t v) {
    if (reg >= 0x40 && reg < 0x80) { apu_run_to(cpu.cyc); apu_port_write(reg & 3, v); return; }
    switch (reg) {
    case 0x80: snes_wram[g_wmadd & 0x1ffff] = v; g_wmadd = (g_wmadd + 1) & 0x1ffff; return;
    case 0x81: g_wmadd = (g_wmadd & 0x1ff00) | v; return;
    case 0x82: g_wmadd = (g_wmadd & 0x100ff) | ((uint32_t)v << 8); return;
    case 0x83: g_wmadd = (g_wmadd & 0x0ffff) | ((uint32_t)(v & 1) << 16); return;
    }
    if (reg < 0x40) ppu_write(reg, v);
}


static uint64_t next_event(void);
static void process_events(void);
uint8_t snes_io_read(uint32_t a) {
    const uint16_t off = (uint16_t)a;
    if (snes_superfx && !(a & 0x400000) && off >= 0x3000 && off < 0x3500) return superfx_read(off);
    if (snes_dsp1) { const int w = dsp1_which(a); if (w) return snes_dsp4 ? dsp4_read(w == 1) : dsp1_read(w); }
    if (snes_dsp2 && dsp2_is(a)) return dsp2_read();
    if (snes_st010 && st010_is(a)) return st010_read(a);
    if (snes_obc1 && !(a & 0x400000) && off >= 0x6000 && off < 0x8000) return obc1_read(off);
    if (snes_sdd1 && !(a & 0x400000) && off >= 0x4800 && off < 0x4810) { uint8_t v; if (sdd1_io_read(off, &v)) return v; }
    if (snes_cx4 && !(a & 0x400000) && off >= 0x6000 && off < 0x8000) return cx4_read(off);
    if (snes_sa1) { uint8_t r; if (sa1_io_read(a, &r)) return r; }
    if ((a & 0x400000) || (off >= 0x6000)) return g_open_bus; /* nothing mapped here */
    if (off >= 0x2100 && off < 0x2200) return g_open_bus = bus_b_read((uint8_t)off);
    if (off == 0x4016 || off == 0x4017) {
        cpu.cyc += 6;
        const int i = off & 1;
        uint8_t r = (uint8_t)(g_open_bus & 0xfc);
        if (g_pad_latch) r |= (uint8_t)((snes_pad[i] >> 15) & 1);
        else { r |= (uint8_t)((g_pad_shift[i] >> 15) & 1); g_pad_shift[i] = (uint16_t)((g_pad_shift[i] << 1) | 1); }
        if (i == 1) r |= 0x1c;
        return g_open_bus = r;
    }
    if (off >= 0x4300 && off < 0x4380) {
        Dma* d = &dma[(off >> 4) & 7];
        switch (off & 0xf) {
        case 0: return d->dmap; case 1: return d->bbad; case 2: return (uint8_t)d->a1t; case 3: return (uint8_t)(d->a1t >> 8);
        case 4: return d->a1b; case 5: return (uint8_t)d->das; case 6: return (uint8_t)(d->das >> 8); case 7: return d->dasb;
        case 8: return (uint8_t)d->a2a; case 9: return (uint8_t)(d->a2a >> 8); case 0xa: return d->nltr; default: return d->unused;
        }
    }
    /* a flag that rises during the reading instruction is seen by it (before
     * the NMI or IRQ it raises is taken): catch the line events up first */
    if (off >= 0x4210 && off <= 0x4212 && cpu.cyc >= next_event()) process_events();
    switch (off) {
    case 0x4210: { const uint8_t r = (uint8_t)((g_rdnmi ? 0x80 : 0) | 0x02 | (g_open_bus & 0x70)); g_rdnmi = 0; return r; }
    case 0x4211: { const uint8_t r = (uint8_t)((g_timeup ? 0x80 : 0) | (g_open_bus & 0x7f)); g_timeup = 0; g_irq_line = 0; return r; }
    case 0x4212: {
        const uint16_t h = snes_hpos();
        uint8_t r = (uint8_t)(g_open_bus & 0x3e);
        if (g_line >= g_vdisp) r |= 0x80;
        if (h < 1 || h >= 274) r |= 0x40;
        if (g_line < g_autojoy_busy_until && g_line >= g_vdisp) r |= 0x01;
        return r;
    }
    case 0x4213: return g_wrio;
    case 0x4214: return (uint8_t)g_rddiv; case 0x4215: return (uint8_t)(g_rddiv >> 8);
    case 0x4216: return (uint8_t)g_rdmpy; case 0x4217: return (uint8_t)(g_rdmpy >> 8);
    case 0x4218: return (uint8_t)g_joy[0]; case 0x4219: return (uint8_t)(g_joy[0] >> 8);
    case 0x421a: return (uint8_t)g_joy[1]; case 0x421b: return (uint8_t)(g_joy[1] >> 8);
    case 0x421c: case 0x421d: case 0x421e: case 0x421f: return 0;
    }
    return g_open_bus;
}

static void run_dma(int ch);
static void hdma_init(void);

void snes_io_write(uint32_t a, uint8_t v) {
    const uint16_t off = (uint16_t)a;
    if (snes_superfx && !(a & 0x400000) && off >= 0x3000 && off < 0x3500) { superfx_write(off, v); return; }
    if (snes_dsp1) { const int w = dsp1_which(a); if (w) { if (snes_dsp4) dsp4_write(w == 1, v); else dsp1_write(w, v); return; } }
    if (snes_dsp2 && dsp2_is(a)) { dsp2_write(v); return; }
    if (snes_st010 && st010_is(a)) { st010_write(a, v); return; }
    if (snes_obc1 && !(a & 0x400000) && off >= 0x6000 && off < 0x8000) { obc1_write(off, v); return; }
    if (snes_sdd1 && !(a & 0x400000) && off >= 0x4800 && off < 0x4810 && sdd1_io_write(off, v)) return;
    if (snes_cx4 && !(a & 0x400000) && off >= 0x6000 && off < 0x8000) { cx4_write(off, v); return; }
    if (snes_sa1 && sa1_io_write(a, v)) return;
    if ((a & 0x400000) || off >= 0x6000) return;
    if (off >= 0x2100 && off < 0x2200) { bus_b_write((uint8_t)off, v); return; }
    if (off == 0x4016) {
        if (g_pad_latch && !(v & 1)) { g_pad_shift[0] = snes_pad[0]; g_pad_shift[1] = snes_pad[1]; }
        g_pad_latch = v & 1;
        if (g_pad_latch) { g_pad_shift[0] = snes_pad[0]; g_pad_shift[1] = snes_pad[1]; }
        return;
    }
    if (off >= 0x4300 && off < 0x4380) {
        Dma* d = &dma[(off >> 4) & 7];
        switch (off & 0xf) {
        case 0: d->dmap = v; break; case 1: d->bbad = v; break;
        case 2: d->a1t = (uint16_t)((d->a1t & 0xff00) | v); break; case 3: d->a1t = (uint16_t)((d->a1t & 0xff) | (v << 8)); break;
        case 4: d->a1b = v; break;
        case 5: d->das = (uint16_t)((d->das & 0xff00) | v); break; case 6: d->das = (uint16_t)((d->das & 0xff) | (v << 8)); break;
        case 7: d->dasb = v; break;
        case 8: d->a2a = (uint16_t)((d->a2a & 0xff00) | v); break; case 9: d->a2a = (uint16_t)((d->a2a & 0xff) | (v << 8)); break;
        case 0xa: d->nltr = v; break;
        default: d->unused = v; break;
        }
        return;
    }
    switch (off) {
    case 0x4200: {
        const uint8_t old = g_nmitimen;
        g_nmitimen = v;
        if (!(old & 0x80) && (v & 0x80) && g_rdnmi) { g_nmi_pending = 1; g_nmi_hold = 1; }
        if (!(v & 0x30)) { g_irq_line = 0; g_timeup = 0; }
        snes_deadline = 0;
        return;
    }
    case 0x4201:
        if ((g_wrio & 0x80) && !(v & 0x80)) ppu_latch_counters();
        g_wrio = v;
        return;
    case 0x4202: g_wrmpya = v; return;
    case 0x4203: g_wrmpyb = v; g_rdmpy = (uint16_t)(g_wrmpya * v); g_rddiv = v; return;
    case 0x4204: g_wrdiv = (uint16_t)((g_wrdiv & 0xff00) | v); return;
    case 0x4205: g_wrdiv = (uint16_t)((g_wrdiv & 0xff) | (v << 8)); return;
    case 0x4206:
        if (v) { g_rddiv = (uint16_t)(g_wrdiv / v); g_rdmpy = (uint16_t)(g_wrdiv % v); }
        else { g_rddiv = 0xffff; g_rdmpy = g_wrdiv; }
        return;
    case 0x4207: g_htime = (uint16_t)((g_htime & 0x100) | v); snes_deadline = 0; return;
    case 0x4208: g_htime = (uint16_t)((g_htime & 0xff) | ((v & 1) << 8)); snes_deadline = 0; return;
    case 0x4209: g_vtime = (uint16_t)((g_vtime & 0x100) | v); snes_deadline = 0; return;
    case 0x420a: g_vtime = (uint16_t)((g_vtime & 0xff) | ((v & 1) << 8)); snes_deadline = 0; return;
    case 0x420b: for (int ch = 0; ch < 8; ch++) if (v & (1 << ch)) run_dma(ch); return;
    case 0x420c: g_hdmaen = v; return;
    case 0x420d: g_memsel = v & 1; snes_speed = g_memsel ? g_speed_fast : g_speed_slow; return;
    }
}

/* -------------------------------------------------------------- DMA ---- */
static const uint8_t PATTERN[8][4] = { {0,0,0,0}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1}, {0,1,2,3}, {0,1,0,1}, {0,0,0,0}, {0,0,1,1} };
static const uint8_t PATLEN[8] = { 1, 2, 2, 4, 4, 4, 2, 4 };

/* A-bus side of a DMA: no access to the B-bus or DMA registers through the A-bus */
static uint8_t dma_a_read(uint32_t a) {
    const uint16_t off = (uint16_t)a;
    if (!(a & 0x400000) && ((off >= 0x2100 && off < 0x2200) || (off >= 0x4300 && off < 0x4380))) return 0;
    const uint8_t* p = snes_rd_page[(a & 0xffffff) >> 12];
    return p ? p[a & 0xfff] : snes_io_read(a);
}
static void dma_a_write(uint32_t a, uint8_t v) {
    const uint16_t off = (uint16_t)a;
    if (!(a & 0x400000) && ((off >= 0x2100 && off < 0x2200) || (off >= 0x4300 && off < 0x4380))) return;
    uint8_t* p = snes_wr_page[(a & 0xffffff) >> 12];
    if (p) p[a & 0xfff] = v;
    else if (!snes_rd_page[(a & 0xffffff) >> 12]) snes_io_write(a, v);
}

static void run_dma(int ch) {
    Dma* d = &dma[ch];
    const int mode = d->dmap & 7;
    const int to_a = (d->dmap & 0x80) != 0;
    const int fixed = (d->dmap & 0x08) != 0, dec = (d->dmap & 0x10) != 0;
    uint32_t count = d->das ? d->das : 0x10000;
    int k = 0;
    cpu.cyc += 8;
    const int sdd1 = !to_a && sdd1_dma_start(ch, ((uint32_t)d->a1b << 16) | d->a1t);
    while (count--) {
        const uint8_t b = (uint8_t)(d->bbad + PATTERN[mode][k & 3]);
        const uint32_t aa = ((uint32_t)d->a1b << 16) | d->a1t;
        if (to_a) dma_a_write(aa, bus_b_read(b));
        else bus_b_write(b, sdd1 ? sdd1_dma_byte() : dma_a_read(aa));
        if (!fixed) d->a1t = (uint16_t)(dec ? d->a1t - 1 : d->a1t + 1);
        k++;
        cpu.cyc += 8;
    }
    d->das = 0;
    if (sdd1) sdd1_dma_end(ch);
}

static void hdma_init(void) {
    for (int ch = 0; ch < 8; ch++) {
        Dma* d = &dma[ch];
        d->hdma_active = 0;
        if (!(g_hdmaen & (1 << ch))) continue;
        d->a2a = d->a1t;
        d->nltr = dma_a_read(((uint32_t)d->a1b << 16) | d->a2a); d->a2a++;
        if (d->dmap & 0x40) {
            const uint8_t lo = dma_a_read(((uint32_t)d->a1b << 16) | d->a2a); d->a2a++;
            const uint8_t hi = dma_a_read(((uint32_t)d->a1b << 16) | d->a2a); d->a2a++;
            d->das = (uint16_t)(lo | (hi << 8));
        }
        if (d->nltr == 0) continue;
        d->hdma_active = 1;
        d->do_transfer = 1;
        cpu.cyc += 8;
    }
}

static void hdma_run(void) {
    for (int ch = 0; ch < 8; ch++) {
        Dma* d = &dma[ch];
        if (!d->hdma_active || !(g_hdmaen & (1 << ch))) continue;
        const int mode = d->dmap & 7;
        if (d->do_transfer) {
            for (int k = 0; k < PATLEN[mode]; k++) {
                const uint8_t b = (uint8_t)(d->bbad + PATTERN[mode][k]);
                uint32_t aa;
                if (d->dmap & 0x40) { aa = ((uint32_t)d->dasb << 16) | d->das; d->das++; }
                else { aa = ((uint32_t)d->a1b << 16) | d->a2a; d->a2a++; }
                if (d->dmap & 0x80) dma_a_write(aa, bus_b_read(b));
                else bus_b_write(b, dma_a_read(aa));
                cpu.cyc += 8;
            }
        }
        d->nltr--;
        d->do_transfer = (d->nltr & 0x80) != 0;
        if ((d->nltr & 0x7f) == 0) {
            d->nltr = dma_a_read(((uint32_t)d->a1b << 16) | d->a2a); d->a2a++;
            if (d->dmap & 0x40) {
                const uint8_t lo = dma_a_read(((uint32_t)d->a1b << 16) | d->a2a); d->a2a++;
                const uint8_t hi = dma_a_read(((uint32_t)d->a1b << 16) | d->a2a); d->a2a++;
                d->das = (uint16_t)(lo | (hi << 8));
            }
            if (d->nltr == 0) d->hdma_active = 0;
            d->do_transfer = 1;
        }
        cpu.cyc += 8;
    }
}

/* ------------------------------------------------------- interrupts ---- */

/* master clock of the H/V timer IRQ on the current line, or UINT64_MAX */
static uint64_t irq_time_this_line(void) {
    const int mode = (g_nmitimen >> 4) & 3;
    if (!mode) return UINT64_MAX;
    if ((mode == 2 || mode == 3) && g_line != g_vtime) return UINT64_MAX;
    const uint64_t line_start = g_frame_base + (uint64_t)g_line * LINE_CLOCKS;
    if (mode == 2) return line_start + 10;
    if (g_htime > 339) return UINT64_MAX;
    return line_start + (uint64_t)g_htime * 4 + 14;
}

/* --------------------------------------------------------- the loop ---- */
typedef struct { uint32_t key; SBlockFn fn; } Slot;
static Slot* g_table;
static uint32_t g_table_mask;
/* keys (address | m<<24 | x<<25 | e<<26) of ROM code that ran in the interpreter */
static uint32_t* g_miss_set;
static uint32_t g_miss_mask, g_miss_n;
static uint32_t* g_cut_set;
static uint32_t g_cut_mask = 4095, g_cut_n;
static uint64_t g_abs_line, g_irq_done_line = UINT64_MAX;

static void table_init(void) {
    uint32_t n = 1;
    while (n < snesrs_block_count * 2 + 16) n <<= 1;
    g_table = (Slot*)calloc(n, sizeof(Slot));
    g_table_mask = n - 1;
    for (size_t i = 0; i < snesrs_block_count; i++) {
        if (!snesrs_blocks[i].fn) continue;
        uint32_t h = (snesrs_blocks[i].key * 2654435761u) & g_table_mask;
        while (g_table[h].fn) h = (h + 1) & g_table_mask;
        g_table[h].key = snesrs_blocks[i].key;
        g_table[h].fn = snesrs_blocks[i].fn;
    }
    g_miss_mask = (1u << 16) - 1;
    g_miss_set = (uint32_t*)calloc(g_miss_mask + 1, sizeof(uint32_t));
    g_cut_set = (uint32_t*)calloc(g_cut_mask + 1, sizeof(uint32_t));
}
static inline SBlockFn table_find(uint32_t key) {
    uint32_t h = (key * 2654435761u) & g_table_mask;
    for (;;) {
        const Slot* s = &g_table[h];
        if (!s->fn) return NULL;
        if (s->key == key) return s->fn;
        h = (h + 1) & g_table_mask;
    }
}
/* a small open-addressing set of keys (key 0 is never used: address 0 is RAM) */
static int set_add(uint32_t** set, uint32_t* mask, uint32_t* n, uint32_t key) {
    uint32_t h = (key * 2654435761u) & *mask;
    while ((*set)[h]) { if ((*set)[h] == key) return 0; h = (h + 1) & *mask; }
    if ((*n + 1) * 2 > *mask) {
        /* grow */
        const uint32_t om = *mask; uint32_t* old = *set;
        *mask = om * 2 + 1;
        *set = (uint32_t*)calloc(*mask + 1, sizeof(uint32_t));
        for (uint32_t i = 0; i <= om; i++) if (old[i]) { uint32_t g = (old[i] * 2654435761u) & *mask; while ((*set)[g]) g = (g + 1) & *mask; (*set)[g] = old[i]; }
        free(old);
        h = (key * 2654435761u) & *mask;
        while ((*set)[h]) h = (h + 1) & *mask;
    }
    (*set)[h] = key;
    (*n)++;
    return 1;
}
static int set_has(uint32_t* set, uint32_t mask, uint32_t key) {
    uint32_t h = (key * 2654435761u) & mask;
    while (set[h]) { if (set[h] == key) return 1; h = (h + 1) & mask; }
    return 0;
}
static inline uint32_t cur_key(void) {
    return ((uint32_t)cpu.pb << 16) | cpu.pc | ((uint32_t)cpu.mf << 24) | ((uint32_t)cpu.xf << 25) | ((uint32_t)cpu.e << 26);
}
static inline int in_rom(uint32_t a) {
    const uint8_t* p = snes_rd_page[(a & 0xffffff) >> 12];
    return p && !snes_wr_page[(a & 0xffffff) >> 12];
}

static void battery_path(char* out, size_t n) {
    snprintf(out, n, "%s", g_rom_path);
    char* dot = strrchr(out, '.');
    if (dot) *dot = 0;
    strncat(out, ".srm", n - strlen(out) - 1);
}

int snes_init(const char* rom_path) {
    snprintf(g_rom_path, sizeof(g_rom_path), "%s", rom_path);
    if (!snes_cart_load(rom_path)) return 0;
    snes_map_memory();
    table_init();
    fprintf(stderr, "[SNESRS] %u recompiled blocks\n", (unsigned)snesrs_block_count);
    if (cart.sram_size) {
        char p[1100];
        battery_path(p, sizeof(p));
        FILE* f = fopen(p, "rb");
        if (f) { if (fread(cart.sram, 1, cart.sram_size, f)) {} fclose(f); fprintf(stderr, "[SNESRS] loaded save %s\n", p); }
    }
    snes_reset();
    return 1;
}

void snes_save_sram(void) {
    if (!cart.sram_size) return;
    char p[1100];
    battery_path(p, sizeof(p));
    FILE* f = fopen(p, "wb");
    if (f) { fwrite(cart.sram, 1, cart.sram_size, f); fclose(f); }
}

void snes_reset(void) {
    memset(snes_wram, 0x55, sizeof(snes_wram));
    memset(dma, 0, sizeof(dma));
    for (int i = 0; i < 8; i++) { dma[i].dmap = 0xff; dma[i].bbad = 0xff; dma[i].a1t = 0xffff; dma[i].a1b = 0xff; dma[i].das = 0xffff; dma[i].dasb = 0xff; dma[i].a2a = 0xffff; dma[i].nltr = 0xff; }
    g_nmitimen = 0; g_hdmaen = 0; g_memsel = 0; snes_speed = g_speed_slow;
    g_rdnmi = 0; g_timeup = 0; g_nmi_pending = 0; g_nmi_hold = 0; g_irq_line = 0;
    cpu.cyc = 0;
    g_frame_base = 0; g_line = 0; g_line_phase = 0; g_abs_line = 0; g_irq_done_line = UINT64_MAX;
    g_lines_per_frame = cart.region_pal ? 312 : 262;
    g_vdisp = 225;
    g_cart_irq = 0;
    if (snes_superfx) superfx_reset();
    if (snes_dsp1) dsp1_reset();
    if (snes_dsp4) dsp4_reset();
    if (snes_dsp2) dsp2_reset();
    if (snes_st010) st010_reset();
    if (snes_obc1) obc1_reset();
    if (snes_cx4) cx4_reset();
    if (snes_sdd1) sdd1_reset();
    if (snes_sa1) sa1_reset();
    ppu_reset();
    apu_reset();
    snes_cpu_reset();
}

/* code the recompiler did not see: the studio adds it next time */
void snes_write_misses(void) {
    if (!g_miss_n) return;
    FILE* f = fopen("snesrs_misses.txt", "w");
    if (!f) return;
    fprintf(f, "# keys (address | m<<24 | x<<25 | e<<26) of ROM code run by the interpreter: recompile these\n");
    for (uint32_t i = 0; i <= g_miss_mask; i++) if (g_miss_set[i]) fprintf(f, "0x%08X\n", g_miss_set[i]);
    fclose(f);
}

static void do_vblank_start(void) {
    g_rdnmi = 1;
    if (g_nmitimen & 0x80) g_nmi_pending = 1;
    /* auto-read clocks all 16 bits out of the pads: $4016/$4017 then read 1 (a pad is plugged in) */
    if (g_nmitimen & 1) { g_joy[0] = snes_pad[0]; g_joy[1] = snes_pad[1]; g_autojoy_busy_until = g_line + 3; g_pad_shift[0] = g_pad_shift[1] = 0xffff; }
    g_frame_done = 1;
}

/* the next master clock something happens at (line work, the timer IRQ) */
static uint64_t next_event(void) {
    const uint64_t line_start = g_frame_base + (uint64_t)g_line * LINE_CLOCKS;
    uint64_t t = g_line_phase == 0 ? line_start + 1104 : line_start + LINE_CLOCKS;
    const uint64_t irq = irq_time_this_line();
    if (irq != UINT64_MAX && g_irq_done_line != g_abs_line && irq < t) t = irq;
    return t;
}

static void process_events(void) {
    for (;;) {
        const uint64_t line_start = g_frame_base + (uint64_t)g_line * LINE_CLOCKS;
        const uint64_t irq = irq_time_this_line();
        if (irq != UINT64_MAX && cpu.cyc >= irq && g_irq_done_line != g_abs_line) {
            g_irq_done_line = g_abs_line;
            g_timeup = 1;
            g_irq_line = 1;
        }
        if (g_line_phase == 0) {
            if (cpu.cyc < line_start + 1104) break;
            /* DRAM refresh: the CPU stops for 40 master clocks on every line
             * (Fishing Master's sound driver hand-over is timed with it) */
            cpu.cyc += 40;
            if (g_line >= 1 && g_line < g_vdisp) ppu_render_line(g_line);
            if (g_line < g_vdisp) hdma_run();
            g_line_phase = 1;
        } else {
            if (cpu.cyc < line_start + LINE_CLOCKS) break;
            g_line++;
            g_abs_line++;
            g_line_phase = 0;
            if (g_line >= g_lines_per_frame) {
                g_line = 0;
                g_frame_base = line_start + LINE_CLOCKS;
                g_rdnmi = 0;
                g_vdisp = (ppu.setini & 0x04) ? 240 : 225;
                snes_frame_lines = g_vdisp - 1;
                ppu_frame_start();
                hdma_init();
            }
            if (g_line == g_vdisp) do_vblank_start();
        }
    }
}

/* Run until the start of the next vblank. */
void snes_run_frame(void) {
    g_frame_done = 0;
    uint64_t guard = 0;
    while (!g_frame_done) {
        if (snes_sa1) sa1_run_to(cpu.cyc);
        if (cpu.cyc >= next_event()) { process_events(); continue; }
        if (cpu.stopped) { cpu.cyc = next_event(); continue; }
        if (g_nmi_pending && g_nmi_hold) {
            /* the 65816 sees an interrupt one instruction late: games store
             * the $4200 shadow right after the write that raised it */
            g_nmi_hold = 0;
            snes_interp_step();
            continue;
        }
        if (g_nmi_pending) {
            g_nmi_pending = 0;
            uint16_t vec;
            if (snes_sa1 && !cpu.e && sa1_snes_vector(1, &vec)) sa1_snes_enter(vec);
            else snes_irq_enter(0xffea, 0xfffa);
        } else if ((g_irq_line || g_cart_irq) && !cpu.i) {
            uint16_t vec;
            if (snes_sa1 && !cpu.e && sa1_snes_vector(0, &vec)) sa1_snes_enter(vec);
            else snes_irq_enter(0xffee, 0xfffe);
        } else if (cpu.waiting) {
            if (g_irq_line || g_cart_irq) cpu.waiting = 0; /* WAI ends on an IRQ even with I set */
            else { cpu.cyc = next_event(); continue; }
        }
        const uint32_t key = cur_key();
        SBlockFn fn = snes_interp_only ? NULL : table_find(key);
        if (fn) {
            snes_deadline = next_event();
            /* two CPUs: short slices keep them in step */
            if (snes_sa1 && snes_deadline > cpu.cyc + 512) snes_deadline = cpu.cyc + 512;
            fn();
            snes_stat_blocks++;
            if (snes_was_cut) { snes_was_cut = 0; set_add(&g_cut_set, &g_cut_mask, &g_cut_n, cur_key()); }
        } else {
            if (!snes_interp_only && in_rom(key & 0xffffff) && !set_has(g_cut_set, g_cut_mask, key)) set_add(&g_miss_set, &g_miss_mask, &g_miss_n, key);
            uint64_t until = next_event();
            if (snes_sa1 && until > cpu.cyc + 512) until = cpu.cyc + 512;
            for (int k = 0; k < 64; k++) {
                snes_stat_interp++;
                if (snes_interp_step()) break;
                if (cpu.cyc >= until) break;
                if (!snes_interp_only && table_find(cur_key())) break;
            }
        }
        if (++guard > 20000000) break;
    }
    if (snes_sa1) sa1_run_to(cpu.cyc);
    apu_run_to(cpu.cyc);
}
