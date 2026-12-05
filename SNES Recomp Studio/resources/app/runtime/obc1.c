/* SNES Recomp Studio: the OBC-1 (Metal Combat): a sprite-table helper over
 * the cartridge's 8 KB RAM at $6000-$7FFF. $7FF0-$7FF3 read/write the four
 * bytes of sprite <index> in the table at $7800/$7C00 (picked by $7FF5 bit 0),
 * $7FF4 its two high bits, packed four sprites per byte after the table. */
#include "snes.h"
#include "snesrt.h"

int snes_obc1;
static uint16_t base = 0x1c00;
static uint8_t index_, shift;

static inline uint8_t* ram(uint16_t a) { return cart.sram + (a & 0x1fff) % (cart.sram_size ? cart.sram_size : 1); }

uint8_t obc1_read(uint16_t a) {
    a &= 0x1fff;
    switch (a) {
    case 0x1ff0: case 0x1ff1: case 0x1ff2: case 0x1ff3: return *ram((uint16_t)(base + (index_ << 2) + (a & 3)));
    case 0x1ff4: return *ram((uint16_t)(base + 0x200 + (index_ >> 2)));
    }
    return *ram(a);
}
void obc1_write(uint16_t a, uint8_t v) {
    a &= 0x1fff;
    switch (a) {
    case 0x1ff0: case 0x1ff1: case 0x1ff2: case 0x1ff3: *ram((uint16_t)(base + (index_ << 2) + (a & 3))) = v; return;
    case 0x1ff4: { uint8_t* p = ram((uint16_t)(base + 0x200 + (index_ >> 2))); *p = (uint8_t)((*p & ~(3 << shift)) | ((v & 3) << shift)); return; }
    case 0x1ff5: base = (v & 1) ? 0x1800 : 0x1c00; break;
    case 0x1ff6: index_ = v & 0x7f; shift = (uint8_t)((v & 3) << 1); break;
    }
    *ram(a) = v;
}
void obc1_reset(void) { base = 0x1c00; index_ = 0; shift = 0; }
