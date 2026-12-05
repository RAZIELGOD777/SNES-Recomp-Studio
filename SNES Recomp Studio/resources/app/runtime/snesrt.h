/* SNES Recomp Studio: the machine around the CPU. */
#ifndef SNESRS_SNESRT_H
#define SNESRS_SNESRT_H
#include <stdint.h>
#include <stddef.h>

/* ---- PPU ---- */
typedef struct {
    uint8_t inidisp, obsel, bgmode, mosaic, bgsc[4], bgnba[2];
    uint16_t hofs[4], vofs[4];
    uint8_t ofs_latch, hofs_latch;
    uint8_t vmain;
    uint16_t vaddr, vram_latch;
    uint16_t vram[0x8000];
    uint8_t m7sel; int16_t m7a, m7b, m7c, m7d, m7x, m7y, m7hofs, m7vofs; uint8_t m7latch;
    uint8_t cgadd_hi, cg_latch; uint16_t cgadd; uint16_t cgram[256];
    uint16_t oamaddr, oamaddr_reload; uint8_t oam[544]; uint8_t oam_latch; uint8_t oam_prio;
    uint8_t w12sel, w34sel, wobjsel, wh[4], wbglog, wobjlog, tm, ts, tmw, tsw, cgwsel, cgadsub, setini;
    uint8_t fixed_r, fixed_g, fixed_b;
    uint8_t hlatch_flip, vlatch_flip, latched; uint16_t hlatch, vlatch;
    uint8_t stat77, stat78;
    int32_t mpy;
} Ppu;
extern Ppu ppu;
extern uint32_t snes_frame[256 * 240];
extern int snes_frame_lines; /* 224 or 239 */
void ppu_reset(void);
uint8_t ppu_read(uint16_t reg);
void ppu_write(uint16_t reg, uint8_t v);
void ppu_render_line(int line); /* line 1..239 */
void ppu_latch_counters(void);
void ppu_frame_start(void);

/* ---- cartridge ---- */
typedef struct {
    uint8_t* rom; uint32_t rom_size;
    uint8_t* sram; uint32_t sram_size;
    int hirom, exhirom, fastrom, region_pal;
    char title[22];
} Cart;
extern Cart cart;
int snes_cart_load(const char* path);
void snes_map_memory(void);

/* ---- APU (SPC700 + DSP) ---- */
void apu_reset(void);
uint8_t apu_port_read(int port);
void apu_port_write(int port, uint8_t v);
void apu_run_to(uint64_t master_clock);
size_t apu_take_samples(int16_t* out, size_t max_frames); /* stereo pairs at 32000 Hz */

/* ---- machine ---- */
extern uint8_t snes_wram[0x20000];
extern uint16_t snes_pad[2];
extern int snes_interp_only;
extern uint64_t snes_stat_blocks, snes_stat_interp;
extern int snes_vcounter, snes_hcounter_base;
uint16_t snes_hpos(void);
uint16_t snes_vpos(void);
int snes_init(const char* rom_path);
void snes_reset(void);
void snes_run_frame(void);
void snes_write_misses(void);
void snes_save_sram(void);
int snes_interp_step(void);
void snes_cpu_reset(void);

#endif
