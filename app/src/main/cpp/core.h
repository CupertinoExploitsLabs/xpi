#pragma once
/* The platform-independent glue between the Android app and XPi.  Two modes:
 *   native   - the shared UI code (ui.c) runs directly on the phone (fast)
 *   emulated - xpemu runs the real XPi x86 kernel from xpi.img, like QEMU would (slower, but it is the real OS) */
#include <stdint.h>
typedef void (*core_snd_cb)(int id);
typedef void (*core_vol_cb)(int level);
typedef void (*core_pcm_cb)(const int16_t *stereo, int frames, int rate);
/* native mode: assets = the contents of assets.bin; returns 0 on success */
int  core_init(const char *disk_path, const void *assets, long assets_bytes, int tod_secs, core_snd_cb play, core_vol_cb vol);
/* emulated mode: img = the complete xpi.img (800x480 build) in writable memory; the file at save_path keeps the saved files */
int  core_init_emu(const char *save_path, void *img, long img_bytes, int tod_secs, core_pcm_cb pcm);
int  core_is_emu(void);
int  core_width(void);
int  core_height(void);
void core_boot_frame(int n);        /* native mode only (the emulated kernel draws its own boot screen) */
void core_show_desktop(void);       /* native mode only */
void core_tick(int uptime_secs);
void core_poll(void);               /* emulated mode: runs the guest for a few milliseconds */
int  core_changed(void);            /* emulated mode: 1 if the guest drew something since the last call */
const char *core_error(void);       /* emulated mode: NULL, or why the guest stopped */
void core_flush(void);              /* make sure the saved files are on flash */
void core_pointer(int x, int y);
void core_button(int down);
void core_rbutton(int down);
void core_key(int k);
void core_wheel(int dz);
int  core_is_off(void);
void core_render(uint32_t *dst, int dst_stride_px);   /* Android ARGB_8888 memory order (R,G,B,A bytes) */
