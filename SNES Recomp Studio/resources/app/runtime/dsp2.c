/* SNES Recomp Studio: the DSP-2 (Dungeon Master), emulated at the level of
 * its commands, following snes9x's reverse engineering (dsp2.cpp). One byte
 * port at banks 20-3F/A0-BF, $6000-$6FFF and $8000-$BFFF. */
#include "snes.h"
#include "snesrt.h"
#include <string.h>

int snes_dsp2;
static struct {
    int waiting; uint8_t command;
    uint32_t in_count, in_index, out_count, out_index;
    uint8_t parameters[512], output[512];
    int Op05HasLen; int32_t Op05Len; uint8_t Op05Transparent;
    int Op06HasLen; int32_t Op06Len;
    int Op0DHasLen; int32_t Op0DOutLen, Op0DInLen;
} D;

static void op01(void) {
    uint8_t *p1 = D.parameters, *a = D.output, *b = D.output + 16;
    for (int j = 0; j < 8; j++) {
        const uint8_t c0 = *p1++, c1 = *p1++, c2 = *p1++, c3 = *p1++;
        *a++ = (uint8_t)((c0 & 0x10) << 3 | (c0 & 0x01) << 6 | (c1 & 0x10) << 1 | (c1 & 0x01) << 4 | (c2 & 0x10) >> 1 | (c2 & 0x01) << 2 | (c3 & 0x10) >> 3 | (c3 & 0x01));
        *a++ = (uint8_t)((c0 & 0x20) << 2 | (c0 & 0x02) << 5 | (c1 & 0x20) | (c1 & 0x02) << 3 | (c2 & 0x20) >> 2 | (c2 & 0x02) << 1 | (c3 & 0x20) >> 4 | (c3 & 0x02) >> 1);
        *b++ = (uint8_t)((c0 & 0x40) << 1 | (c0 & 0x04) << 4 | (c1 & 0x40) >> 1 | (c1 & 0x04) << 2 | (c2 & 0x40) >> 3 | (c2 & 0x04) | (c3 & 0x40) >> 5 | (c3 & 0x04) >> 2);
        *b++ = (uint8_t)((c0 & 0x80) | (c0 & 0x08) << 3 | (c1 & 0x80) >> 2 | (c1 & 0x08) << 1 | (c2 & 0x80) >> 4 | (c2 & 0x08) >> 1 | (c3 & 0x80) >> 6 | (c3 & 0x08) >> 3);
    }
}
static void op05(void) {
    const uint8_t color = D.Op05Transparent & 0x0f;
    for (int32_t n = 0; n < D.Op05Len; n++) {
        const uint8_t c1 = D.parameters[n], c2 = D.parameters[(D.Op05Len + n) & 511];
        D.output[n] = (uint8_t)((((c2 >> 4) == color) ? c1 & 0xf0 : c2 & 0xf0) | (((c2 & 0x0f) == color) ? c1 & 0x0f : c2 & 0x0f));
    }
}
static void op06(void) {
    for (int32_t i = 0, j = D.Op06Len - 1; i < D.Op06Len; i++, j--) D.output[j] = (uint8_t)((D.parameters[i] << 4) | (D.parameters[i] >> 4));
}
static void op09(void) {
    const uint32_t t = (uint32_t)(D.parameters[0] | (D.parameters[1] << 8)) * (uint32_t)(D.parameters[2] | (D.parameters[3] << 8));
    D.output[0] = (uint8_t)t; D.output[1] = (uint8_t)(t >> 8); D.output[2] = (uint8_t)(t >> 16); D.output[3] = (uint8_t)(t >> 24);
}
static void op0d(void) {
    uint8_t px[512];
    const uint32_t mul = D.Op0DInLen <= D.Op0DOutLen ? 0x10000u : (uint32_t)((D.Op0DInLen << 17) / ((D.Op0DOutLen << 1) + 1));
    uint32_t loc = 0;
    for (int32_t i = 0; i < D.Op0DOutLen * 2 && i < 512; i++) {
        const int32_t j = (int32_t)(loc >> 16);
        px[i] = (j & 1) ? (D.parameters[(j >> 1) & 511] & 0x0f) : (uint8_t)((D.parameters[(j >> 1) & 511] & 0xf0) >> 4);
        loc += mul;
    }
    for (int32_t i = 0; i < D.Op0DOutLen && i < 256; i++) D.output[i] = (uint8_t)((px[i << 1] << 4) | px[(i << 1) + 1]);
}

int dsp2_is(uint32_t a) {
    const uint8_t b = (uint8_t)(a >> 16) & 0x7f; const uint16_t o = (uint16_t)a;
    return b >= 0x20 && b <= 0x3f && ((o & 0xf000) == 0x6000 || (o >= 0x8000 && o < 0xc000));
}
void dsp2_write(uint8_t byte) {
    if (D.waiting) {
        D.command = byte; D.in_index = 0; D.waiting = 0;
        switch (byte) {
        case 0x01: D.in_count = 32; break;
        case 0x03: case 0x05: case 0x06: D.in_count = 1; break;
        case 0x09: D.in_count = 4; break;
        case 0x0d: D.in_count = 2; break;
        default: D.in_count = 0; break;
        }
    } else { D.parameters[D.in_index & 511] = byte; D.in_index++; }
    if (D.in_count == D.in_index) {
        D.waiting = 1; D.out_index = 0;
        switch (D.command) {
        case 0x01: D.out_count = 32; op01(); break;
        case 0x03: D.Op05Transparent = D.parameters[0]; break;
        case 0x05:
            if (D.Op05HasLen) { D.Op05HasLen = 0; D.out_count = (uint32_t)D.Op05Len; op05(); }
            else { D.Op05Len = D.parameters[0]; D.in_index = 0; D.in_count = (uint32_t)(2 * D.Op05Len); D.Op05HasLen = 1; if (byte) D.waiting = 0; }
            break;
        case 0x06:
            if (D.Op06HasLen) { D.Op06HasLen = 0; D.out_count = (uint32_t)D.Op06Len; op06(); }
            else { D.Op06Len = D.parameters[0]; D.in_index = 0; D.in_count = (uint32_t)D.Op06Len; D.Op06HasLen = 1; if (byte) D.waiting = 0; }
            break;
        case 0x09: D.out_count = 4; op09(); break;
        case 0x0d:
            if (D.Op0DHasLen) { D.Op0DHasLen = 0; D.out_count = (uint32_t)D.Op0DOutLen; op0d(); }
            else { D.Op0DInLen = D.parameters[0]; D.Op0DOutLen = D.parameters[1]; D.in_index = 0; D.in_count = (uint32_t)((D.Op0DInLen + 1) >> 1); D.Op0DHasLen = 1; if (byte) D.waiting = 0; }
            break;
        }
    }
}
uint8_t dsp2_read(void) {
    if (!D.out_count) return 0xff;
    const uint8_t t = D.output[D.out_index & 511];
    if (++D.out_index == D.out_count) D.out_count = 0;
    return t;
}
void dsp2_reset(void) { memset(&D, 0, sizeof D); D.waiting = 1; }
