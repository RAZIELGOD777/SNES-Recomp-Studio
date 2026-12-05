/* SNES Recomp Studio: the PPU (S-PPU1/2): registers and a scanline renderer
 * (modes 0-7, sprites, windows, color math, mosaic, brightness). */
#include "snes.h"
#include "snesrt.h"
#include <string.h>

Ppu ppu;
uint32_t snes_frame[256 * 240];
int snes_frame_lines = 224;

void ppu_reset(void) {
    memset(&ppu, 0, sizeof(ppu));
    ppu.inidisp = 0x80;
    memset(snes_frame, 0, sizeof(snes_frame));
}
void ppu_frame_start(void) {
    ppu.stat77 &= 0x3f; /* clear range/time over */
    ppu.oamaddr = ppu.oamaddr_reload;
}

void ppu_latch_counters(void) {
    ppu.hlatch = snes_hpos();
    ppu.vlatch = snes_vpos();
    ppu.latched = 1;
}

static uint16_t vram_remap(uint16_t a) {
    switch ((ppu.vmain >> 2) & 3) {
    case 1: return (uint16_t)((a & 0xff00) | ((a & 0x001f) << 3) | ((a >> 5) & 7));
    case 2: return (uint16_t)((a & 0xfe00) | ((a & 0x003f) << 3) | ((a >> 6) & 7));
    case 3: return (uint16_t)((a & 0xfc00) | ((a & 0x007f) << 3) | ((a >> 7) & 7));
    default: return a;
    }
}
static void vram_step(void) {
    static const uint16_t inc[4] = { 1, 32, 128, 128 };
    ppu.vaddr = (uint16_t)(ppu.vaddr + inc[ppu.vmain & 3]);
}

uint8_t ppu_read(uint16_t reg) {
    switch (reg & 0xff) {
    case 0x34: return (uint8_t)ppu.mpy;
    case 0x35: return (uint8_t)(ppu.mpy >> 8);
    case 0x36: return (uint8_t)(ppu.mpy >> 16);
    case 0x37: ppu_latch_counters(); return 0;
    case 0x38: {
        uint8_t v;
        const uint16_t a = ppu.oamaddr;
        if (a & 0x200) v = ppu.oam[0x200 | (a & 0x1f)];
        else v = ppu.oam[a & 0x1ff];
        ppu.oamaddr = (uint16_t)((a + 1) & 0x3ff);
        return v;
    }
    case 0x39: { const uint8_t v = (uint8_t)ppu.vram_latch; if (!(ppu.vmain & 0x80)) { ppu.vram_latch = ppu.vram[vram_remap(ppu.vaddr) & 0x7fff]; vram_step(); } return v; }
    case 0x3a: { const uint8_t v = (uint8_t)(ppu.vram_latch >> 8); if (ppu.vmain & 0x80) { ppu.vram_latch = ppu.vram[vram_remap(ppu.vaddr) & 0x7fff]; vram_step(); } return v; }
    case 0x3b: {
        uint8_t v;
        if (!ppu.cgadd_hi) v = (uint8_t)ppu.cgram[ppu.cgadd & 0xff];
        else { v = (uint8_t)(ppu.cgram[ppu.cgadd & 0xff] >> 8); ppu.cgadd++; }
        ppu.cgadd_hi ^= 1;
        return v;
    }
    case 0x3c: { const uint8_t v = ppu.hlatch_flip ? (uint8_t)(ppu.hlatch >> 8) : (uint8_t)ppu.hlatch; ppu.hlatch_flip ^= 1; return v; }
    case 0x3d: { const uint8_t v = ppu.vlatch_flip ? (uint8_t)(ppu.vlatch >> 8) : (uint8_t)ppu.vlatch; ppu.vlatch_flip ^= 1; return v; }
    case 0x3e: return (uint8_t)(ppu.stat77 | 0x01);
    case 0x3f: {
        const uint8_t v = (uint8_t)((ppu.latched ? 0x40 : 0) | 0x03 | (cart.region_pal ? 0x10 : 0));
        ppu.latched = 0; ppu.hlatch_flip = 0; ppu.vlatch_flip = 0;
        return v;
    }
    }
    return 0;
}

void ppu_write(uint16_t reg, uint8_t v) {
    reg &= 0xff;
    switch (reg) {
    case 0x00: ppu.inidisp = v; return;
    case 0x01: ppu.obsel = v; return;
    case 0x02: ppu.oamaddr_reload = (uint16_t)((ppu.oamaddr_reload & 0x200) | (v << 1)); ppu.oamaddr = ppu.oamaddr_reload; return;
    case 0x03: ppu.oamaddr_reload = (uint16_t)((ppu.oamaddr_reload & 0x1fe) | ((v & 1) << 9)); ppu.oam_prio = v >> 7; ppu.oamaddr = ppu.oamaddr_reload; return;
    case 0x04: {
        const uint16_t a = ppu.oamaddr;
        if (a & 0x200) ppu.oam[0x200 | (a & 0x1f)] = v;
        else if (!(a & 1)) ppu.oam_latch = v;
        else { ppu.oam[a - 1] = ppu.oam_latch; ppu.oam[a] = v; }
        ppu.oamaddr = (uint16_t)((a + 1) & 0x3ff);
        return;
    }
    case 0x05: ppu.bgmode = v; return;
    case 0x06: ppu.mosaic = v; return;
    case 0x07: case 0x08: case 0x09: case 0x0a: ppu.bgsc[reg - 7] = v; return;
    case 0x0b: ppu.bgnba[0] = v; return;
    case 0x0c: ppu.bgnba[1] = v; return;
    case 0x0d: case 0x0f: case 0x11: case 0x13: {
        const int bg = (reg - 0x0d) >> 1;
        ppu.hofs[bg] = (uint16_t)(((v << 8) | (ppu.ofs_latch & ~7) | (ppu.hofs_latch & 7)) & 0x3ff);
        ppu.ofs_latch = v; ppu.hofs_latch = v;
        if (bg == 0) { ppu.m7hofs = (int16_t)(((v << 8) | ppu.m7latch) << 3) >> 3; ppu.m7latch = v; }
        return;
    }
    case 0x0e: case 0x10: case 0x12: case 0x14: {
        const int bg = (reg - 0x0e) >> 1;
        ppu.vofs[bg] = (uint16_t)(((v << 8) | ppu.ofs_latch) & 0x3ff);
        ppu.ofs_latch = v;
        if (bg == 0) { ppu.m7vofs = (int16_t)(((v << 8) | ppu.m7latch) << 3) >> 3; ppu.m7latch = v; }
        return;
    }
    case 0x15: ppu.vmain = v; return;
    case 0x16: ppu.vaddr = (uint16_t)((ppu.vaddr & 0xff00) | v); ppu.vram_latch = ppu.vram[vram_remap(ppu.vaddr) & 0x7fff]; return;
    case 0x17: ppu.vaddr = (uint16_t)((ppu.vaddr & 0x00ff) | (v << 8)); ppu.vram_latch = ppu.vram[vram_remap(ppu.vaddr) & 0x7fff]; return;
    case 0x18: { const uint16_t a = vram_remap(ppu.vaddr) & 0x7fff; ppu.vram[a] = (uint16_t)((ppu.vram[a] & 0xff00) | v); if (!(ppu.vmain & 0x80)) vram_step(); return; }
    case 0x19: { const uint16_t a = vram_remap(ppu.vaddr) & 0x7fff; ppu.vram[a] = (uint16_t)((ppu.vram[a] & 0x00ff) | (v << 8)); if (ppu.vmain & 0x80) vram_step(); return; }
    case 0x1a: ppu.m7sel = v; return;
    case 0x1b: ppu.m7a = (int16_t)((v << 8) | ppu.m7latch); ppu.m7latch = v; ppu.mpy = (int32_t)ppu.m7a * (int8_t)(ppu.m7b >> 8); return;
    case 0x1c: ppu.m7b = (int16_t)((v << 8) | ppu.m7latch); ppu.m7latch = v; ppu.mpy = (int32_t)ppu.m7a * (int8_t)v; return;
    case 0x1d: ppu.m7c = (int16_t)((v << 8) | ppu.m7latch); ppu.m7latch = v; return;
    case 0x1e: ppu.m7d = (int16_t)((v << 8) | ppu.m7latch); ppu.m7latch = v; return;
    case 0x1f: ppu.m7x = (int16_t)((((v << 8) | ppu.m7latch) << 3)) >> 3; ppu.m7latch = v; return;
    case 0x20: ppu.m7y = (int16_t)((((v << 8) | ppu.m7latch) << 3)) >> 3; ppu.m7latch = v; return;
    case 0x21: ppu.cgadd = v; ppu.cgadd_hi = 0; return;
    case 0x22:
        if (!ppu.cgadd_hi) ppu.cg_latch = v;
        else { ppu.cgram[ppu.cgadd & 0xff] = (uint16_t)(((v & 0x7f) << 8) | ppu.cg_latch); ppu.cgadd++; }
        ppu.cgadd_hi ^= 1;
        return;
    case 0x23: ppu.w12sel = v; return;
    case 0x24: ppu.w34sel = v; return;
    case 0x25: ppu.wobjsel = v; return;
    case 0x26: case 0x27: case 0x28: case 0x29: ppu.wh[reg - 0x26] = v; return;
    case 0x2a: ppu.wbglog = v; return;
    case 0x2b: ppu.wobjlog = v; return;
    case 0x2c: ppu.tm = v; return;
    case 0x2d: ppu.ts = v; return;
    case 0x2e: ppu.tmw = v; return;
    case 0x2f: ppu.tsw = v; return;
    case 0x30: ppu.cgwsel = v; return;
    case 0x31: ppu.cgadsub = v; return;
    case 0x32:
        if (v & 0x20) ppu.fixed_r = v & 0x1f;
        if (v & 0x40) ppu.fixed_g = v & 0x1f;
        if (v & 0x80) ppu.fixed_b = v & 0x1f;
        return;
    case 0x33: ppu.setini = v; return;
    }
}

/* ------------------------------------------------------------ render ---- */
/* one layer's line: colour (15-bit, or 0x8000 = transparent), priority, and
 * which palette range (sprites 4-7 take part in colour math) */
typedef struct { uint16_t col[256]; uint8_t prio[256]; uint8_t pal47[256]; } Layer;
static Layer L[5]; /* BG1-4, OBJ */
#define TRANSPARENT 0x8000

static const int BPP[8][4] = { {2,2,2,2}, {4,4,2,0}, {4,4,0,0}, {8,4,0,0}, {8,2,0,0}, {4,2,0,0}, {4,0,0,0}, {8,0,0,0} };

static inline uint16_t direct_color(uint8_t idx, int pal) {
    const int r = ((idx & 7) << 2) | ((pal & 1) << 1);
    const int g = ((idx >> 3) & 7) << 2 | (pal & 2);
    const int b = ((idx >> 6) & 3) << 3 | ((pal & 4) >> 0);
    return (uint16_t)(r | (g << 5) | (b << 10));
}

/* a pixel of a 2/4/8 bpp tile row (planar) */
static inline int tile_pixel(uint16_t base, int bpp, int row, int col) {
    const uint16_t a = (uint16_t)(base + row);
    int c = 0;
    const int bit = 7 - col;
    const uint16_t w0 = ppu.vram[a & 0x7fff];
    c = ((w0 >> bit) & 1) | (((w0 >> (8 + bit)) & 1) << 1);
    if (bpp >= 4) {
        const uint16_t w1 = ppu.vram[(a + 8) & 0x7fff];
        c |= (((w1 >> bit) & 1) << 2) | (((w1 >> (8 + bit)) & 1) << 3);
    }
    if (bpp == 8) {
        const uint16_t w2 = ppu.vram[(a + 16) & 0x7fff], w3 = ppu.vram[(a + 24) & 0x7fff];
        c |= (((w2 >> bit) & 1) << 4) | (((w2 >> (8 + bit)) & 1) << 5) | (((w3 >> bit) & 1) << 6) | (((w3 >> (8 + bit)) & 1) << 7);
    }
    return c;
}

static void render_bg(int bg, int line, int mode) {
    Layer* l = &L[bg];
    for (int x = 0; x < 256; x++) l->col[x] = TRANSPARENT;
    const int bpp = BPP[mode][bg];
    if (!bpp) return;
    const int big = (ppu.bgmode >> (4 + bg)) & 1;
    const int tw = (mode == 5 || mode == 6) ? 16 : (big ? 16 : 8); /* hires modes use 16-wide tiles */
    const int th = big ? 16 : 8;
    const uint16_t sc = ppu.bgsc[bg];
    const uint16_t map_base = (uint16_t)((sc & 0xfc) << 8);
    const int map_w = (sc & 1) ? 64 : 32, map_h = (sc & 2) ? 64 : 32;
    const uint16_t chr_base = (uint16_t)(((ppu.bgnba[bg >> 1] >> ((bg & 1) * 4)) & 0x0f) << 12);
    const int mos = (ppu.mosaic & (1 << bg)) ? (ppu.mosaic >> 4) + 1 : 1;
    const int y_line = mos > 1 ? (line - (line - 1) % mos) : line;
    const int words_per_tile = bpp * 4;
    const int opt = (mode == 2 || mode == 4 || mode == 6) && bg < 2;
    for (int x = 0; x < 256; x++) {
        int hofs = ppu.hofs[bg], vofs = ppu.vofs[bg];
        if (opt && x >= 8) {
            /* offset per tile: BG3's first row of map entries gives new scroll values per column */
            const int col = ((x - 8 + (ppu.hofs[2] & 7)) >> 3) + ((ppu.hofs[2] >> 3) & 0x3f) ;
            const uint16_t base3 = (uint16_t)((ppu.bgsc[2] & 0xfc) << 8);
            const int row3 = (ppu.vofs[2] >> 3) & 0x1f;
            const int mapc = col & 31, mapx = (col & 32) && (ppu.bgsc[2] & 1) ? 0x400 : 0;
            const uint16_t hent = ppu.vram[(base3 + mapx + row3 * 32 + mapc) & 0x7fff];
            if (mode == 4) {
                if (hent & (0x2000 << bg)) { if (hent & 0x8000) vofs = hent & 0x3ff; else hofs = (hofs & 7) | (hent & 0x3f8); }
            } else {
                const uint16_t vent = ppu.vram[(base3 + mapx + ((row3 + 1) & 0x1f) * 32 + mapc) & 0x7fff];
                if (hent & (0x2000 << bg)) hofs = (hofs & 7) | (hent & 0x3f8);
                if (vent & (0x2000 << bg)) vofs = vent & 0x3ff;
            }
        }
        const int xm = mos > 1 ? x - x % mos : x;
        const int px = (xm + hofs) & 0x3ff, py = (y_line + vofs) & 0x3ff;
        uint16_t addr = map_base;
        const int tx = (px / tw) & (map_w - 1);
        const int ty = (py / th) & (map_h - 1);
        if (tx >= 32) addr += 0x400;
        if (ty >= 32) addr += (map_w == 64) ? 0x800 : 0x400;
        const uint16_t ent = ppu.vram[(addr + (ty & 31) * 32 + (tx & 31)) & 0x7fff];
        int tile = ent & 0x3ff;
        const int pal = (ent >> 10) & 7, pr = (ent >> 13) & 1;
        int fx = px % tw, fy = py % th;
        if (ent & 0x4000) fx = tw - 1 - fx;
        if (ent & 0x8000) fy = th - 1 - fy;
        if (fx >= 8) tile += 1;
        if (fy >= 8) tile += 16;
        const uint16_t tbase = (uint16_t)(chr_base + (tile & 0x3ff) * words_per_tile);
        const int c = tile_pixel(tbase, bpp, fy & 7, fx & 7);
        if (!c) continue;
        uint16_t color;
        if (bpp == 8 && (ppu.cgwsel & 1)) color = direct_color((uint8_t)c, pal);
        else if (bpp == 8) color = ppu.cgram[c];
        else if (bpp == 4) color = ppu.cgram[(pal * 16 + c) & 0xff];
        else color = ppu.cgram[((mode == 0 ? bg * 32 : 0) + pal * 4 + c) & 0xff];
        l->col[x] = color & 0x7fff;
        l->prio[x] = (uint8_t)pr;
    }
}

static void render_mode7(int line) {
    Layer* l1 = &L[0];
    Layer* l2 = &L[1];
    for (int x = 0; x < 256; x++) { l1->col[x] = TRANSPARENT; l2->col[x] = TRANSPARENT; }
    const int extbg = (ppu.setini & 0x40) != 0;
    const int fy = (ppu.m7sel & 2) != 0, fx = (ppu.m7sel & 1) != 0;
    const int over = ppu.m7sel >> 6;
    const int y = fy ? 255 - line : line;
    const int cx = ppu.m7x, cy = ppu.m7y;
    const int hofs = ppu.m7hofs, vofs = ppu.m7vofs;
    for (int sx = 0; sx < 256; sx++) {
        const int xx = fx ? 255 - sx : sx;
        const int dx = (hofs - cx), dy = (vofs - cy);
        const int px = ((ppu.m7a * (xx + dx) + ppu.m7b * (y + dy)) >> 8) + cx; /* approximations of the hardware's rounding */
        const int py = ((ppu.m7c * (xx + dx) + ppu.m7d * (y + dy)) >> 8) + cy;
        int c;
        if ((px | py) & ~0x3ff) {
            if (over == 2) continue;
            if (over == 3) { c = ppu.vram[((py & 7) * 8 + (px & 7)) & 0x7fff] >> 8; goto have; }
        }
        {
            const uint8_t tile = (uint8_t)ppu.vram[(((py >> 3) & 127) * 128 + ((px >> 3) & 127)) & 0x7fff];
            c = ppu.vram[(tile * 64 + (py & 7) * 8 + (px & 7)) & 0x7fff] >> 8;
        }
    have:
        if (!c) continue;
        if (ppu.cgwsel & 1) l1->col[sx] = direct_color((uint8_t)c, 0);
        else l1->col[sx] = ppu.cgram[c] & 0x7fff;
        l1->prio[sx] = 0;
        if (extbg && (c & 0x7f)) { l2->col[sx] = ppu.cgram[c & 0x7f] & 0x7fff; l2->prio[sx] = (uint8_t)(c >> 7); }
    }
}

static const uint8_t OBJ_SIZES[8][2][2] = {
    {{8,8},{16,16}}, {{8,8},{32,32}}, {{8,8},{64,64}}, {{16,16},{32,32}},
    {{16,16},{64,64}}, {{32,32},{64,64}}, {{16,32},{32,64}}, {{16,32},{32,32}} };

static void render_obj(int line) {
    Layer* l = &L[4];
    for (int x = 0; x < 256; x++) l->col[x] = TRANSPARENT;
    const int sz = ppu.obsel >> 5;
    const uint16_t base = (uint16_t)((ppu.obsel & 7) << 13);
    const uint16_t gap = (uint16_t)(((ppu.obsel >> 3) & 3) + 1) << 12;
    int count = 0;
    const int first = ppu.oam_prio ? ((ppu.oamaddr_reload >> 2) & 0x7f) : 0;
    uint8_t done[256];
    memset(done, 0, sizeof(done));
    for (int k = 0; k < 128; k++) {
        const int i = (first + k) & 0x7f;
        const uint8_t* o = ppu.oam + i * 4;
        const uint8_t hi = (uint8_t)(ppu.oam[0x200 + (i >> 2)] >> ((i & 3) * 2));
        int x = o[0] | ((hi & 1) << 8);
        if (x >= 256) x -= 512;
        const int large = (hi >> 1) & 1;
        const int w = OBJ_SIZES[sz][large][0], h = OBJ_SIZES[sz][large][1];
        int row = (line - 1 - o[1]) & 0xff;
        if (row >= h) continue;
        if (x <= -w || x >= 256) continue;
        if (++count > 32) { ppu.stat77 |= 0x40; break; }
        const uint8_t attr = o[3];
        if (attr & 0x80) row = h - 1 - row;
        const int pal = (attr >> 1) & 7, pr = (attr >> 4) & 3;
        const int tile0 = o[2] | ((attr & 1) << 8);
        for (int cx = 0; cx < w; cx++) {
            const int sx = x + cx;
            if (sx < 0 || sx > 255) continue;
            const int col = (attr & 0x40) ? w - 1 - cx : cx;
            const int t = ((((tile0 >> 4) + (row >> 3)) & 0x0f) << 4) | ((tile0 + (col >> 3)) & 0x0f);
            uint16_t tb = (uint16_t)(base + ((t & 0xff) << 4));
            if (tile0 & 0x100) tb = (uint16_t)(tb + gap);
            const int c = tile_pixel(tb, 4, row & 7, col & 7);
            if (!c || done[sx]) continue;
            done[sx] = 1;
            l->col[sx] = ppu.cgram[128 + pal * 16 + c] & 0x7fff;
            l->prio[sx] = (uint8_t)pr;
            l->pal47[sx] = pal >= 4;
        }
    }
}

/* window: is x inside the combined window for layer settings `sel` (2 bits per window) and logic `log` */
static int in_window(int x, uint8_t sel, uint8_t log) {
    const int w1en = sel & 2, w1inv = sel & 1, w2en = sel & 8, w2inv = sel & 4;
    if (!w1en && !w2en) return 0;
    int a = 0, b = 0;
    if (w1en) { a = x >= ppu.wh[0] && x <= ppu.wh[1]; if (w1inv) a = !a; }
    if (w2en) { b = x >= ppu.wh[2] && x <= ppu.wh[3]; if (w2inv) b = !b; }
    if (!w1en) return b;
    if (!w2en) return a;
    switch (log & 3) {
    case 0: return a | b;
    case 1: return a & b;
    case 2: return a ^ b;
    default: return !(a ^ b);
    }
}
static uint8_t win_sel(int layer) {
    switch (layer) {
    case 0: return ppu.w12sel & 0x0f; case 1: return ppu.w12sel >> 4;
    case 2: return ppu.w34sel & 0x0f; case 3: return ppu.w34sel >> 4;
    case 4: return ppu.wobjsel & 0x0f; default: return ppu.wobjsel >> 4; /* 5: colour window */
    }
}
static uint8_t win_log(int layer) {
    if (layer < 4) return (uint8_t)(ppu.wbglog >> (layer * 2));
    return (uint8_t)(ppu.wobjlog >> ((layer - 4) * 2));
}

/* priority "depth" of each layer pixel per mode: bigger is in front */
static int depth(int mode, int layer, int prio) {
    if (layer == 4) { /* sprites */
        static const int s[4] = { 2, 5, 8, 11 };
        if (mode == 0 || mode == 1) return s[prio];
        static const int s2[4] = { 2, 4, 6, 8 };
        return s2[prio];
    }
    switch (mode) {
    case 0: { static const int t[4][2] = { {6, 9}, {5, 8}, {0, 3}, {-1, 2} }; return t[layer][prio] + 1; }
    case 1: {
        if (layer == 2) return prio ? ((ppu.bgmode & 8) ? 13 : 3) : 0;
        static const int t[2][2] = { {7, 10}, {6, 9} }; return t[layer][prio];
    }
    case 7: if (layer == 0) return 3; return prio ? 5 : 1;
    default: { static const int t[2][2] = { {5, 9}, {1, 7} }; return t[layer][prio]; }
    }
}

static void compose(int which_main, const int* layers, int nl, int mode, uint16_t* out, uint8_t* out_layer) {
    const uint8_t mask = which_main ? ppu.tm : ppu.ts;
    const uint8_t wmask = which_main ? ppu.tmw : ppu.tsw;
    for (int x = 0; x < 256; x++) {
        int best = -100, bl = 5;
        uint16_t c = 0;
        for (int k = 0; k < nl; k++) {
            const int ly = layers[k];
            if (!(mask & (1 << ly))) continue;
            const Layer* l = &L[ly];
            if (l->col[x] & TRANSPARENT) continue;
            if ((wmask & (1 << ly)) && in_window(x, win_sel(ly), win_log(ly))) continue;
            const int d = depth(mode, ly, l->prio[x]);
            if (d > best) { best = d; c = l->col[x]; bl = ly; }
        }
        if (bl == 5) c = which_main ? (ppu.cgram[0] & 0x7fff) : (uint16_t)(ppu.fixed_r | (ppu.fixed_g << 5) | (ppu.fixed_b << 10));
        out[x] = c;
        out_layer[x] = (uint8_t)bl;
    }
}

void ppu_render_line(int line) {
    if (line < 1 || line > 239) return;
    uint32_t* dst = snes_frame + (line - 1) * 256;
    if (ppu.inidisp & 0x80) { for (int x = 0; x < 256; x++) dst[x] = 0xff000000u; return; }
    const int mode = ppu.bgmode & 7;
    int layers[5], nl = 0;
    if (mode == 7) { render_mode7(line); layers[nl++] = 0; if (ppu.setini & 0x40) layers[nl++] = 1; }
    else {
        for (int bg = 0; bg < 4; bg++) if (BPP[mode][bg] && ((ppu.tm | ppu.ts) & (1 << bg))) { render_bg(bg, line, mode); layers[nl++] = bg; }
    }
    if ((ppu.tm | ppu.ts) & 0x10) { render_obj(line); layers[nl++] = 4; }
    else for (int x = 0; x < 256; x++) L[4].col[x] = TRANSPARENT;
    uint16_t mainc[256], subc[256];
    uint8_t mainl[256], subl[256];
    compose(1, layers, nl, mode, mainc, mainl);
    const int use_sub = (ppu.cgwsel & 2) != 0;
    if (use_sub) compose(0, layers, nl, mode, subc, subl);
    const int bright = ppu.inidisp & 0x0f;
    for (int x = 0; x < 256; x++) {
        uint16_t c = mainc[x];
        const int ly = mainl[x];
        const int cw = in_window(x, win_sel(5), win_log(5));
        /* clip to black */
        const int clipm = (ppu.cgwsel >> 6) & 3;
        const int black = clipm == 3 || (clipm == 1 && !cw) || (clipm == 2 && cw);
        if (black) c = 0;
        const int prevent = (ppu.cgwsel >> 4) & 3;
        const int nomath = prevent == 3 || (prevent == 1 && !cw) || (prevent == 2 && cw);
        int math_on = (ppu.cgadsub & (1 << (ly == 5 ? 5 : ly))) != 0;
        if (ly == 4 && !L[4].pal47[x]) math_on = 0;
        if (math_on && !nomath) {
            uint16_t s;
            int half = (ppu.cgadsub & 0x40) != 0;
            if (use_sub) {
                if (subl[x] == 5) { s = (uint16_t)(ppu.fixed_r | (ppu.fixed_g << 5) | (ppu.fixed_b << 10)); half = half && 0; }
                else s = subc[x];
            } else s = (uint16_t)(ppu.fixed_r | (ppu.fixed_g << 5) | (ppu.fixed_b << 10));
            if (black) half = 0;
            int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
            const int sr = s & 31, sg = (s >> 5) & 31, sb = (s >> 10) & 31;
            if (ppu.cgadsub & 0x80) { r -= sr; g -= sg; b -= sb; if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0; if (half) { r >>= 1; g >>= 1; b >>= 1; } }
            else { r += sr; g += sg; b += sb; if (half) { r >>= 1; g >>= 1; b >>= 1; } if (r > 31) r = 31; if (g > 31) g = 31; if (b > 31) b = 31; }
            c = (uint16_t)(r | (g << 5) | (b << 10));
        }
        /* to 8-bit RGB with the master brightness */
        const int r = ((c & 31) * bright / 15), g = (((c >> 5) & 31) * bright / 15), b = (((c >> 10) & 31) * bright / 15);
        dst[x] = 0xff000000u | ((uint32_t)((r << 3) | (r >> 2)) << 16) | ((uint32_t)((g << 3) | (g >> 2)) << 8) | (uint32_t)((b << 3) | (b >> 2));
    }
}
