#pragma once
#include <stdint.h>

typedef struct {
    const char *board;   /* e.g. "x86 PC (BIOS + VBE)" */
    const char *cpu;
    int tod_secs;        /* time of day (seconds since midnight) at boot */
    const char *sound;   /* sound card name, or NULL when there is none */
} sysinfo_t;

enum {
    KEY_ENTER = 0x0D, KEY_ESC = 0x1B, KEY_TAB = 0x09, KEY_BKSP = 0x08,
    KEY_UP = 0x101, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
    KEY_UP_BIG, KEY_DOWN_BIG, KEY_LEFT_BIG, KEY_RIGHT_BIG,
    KEY_DELETE, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN,
    KEY_CTRL_N = 0x0E, KEY_CTRL_S = 0x13   /* Ctrl+letter arrives as letter & 0x1F */
};

void ui_init(uint32_t *fb, int w, int h, int pitch_bytes, const sysinfo_t *si, const uint32_t *assets);
void ui_boot_frame(int n);          /* boot splash, n = frame counter */
void ui_show_desktop(void);
void ui_key(int key);
void ui_tick(uint32_t uptime_secs); /* call about once per second */
int  ui_is_off(void);
/* 1 (default): arrow keys move the pointer and Enter/Space click (serial/keyboard-only boards).
 * 0: a real mouse exists, so keys go to the focused app only. */
void ui_set_pointer_keys(int on);

/* test hooks (used by the host screenshot harness) */
void ui_pointer_to(int x, int y);
void ui_click(void);                /* press + release in one go (keyboard 'click') */
void ui_button(int down);           /* left button went down (1) or up (0): enables dragging windows */
void ui_rbutton(int down);          /* right button (flags a mine in Minesweeper) */
void ui_wheel(int dz);              /* mouse wheel: dz > 0 = towards the user = scroll down */
void ui_poll(void);                 /* call from the main loop: redraws a window that is being dragged */

/* System sounds: the platform plays them (the order matches tools/mksounds.py). */
enum { SND_STARTUP, SND_LOGON, SND_LOGOFF, SND_SHUTDOWN, SND_ERROR, SND_EXCL, SND_CRITICAL, SND_DING,
       SND_MINIMIZE, SND_RESTORE, SND_RECYCLE, SND_MENU, SND_START, SND_NOTIFY, SND_COUNT };
void xp_sound(int id);              /* start playing sound id (replaces one that is still playing) */
void xp_sound_volume(int level);    /* 0 = loudest ... 7 = quietest */
int  xp_sound_busy(void);           /* 1 while a sound is still playing */

/* Saving: the platform provides raw sector access (0 = ok); the UI keeps its files in a reserved area. */
int xp_disk_read(uint32_t lba, void *buf, int sectors);
int xp_disk_write(uint32_t lba, const void *buf, int sectors);
void ui_mount(int first_sector);    /* call after ui_init: loads saved files; -1 = no disk, files stay in RAM */
