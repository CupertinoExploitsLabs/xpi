#pragma once
/* xpemu - a small x86 (32-bit, flat protected mode) machine that exists only to run the XPi kernel.
 * It does what QEMU does for a whole PC, but only for XPi: the CPU instructions the kernel uses (integer, a small x87
 * subset), the PIT timer interrupt, a PS/2 keyboard + wheel mouse, an ATA disk, the CMOS clock, power-off and an AC97
 * sound card.  The real-mode boot loader (stage 1/2) is replaced by a direct load of the kernel from the disk image. */
#include <stdint.h>

typedef void (*emu_disk_write_cb)(uint32_t lba, const uint8_t *sector512);   /* a sector was written to the disk */
typedef void (*emu_pcm_cb)(const int16_t *stereo, int frames, int rate);     /* the guest started playing sound */

/* disk = the complete xpi.img (the emulator writes into it); returns 0 on success */
int  emu_init(uint8_t *disk, uint32_t disk_bytes, int screen_w, int screen_h, emu_disk_write_cb dw, emu_pcm_cb pcm);
void emu_set_time(int seconds_of_day);               /* fixed clock for tests; -1 = use the host clock */
void emu_irq0(void);                                 /* call 100 times a second: the timer tick */
long emu_run(long max_instructions);                 /* returns how many were executed */
enum { EMU_RUNNING = 0, EMU_IDLE = 1, EMU_OFF = 2, EMU_ERROR = -1 };
int  emu_state(void);                                /* IDLE = halted, waiting for the next timer tick */
const char *emu_error(void);
uint32_t emu_eip(void);
const uint32_t *emu_fb(void);                        /* screen_w*screen_h pixels, 0x00RRGGBB */
uint32_t emu_fb_gen(void);                           /* changes whenever the guest drew something */
void emu_key_scancode(int sc);                       /* one PS/2 set-1 byte (make: key, break: key|0x80, E0 prefix = 0xE0) */
int  emu_mouse_ready(void);                          /* 1 once the guest has started the mouse */
void emu_mouse_rel(int dx, int dy, int buttons, int wheel);       /* dy: positive = down on screen */
void emu_pointer_abs(int x, int y, int buttons, int wheel);       /* touch: absolute position, converted to mouse moves */
int  emu_input_room(void);                          /* free bytes in the keyboard/mouse queue; send events only when there is room */
