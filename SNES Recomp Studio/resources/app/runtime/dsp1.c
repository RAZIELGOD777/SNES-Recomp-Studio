/* SNES Recomp Studio: the DSP-1 math chip (Super Mario Kart, Pilotwings,
 * Suzuka 8 Hours, Super Bases Loaded 2, Ballz 3D, Lock On, IndyCar...),
 * emulated at the level of its commands. The algorithms follow the
 * reverse-engineered DSP-1 command set as implemented in bsnes' HLE
 * (dsp1emu.cpp, by Andreas Naive, John Weidman and others); the chip's data
 * tables are computed here instead of copied (shift tables, reciprocal
 * seeds, square roots). Four correction constants used only when a view
 * angle is clipped at the horizon are not known and are left at 0.
 *
 * Bus: one data register (DR, 8 bits at a time, words low byte first) and
 * a status register (SR: RQM 0x80, DRS 0x10, DRC 0x04). */
#include "snes.h"
#include "snesrt.h"
#include <math.h>
#include <string.h>

int snes_dsp1;      /* 1: a DSP-1 board */
int snes_dsp1_map;  /* 0: LoROM up to 1 MB, 1: LoROM 2 MB, 2: HiROM */

typedef int16_t i16;
typedef int32_t i32;

static uint16_t DataRom[1024];
static i16 SinTable[256];
static i16 MulTable[256];
static const i16 MaxAZS_Exp[16] = { 0x38b4, 0x38b7, 0x38ba, 0x38be, 0x38c0, 0x38c4, 0x38c7, 0x38ca, 0x38ce, 0x38d0, 0x38d4, 0x38d7, 0x38da, 0x38dd, 0x38e0, 0x38e4 };
static const i16 SinQuarter[65] = {
    0x0000, 0x0324, 0x0647, 0x096a, 0x0c8b, 0x0fab, 0x12c8, 0x15e2, 0x18f8, 0x1c0b, 0x1f19, 0x2223, 0x2528, 0x2826, 0x2b1f, 0x2e11,
    0x30fb, 0x33de, 0x36ba, 0x398c, 0x3c56, 0x3f17, 0x41ce, 0x447a, 0x471c, 0x49b4, 0x4c3f, 0x4ebf, 0x5133, 0x539b, 0x55f5, 0x5842,
    0x5a82, 0x5cb4, 0x5ed7, 0x60ec, 0x62f2, 0x64e8, 0x66cf, 0x68a6, 0x6a6d, 0x6c24, 0x6dca, 0x6f5f, 0x70e2, 0x7255, 0x73b5, 0x7504,
    0x7641, 0x776c, 0x7884, 0x798a, 0x7a7d, 0x7b5d, 0x7c29, 0x7ce3, 0x7d8a, 0x7e1d, 0x7e9d, 0x7f09, 0x7f62, 0x7fa7, 0x7fd8, 0x7ff6, 0x7fff };

static void build_tables(void) {
    static int done;
    if (done) return;
    done = 1;
    memset(DataRom, 0, sizeof(DataRom));
    for (int k = 0; k <= 14; k++) DataRom[0x22 + k] = (uint16_t)(1u << k); /* left shifts */
    DataRom[0x31] = 0x7fff;
    for (int k = 1; k <= 15; k++) DataRom[0x31 + k] = (uint16_t)(0x8000u >> k); /* right shifts */
    for (int k = 0; k < 128; k++) { /* reciprocal seeds for 0x4000..0x7fff */
        double v = 536870912.0 / (0x4000 + k * 128 + 64);
        DataRom[0x65 + k] = (uint16_t)(v > 32767 ? 32767 : (int)(v + 0.5));
    }
    for (int p = 0x10; p <= 0x40; p++) { /* square roots */
        double v = 4096.0 * sqrt((double)p);
        DataRom[0xd5 + p] = (uint16_t)(v > 32767 ? 32767 : (int)(v + 0.5));
    }
    for (int k = 0; k <= 64; k++) SinTable[k] = SinQuarter[k];
    for (int k = 65; k < 128; k++) SinTable[k] = SinQuarter[128 - k];
    for (int k = 0; k < 128; k++) SinTable[128 + k] = (i16)-SinTable[k];
    for (int k = 0; k < 256; k++) MulTable[k] = (i16)floor(k * 3.14159265358979);
}

static struct {
    i16 MatrixA[3][3], MatrixB[3][3], MatrixC[3][3];
    i16 CentreX, CentreY, CentreZ, CentreZ_C, CentreZ_E;
    i16 VOffset, Les, C_Les, E_Les, SinAas, CosAas, SinAzs, CosAzs, SinAZS, CosAZS;
    i16 SecAZS_C1, SecAZS_E1, SecAZS_C2, SecAZS_E2;
    i16 Nx, Ny, Nz, Gx, Gy, Gz, Hx, Hy, Vx, Vy, Vz;
} sh;

/* ------------------------------------------------------------ helpers ---- */
static i16 dsin(i16 a) {
    if (a < 0) { if (a == -32768) return 0; return (i16)-dsin((i16)-a); }
    i32 S = SinTable[a >> 8] + (MulTable[a & 0xff] * SinTable[0x40 + (a >> 8)] >> 15);
    if (S > 32767) S = 32767;
    return (i16)S;
}
static i16 dcos(i16 a) {
    if (a < 0) { if (a == -32768) return -32768; a = (i16)-a; }
    i32 S = SinTable[0x40 + (a >> 8)] - (MulTable[a & 0xff] * SinTable[a >> 8] >> 15);
    if (S < -32768) S = -32767;
    return (i16)S;
}
static void inverse(i16 Coefficient, i16 Exponent, i16* iC, i16* iE) {
    if (Coefficient == 0) { *iC = 0x7fff; *iE = 0x002f; return; }
    i16 Sign = 1;
    if (Coefficient < 0) { if (Coefficient < -32767) Coefficient = -32767; Coefficient = (i16)-Coefficient; Sign = -1; }
    while (Coefficient < 0x4000) { Coefficient = (i16)(Coefficient << 1); Exponent--; }
    if (Coefficient == 0x4000) {
        if (Sign == 1) *iC = 0x7fff;
        else { *iC = -0x4000; Exponent--; }
    } else {
        i16 i = (i16)DataRom[((Coefficient - 0x4000) >> 7) + 0x0065];
        i = (i16)((i + (-i * (Coefficient * i >> 15) >> 15)) << 1);
        i = (i16)((i + (-i * (Coefficient * i >> 15) >> 15)) << 1);
        *iC = (i16)(i * Sign);
    }
    *iE = (i16)(1 - Exponent);
}
static i16 denorm_clip(i16 C, i16 E) {
    if (E > 0) { if (C > 0) return 32767; if (C < 0) return -32767; }
    else if (E < 0) { const int idx = 0x31 + E; return (i16)(idx >= 0 ? (C * DataRom[idx] >> 15) : 0); }
    return C;
}
static void normalize(i16 m, i16* Coefficient, i16* Exponent) {
    i16 i = 0x4000, e = 0;
    if (m < 0) while ((m & i) && i) { i >>= 1; e++; }
    else while (!(m & i) && i) { i >>= 1; e++; }
    if (e > 0) *Coefficient = (i16)(m * DataRom[0x21 + e] << 1);
    else *Coefficient = m;
    *Exponent = (i16)(*Exponent - e);
}
static void normalize_double(i32 Product, i16* Coefficient, i16* Exponent) {
    i16 n = (i16)(Product & 0x7fff);
    i16 m = (i16)(Product >> 15);
    i16 i = 0x4000, e = 0;
    if (m < 0) while ((m & i) && i) { i >>= 1; e++; }
    else while (!(m & i) && i) { i >>= 1; e++; }
    if (e > 0) {
        *Coefficient = (i16)(m * DataRom[0x0021 + e] << 1);
        if (e < 15) *Coefficient = (i16)(*Coefficient + (n * DataRom[0x0040 - e] >> 15));
        else {
            i = 0x4000;
            if (m < 0) while ((n & i) && i) { i >>= 1; e++; }
            else while (!(n & i) && i) { i >>= 1; e++; }
            if (e > 15) *Coefficient = (i16)(n * DataRom[0x0012 + e] << 1);
            else *Coefficient = (i16)(*Coefficient + n);
        }
    } else *Coefficient = m;
    *Exponent = e;
}
static i16 shiftR(i16 C, i16 E) { const int idx = 0x31 + E; return (i16)(idx < 1024 && idx >= 0 ? (C * DataRom[idx] >> 15) : 0); }

/* ----------------------------------------------------------- commands ---- */
typedef void (*Cmd)(i16* in, i16* out);
static void multiply(i16* in, i16* out) { out[0] = (i16)(in[0] * in[1] >> 15); }
static void multiply2(i16* in, i16* out) { out[0] = (i16)((in[0] * in[1] >> 15) + 1); }
static void c_inverse(i16* in, i16* out) { inverse(in[0], in[1], &out[0], &out[1]); }
static void triangle(i16* in, i16* out) { out[0] = (i16)(dsin(in[0]) * in[1] >> 15); out[1] = (i16)(dcos(in[0]) * in[1] >> 15); }
static void radius(i16* in, i16* out) {
    const i32 r = (in[0] * in[0] + in[1] * in[1] + in[2] * in[2]) << 1;
    out[0] = (i16)r; out[1] = (i16)(r >> 16);
}
static void range(i16* in, i16* out) { out[0] = (i16)((in[0] * in[0] + in[1] * in[1] + in[2] * in[2] - in[3] * in[3]) >> 15); }
static void range2(i16* in, i16* out) { out[0] = (i16)(((in[0] * in[0] + in[1] * in[1] + in[2] * in[2] - in[3] * in[3]) >> 15) + 1); }
static void distance(i16* in, i16* out) {
    const i32 R = in[0] * in[0] + in[1] * in[1] + in[2] * in[2];
    if (R == 0) { out[0] = 0; return; }
    i16 C, E = 0;
    normalize_double(R, &C, &E);
    if (E & 1) C = (i16)(C * 0x4000 >> 15);
    const i16 Pos = (i16)(C * 0x0040 >> 15);
    const i16 N1 = (i16)DataRom[0x00d5 + Pos], N2 = (i16)DataRom[0x00d6 + Pos];
    i16 D = (i16)(((N2 - N1) * (C & 0x1ff) >> 9) + N1);
    out[0] = (i16)(D >> (E >> 1));
}
static void rotate(i16* in, i16* out) {
    const i16 A = in[0], X1 = in[1], Y1 = in[2];
    out[0] = (i16)((Y1 * dsin(A) >> 15) + (X1 * dcos(A) >> 15));
    out[1] = (i16)((Y1 * dcos(A) >> 15) - (X1 * dsin(A) >> 15));
}
static void polar(i16* in, i16* out) {
    const i16 Az = in[0], Ay = in[1], Ax = in[2];
    i16 X1 = in[3], Y1 = in[4], Z1 = in[5], X, Y, Z;
    X = (i16)((Y1 * dsin(Az) >> 15) + (X1 * dcos(Az) >> 15));
    Y = (i16)((Y1 * dcos(Az) >> 15) - (X1 * dsin(Az) >> 15));
    X1 = X; Y1 = Y;
    Z = (i16)((X1 * dsin(Ay) >> 15) + (Z1 * dcos(Ay) >> 15));
    X = (i16)((X1 * dcos(Ay) >> 15) - (Z1 * dsin(Ay) >> 15));
    out[0] = X; Z1 = Z;
    Y = (i16)((Z1 * dsin(Ax) >> 15) + (Y1 * dcos(Ax) >> 15));
    Z = (i16)((Z1 * dcos(Ax) >> 15) - (Y1 * dsin(Ax) >> 15));
    out[1] = Y; out[2] = Z;
}
static void attitude(i16 M[3][3], i16* in) {
    i16 S = in[0];
    const i16 SinRz = dsin(in[1]), CosRz = dcos(in[1]), SinRy = dsin(in[2]), CosRy = dcos(in[2]), SinRx = dsin(in[3]), CosRx = dcos(in[3]);
    S >>= 1;
    M[0][0] = (i16)((S * CosRz >> 15) * CosRy >> 15);
    M[0][1] = (i16)(((S * SinRz >> 15) * CosRx >> 15) + (((S * CosRz >> 15) * SinRx >> 15) * SinRy >> 15));
    M[0][2] = (i16)(((S * SinRz >> 15) * SinRx >> 15) - (((S * CosRz >> 15) * CosRx >> 15) * SinRy >> 15));
    M[1][0] = (i16)-((S * SinRz >> 15) * CosRy >> 15);
    M[1][1] = (i16)(((S * CosRz >> 15) * CosRx >> 15) - (((S * SinRz >> 15) * SinRx >> 15) * SinRy >> 15));
    M[1][2] = (i16)(((S * CosRz >> 15) * SinRx >> 15) + (((S * SinRz >> 15) * CosRx >> 15) * SinRy >> 15));
    M[2][0] = (i16)(S * SinRy >> 15);
    M[2][1] = (i16)-((S * SinRx >> 15) * CosRy >> 15);
    M[2][2] = (i16)((S * CosRx >> 15) * CosRy >> 15);
}
static void attitudeA(i16* in, i16* out) { (void)out; attitude(sh.MatrixA, in); }
static void attitudeB(i16* in, i16* out) { (void)out; attitude(sh.MatrixB, in); }
static void attitudeC(i16* in, i16* out) { (void)out; attitude(sh.MatrixC, in); }
static void objective(i16 M[3][3], i16* in, i16* out) {
    const i16 X = in[0], Y = in[1], Z = in[2];
    out[0] = (i16)((M[0][0] * X >> 15) + (M[1][0] * Y >> 15) + (M[2][0] * Z >> 15));
    out[1] = (i16)((M[0][1] * X >> 15) + (M[1][1] * Y >> 15) + (M[2][1] * Z >> 15));
    out[2] = (i16)((M[0][2] * X >> 15) + (M[1][2] * Y >> 15) + (M[2][2] * Z >> 15));
}
static void objectiveA(i16* in, i16* out) { objective(sh.MatrixA, in, out); }
static void objectiveB(i16* in, i16* out) { objective(sh.MatrixB, in, out); }
static void objectiveC(i16* in, i16* out) { objective(sh.MatrixC, in, out); }
static void subjective(i16 M[3][3], i16* in, i16* out) {
    const i16 F = in[0], L = in[1], U = in[2];
    out[0] = (i16)((M[0][0] * F >> 15) + (M[0][1] * L >> 15) + (M[0][2] * U >> 15));
    out[1] = (i16)((M[1][0] * F >> 15) + (M[1][1] * L >> 15) + (M[1][2] * U >> 15));
    out[2] = (i16)((M[2][0] * F >> 15) + (M[2][1] * L >> 15) + (M[2][2] * U >> 15));
}
static void subjectiveA(i16* in, i16* out) { subjective(sh.MatrixA, in, out); }
static void subjectiveB(i16* in, i16* out) { subjective(sh.MatrixB, in, out); }
static void subjectiveC(i16* in, i16* out) { subjective(sh.MatrixC, in, out); }
static void scalar(i16 M[3][3], i16* in, i16* out) { out[0] = (i16)((in[0] * M[0][0] + in[1] * M[1][0] + in[2] * M[2][0]) >> 15); }
static void scalarA(i16* in, i16* out) { scalar(sh.MatrixA, in, out); }
static void scalarB(i16* in, i16* out) { scalar(sh.MatrixB, in, out); }
static void scalarC(i16* in, i16* out) { scalar(sh.MatrixC, in, out); }
static void gyrate(i16* in, i16* out) {
    const i16 Az = in[0], Ax = in[1], Ay = in[2], U = in[3], F = in[4], L = in[5];
    i16 CSec, ESec, CSin, C, E;
    const i16 SinAy = dsin(Ay), CosAy = dcos(Ay);
    inverse(dcos(Ax), 0, &CSec, &ESec);
    E = 0; normalize_double(U * CosAy - F * SinAy, &C, &E);
    E = (i16)(ESec - E);
    normalize((i16)(C * CSec >> 15), &C, &E);
    out[0] = (i16)(Az + denorm_clip(C, E));
    out[1] = (i16)(Ax + (U * SinAy >> 15) + (F * CosAy >> 15));
    E = 0; normalize_double(U * CosAy + F * SinAy, &C, &E);
    E = (i16)(ESec - E);
    normalize(dsin(Ax), &CSin, &E);
    normalize((i16)-(C * (CSec * CSin >> 15) >> 15), &C, &E);
    out[2] = (i16)(Ay + denorm_clip(C, E) + L);
}
static void parameter(i16* in, i16* out) {
    const i16 Fx = in[0], Fy = in[1], Fz = in[2], Lfe = in[3], Les = in[4], Aas = in[5];
    i16 Azs = in[6];
    i16 C, E, AZS = Azs, CSec;
    sh.Les = Les; sh.E_Les = 0; normalize(Les, &sh.C_Les, &sh.E_Les);
    sh.SinAas = dsin(Aas); sh.CosAas = dcos(Aas); sh.SinAzs = dsin(Azs); sh.CosAzs = dcos(Azs);
    sh.Nx = (i16)(sh.SinAzs * -sh.SinAas >> 15);
    sh.Ny = (i16)(sh.SinAzs * sh.CosAas >> 15);
    sh.Nz = (i16)(sh.CosAzs * 0x7fff >> 15);
    sh.Hx = (i16)(sh.CosAas * 0x7fff >> 15);
    sh.Hy = (i16)(sh.SinAas * 0x7fff >> 15);
    sh.Vx = (i16)(sh.CosAzs * -sh.SinAas >> 15);
    sh.Vy = (i16)(sh.CosAzs * sh.CosAas >> 15);
    sh.Vz = (i16)(-sh.SinAzs * 0x7fff >> 15);
    sh.CentreX = (i16)(Fx + (Lfe * sh.Nx >> 15));
    sh.CentreY = (i16)(Fy + (Lfe * sh.Ny >> 15));
    sh.CentreZ = (i16)(Fz + (Lfe * sh.Nz >> 15));
    sh.Gx = (i16)(sh.CentreX - (Les * sh.Nx >> 15));
    sh.Gy = (i16)(sh.CentreY - (Les * sh.Ny >> 15));
    sh.Gz = (i16)(sh.CentreZ - (Les * sh.Nz >> 15));
    E = 0; normalize(sh.CentreZ, &C, &E);
    sh.CentreZ_C = C; sh.CentreZ_E = E;
    i16 MaxAZS = MaxAZS_Exp[(-E) & 15];
    if (AZS < 0) { MaxAZS = (i16)-MaxAZS; if (AZS < MaxAZS + 1) AZS = (i16)(MaxAZS + 1); }
    else if (AZS > MaxAZS) AZS = MaxAZS;
    sh.SinAZS = dsin(AZS); sh.CosAZS = dcos(AZS);
    inverse(sh.CosAZS, 0, &sh.SecAZS_C1, &sh.SecAZS_E1);
    normalize((i16)(C * sh.SecAZS_C1 >> 15), &C, &E);
    E = (i16)(E + sh.SecAZS_E1);
    C = (i16)(denorm_clip(C, E) * sh.SinAZS >> 15);
    sh.CentreX = (i16)(sh.CentreX + (C * sh.SinAas >> 15));
    sh.CentreY = (i16)(sh.CentreY - (C * sh.CosAas >> 15));
    out[2] = sh.CentreX; out[3] = sh.CentreY;
    i16 Vof = 0;
    if ((Azs != AZS) || (Azs == MaxAZS)) {
        if (Azs == -32768) Azs = -32767;
        C = (i16)(Azs - MaxAZS);
        if (C >= 0) C--;
        i16 Aux = (i16)~(C << 2);
        C = (i16)(Aux * (i16)DataRom[0x0328] >> 15);
        C = (i16)((C * Aux >> 15) + (i16)DataRom[0x0327]);
        Vof = (i16)(Vof - ((C * Aux >> 15) * Les >> 15));
        C = (i16)(Aux * Aux >> 15);
        Aux = (i16)((C * (i16)DataRom[0x0324] >> 15) + (i16)DataRom[0x0325]);
        sh.CosAZS = (i16)(sh.CosAZS + ((C * Aux >> 15) * sh.CosAZS >> 15));
    }
    out[0] = Vof;
    sh.VOffset = (i16)(Les * sh.CosAZS >> 15);
    inverse(sh.SinAZS, 0, &CSec, &E);
    normalize(sh.VOffset, &C, &E);
    normalize((i16)(C * CSec >> 15), &C, &E);
    if (C == -32768) { C >>= 1; E++; }
    out[1] = denorm_clip((i16)-C, E);
    inverse(sh.CosAZS, 0, &sh.SecAZS_C2, &sh.SecAZS_E2);
}
static void raster(i16* in, i16* out) {
    const i16 Vs = in[0];
    i16 C, E, C1, E1;
    inverse((i16)((Vs * sh.SinAzs >> 15) + sh.VOffset), 7, &C, &E);
    E = (i16)(E + sh.CentreZ_E);
    C1 = (i16)(C * sh.CentreZ_C >> 15);
    E1 = (i16)(E + sh.SecAZS_E2);
    normalize(C1, &C, &E);
    C = denorm_clip(C, E);
    out[0] = (i16)(C * sh.CosAas >> 15);
    out[2] = (i16)(C * sh.SinAas >> 15);
    normalize((i16)(C1 * sh.SecAZS_C2 >> 15), &C, &E1);
    C = denorm_clip(C, E1);
    out[1] = (i16)(C * -sh.SinAas >> 15);
    out[3] = (i16)(C * sh.CosAas >> 15);
}
static void target(i16* in, i16* out) {
    i16 H = in[0], V = in[1];
    i16 C, E, C1, E1;
    inverse((i16)((V * sh.SinAzs >> 15) + sh.VOffset), 8, &C, &E);
    E = (i16)(E + sh.CentreZ_E);
    C1 = (i16)(C * sh.CentreZ_C >> 15);
    E1 = (i16)(E + sh.SecAZS_E1);
    H = (i16)(H << 8);
    normalize(C1, &C, &E);
    C = (i16)(denorm_clip(C, E) * H >> 15);
    i16 X = (i16)(sh.CentreX + (C * sh.CosAas >> 15));
    i16 Y = (i16)(sh.CentreY - (C * sh.SinAas >> 15));
    V = (i16)(V << 8);
    normalize((i16)(C1 * sh.SecAZS_C1 >> 15), &C, &E1);
    C = (i16)(denorm_clip(C, E1) * V >> 15);
    X = (i16)(X + (C * -sh.SinAas >> 15));
    Y = (i16)(Y + (C * sh.CosAas >> 15));
    out[0] = X; out[1] = Y;
}
static void project(i16* in, i16* out) {
    const i16 X = in[0], Y = in[1], Z = in[2];
    i32 aux, aux4;
    i16 E, E2, E3, E4, refE, E6, E7;
    i16 C2, C4, C6, C10, C17, C18, C19, C24, C25, C26;
    i16 Px, Py, Pz;
    E4 = E3 = E2 = E = 0;
    normalize_double((i32)X - sh.Gx, &Px, &E4);
    normalize_double((i32)Y - sh.Gy, &Py, &E);
    normalize_double((i32)Z - sh.Gz, &Pz, &E3);
    Px >>= 1; E4--; Py >>= 1; E--; Pz >>= 1; E3--;
    refE = E < E3 ? E : E3;
    refE = refE < E4 ? refE : E4;
    Px = shiftR(Px, (i16)(E4 - refE)); Py = shiftR(Py, (i16)(E - refE)); Pz = shiftR(Pz, (i16)(E3 - refE));
    const i16 C11 = (i16)-(Px * sh.Nx >> 15), C8 = (i16)-(Py * sh.Ny >> 15), C9 = (i16)-(Pz * sh.Nz >> 15);
    const i16 C12 = (i16)(C11 + C8 + C9);
    aux4 = C12;
    refE = (i16)(16 - refE);
    if (refE >= 0) aux4 = (i32)((uint32_t)aux4 << refE); else aux4 >>= -refE;
    if (aux4 == -1) aux4 = 0;
    aux4 >>= 1;
    aux = (uint16_t)sh.Les + aux4;
    normalize_double(aux, &C10, &E2);
    E2 = (i16)(15 - E2);
    inverse(C10, 0, &C4, &E4);
    C2 = (i16)(C4 * sh.C_Les >> 15);
    E7 = 0;
    C17 = (i16)((Px * sh.Hx >> 15) + (Py * sh.Hy >> 15));
    C18 = (i16)(C17 * C2 >> 15);
    normalize(C18, &C19, &E7);
    out[0] = denorm_clip(C19, (i16)(sh.E_Les - E2 + refE + E7));
    E6 = 0;
    C24 = (i16)((Px * sh.Vx >> 15) + (Py * sh.Vy >> 15) + (Pz * sh.Vz >> 15));
    C26 = (i16)(C24 * C2 >> 15);
    normalize(C26, &C25, &E6);
    out[1] = denorm_clip(C25, (i16)(sh.E_Les - E2 + refE + E6));
    normalize(C2, &C6, &E4);
    out[2] = denorm_clip(C6, (i16)(E4 + sh.E_Les - E2 - 7));
}
static void memtest(i16* in, i16* out) { (void)in; out[0] = 0; }
static void memdump(i16* in, i16* out) { (void)in; for (int k = 0; k < 1024; k++) out[k] = (i16)DataRom[k]; }
static void memsize(i16* in, i16* out) { (void)in; out[0] = 0x0100; }

static const struct { Cmd fn; uint8_t reads; uint16_t writes; } T[64] = {
    {multiply,2,1},{attitudeA,4,0},{parameter,7,4},{subjectiveA,3,3},{triangle,2,2},{attitudeA,4,0},{project,3,3},{memtest,1,1},
    {radius,3,2},{objectiveA,3,3},{raster,1,4},{scalarA,3,1},{rotate,3,2},{objectiveA,3,3},{target,2,2},{memtest,1,1},
    {c_inverse,2,2},{attitudeB,4,0},{parameter,7,4},{subjectiveB,3,3},{gyrate,6,3},{attitudeB,4,0},{project,3,3},{memdump,1,1024},
    {range,4,1},{objectiveB,3,3},{0,0,0},{scalarB,3,1},{polar,6,3},{objectiveB,3,3},{target,2,2},{memdump,1,1024},
    {multiply2,2,1},{attitudeC,4,0},{parameter,7,4},{subjectiveC,3,3},{triangle,2,2},{attitudeC,4,0},{project,3,3},{memsize,1,1},
    {distance,3,1},{objectiveC,3,3},{0,0,0},{scalarC,3,1},{rotate,3,2},{objectiveC,3,3},{target,2,2},{memsize,1,1},
    {c_inverse,2,2},{attitudeA,4,0},{parameter,7,4},{subjectiveA,3,3},{gyrate,6,3},{attitudeA,4,0},{project,3,3},{memdump,1,1024},
    {range2,4,1},{objectiveA,3,3},{0,0,0},{scalarA,3,1},{polar,6,3},{objectiveA,3,3},{target,2,2},{memdump,1,1024},
};

/* ---------------------------------------------------------- the port ---- */
enum { DRC = 0x04, DRS = 0x10, RQM = 0x80 };
enum { WAIT_COMMAND, READ_DATA, WRITE_DATA };
static uint8_t g_sr, g_cmd, g_count, g_freeze;
static uint16_t g_dr;
static int g_state;
static i16 g_in[8], g_out[1024];

static void step(int read, uint8_t* data) {
    if (!(g_sr & RQM)) return;
    if (read) *data = (g_sr & DRS) ? (uint8_t)(g_dr >> 8) : (uint8_t)g_dr;
    else if (g_sr & DRS) g_dr = (uint16_t)((g_dr & 0x00ff) | (*data << 8));
    else g_dr = (uint16_t)((g_dr & 0xff00) | *data);
    switch (g_state) {
    case WAIT_COMMAND:
        g_cmd = (uint8_t)g_dr;
        if (!(g_cmd & 0xc0)) {
            if (g_cmd == 0x1a || g_cmd == 0x2a || g_cmd == 0x3a) g_freeze = 1;
            else { g_count = 0; g_state = READ_DATA; g_sr &= ~DRC; }
        }
        break;
    case READ_DATA:
        g_sr ^= DRS;
        if (!(g_sr & DRS)) {
            g_in[g_count++] = (i16)g_dr;
            if (g_count >= T[g_cmd].reads) {
                T[g_cmd].fn(g_in, g_out);
                if (T[g_cmd].writes) { g_count = 0; g_dr = (uint16_t)g_out[0]; g_state = WRITE_DATA; }
                else { g_dr = 0x0080; g_state = WAIT_COMMAND; g_sr |= DRC; }
            }
        }
        break;
    case WRITE_DATA:
        g_sr ^= DRS;
        if (!(g_sr & DRS)) {
            ++g_count;
            if (g_count >= T[g_cmd].writes) {
                if (g_cmd == 0x0a && g_dr != 0x8000) { /* raster goes on with the next line */
                    g_in[0]++;
                    T[g_cmd].fn(g_in, g_out);
                    g_count = 0; g_dr = (uint16_t)g_out[0];
                } else { g_dr = 0x0080; g_state = WAIT_COMMAND; g_sr |= DRC; }
            } else g_dr = (uint16_t)g_out[g_count];
        }
        break;
    }
    if (g_freeze) g_sr &= ~RQM;
}

/* the board's DR/SR addresses: 0 not ours, 1 DR, 2 SR */
int dsp1_which(uint32_t a) {
    const uint8_t bank = (uint8_t)(a >> 16) & 0x7f;
    const uint16_t off = (uint16_t)a;
    switch (snes_dsp1_map) {
    case 0: if (bank >= 0x30 && bank <= 0x3f && off >= 0x8000) return off < 0xc000 ? 1 : 2; break;
    case 1: if (bank >= 0x60 && bank <= 0x6f && off < 0x8000) return off < 0x4000 ? 1 : 2; break;
    case 2: if (bank <= 0x1f && off >= 0x6000 && off < 0x8000) return off < 0x7000 ? 1 : 2; break;
    }
    return 0;
}
uint8_t dsp1_read(int which) {
    if (which == 2) return g_sr;
    uint8_t v = 0;
    step(1, &v);
    return v;
}
void dsp1_write(int which, uint8_t v) { if (which == 1) step(0, &v); }
void dsp1_reset(void) {
    build_tables();
    g_sr = DRC | RQM; g_dr = 0x0080; g_freeze = 0; g_state = WAIT_COMMAND;
    memset(&sh, 0, sizeof(sh));
}
