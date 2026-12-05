/* SNES Recomp Studio: the sound unit: SPC700 CPU (interpreted: it is fast
 * enough), the boot loader protocol, timers and the S-DSP (8 voices, BRR,
 * ADSR/GAIN, noise, pitch modulation, echo). Output: 32000 Hz stereo. */
#include "snes.h"
#include "snesrt.h"
#include <string.h>
#include <math.h>

/* ---------------------------------------------------------------- state */
static uint8_t ram[0x10000];
static struct { uint8_t a, x, y, sp; uint16_t pc; uint8_t n, v, p, b, h, i, z, c; int sleeping; } s;
static uint8_t in_port[4];   /* written by the CPU, read by the SPC */
static uint8_t out_port[4];  /* written by the SPC, read by the CPU */
/* an SPC port write lands at the end of its instruction: the SPC runs whole
 * instructions ahead of the CPU, and the CPU must not see the value before
 * then (loaders echo port 0, then read port 1: seen early, the CPU's next
 * byte overwrites port 1 before the SPC reads it - ActRaiser 2's music) */
static uint8_t out_old[4], out_dirty;
static uint64_t out_ts[4];
static uint8_t control, dsp_addr;
static uint8_t timer_target[3], timer_out[3], timer_div[3];
static int timer_ticks[3];
static uint64_t apu_master;  /* master clock the APU has run to */
static double spc_frac;
static int64_t spc_cycles;   /* SPC cycles run (1.024 MHz) */
static int sample_clock;     /* SPC cycles until the next sample */
/* boot loader (done in C: same protocol as the console's IPL) */
static int ipl_active, ipl_state, ipl_pending, ipl_wait;
static uint16_t ipl_addr; static uint8_t ipl_index;

/* -------------------------------------------------------------- DSP ---- */
static uint8_t dsp[128];
typedef struct {
    int buf[12]; int buf_pos;
    uint16_t brr_addr; int brr_off; uint8_t brr_header;
    int interp_pos; /* 12-bit fraction */
    int env, env_mode; /* 0 release,1 attack,2 decay,3 sustain */
    int hidden_env;
    int kon_delay;
    int out; /* last output, for pitch modulation */
    int on;
} Voice;
static Voice vo[8];
static int noise_lfsr = 0x4000;
static int echo_pos, echo_len;
static int fir[8][2]; static int fir_pos;
static int env_counter;
static int16_t out_buf[8192 * 2];
static size_t out_head, out_count;
static int kon_latch, koff_latch;

static const int RATES[32] = { 0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
                               64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1 };
static const int OFFSETS[32] = { 0, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536,
                                 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0 };
static int16_t gauss[512];

static void build_gauss(void) {
    /* a smooth 4-tap kernel close to the hardware's gaussian filter */
    for (int i = 0; i < 512; i++) {
        const double x = (double)i / 512.0; /* distance from the far tap */
        const double t = x * 2.0;
        const double g = exp(-(1.8 - t) * (1.8 - t) * 0.9);
        gauss[i] = (int16_t)(g * 1305.0);
    }
}
static inline int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

static int rate_hit(int rate) {
    if (!rate) return 0;
    return ((env_counter + OFFSETS[rate]) % RATES[rate]) == 0;
}

static void voice_kon(int v) {
    Voice* x = &vo[v];
    const uint16_t dir = (uint16_t)(dsp[0x5d] << 8);
    const uint8_t srcn = dsp[v * 16 + 4];
    x->brr_addr = (uint16_t)(ram[(uint16_t)(dir + srcn * 4)] | (ram[(uint16_t)(dir + srcn * 4 + 1)] << 8));
    x->brr_off = 0;
    x->buf_pos = 0;
    memset(x->buf, 0, sizeof(x->buf));
    x->interp_pos = 0;
    x->env = 0; x->hidden_env = 0;
    x->env_mode = 1;
    x->kon_delay = 5;
    x->on = 1;
    dsp[0x7c] &= (uint8_t)~(1 << v);
}

static void brr_decode(int v) {
    Voice* x = &vo[v];
    if (x->brr_off == 0) x->brr_header = ram[x->brr_addr];
    const uint8_t hdr = x->brr_header;
    const int shift = hdr >> 4, filter = (hdr >> 2) & 3;
    for (int i = 0; i < 4; i++) {
        const uint8_t byte = ram[(uint16_t)(x->brr_addr + 1 + x->brr_off + (i >> 1))];
        int n = (i & 1) ? (byte & 0x0f) : (byte >> 4);
        n = (n ^ 8) - 8;
        int smp = shift <= 12 ? ((n << shift) >> 1) : (n < 0 ? -2048 : 0);
        const int p1 = x->buf[(x->buf_pos + 11) % 12], p2 = x->buf[(x->buf_pos + 10) % 12];
        switch (filter) {
        case 1: smp += p1 + ((-p1) >> 4); break;
        case 2: smp += (p1 << 1) + ((-((p1 << 1) + p1)) >> 5) - p2 + (p2 >> 4); break;
        case 3: smp += (p1 << 1) + ((-(p1 + (p1 << 2) + (p1 << 3))) >> 6) - p2 + (((p2 << 1) + p2) >> 4); break;
        }
        smp = clamp16(smp);
        smp = (int16_t)(smp << 1);
        x->buf[x->buf_pos] = smp;
        x->buf_pos = (x->buf_pos + 1) % 12;
    }
    x->brr_off += 2;
    if (x->brr_off >= 8) {
        x->brr_off = 0;
        if (hdr & 1) {
            dsp[0x7c] |= (uint8_t)(1 << v); /* ENDX */
            if (hdr & 2) {
                const uint16_t dir = (uint16_t)(dsp[0x5d] << 8);
                const uint8_t srcn = dsp[v * 16 + 4];
                x->brr_addr = (uint16_t)(ram[(uint16_t)(dir + srcn * 4 + 2)] | (ram[(uint16_t)(dir + srcn * 4 + 3)] << 8));
            } else { x->env_mode = 0; x->env = 0; x->on = 0; }
        } else x->brr_addr = (uint16_t)(x->brr_addr + 9);
    }
}

static void voice_env(int v) {
    Voice* x = &vo[v];
    const uint8_t adsr1 = dsp[v * 16 + 5], adsr2 = dsp[v * 16 + 6], gain = dsp[v * 16 + 7];
    if (x->env_mode == 0) { x->env -= 8; if (x->env < 0) x->env = 0; return; }
    int rate, env = x->env;
    if (adsr1 & 0x80) {
        if (x->env_mode == 1) { rate = (adsr1 & 0x0f) * 2 + 1; if (rate_hit(rate)) env += rate == 31 ? 1024 : 32; }
        else if (x->env_mode == 2) { rate = ((adsr1 >> 4) & 7) * 2 + 16; if (rate_hit(rate)) env -= ((env - 1) >> 8) + 1; }
        else { rate = adsr2 & 0x1f; if (rate_hit(rate)) env -= ((env - 1) >> 8) + 1; }
    } else {
        if (!(gain & 0x80)) { env = (gain & 0x7f) << 4; }
        else {
            rate = gain & 0x1f;
            if (rate_hit(rate)) {
                switch ((gain >> 5) & 3) {
                case 0: env -= 32; break;
                case 1: env -= ((env - 1) >> 8) + 1; break;
                case 2: env += 32; break;
                case 3: env += (x->hidden_env < 0x600) ? 32 : 8; break;
                }
            }
        }
    }
    if (x->env_mode == 2 && (adsr1 & 0x80) && (env >> 8) == (adsr2 >> 5)) x->env_mode = 3;
    x->hidden_env = env;
    if (env > 0x7ff) { env = env < 0 ? 0 : 0x7ff; if (x->env_mode == 1) x->env_mode = 2; }
    if (env < 0) env = 0;
    x->env = env;
}

static void dsp_sample(void) {
    env_counter = (env_counter + 30719) % 30720;
    /* noise */
    if (rate_hit(dsp[0x6c] & 0x1f)) {
        const int fb = (noise_lfsr << 13) ^ (noise_lfsr << 14);
        noise_lfsr = (fb & 0x4000) ^ (noise_lfsr >> 1);
    }
    /* key on / off are polled every other sample on hardware; every sample here */
    if (kon_latch) { for (int v = 0; v < 8; v++) if (kon_latch & (1 << v)) voice_kon(v); kon_latch = 0; }
    int main_l = 0, main_r = 0, echo_l = 0, echo_r = 0;
    for (int v = 0; v < 8; v++) {
        Voice* x = &vo[v];
        if (dsp[0x5c] & (1 << v)) x->env_mode = 0; /* key off */
        if (dsp[0x6c] & 0x80) { x->env_mode = 0; x->env = 0; }
        int pitch = (dsp[v * 16 + 2] | (dsp[v * 16 + 3] << 8)) & 0x3fff;
        if (v > 0 && (dsp[0x2d] & (1 << v))) pitch += ((vo[v - 1].out >> 5) * pitch) >> 10;
        if (x->kon_delay) {
            x->kon_delay--;
            if (x->kon_delay == 4) { brr_decode(v); brr_decode(v); brr_decode(v); }
            x->out = 0;
            dsp[v * 16 + 8] = 0; dsp[v * 16 + 9] = 0;
            continue;
        }
        /* interpolate */
        const int idx = (x->interp_pos >> 4) & 0xff;
        const int base = x->buf_pos + (x->interp_pos >> 12);
        const int s0 = x->buf[(base + 0) % 12], s1 = x->buf[(base + 1) % 12], s2 = x->buf[(base + 2) % 12], s3 = x->buf[(base + 3) % 12];
        int smp;
        if (dsp[0x3d] & (1 << v)) smp = (int16_t)(noise_lfsr << 1);
        else {
            smp = (gauss[255 - idx] * s0) >> 11;
            smp += (gauss[511 - idx] * s1) >> 11;
            smp += (gauss[256 + idx] * s2) >> 11;
            smp = (int16_t)smp;
            smp += (gauss[idx] * s3) >> 11;
            smp = clamp16(smp) & ~1;
        }
        voice_env(v);
        const int o = (smp * x->env) >> 11;
        x->out = o;
        dsp[v * 16 + 8] = (uint8_t)(x->env >> 4);
        dsp[v * 16 + 9] = (uint8_t)(o >> 8);
        const int vl = (int8_t)dsp[v * 16 + 0], vr = (int8_t)dsp[v * 16 + 1];
        const int l = (o * vl) >> 7, r = (o * vr) >> 7;
        main_l = clamp16(main_l + l); main_r = clamp16(main_r + r);
        if (dsp[0x4d] & (1 << v)) { echo_l = clamp16(echo_l + l); echo_r = clamp16(echo_r + r); }
        /* advance */
        x->interp_pos += pitch;
        while (x->interp_pos >= 0x4000) { x->interp_pos -= 0x4000; brr_decode(v); }
    }
    /* echo */
    const uint16_t esa = (uint16_t)(dsp[0x6d] << 8);
    const int edl = dsp[0x7d] & 15;
    const int len = edl ? edl * 2048 : 4;
    if (echo_pos >= len) echo_pos = 0;
    const uint16_t ea = (uint16_t)(esa + echo_pos);
    const int el_in = (int16_t)(ram[ea] | (ram[(uint16_t)(ea + 1)] << 8)) >> 1;
    const int er_in = (int16_t)(ram[(uint16_t)(ea + 2)] | (ram[(uint16_t)(ea + 3)] << 8)) >> 1;
    fir[fir_pos][0] = el_in; fir[fir_pos][1] = er_in;
    int fl = 0, fr = 0;
    for (int k = 0; k < 8; k++) {
        const int c = (int8_t)dsp[k * 16 + 0x0f];
        const int p = (fir_pos + 1 + k) & 7;
        fl += (fir[p][0] * c) >> 6; fr += (fir[p][1] * c) >> 6;
    }
    fir_pos = (fir_pos + 1) & 7;
    fl = clamp16(fl); fr = clamp16(fr);
    int outl = clamp16(((main_l * (int8_t)dsp[0x0c]) >> 7) + ((fl * (int8_t)dsp[0x2c]) >> 7));
    int outr = clamp16(((main_r * (int8_t)dsp[0x1c]) >> 7) + ((fr * (int8_t)dsp[0x3c]) >> 7));
    if (!(dsp[0x6c] & 0x20)) {
        const int wl = clamp16(echo_l + ((fl * (int8_t)dsp[0x0d]) >> 7)) & ~1;
        const int wr = clamp16(echo_r + ((fr * (int8_t)dsp[0x0d]) >> 7)) & ~1;
        ram[ea] = (uint8_t)wl; ram[(uint16_t)(ea + 1)] = (uint8_t)(wl >> 8);
        ram[(uint16_t)(ea + 2)] = (uint8_t)wr; ram[(uint16_t)(ea + 3)] = (uint8_t)(wr >> 8);
    }
    echo_pos += 4;
    if (dsp[0x6c] & 0x40) { outl = 0; outr = 0; }
    const size_t cap = sizeof(out_buf) / sizeof(out_buf[0]) / 2;
    if (out_count < cap) {
        const size_t i = ((out_head + out_count) % cap) * 2;
        out_buf[i] = (int16_t)outl; out_buf[i + 1] = (int16_t)outr;
        out_count++;
    }
}

static uint8_t dsp_read(uint8_t a) { return dsp[a & 0x7f]; }
static void dsp_write(uint8_t a, uint8_t v) {
    if (a & 0x80) return;
    dsp[a] = v;
    if (a == 0x4c) kon_latch |= v;
    if (a == 0x7c) dsp[0x7c] = 0; /* writing ENDX clears it */
}

/* ---------------------------------------------------- SPC memory map ---- */
static void timers_step(int cycles);
static uint8_t spc_read(uint16_t a) {
    if (a >= 0xf0 && a <= 0xff) {
        switch (a) {
        case 0xf2: return dsp_addr;
        case 0xf3: return dsp_read(dsp_addr);
        case 0xf4: case 0xf5: case 0xf6: case 0xf7: return in_port[a - 0xf4];
        case 0xfd: case 0xfe: case 0xff: { const uint8_t v = timer_out[a - 0xfd] & 15; timer_out[a - 0xfd] = 0; return v; }
        default: return ram[a];
        }
    }
    /* the boot ROM's reset vector ($FFC0): drivers return to the loader with JMP [$FFFE+X] */
    if (a >= 0xfffe && (control & 0x80)) return a == 0xfffe ? 0xc0 : 0xff;
    return ram[a];
}
static void spc_write(uint16_t a, uint8_t v) {
    if (a >= 0xf0 && a <= 0xff) {
        switch (a) {
        case 0xf1:
            for (int t = 0; t < 3; t++) if ((v & (1 << t)) && !(control & (1 << t))) { timer_div[t] = 0; timer_out[t] = 0; }
            if (v & 0x10) { in_port[0] = 0; in_port[1] = 0; }
            if (v & 0x20) { in_port[2] = 0; in_port[3] = 0; }
            control = v;
            return;
        case 0xf2: dsp_addr = v; return;
        case 0xf3: dsp_write(dsp_addr, v); return;
        case 0xf4: case 0xf5: case 0xf6: case 0xf7: out_old[a - 0xf4] = out_port[a - 0xf4]; out_port[a - 0xf4] = v; out_dirty |= (uint8_t)(1 << (a - 0xf4)); return;
        case 0xfa: case 0xfb: case 0xfc: timer_target[a - 0xfa] = v; return;
        default: break;
        }
    }
    ram[a] = v;
}

/* --------------------------------------------------------- SPC700 ---- */
static const uint8_t CYC[256] = {
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,6,8, 2,8,4,5,4,5,5,6,5,5,6,5,2,2,4,6,
    2,8,4,5,3,4,3,6,2,6,5,4,5,4,5,4, 2,8,4,5,4,5,5,6,5,5,6,5,2,2,3,8,
    2,8,4,5,3,4,3,6,2,6,4,4,5,4,6,6, 2,8,4,5,4,5,5,6,5,5,4,5,2,2,4,3,
    2,8,4,5,3,4,3,6,2,6,4,4,5,4,5,5, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,3,6,
    2,8,4,5,3,4,3,6,2,6,5,4,5,2,4,5, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,12,5,
    3,8,4,5,3,4,3,6,2,6,4,4,5,2,4,4, 2,8,4,5,4,5,5,6,5,5,5,5,2,2,3,4,
    3,8,4,5,4,5,4,7,2,5,6,4,5,2,4,9, 2,8,4,5,5,6,6,7,4,5,5,5,2,2,6,3,
    2,8,4,5,3,4,3,6,2,4,5,3,4,3,4,3, 2,8,4,5,4,5,5,6,3,4,5,4,2,2,4,3,
};

#define RD(a) spc_read((uint16_t)(a))
#define WR(a, v) spc_write((uint16_t)(a), (uint8_t)(v))
static inline uint8_t imm(void) { return RD(s.pc++); }
static inline uint16_t imm16(void) { const uint8_t lo = imm(); return (uint16_t)(lo | (imm() << 8)); }
static inline uint16_t dp(uint8_t o) { return (uint16_t)((s.p ? 0x100 : 0) | o); }
static inline uint16_t rd16dp(uint8_t o) { return (uint16_t)(RD(dp(o)) | (RD(dp((uint8_t)(o + 1))) << 8)); }
static inline void wr16dp(uint8_t o, uint16_t v) { WR(dp(o), v); WR(dp((uint8_t)(o + 1)), v >> 8); }
static inline void push(uint8_t v) { ram[0x100 | s.sp] = v; s.sp--; }
static inline uint8_t pop(void) { s.sp++; return ram[0x100 | s.sp]; }
static inline void nz(uint8_t v) { s.n = v & 0x80; s.z = v == 0; }
static inline uint8_t psw(void) { return (uint8_t)((s.n ? 0x80 : 0) | (s.v ? 0x40 : 0) | (s.p ? 0x20 : 0) | (s.b ? 0x10 : 0) | (s.h ? 0x08 : 0) | (s.i ? 0x04 : 0) | (s.z ? 0x02 : 0) | (s.c ? 0x01 : 0)); }
static inline void setpsw(uint8_t v) { s.n = v & 0x80; s.v = (v >> 6) & 1; s.p = (v >> 5) & 1; s.b = (v >> 4) & 1; s.h = (v >> 3) & 1; s.i = (v >> 2) & 1; s.z = (v >> 1) & 1; s.c = v & 1; }
static inline uint8_t adc(uint8_t a, uint8_t b) {
    const int r = a + b + s.c;
    s.v = (~(a ^ b) & (a ^ r) & 0x80) != 0;
    s.h = ((a & 15) + (b & 15) + s.c) > 15;
    s.c = r > 0xff;
    nz((uint8_t)r);
    return (uint8_t)r;
}
static inline uint8_t sbc(uint8_t a, uint8_t b) { return adc(a, (uint8_t)~b); }
static inline void cmp(uint8_t a, uint8_t b) { const int r = a - b; s.c = r >= 0; nz((uint8_t)r); }
static inline int branch(int cond) { const int8_t d = (int8_t)imm(); if (cond) { s.pc = (uint16_t)(s.pc + d); return 2; } return 0; }

/* operand address for the ALU columns 4..7 (and the d,d / d,#i / (X),(Y) forms) */
static uint16_t alu_addr(int col, int odd) {
    if (!odd) {
        switch (col) {
        case 4: return dp(imm());
        case 5: return imm16();
        case 6: return dp(s.x);
        case 7: { const uint8_t o = (uint8_t)(imm() + s.x); return rd16dp(o); }
        }
    } else {
        switch (col) {
        case 4: return dp((uint8_t)(imm() + s.x));
        case 5: return (uint16_t)(imm16() + s.x);
        case 6: return (uint16_t)(imm16() + s.y);
        case 7: { const uint8_t o = imm(); return (uint16_t)(rd16dp(o) + s.y); }
        }
    }
    return 0;
}
static inline uint8_t alu(int k, uint8_t a, uint8_t b, int* store) {
    *store = 1;
    switch (k) {
    case 0: a |= b; nz(a); return a;
    case 1: a &= b; nz(a); return a;
    case 2: a ^= b; nz(a); return a;
    case 3: cmp(a, b); *store = 0; return a;
    case 4: return adc(a, b);
    default: return sbc(a, b);
    }
}
static inline uint16_t bitaddr(uint16_t w, int* bit) { *bit = w >> 13; return w & 0x1fff; }

static void ipl_enter(void) {
    ipl_active = 1; ipl_state = 0;
    out_port[0] = 0xaa; out_port[1] = 0xbb;
}

static int spc_step(void) {
    if (ipl_active || s.sleeping) return 2;
    /* code at $FFC0+ with the boot ROM mapped in is the boot ROM (a jump there restarts the loader) */
    if (s.pc >= 0xffc0 && (control & 0x80)) { ipl_enter(); return 2; }
    const uint8_t op = imm();
    int extra = 0;
    const int hi = op >> 4, lo = op & 15;
    /* ALU block: rows 0-B, columns 4-9 */
    if (hi < 0xc && lo >= 4 && lo <= 9) {
        const int k = hi >> 1, odd = hi & 1;
        int store;
        if (lo <= 7) { const uint16_t a = alu_addr(lo, odd); s.a = alu(k, s.a, RD(a), &store); }
        else if (lo == 8 && !odd) { s.a = alu(k, s.a, imm(), &store); }
        else if (lo == 8) { const uint8_t i = imm(); const uint16_t d = dp(imm()); const uint8_t r = alu(k, RD(d), i, &store); if (store) WR(d, r); }
        else if (!odd) { const uint8_t src = RD(dp(imm())); const uint16_t d = dp(imm()); const uint8_t r = alu(k, RD(d), src, &store); if (store) WR(d, r); }
        else { const uint8_t src = RD(dp(s.y)); const uint16_t d = dp(s.x); const uint8_t r = alu(k, RD(d), src, &store); if (store) WR(d, r); }
        return CYC[op];
    }
    if (lo == 1) { /* TCALL n */
        push((uint8_t)(s.pc >> 8)); push((uint8_t)s.pc);
        const uint16_t v = (uint16_t)(0xffde - hi * 2);
        s.pc = (uint16_t)(RD(v) | (RD(v + 1) << 8));
        return CYC[op];
    }
    if (lo == 2) { /* SET1 / CLR1 d.b */
        const uint16_t d = dp(imm());
        const int bit = hi >> 1;
        uint8_t v = RD(d);
        if (hi & 1) v &= (uint8_t)~(1 << bit); else v |= (uint8_t)(1 << bit);
        WR(d, v);
        return CYC[op];
    }
    if (lo == 3) { /* BBS / BBC d.b, r */
        const uint8_t v = RD(dp(imm()));
        const int bit = (v >> (hi >> 1)) & 1;
        extra = branch((hi & 1) ? !bit : bit);
        return CYC[op] + extra;
    }
    switch (op) {
    case 0x00: break;
    case 0x0a: case 0x2a: case 0x4a: case 0x6a: case 0x8a: case 0xaa: { /* OR1 OR1/ AND1 AND1/ EOR1 MOV1 C,m.b */
        int bit; const uint16_t a = bitaddr(imm16(), &bit);
        const int b = (RD(a) >> bit) & 1;
        switch (op) {
        case 0x0a: s.c |= b; break; case 0x2a: s.c |= !b; break;
        case 0x4a: s.c &= b; break; case 0x6a: s.c &= !b; break;
        case 0x8a: s.c ^= b; break; case 0xaa: s.c = (uint8_t)b; break;
        }
        break;
    }
    case 0xca: { int bit; const uint16_t a = bitaddr(imm16(), &bit); uint8_t v = RD(a); v = (uint8_t)((v & ~(1 << bit)) | (s.c << bit)); WR(a, v); break; }
    case 0xea: { int bit; const uint16_t a = bitaddr(imm16(), &bit); WR(a, RD(a) ^ (1 << bit)); break; }
    /* shifts */
    case 0x0b: case 0x0c: case 0x1b: case 0x1c: case 0x2b: case 0x2c: case 0x3b: case 0x3c:
    case 0x4b: case 0x4c: case 0x5b: case 0x5c: case 0x6b: case 0x6c: case 0x7b: case 0x7c: {
        uint16_t a = 0; uint8_t v;
        const int acc = (lo == 0xc) && (hi & 1);
        if (acc) v = s.a;
        else { a = (lo == 0xb) ? ((hi & 1) ? dp((uint8_t)(imm() + s.x)) : dp(imm())) : imm16(); v = RD(a); }
        const int kind = hi >> 1; /* 0 ASL 1 ROL 2 LSR 3 ROR */
        const uint8_t c = s.c;
        switch (kind) {
        case 0: s.c = v >> 7; v = (uint8_t)(v << 1); break;
        case 1: s.c = v >> 7; v = (uint8_t)((v << 1) | c); break;
        case 2: s.c = v & 1; v >>= 1; break;
        default: s.c = v & 1; v = (uint8_t)((v >> 1) | (c << 7)); break;
        }
        nz(v);
        if (acc) s.a = v; else WR(a, v);
        break;
    }
    /* inc / dec */
    case 0x8b: case 0x8c: case 0x9b: case 0xab: case 0xac: case 0xbb: {
        uint16_t a = (op == 0x8c || op == 0xac) ? imm16() : (op == 0x9b || op == 0xbb) ? dp((uint8_t)(imm() + s.x)) : dp(imm());
        uint8_t v = RD(a);
        v = (op == 0x8b || op == 0x8c || op == 0x9b) ? (uint8_t)(v - 1) : (uint8_t)(v + 1);
        nz(v); WR(a, v); break;
    }
    case 0x9c: s.a--; nz(s.a); break;
    case 0xbc: s.a++; nz(s.a); break;
    case 0x1d: s.x--; nz(s.x); break;
    case 0x3d: s.x++; nz(s.x); break;
    case 0xdc: s.y--; nz(s.y); break;
    case 0xfc: s.y++; nz(s.y); break;
    case 0x1a: case 0x3a: { const uint8_t o = imm(); uint16_t w = rd16dp(o); w = (uint16_t)(op == 0x1a ? w - 1 : w + 1); wr16dp(o, w); s.z = w == 0; s.n = (w >> 15) & 1; break; }
    /* 16-bit */
    case 0x5a: { const uint16_t w = rd16dp(imm()); const uint16_t ya = (uint16_t)((s.y << 8) | s.a); const int r = ya - w; s.c = r >= 0; s.z = (uint16_t)r == 0; s.n = ((uint16_t)r >> 15) & 1; break; }
    case 0x7a: case 0x9a: {
        const uint16_t w = rd16dp(imm());
        const uint16_t ya = (uint16_t)((s.y << 8) | s.a);
        uint32_t r;
        if (op == 0x7a) { r = (uint32_t)ya + w; s.c = r > 0xffff; s.h = ((ya & 0xfff) + (w & 0xfff)) > 0xfff; s.v = (~(ya ^ w) & (ya ^ r) & 0x8000) != 0; }
        else { r = (uint32_t)ya - w; s.c = (int)ya - (int)w >= 0; s.h = ((ya & 0xfff) - (w & 0xfff)) >= 0 ? 1 : 0; s.h = (int)(ya & 0xfff) - (int)(w & 0xfff) >= 0; s.v = ((ya ^ w) & (ya ^ r) & 0x8000) != 0; }
        s.a = (uint8_t)r; s.y = (uint8_t)(r >> 8); s.z = (uint16_t)r == 0; s.n = ((uint16_t)r >> 15) & 1;
        break;
    }
    case 0xba: { const uint16_t w = rd16dp(imm()); s.a = (uint8_t)w; s.y = (uint8_t)(w >> 8); s.z = w == 0; s.n = (w >> 15) & 1; break; }
    case 0xda: { const uint8_t o = imm(); wr16dp(o, (uint16_t)((s.y << 8) | s.a)); break; }
    case 0xcf: { const uint16_t r = (uint16_t)(s.y * s.a); s.a = (uint8_t)r; s.y = (uint8_t)(r >> 8); nz(s.y); break; }
    case 0x9e: { /* DIV YA,X */
        const uint32_t ya = (uint32_t)((s.y << 8) | s.a);
        s.v = s.y >= s.x; s.h = (s.y & 15) >= (s.x & 15);
        if (s.y < (s.x << 1)) { s.a = (uint8_t)(s.x ? ya / s.x : 0xff); s.y = (uint8_t)(s.x ? ya % s.x : s.a); }
        else { s.a = (uint8_t)(255 - (ya - (s.x << 9)) / (256 - s.x)); s.y = (uint8_t)(s.x + (ya - (s.x << 9)) % (256 - s.x)); }
        nz(s.a);
        break;
    }
    case 0x9f: s.a = (uint8_t)((s.a >> 4) | (s.a << 4)); nz(s.a); break;
    case 0xdf: if (s.c || s.a > 0x99) { s.a += 0x60; s.c = 1; } if (s.h || (s.a & 15) > 9) s.a += 6; nz(s.a); break;
    case 0xbe: if (!s.c || s.a > 0x99) { s.a -= 0x60; s.c = 0; } if (!s.h || (s.a & 15) > 9) s.a -= 6; nz(s.a); break;
    /* compares with X / Y */
    case 0x1e: cmp(s.x, RD(imm16())); break;
    case 0x3e: cmp(s.x, RD(dp(imm()))); break;
    case 0xc8: cmp(s.x, imm()); break;
    case 0x5e: cmp(s.y, RD(imm16())); break;
    case 0x7e: cmp(s.y, RD(dp(imm()))); break;
    case 0xad: cmp(s.y, imm()); break;
    /* moves */
    case 0xe8: s.a = imm(); nz(s.a); break;
    case 0xcd: s.x = imm(); nz(s.x); break;
    case 0x8d: s.y = imm(); nz(s.y); break;
    case 0xe4: s.a = RD(dp(imm())); nz(s.a); break;
    case 0xe5: s.a = RD(imm16()); nz(s.a); break;
    case 0xe6: s.a = RD(dp(s.x)); nz(s.a); break;
    case 0xe7: s.a = RD(alu_addr(7, 0)); nz(s.a); break;
    case 0xf4: s.a = RD(dp((uint8_t)(imm() + s.x))); nz(s.a); break;
    case 0xf5: s.a = RD(alu_addr(5, 1)); nz(s.a); break;
    case 0xf6: s.a = RD(alu_addr(6, 1)); nz(s.a); break;
    case 0xf7: s.a = RD(alu_addr(7, 1)); nz(s.a); break;
    case 0xbf: s.a = RD(dp(s.x)); s.x++; nz(s.a); break;
    case 0xf8: s.x = RD(dp(imm())); nz(s.x); break;
    case 0xf9: s.x = RD(dp((uint8_t)(imm() + s.y))); nz(s.x); break;
    case 0xe9: s.x = RD(imm16()); nz(s.x); break;
    case 0xeb: s.y = RD(dp(imm())); nz(s.y); break;
    case 0xfb: s.y = RD(dp((uint8_t)(imm() + s.x))); nz(s.y); break;
    case 0xec: s.y = RD(imm16()); nz(s.y); break;
    case 0xc4: WR(dp(imm()), s.a); break;
    case 0xc5: WR(imm16(), s.a); break;
    case 0xc6: WR(dp(s.x), s.a); break;
    case 0xc7: WR(alu_addr(7, 0), s.a); break;
    case 0xd4: WR(dp((uint8_t)(imm() + s.x)), s.a); break;
    case 0xd5: WR(alu_addr(5, 1), s.a); break;
    case 0xd6: WR(alu_addr(6, 1), s.a); break;
    case 0xd7: WR(alu_addr(7, 1), s.a); break;
    case 0xaf: WR(dp(s.x), s.a); s.x++; break;
    case 0xd8: WR(dp(imm()), s.x); break;
    case 0xd9: WR(dp((uint8_t)(imm() + s.y)), s.x); break;
    case 0xc9: WR(imm16(), s.x); break;
    case 0xcb: WR(dp(imm()), s.y); break;
    case 0xdb: WR(dp((uint8_t)(imm() + s.x)), s.y); break;
    case 0xcc: WR(imm16(), s.y); break;
    case 0x8f: { const uint8_t i = imm(); WR(dp(imm()), i); break; }
    case 0xfa: { const uint8_t v = RD(dp(imm())); WR(dp(imm()), v); break; }
    case 0x5d: s.x = s.a; nz(s.x); break;
    case 0x7d: s.a = s.x; nz(s.a); break;
    case 0xdd: s.a = s.y; nz(s.a); break;
    case 0xfd: s.y = s.a; nz(s.y); break;
    case 0x9d: s.x = s.sp; nz(s.x); break;
    case 0xbd: s.sp = s.x; break;
    /* stack */
    case 0x0d: push(psw()); break;
    case 0x2d: push(s.a); break;
    case 0x4d: push(s.x); break;
    case 0x6d: push(s.y); break;
    case 0x8e: setpsw(pop()); break;
    case 0xae: s.a = pop(); break;
    case 0xce: s.x = pop(); break;
    case 0xee: s.y = pop(); break;
    /* flags */
    case 0x20: s.p = 0; break;
    case 0x40: s.p = 1; break;
    case 0x60: s.c = 0; break;
    case 0x80: s.c = 1; break;
    case 0xa0: s.i = 1; break;
    case 0xc0: s.i = 0; break;
    case 0xe0: s.v = 0; s.h = 0; break;
    case 0xed: s.c ^= 1; break;
    /* test-and-set */
    case 0x0e: case 0x4e: { const uint16_t a = imm16(); const uint8_t v = RD(a); const uint8_t r = (uint8_t)(s.a - v); s.n = r & 0x80; s.z = r == 0; WR(a, op == 0x0e ? (v | s.a) : (v & ~s.a)); break; }
    /* branches and jumps */
    case 0x10: extra = branch(!s.n); break;
    case 0x30: extra = branch(s.n != 0); break;
    case 0x50: extra = branch(!s.v); break;
    case 0x70: extra = branch(s.v); break;
    case 0x90: extra = branch(!s.c); break;
    case 0xb0: extra = branch(s.c); break;
    case 0xd0: extra = branch(!s.z); break;
    case 0xf0: extra = branch(s.z); break;
    case 0x2f: extra = branch(1); break;
    case 0x2e: { const uint8_t v = RD(dp(imm())); extra = branch(s.a != v); break; }
    case 0xde: { const uint8_t v = RD(dp((uint8_t)(imm() + s.x))); extra = branch(s.a != v); break; }
    case 0x6e: { const uint16_t d = dp(imm()); const uint8_t v = (uint8_t)(RD(d) - 1); WR(d, v); extra = branch(v != 0); break; }
    case 0xfe: s.y--; extra = branch(s.y != 0); break;
    case 0x5f: s.pc = imm16(); break;
    case 0x1f: { const uint16_t a = (uint16_t)(imm16() + s.x); s.pc = (uint16_t)(RD(a) | (RD(a + 1) << 8)); break; }
    case 0x3f: { const uint16_t t = imm16(); push((uint8_t)(s.pc >> 8)); push((uint8_t)s.pc); s.pc = t; break; }
    case 0x4f: { const uint8_t u = imm(); push((uint8_t)(s.pc >> 8)); push((uint8_t)s.pc); s.pc = (uint16_t)(0xff00 | u); break; }
    case 0x6f: { const uint8_t l = pop(); s.pc = (uint16_t)(l | (pop() << 8)); break; }
    case 0x7f: { setpsw(pop()); const uint8_t l = pop(); s.pc = (uint16_t)(l | (pop() << 8)); break; }
    case 0x0f: { push((uint8_t)(s.pc >> 8)); push((uint8_t)s.pc); push(psw()); s.b = 1; s.i = 0; s.pc = (uint16_t)(RD(0xffde) | (RD(0xffdf) << 8)); break; }
    case 0xef: case 0xff: s.sleeping = 1; break;
    default: break;
    }
    /* the game jumped back into the boot ROM to load more data */
    if (s.pc >= 0xffc0 && (control & 0x80)) ipl_enter();
    return CYC[op] + extra;
}

/* the boot loader, as the console's IPL does it */
static void ipl_process(void) {
    if (!ipl_active || !ipl_pending) return;
    ipl_pending = 0;
    const uint8_t p0 = in_port[0];
    if (ipl_state == 0) {
        if (p0 != 0xcc) return;
        ipl_addr = (uint16_t)(in_port[2] | (in_port[3] << 8));
        out_port[0] = p0;
        if (in_port[1] == 0) { ipl_active = 0; s.pc = ipl_addr; return; }
        ipl_state = 1; ipl_index = 0;
        return;
    }
    if (p0 == ipl_index) {
        ram[ipl_addr++] = in_port[1];
        out_port[0] = p0;
        ipl_index++;
        return;
    }
    if ((uint8_t)(ipl_index - p0) & 0x80) { /* as the boot ROM tests it: Y - port0 negative */
        /* a new block (or the jump) */
        ipl_addr = (uint16_t)(in_port[2] | (in_port[3] << 8));
        out_port[0] = p0;
        if (in_port[1] == 0) { ipl_active = 0; s.pc = ipl_addr; return; }
        ipl_index = 0;
    }
}

static void timers_step(int cycles) {
    static int div8 = 0, div16 = 0;
    div8 += cycles; div16 += cycles;
    while (div16 >= 16) { /* 64 kHz */
        div16 -= 16;
        if (control & 4) { if (++timer_div[2] == timer_target[2]) { timer_div[2] = 0; timer_out[2] = (timer_out[2] + 1) & 15; } }
    }
    while (div8 >= 128) { /* 8 kHz */
        div8 -= 128;
        for (int t = 0; t < 2; t++) if (control & (1 << t)) { if (++timer_div[t] == timer_target[t]) { timer_div[t] = 0; timer_out[t] = (timer_out[t] + 1) & 15; } }
    }
}

void apu_reset(void) {
    memset(ram, 0, sizeof(ram));
    memset(&s, 0, sizeof(s));
    memset(dsp, 0, sizeof(dsp));
    memset(vo, 0, sizeof(vo));
    memset(in_port, 0, sizeof(in_port));
    memset(out_port, 0, sizeof(out_port));
    memset(out_old, 0, sizeof(out_old)); memset(out_ts, 0, sizeof(out_ts)); out_dirty = 0;
    s.sp = 0xef; s.pc = 0xffc0;
    control = 0x80;
    dsp[0x6c] = 0xe0;
    noise_lfsr = 0x4000;
    apu_master = cpu.cyc; spc_frac = 0; spc_cycles = 0; sample_clock = 32;
    out_head = out_count = 0;
    echo_pos = 0; fir_pos = 0; memset(fir, 0, sizeof(fir));
    kon_latch = 0;
    build_gauss();
    ipl_pending = 0;
    ipl_enter();
}

void apu_run_to(uint64_t master) {
    if (master <= apu_master) return;
    /* 1.024 MHz from 21.477 MHz */
    spc_frac += (double)(master - apu_master) * (1024000.0 / 21477272.0);
    apu_master = master;
    int budget = (int)spc_frac;
    spc_frac -= budget;
    /* (the boot loader answers when the CPU reads a port, not here: this also
     * runs between the two halves of a 16-bit port write, and the loader then
     * saw the new port 0 with the old port 1 - DKC2's 0xCC kick read as "jump") */
    while (budget > 0) {
        /* the boot ROM polls its port: a kick the CPU never reads back still
         * lands, some cycles after the write (never between two halves of a
         * 16-bit write, which are a few master clocks apart) */
        if (ipl_pending && ++ipl_wait > 8) ipl_process();
        const int c = spc_step();
        budget -= c;
        if (out_dirty) {
            /* the instruction ended "budget" SPC cycles before (or after, when negative) "master" */
            const double end = (double)master - (double)budget * (21477272.0 / 1024000.0);
            for (int i = 0; i < 4; i++) if (out_dirty & (1 << i)) out_ts[i] = end > 0 ? (uint64_t)end : 0;
            out_dirty = 0;
        }
        timers_step(c);
        sample_clock -= c;
        while (sample_clock <= 0) { sample_clock += 32; dsp_sample(); }
    }
    spc_frac += budget; /* overshoot carries over */
}

uint8_t apu_port_read(int port) {
    ipl_process();
    const int i = port & 3;
    if (!ipl_active && apu_master < out_ts[i]) return out_old[i];
    return out_port[i];
}
void apu_port_write(int port, uint8_t v) {
    in_port[port & 3] = v;
    if (ipl_active && (port & 3) == 0) { ipl_pending = 1; ipl_wait = 0; }
}

size_t apu_take_samples(int16_t* out, size_t max_frames) {
    const size_t cap = sizeof(out_buf) / sizeof(out_buf[0]) / 2;
    size_t n = out_count < max_frames ? out_count : max_frames;
    for (size_t i = 0; i < n; i++) {
        const size_t j = ((out_head + i) % cap) * 2;
        out[i * 2] = out_buf[j]; out[i * 2 + 1] = out_buf[j + 1];
    }
    out_head = (out_head + n) % cap;
    out_count -= n;
    return n;
}
