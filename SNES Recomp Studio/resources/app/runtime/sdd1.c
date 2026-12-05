/* SNES Recomp Studio: the S-DD1 (Street Fighter Alpha 2, Star Ocean): a
 * ROM bank controller (banks C0-FF in four 1 MB windows, $4804-$4807) and a
 * graphics decompressor that feeds DMA. The decompressor follows Andreas
 * Naive's reverse engineering (public domain), as ported in bsnes. */
#include "snes.h"
#include "snesrt.h"
#include <string.h>

int snes_sdd1;
uint8_t sdd1_r4800, sdd1_r4801, sdd1_mmc[4] = { 0, 1, 2, 3 };
void snes_map_memory(void);

static inline uint8_t mmc_read(uint32_t addr) {
    const uint32_t o = ((uint32_t)(sdd1_mmc[(addr >> 20) & 3] & 0xf) << 20) | (addr & 0xfffff);
    return cart.rom[cart.rom_size ? o % cart.rom_size : 0];
}

/* input manager */
static uint32_t im_offset; static unsigned im_bits;
static uint8_t im_codeword(uint8_t len) {
    uint8_t w = (uint8_t)(mmc_read(im_offset) << im_bits);
    im_bits++;
    if (w & 0x80) { w |= (uint8_t)(mmc_read(im_offset + 1) >> (9 - im_bits)); im_bits += len; }
    if (im_bits & 8) { im_offset++; im_bits &= 7; }
    return w;
}
/* golomb-code decoder */
static const uint8_t runCount[256] = {
    0x00,0x00,0x01,0x00,0x03,0x01,0x02,0x00,0x07,0x03,0x05,0x01,0x06,0x02,0x04,0x00,
    0x0f,0x07,0x0b,0x03,0x0d,0x05,0x09,0x01,0x0e,0x06,0x0a,0x02,0x0c,0x04,0x08,0x00,
    0x1f,0x0f,0x17,0x07,0x1b,0x0b,0x13,0x03,0x1d,0x0d,0x15,0x05,0x19,0x09,0x11,0x01,
    0x1e,0x0e,0x16,0x06,0x1a,0x0a,0x12,0x02,0x1c,0x0c,0x14,0x04,0x18,0x08,0x10,0x00,
    0x3f,0x1f,0x2f,0x0f,0x37,0x17,0x27,0x07,0x3b,0x1b,0x2b,0x0b,0x33,0x13,0x23,0x03,
    0x3d,0x1d,0x2d,0x0d,0x35,0x15,0x25,0x05,0x39,0x19,0x29,0x09,0x31,0x11,0x21,0x01,
    0x3e,0x1e,0x2e,0x0e,0x36,0x16,0x26,0x06,0x3a,0x1a,0x2a,0x0a,0x32,0x12,0x22,0x02,
    0x3c,0x1c,0x2c,0x0c,0x34,0x14,0x24,0x04,0x38,0x18,0x28,0x08,0x30,0x10,0x20,0x00,
    0x7f,0x3f,0x5f,0x1f,0x6f,0x2f,0x4f,0x0f,0x77,0x37,0x57,0x17,0x67,0x27,0x47,0x07,
    0x7b,0x3b,0x5b,0x1b,0x6b,0x2b,0x4b,0x0b,0x73,0x33,0x53,0x13,0x63,0x23,0x43,0x03,
    0x7d,0x3d,0x5d,0x1d,0x6d,0x2d,0x4d,0x0d,0x75,0x35,0x55,0x15,0x65,0x25,0x45,0x05,
    0x79,0x39,0x59,0x19,0x69,0x29,0x49,0x09,0x71,0x31,0x51,0x11,0x61,0x21,0x41,0x01,
    0x7e,0x3e,0x5e,0x1e,0x6e,0x2e,0x4e,0x0e,0x76,0x36,0x56,0x16,0x66,0x26,0x46,0x06,
    0x7a,0x3a,0x5a,0x1a,0x6a,0x2a,0x4a,0x0a,0x72,0x32,0x52,0x12,0x62,0x22,0x42,0x02,
    0x7c,0x3c,0x5c,0x1c,0x6c,0x2c,0x4c,0x0c,0x74,0x34,0x54,0x14,0x64,0x24,0x44,0x04,
    0x78,0x38,0x58,0x18,0x68,0x28,0x48,0x08,0x70,0x30,0x50,0x10,0x60,0x20,0x40,0x00 };
/* bit generators */
static uint8_t bg_mps[8], bg_lps[8];
static uint8_t bg_bit(int n, int* eor) {
    if (!(bg_mps[n] || bg_lps[n])) {
        const uint8_t w = im_codeword((uint8_t)n);
        if (w & 0x80) { bg_lps[n] = 1; bg_mps[n] = runCount[w >> (n ^ 7)]; }
        else bg_mps[n] = (uint8_t)(1 << n);
    }
    uint8_t bit;
    if (bg_mps[n]) { bit = 0; bg_mps[n]--; } else { bit = 1; bg_lps[n] = 0; }
    *eor = !(bg_mps[n] || bg_lps[n]);
    return bit;
}
/* probability estimation */
static const uint8_t evo[33][3] = {
    {0,25,25},{0,2,1},{0,3,1},{0,4,2},{0,5,3},{1,6,4},{1,7,5},{1,8,6},{1,9,7},{2,10,8},{2,11,9},{2,12,10},{2,13,11},
    {3,14,12},{3,15,13},{3,16,14},{3,17,15},{4,18,16},{4,19,17},{5,20,18},{5,21,19},{6,22,20},{6,23,21},{7,24,22},
    {7,24,23},{0,26,1},{1,27,2},{2,28,4},{3,29,8},{4,30,12},{5,31,16},{6,32,18},{7,24,22} };
static uint8_t ctx_status[32], ctx_mps[32];
static uint8_t pem_bit(uint8_t c) {
    const uint8_t st = ctx_status[c], mps = ctx_mps[c];
    int eor;
    const uint8_t bit = bg_bit(evo[st][0], &eor);
    if (eor) {
        if (bit) { if (!(st & 0xfe)) ctx_mps[c] ^= 1; ctx_status[c] = evo[st][2]; }
        else ctx_status[c] = evo[st][1];
    }
    return bit ^ mps;
}
/* context model */
static uint8_t cm_planes, cm_ctxbits, cm_bitnum, cm_plane;
static uint16_t cm_prev[8];
static uint8_t cm_bit(void) {
    switch (cm_planes) {
    case 0x00: cm_plane ^= 1; break;
    case 0x40: cm_plane ^= 1; if (!(cm_bitnum & 0x7f)) cm_plane = (uint8_t)((cm_plane + 2) & 7); break;
    case 0x80: cm_plane ^= 1; if (!(cm_bitnum & 0x7f)) cm_plane ^= 2; break;
    case 0xc0: cm_plane = cm_bitnum & 7; break;
    }
    uint16_t* cb = &cm_prev[cm_plane];
    uint8_t c = (uint8_t)((cm_plane & 1) << 4);
    switch (cm_ctxbits) {
    case 0x00: c |= (uint8_t)(((*cb & 0x01c0) >> 5) | (*cb & 1)); break;
    case 0x10: c |= (uint8_t)(((*cb & 0x0180) >> 5) | (*cb & 1)); break;
    case 0x20: c |= (uint8_t)(((*cb & 0x00c0) >> 5) | (*cb & 1)); break;
    case 0x30: c |= (uint8_t)(((*cb & 0x0180) >> 5) | (*cb & 3)); break;
    }
    const uint8_t bit = pem_bit(c);
    *cb = (uint16_t)((*cb << 1) | bit);
    cm_bitnum++;
    return bit;
}
/* output logic */
static uint8_t ol_planes, r0, r1, r2;
static uint8_t ol_byte(void) {
    if (ol_planes == 0xc0) {
        for (r0 = 1, r1 = 0; r0; r0 <<= 1) if (cm_bit()) r1 |= r0;
        return r1;
    }
    if (r0 == 0) { r0 = (uint8_t)~r0; return r2; }
    for (r0 = 0x80, r1 = 0, r2 = 0; r0; r0 >>= 1) { if (cm_bit()) r1 |= r0; if (cm_bit()) r2 |= r0; }
    return r1;
}
static void dec_init(uint32_t off) {
    im_offset = off; im_bits = 4;
    memset(bg_mps, 0, sizeof bg_mps); memset(bg_lps, 0, sizeof bg_lps);
    memset(ctx_status, 0, sizeof ctx_status); memset(ctx_mps, 0, sizeof ctx_mps);
    const uint8_t h = mmc_read(off);
    cm_planes = h & 0xc0; cm_ctxbits = h & 0x30; cm_bitnum = 0; memset(cm_prev, 0, sizeof cm_prev);
    cm_plane = cm_planes == 0x40 ? 7 : cm_planes == 0x80 ? 3 : 1;
    ol_planes = h & 0xc0; r0 = 1;
}

/* DMA: a channel enabled in both $4800 and $4801 reading banks C0-FF streams decompressed bytes */
int sdd1_dma_start(int ch, uint32_t src) {
    if (!snes_sdd1 || !((sdd1_r4800 & sdd1_r4801) & (1 << ch)) || (src >> 16) < 0xc0) return 0;
    dec_init(src);
    return 1;
}
uint8_t sdd1_dma_byte(void) { return ol_byte(); }
void sdd1_dma_end(int ch) { sdd1_r4801 &= (uint8_t)~(1 << ch); }

int sdd1_io_read(uint16_t a, uint8_t* v) {
    switch (a) {
    case 0x4800: *v = sdd1_r4800; return 1;
    case 0x4801: *v = sdd1_r4801; return 1;
    case 0x4804: case 0x4805: case 0x4806: case 0x4807: *v = sdd1_mmc[a & 3]; return 1;
    }
    return 0;
}
int sdd1_io_write(uint16_t a, uint8_t v) {
    switch (a) {
    case 0x4800: sdd1_r4800 = v; return 1;
    case 0x4801: sdd1_r4801 = v; return 1;
    case 0x4804: case 0x4805: case 0x4806: case 0x4807: sdd1_mmc[a & 3] = v & 0x8f; snes_map_memory(); return 1;
    }
    return 0;
}
void sdd1_reset(void) { sdd1_r4800 = sdd1_r4801 = 0; for (int k = 0; k < 4; k++) sdd1_mmc[k] = (uint8_t)k; }
