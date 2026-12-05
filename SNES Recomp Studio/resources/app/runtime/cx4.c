/* SNES Recomp Studio: Capcom's Cx4 (Mega Man X2, X3), emulated at the level
 * of its commands, following the reverse engineering in snes9x (c4emu.cpp,
 * c4.cpp). The chip's 8 KB RAM and registers sit at $6000-$7FFF of the
 * system banks; a write to $7F4F runs a command, a write to $7F47 copies
 * ROM into its RAM. */
#include "snes.h"
#include "snesrt.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

int snes_cx4;
static uint8_t RAMbuf[0x10000]; /* 8 KB used; the rest absorbs overruns as snes9x's buffer does */
#define C4RAM RAMbuf
static int16_t SinT[512], CosT[512];
static const uint8_t TestPattern[48] = {
    0x00,0x00,0x00,0xff, 0xff,0xff,0x00,0xff, 0x00,0x00,0x00,0xff, 0xff,0xff,0x00,0x00,
    0xff,0xff,0x00,0x00, 0x80,0xff,0xff,0x7f, 0x00,0x80,0x00,0xff, 0x7f,0x00,0xff,0x7f,
    0xff,0x7f,0xff,0xff, 0x00,0x00,0x01,0xff, 0xff,0xfe,0x00,0x01, 0x00,0xff,0xfe,0x00 };

#define SAR(v, n) ((v) >> (n))
#define RW(p) ((uint16_t)((p)[0] | ((p)[1] << 8)))
#define R3(p) ((uint32_t)((p)[0] | ((p)[1] << 8) | ((p)[2] << 16)))
static inline void WW(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void W3(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); }
static uint8_t* memptr(uint32_t a) {
    const uint32_t o = ((a & 0xff0000) >> 1) + (a & 0x7fff);
    return cart.rom + (cart.rom_size ? o % cart.rom_size : 0);
}

static int16_t WFX, WFY, WFZ, WFX2, WFY2, WFDist, WFScale, FX, FY, FAngle, FDist, FDistVal;
#define C4_PI 3.14159265

static void TransfWireFrame(void) {
    double x = WFX, y = WFY, z = (double)WFZ - 0x95, t, y2, z2, x2;
    t = -(double)WFX2 * C4_PI * 2 / 128; y2 = y * cos(t) - z * sin(t); z2 = y * sin(t) + z * cos(t);
    t = -(double)WFY2 * C4_PI * 2 / 128; x2 = x * cos(t) + z2 * sin(t); z = x * -sin(t) + z2 * cos(t);
    t = -(double)WFDist * C4_PI * 2 / 128; x = x2 * cos(t) - y2 * sin(t); y = x2 * sin(t) + y2 * cos(t);
    WFX = (int16_t)(x * (double)WFScale / (0x90 * (z + 0x95)) * 0x95);
    WFY = (int16_t)(y * (double)WFScale / (0x90 * (z + 0x95)) * 0x95);
}
static void TransfWireFrame2(void) {
    double x = WFX, y = WFY, z = WFZ, t, y2, z2, x2;
    t = -(double)WFX2 * C4_PI * 2 / 128; y2 = y * cos(t) - z * sin(t); z2 = y * sin(t) + z * cos(t);
    t = -(double)WFY2 * C4_PI * 2 / 128; x2 = x * cos(t) + z2 * sin(t); z = x * -sin(t) + z2 * cos(t);
    t = -(double)WFDist * C4_PI * 2 / 128; x = x2 * cos(t) - y2 * sin(t); y = x2 * sin(t) + y2 * cos(t);
    (void)z;
    WFX = (int16_t)(x * (double)WFScale / 0x100);
    WFY = (int16_t)(y * (double)WFScale / 0x100);
}
static void CalcWireFrame(void) {
    WFX = (int16_t)(WFX2 - WFX);
    WFY = (int16_t)(WFY2 - WFY);
    if (abs(WFX) > abs(WFY)) {
        WFDist = (int16_t)(abs(WFX) + 1);
        WFY = (int16_t)(256 * (double)WFY / abs(WFX));
        WFX = WFX < 0 ? -256 : 256;
    } else if (WFY != 0) {
        WFDist = (int16_t)(abs(WFY) + 1);
        WFX = (int16_t)(256 * (double)WFX / abs(WFY));
        WFY = WFY < 0 ? -256 : 256;
    } else WFDist = 0;
}
static void Op1F(void) {
    if (FX == 0) FAngle = FY > 0 ? 0x80 : 0x180;
    else {
        FAngle = (int16_t)(atan((double)FY / FX) / (C4_PI * 2) * 512);
        if (FX < 0) FAngle += 0x100;
        FAngle &= 0x1ff;
    }
}
static void Op0D(void) {
    double t = sqrt((double)FY * FY + (double)FX * FX);
    t = FDistVal / t;
    FY = (int16_t)(FY * t * 0.99);
    FX = (int16_t)(FX * t * 0.98);
}

static void ConvOAM(void) {
    uint8_t* OAMptr = C4RAM + (C4RAM[0x626] << 2);
    for (uint8_t* i = C4RAM + 0x1fd; i > OAMptr; i -= 4) *i = 0xe0;
    const uint16_t gX = RW(C4RAM + 0x621), gY = RW(C4RAM + 0x623);
    uint8_t* OAMptr2 = C4RAM + 0x200 + (C4RAM[0x626] >> 2);
    if (C4RAM[0x620] == 0) return;
    uint8_t SprCount = (uint8_t)(128 - C4RAM[0x626]);
    uint8_t offset = (uint8_t)((C4RAM[0x626] & 3) * 2);
    uint8_t* src = C4RAM + 0x220;
    for (int i = C4RAM[0x620]; i > 0 && SprCount > 0; i--, src += 16) {
        const int16_t SprX = (int16_t)(RW(src) - gX), SprY = (int16_t)(RW(src + 2) - gY);
        const uint8_t SprName = src[5], SprAttr = (uint8_t)(src[4] | src[6]);
        uint8_t* spr = memptr(R3(src + 7));
        if (*spr != 0) {
            for (int n = *spr++; n > 0 && SprCount > 0; n--, spr += 4) {
                int16_t X = (int8_t)spr[1];
                if (SprAttr & 0x40) X = (int16_t)(-X - ((spr[0] & 0x20) ? 16 : 8));
                X = (int16_t)(X + SprX);
                if (X >= -16 && X <= 272) {
                    int16_t Y = (int8_t)spr[2];
                    if (SprAttr & 0x80) Y = (int16_t)(-Y - ((spr[0] & 0x20) ? 16 : 8));
                    Y = (int16_t)(Y + SprY);
                    if (Y >= -16 && Y <= 224) {
                        OAMptr[0] = (uint8_t)X; OAMptr[1] = (uint8_t)Y;
                        OAMptr[2] = (uint8_t)(SprName + spr[3]);
                        OAMptr[3] = (uint8_t)(SprAttr ^ (spr[0] & 0xc0));
                        *OAMptr2 &= (uint8_t)~(3 << offset);
                        if (X & 0x100) *OAMptr2 |= (uint8_t)(1 << offset);
                        if (spr[0] & 0x20) *OAMptr2 |= (uint8_t)(2 << offset);
                        OAMptr += 4; SprCount--;
                        offset = (uint8_t)((offset + 2) & 6);
                        if (offset == 0) OAMptr2++;
                    }
                }
            }
        } else if (SprCount > 0) {
            OAMptr[0] = (uint8_t)SprX; OAMptr[1] = (uint8_t)SprY; OAMptr[2] = SprName; OAMptr[3] = SprAttr;
            *OAMptr2 &= (uint8_t)~(3 << offset);
            *OAMptr2 |= (uint8_t)(((SprX & 0x100) ? 3 : 2) << offset);
            OAMptr += 4; SprCount--;
            offset = (uint8_t)((offset + 2) & 6);
            if (offset == 0) OAMptr2++;
        }
    }
}

static void DoScaleRotate(int pad) {
    int16_t A, B, C, D;
    int32_t XS = RW(C4RAM + 0x1f8f); if (XS & 0x8000) XS = 0x7fff;
    int32_t YS = RW(C4RAM + 0x1f92); if (YS & 0x8000) YS = 0x7fff;
    const uint16_t ang = RW(C4RAM + 0x1f80);
    if (ang == 0) { A = (int16_t)XS; B = 0; C = 0; D = (int16_t)YS; }
    else if (ang == 128) { A = 0; B = (int16_t)-YS; C = (int16_t)XS; D = 0; }
    else if (ang == 256) { A = (int16_t)-XS; B = 0; C = 0; D = (int16_t)-YS; }
    else if (ang == 384) { A = 0; B = (int16_t)YS; C = (int16_t)-XS; D = 0; }
    else {
        A = (int16_t)SAR(CosT[ang & 0x1ff] * XS, 15);
        B = (int16_t)-SAR(SinT[ang & 0x1ff] * YS, 15);
        C = (int16_t)SAR(SinT[ang & 0x1ff] * XS, 15);
        D = (int16_t)SAR(CosT[ang & 0x1ff] * YS, 15);
    }
    const uint8_t w = C4RAM[0x1f89] & ~7, h = C4RAM[0x1f8c] & ~7;
    memset(C4RAM, 0, (size_t)((w + pad / 4) * h / 2));
    const int32_t Cx = (int16_t)RW(C4RAM + 0x1f83), Cy = (int16_t)RW(C4RAM + 0x1f86);
    int32_t LineX = (Cx << 12) - Cx * A - Cx * B;
    int32_t LineY = (Cy << 12) - Cy * C - Cy * D;
    int outidx = 0; uint8_t bit = 0x80;
    for (int y = 0; y < h; y++) {
        uint32_t X = (uint32_t)LineX, Y = (uint32_t)LineY;
        for (int x = 0; x < w; x++) {
            uint8_t byte;
            if ((X >> 12) >= w || (Y >> 12) >= h) byte = 0;
            else {
                const uint32_t addr = (Y >> 12) * w + (X >> 12);
                byte = C4RAM[(0x600 + (addr >> 1)) & 0xffff];
                if (addr & 1) byte >>= 4;
            }
            if (outidx >= 0 && outidx < 0xffe0) {
                if (byte & 1) C4RAM[outidx] |= bit;
                if (byte & 2) C4RAM[outidx + 1] |= bit;
                if (byte & 4) C4RAM[outidx + 16] |= bit;
                if (byte & 8) C4RAM[outidx + 17] |= bit;
            }
            bit >>= 1;
            if (!bit) { bit = 0x80; outidx += 32; }
            X += (uint32_t)(int32_t)A; Y += (uint32_t)(int32_t)C;
        }
        outidx += 2 + pad;
        if (outidx & 0x10) outidx &= ~0x10;
        else outidx -= w * 4 + pad;
        LineX += B; LineY += D;
    }
}

static void DrawLine(int32_t X1, int32_t Y1, int16_t Z1, int32_t X2, int32_t Y2, int16_t Z2, uint8_t Color) {
    WFX = (int16_t)X1; WFY = (int16_t)Y1; WFZ = Z1;
    WFScale = C4RAM[0x1f90]; WFX2 = C4RAM[0x1f86]; WFY2 = C4RAM[0x1f87]; WFDist = C4RAM[0x1f88];
    TransfWireFrame2();
    X1 = (WFX + 48) << 8; Y1 = (WFY + 48) << 8;
    WFX = (int16_t)X2; WFY = (int16_t)Y2; WFZ = Z2;
    TransfWireFrame2();
    X2 = (WFX + 48) << 8; Y2 = (WFY + 48) << 8;
    WFX = (int16_t)(X1 >> 8); WFY = (int16_t)(Y1 >> 8); WFX2 = (int16_t)(X2 >> 8); WFY2 = (int16_t)(Y2 >> 8);
    CalcWireFrame();
    X2 = WFX; Y2 = WFY;
    for (int i = WFDist ? WFDist : 1; i > 0; i--) {
        if (X1 > 0xff && Y1 > 0xff && X1 < 0x6000 && Y1 < 0x6000) {
            const uint16_t addr = (uint16_t)((((Y1 >> 8) >> 3) << 8) - (((Y1 >> 8) >> 3) << 6) + (((X1 >> 8) >> 3) << 4) + ((Y1 >> 8) & 7) * 2);
            const uint8_t bit = (uint8_t)(0x80 >> ((X1 >> 8) & 7));
            C4RAM[addr + 0x300] &= (uint8_t)~bit; C4RAM[addr + 0x301] &= (uint8_t)~bit;
            if (Color & 1) C4RAM[addr + 0x300] |= bit;
            if (Color & 2) C4RAM[addr + 0x301] |= bit;
        }
        X1 += X2; Y1 += Y2;
    }
}
static void DrawWireFrame(void) {
    uint8_t* line = memptr(R3(C4RAM + 0x1f80));
    for (int i = C4RAM[0x295]; i > 0; i--, line += 5) {
        uint8_t *p1, *p2;
        if (line[0] == 0xff && line[1] == 0xff) {
            uint8_t* tmp = line - 5;
            while (tmp[2] == 0xff && tmp[3] == 0xff) tmp -= 5;
            p1 = memptr((uint32_t)(C4RAM[0x1f82] << 16) | (tmp[2] << 8) | tmp[3]);
        } else p1 = memptr((uint32_t)(C4RAM[0x1f82] << 16) | (line[0] << 8) | line[1]);
        p2 = memptr((uint32_t)(C4RAM[0x1f82] << 16) | (line[2] << 8) | line[3]);
        DrawLine((int16_t)((p1[0] << 8) | p1[1]), (int16_t)((p1[2] << 8) | p1[3]), (int16_t)((p1[4] << 8) | p1[5]),
                 (int16_t)((p2[0] << 8) | p2[1]), (int16_t)((p2[2] << 8) | p2[3]), (int16_t)((p2[4] << 8) | p2[5]), line[4]);
    }
}
static void TransformLines(void) {
    WFX2 = C4RAM[0x1f83]; WFY2 = C4RAM[0x1f86]; WFDist = C4RAM[0x1f89]; WFScale = C4RAM[0x1f8c];
    uint8_t* ptr = C4RAM;
    for (int i = RW(C4RAM + 0x1f80); i > 0 && ptr < C4RAM + 0xfff0; i--, ptr += 0x10) {
        WFX = (int16_t)RW(ptr + 1); WFY = (int16_t)RW(ptr + 5); WFZ = (int16_t)RW(ptr + 9);
        TransfWireFrame();
        WW(ptr + 1, (uint16_t)(WFX + 0x80)); WW(ptr + 5, (uint16_t)(WFY + 0x50));
    }
    WW(C4RAM + 0x600, 23); WW(C4RAM + 0x602, 0x60); WW(C4RAM + 0x605, 0x40);
    WW(C4RAM + 0x608, 23); WW(C4RAM + 0x60a, 0x60); WW(C4RAM + 0x60d, 0x40);
    ptr = C4RAM + 0xb02;
    uint8_t* ptr2 = C4RAM;
    for (int i = RW(C4RAM + 0xb00); i > 0 && ptr2 < C4RAM + 0xf000; i--, ptr += 2, ptr2 += 8) {
        WFX = (int16_t)RW(C4RAM + (ptr[0] << 4) + 1); WFY = (int16_t)RW(C4RAM + (ptr[0] << 4) + 5);
        WFX2 = (int16_t)RW(C4RAM + (ptr[1] << 4) + 1); WFY2 = (int16_t)RW(C4RAM + (ptr[1] << 4) + 5);
        CalcWireFrame();
        WW(ptr2 + 0x600, (uint16_t)(WFDist ? WFDist : 1));
        WW(ptr2 + 0x602, (uint16_t)WFX);
        WW(ptr2 + 0x605, (uint16_t)WFY);
    }
}
static void BitPlaneWave(void) {
    static const uint16_t bmp[40] = {
        0x0000,0x0002,0x0004,0x0006,0x0008,0x000A,0x000C,0x000E, 0x0200,0x0202,0x0204,0x0206,0x0208,0x020A,0x020C,0x020E,
        0x0400,0x0402,0x0404,0x0406,0x0408,0x040A,0x040C,0x040E, 0x0600,0x0602,0x0604,0x0606,0x0608,0x060A,0x060C,0x060E,
        0x0800,0x0802,0x0804,0x0806,0x0808,0x080A,0x080C,0x080E };
    uint8_t* dst = C4RAM;
    uint32_t wp = C4RAM[0x1f83];
    uint16_t m1 = 0xc0c0, m2 = 0x3f3f;
    for (int j = 0; j < 0x10; j++) {
        for (int half = 0; half < 2; half++) {
            do {
                int16_t height = (int16_t)(-((int8_t)C4RAM[wp + 0xb00]) - 16);
                for (int i = 0; i < 40; i++) {
                    uint16_t tmp = RW(dst + bmp[i]) & m2;
                    if (height >= 0) {
                        if (height < 8) tmp |= m1 & RW(C4RAM + (half ? 0xa10 : 0xa00) + height * 2);
                        else tmp |= m1 & 0xff00;
                    }
                    WW(dst + bmp[i], tmp);
                    height++;
                }
                wp = (wp + 1) & 0x7f;
                m1 = (uint16_t)((m1 >> 2) | (m1 << 6));
                m2 = (uint16_t)((m2 >> 2) | (m2 << 6));
            } while (m1 != 0xc0c0);
            dst += 16;
        }
    }
}
static void SprDisintegrate(void) {
    const uint8_t width = C4RAM[0x1f89], height = C4RAM[0x1f8c];
    const int32_t Cx = (int16_t)RW(C4RAM + 0x1f80), Cy = (int16_t)RW(C4RAM + 0x1f83);
    const int32_t sX = (int16_t)RW(C4RAM + 0x1f86), sY = (int16_t)RW(C4RAM + 0x1f8f);
    const uint32_t StartX = (uint32_t)(-Cx * sX + (Cx << 8)), StartY = (uint32_t)(-Cy * sY + (Cy << 8));
    uint8_t* src = C4RAM + 0x600;
    memset(C4RAM, 0, (size_t)(width * height / 2));
    uint32_t y = StartY;
    for (uint32_t i = 0; i < height; i++, y += (uint32_t)sY) {
        uint32_t x = StartX;
        for (uint32_t j = 0; j < width; j++, x += (uint32_t)sX) {
            if ((x >> 8) < width && (y >> 8) < height && (y >> 8) * width + (x >> 8) < 0x2000) {
                const uint8_t px = (j & 1) ? (*src >> 4) : *src;
                const uint32_t idx = (y >> 11) * width * 4 + (x >> 11) * 32 + ((y >> 8) & 7) * 2;
                const uint8_t mask = (uint8_t)(0x80 >> ((x >> 8) & 7));
                if (idx < 0xffe0) {
                    if (px & 1) C4RAM[idx] |= mask;
                    if (px & 2) C4RAM[idx + 1] |= mask;
                    if (px & 4) C4RAM[idx + 16] |= mask;
                    if (px & 8) C4RAM[idx + 17] |= mask;
                }
            }
            if ((j & 1) && src < C4RAM + 0xffff) src++;
        }
    }
}
static void ProcessSprites(void) {
    switch (C4RAM[0x1f4d]) {
    case 0x00: ConvOAM(); break;
    case 0x03: DoScaleRotate(0); break;
    case 0x05: TransformLines(); break;
    case 0x07: DoScaleRotate(64); break;
    case 0x08: DrawWireFrame(); break;
    case 0x0b: SprDisintegrate(); break;
    case 0x0c: BitPlaneWave(); break;
    }
}

uint8_t cx4_read(uint16_t a) {
    if (a == 0x7f5e) return 0;
    return C4RAM[(a - 0x6000) & 0x1fff];
}
void cx4_write(uint16_t a, uint8_t byte) {
    C4RAM[(a - 0x6000) & 0x1fff] = byte;
    if (a == 0x7f4f) {
        if (C4RAM[0x1f4d] == 0x0e && byte < 0x40 && (byte & 3) == 0) { C4RAM[0x1f80] = byte >> 2; return; }
        switch (byte) {
        case 0x00: ProcessSprites(); break;
        case 0x01: memset(C4RAM + 0x300, 0, 16 * 12 * 3 * 4); DrawWireFrame(); break;
        case 0x05: {
            int32_t tmp = 0x10000;
            if (RW(C4RAM + 0x1f83)) tmp = SAR((tmp / RW(C4RAM + 0x1f83)) * RW(C4RAM + 0x1f81), 8);
            WW(C4RAM + 0x1f80, (uint16_t)tmp);
            break;
        }
        case 0x0d:
            FX = (int16_t)RW(C4RAM + 0x1f80); FY = (int16_t)RW(C4RAM + 0x1f83); FDistVal = (int16_t)RW(C4RAM + 0x1f86);
            Op0D();
            WW(C4RAM + 0x1f89, (uint16_t)FX); WW(C4RAM + 0x1f8c, (uint16_t)FY);
            break;
        case 0x10: {
            int32_t r1 = RW(C4RAM + 0x1f83);
            if (r1 & 0x8000) r1 |= ~0x7fff; else r1 &= 0x7fff;
            int32_t tmp = SAR(r1 * CosT[RW(C4RAM + 0x1f80) & 0x1ff] * 2, 16);
            W3(C4RAM + 0x1f86, (uint32_t)tmp);
            tmp = SAR(r1 * SinT[RW(C4RAM + 0x1f80) & 0x1ff] * 2, 16);
            W3(C4RAM + 0x1f89, (uint32_t)(tmp - SAR(tmp, 6)));
            break;
        }
        case 0x13: {
            int32_t tmp = SAR((int32_t)RW(C4RAM + 0x1f83) * CosT[RW(C4RAM + 0x1f80) & 0x1ff] * 2, 8);
            W3(C4RAM + 0x1f86, (uint32_t)tmp);
            tmp = SAR((int32_t)RW(C4RAM + 0x1f83) * SinT[RW(C4RAM + 0x1f80) & 0x1ff] * 2, 8);
            W3(C4RAM + 0x1f89, (uint32_t)tmp);
            break;
        }
        case 0x15:
            FX = (int16_t)RW(C4RAM + 0x1f80); FY = (int16_t)RW(C4RAM + 0x1f83);
            FDist = (int16_t)sqrt((double)FX * FX + (double)FY * FY);
            WW(C4RAM + 0x1f80, (uint16_t)FDist);
            break;
        case 0x1f:
            FX = (int16_t)RW(C4RAM + 0x1f80); FY = (int16_t)RW(C4RAM + 0x1f83);
            Op1F();
            WW(C4RAM + 0x1f86, (uint16_t)FAngle);
            break;
        case 0x22: {
            const int16_t a1 = RW(C4RAM + 0x1f8c) & 0x1ff, a2 = RW(C4RAM + 0x1f8f) & 0x1ff;
            const int32_t tan1 = CosT[a1] ? (int32_t)(((int32_t)SinT[a1] << 16) / CosT[a1]) : (int32_t)0x80000000;
            const int32_t tan2 = CosT[a2] ? (int32_t)(((int32_t)SinT[a2] << 16) / CosT[a2]) : (int32_t)0x80000000;
            int16_t y = (int16_t)(RW(C4RAM + 0x1f83) - RW(C4RAM + 0x1f89));
            for (int j = 0; j < 225; j++) {
                int16_t left, right;
                if (y >= 0) {
                    left = (int16_t)(SAR((int64_t)tan1 * y, 16) - RW(C4RAM + 0x1f80) + RW(C4RAM + 0x1f86));
                    right = (int16_t)(SAR((int64_t)tan2 * y, 16) - RW(C4RAM + 0x1f80) + RW(C4RAM + 0x1f86) + RW(C4RAM + 0x1f93));
                    if (left < 0 && right < 0) { left = 1; right = 0; }
                    else if (left < 0) left = 0;
                    else if (right < 0) right = 0;
                    if (left > 255 && right > 255) { left = 255; right = 254; }
                    else if (left > 255) left = 255;
                    else if (right > 255) right = 255;
                } else { left = 1; right = 0; }
                C4RAM[j + 0x800] = (uint8_t)left;
                C4RAM[j + 0x900] = (uint8_t)right;
                y++;
            }
            break;
        }
        case 0x25: {
            int32_t foo = (int32_t)R3(C4RAM + 0x1f80), bar = (int32_t)R3(C4RAM + 0x1f83);
            W3(C4RAM + 0x1f80, (uint32_t)(foo * bar));
            break;
        }
        case 0x2d:
            WFX = (int16_t)RW(C4RAM + 0x1f81); WFY = (int16_t)RW(C4RAM + 0x1f84); WFZ = (int16_t)RW(C4RAM + 0x1f87);
            WFX2 = C4RAM[0x1f89]; WFY2 = C4RAM[0x1f8a]; WFDist = C4RAM[0x1f8b]; WFScale = (int16_t)RW(C4RAM + 0x1f90);
            TransfWireFrame2();
            WW(C4RAM + 0x1f80, (uint16_t)WFX); WW(C4RAM + 0x1f83, (uint16_t)WFY);
            break;
        case 0x40: { uint16_t sum = 0; for (int i = 0; i < 0x800; i++) sum = (uint16_t)(sum + C4RAM[i]); WW(C4RAM + 0x1f80, sum); break; }
        case 0x54: {
            int64_t v = (int64_t)R3(C4RAM + 0x1f80);
            if (v & 0x800000) v |= (int64_t)0xffffffffff000000ull;
            v *= v;
            W3(C4RAM + 0x1f83, (uint32_t)v); W3(C4RAM + 0x1f86, (uint32_t)(v >> 24));
            break;
        }
        case 0x5c: memcpy(C4RAM, TestPattern, sizeof(TestPattern)); break;
        case 0x89: C4RAM[0x1f80] = 0x36; C4RAM[0x1f81] = 0x43; C4RAM[0x1f82] = 0x05; break;
        }
    } else if (a == 0x7f47) {
        const uint16_t dst = RW(C4RAM + 0x1f45) & 0x1fff, n = RW(C4RAM + 0x1f43);
        const uint8_t* s = memptr(R3(C4RAM + 0x1f40));
        for (uint32_t k = 0; k < n && dst + k < sizeof(RAMbuf); k++) {
            const size_t so = (size_t)(s - cart.rom) + k;
            C4RAM[dst + k] = cart.rom[cart.rom_size ? so % cart.rom_size : 0];
        }
    }
}
void cx4_reset(void) {
    memset(RAMbuf, 0, sizeof(RAMbuf));
    for (int i = 0; i < 512; i++) {
        SinT[i] = (int16_t)lround(32767.0 * sin(2 * C4_PI * i / 512));
        CosT[i] = (int16_t)lround(32767.0 * cos(2 * C4_PI * i / 512));
    }
}
