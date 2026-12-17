#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "ui.h"
#include "xpemu.h"
#include "assets.h"
#include "core.h"

#define DISK_SECTORS 512                    /* 256 KiB: the file-save area, same size as the PC version */
static uint32_t fb[ASSET_SCREEN_W * ASSET_SCREEN_H];
static FILE *disk;
static core_snd_cb snd_cb;
static core_vol_cb vol_cb;
static int emu_mode;

/* ---- what ui.h asks the platform for ---- */
int xp_disk_read(uint32_t lba, void *buf, int n) {
    if (!disk || lba + (uint32_t)n > DISK_SECTORS) return -1;
    if (fseek(disk, (long)lba * 512, SEEK_SET) || fread(buf, 512, (size_t)n, disk) != (size_t)n) return -1;
    return 0;
}
int xp_disk_write(uint32_t lba, const void *buf, int n) {
    if (!disk || lba + (uint32_t)n > DISK_SECTORS) return -1;
    if (fseek(disk, (long)lba * 512, SEEK_SET) || fwrite(buf, 512, (size_t)n, disk) != (size_t)n) return -1;
    if (fflush(disk)) return -1;
    fsync(fileno(disk));
    return 0;
}
void xp_sound(int id) { if (snd_cb) snd_cb(id); }
void xp_sound_volume(int level) { if (vol_cb) vol_cb(level); }
int xp_sound_busy(void) { return 0; }

int core_init(const char *disk_path, const void *assets, long assets_bytes, int tod_secs, core_snd_cb play, core_vol_cb vol) {
    if (!assets || assets_bytes != (long)A_TOTAL_WORDS * 4 || ((uintptr_t)assets & 3)) return -1;
    emu_mode = 0; snd_cb = play; vol_cb = vol;
    static sysinfo_t si;
    si.board = "Samsung GT-I8262 (Android)";
    si.cpu = "ARM Cortex-A9";
    si.tod_secs = tod_secs;
    si.sound = "Android audio";
    ui_init(fb, ASSET_SCREEN_W, ASSET_SCREEN_H, ASSET_SCREEN_W * 4, &si, (const uint32_t *)assets);
    ui_set_pointer_keys(0);                  /* touch: keys belong to the apps */
    if (disk) { fclose(disk); disk = 0; }
    int ok = 0;
    if (disk_path) {
        disk = fopen(disk_path, "r+b");
        if (!disk) disk = fopen(disk_path, "w+b");
        if (disk) {
            fseek(disk, 0, SEEK_END);
            if (ftell(disk) < DISK_SECTORS * 512) {                  /* new or short file: make it the right size, all zero */
                if (ftruncate(fileno(disk), DISK_SECTORS * 512)) { fclose(disk); disk = 0; }
            }
            ok = disk != 0;
        }
    }
    ui_mount(ok ? 0 : -1);                   /* no file: files stay in RAM */
    return 0;
}
/* ================= emulated mode (xpemu runs the real kernel) ================= */
#define EMU_SAVE_LBA 16384u                 /* same layout as the PC image (x86/layout.h) */
#define EMU_SAVE_SECT 512u
static uint8_t *emu_img;
static FILE *emu_save;
static int emu_save_dirty, emu_tod0, emu_last_gen;
static long emu_tick_ms, emu_start_ms;
static char emu_err[160];

static long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

static void emu_on_write(uint32_t lba, const uint8_t *sector) {
    if (!emu_save || lba < EMU_SAVE_LBA || lba >= EMU_SAVE_LBA + EMU_SAVE_SECT) return;
    if (fseek(emu_save, (long)(lba - EMU_SAVE_LBA) * 512, SEEK_SET) == 0 && fwrite(sector, 512, 1, emu_save) == 1) {
        fflush(emu_save); emu_save_dirty = 1;
    }
}

/* Touch / key events wait here until the guest's keyboard-mouse queue has room, so no packet is ever cut in half. */
typedef struct { uint8_t kind, nsc; int x, y, b, wheel; uint8_t sc[8]; } ev_t;      /* kind 0 = pointer, 1 = scancodes */
#define EVQ 128
static ev_t evq[EVQ];
static int ev_head, ev_tail, cur_x, cur_y, cur_b;
static void ev_push(const ev_t *e) {
    int next = (ev_tail + 1) % EVQ;
    if (next == ev_head) {                                    /* full: drop the oldest move-only entry, else the new one */
        if (e->kind == 0) { evq[(ev_tail + EVQ - 1) % EVQ] = *e; }
        return;
    }
    evq[ev_tail] = *e; ev_tail = next;
}
static void ptr_event(int wheel) {
    ev_t e; memset(&e, 0, sizeof e);
    e.kind = 0; e.x = cur_x; e.y = cur_y; e.b = cur_b; e.wheel = wheel;
    if (!wheel && ev_head != ev_tail) {                       /* merge consecutive moves with the same buttons */
        ev_t *l = &evq[(ev_tail + EVQ - 1) % EVQ];
        if (l->kind == 0 && l->b == cur_b && l->wheel == 0) { l->x = cur_x; l->y = cur_y; return; }
    }
    ev_push(&e);
}
static void ev_flush(void) {
    while (ev_head != ev_tail) {
        ev_t *e = &evq[ev_head];
        if (emu_input_room() < (e->kind == 0 ? 64 : e->nsc + 2)) break;
        if (e->kind == 0) emu_pointer_abs(e->x, e->y, e->b, e->wheel);
        else for (int i = 0; i < e->nsc; i++) emu_key_scancode(e->sc[i]);
        ev_head = (ev_head + 1) % EVQ;
    }
}

/* ui key code (ASCII, 0x1B, 0x08, KEY_* = 0x101..) -> PS/2 set-1 scancodes; returns how many bytes */
static int key_scancodes(int k, uint8_t *o) {
    static const char *rn[] = {"1234567890-=", "qwertyuiop[]", "asdfghjkl;'", "zxcvbnm,./"};
    static const char *rs[] = {"!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"", "ZXCVBNM<>?"};
    static const uint8_t base[] = {0x02, 0x10, 0x1E, 0x2C};
    int n = 0, sc = 0, shift = 0, ctrl = 0, ext = 0;
    switch (k) {
    case 0x1B: sc = 0x01; break;   case 0x08: sc = 0x0E; break;   case 0x09: sc = 0x0F; break;
    case 0x0D: sc = 0x1C; break;   case ' ': sc = 0x39; break;
    case 0x101: sc = 0x48; ext = 1; break;  case 0x102: sc = 0x50; ext = 1; break;       /* up, down */
    case 0x103: sc = 0x4B; ext = 1; break;  case 0x104: sc = 0x4D; ext = 1; break;       /* left, right */
    case 0x109: sc = 0x53; ext = 1; break;                                               /* delete */
    case 0x10A: sc = 0x47; ext = 1; break;  case 0x10B: sc = 0x4F; ext = 1; break;       /* home, end */
    case 0x10C: sc = 0x49; ext = 1; break;  case 0x10D: sc = 0x51; ext = 1; break;       /* page up, page down */
    default:
        if (k >= 1 && k <= 26) { k = 'a' + k - 1; ctrl = 1; }                            /* Ctrl+letter */
        if (k == '`') sc = 0x29; else if (k == '~') { sc = 0x29; shift = 1; }
        else if (k == '\\') sc = 0x2B; else if (k == '|') { sc = 0x2B; shift = 1; }
        else for (int r = 0; r < 4 && !sc; r++)
            for (int i = 0; rn[r][i]; i++) {
                if (rn[r][i] == k) { sc = base[r] + i; break; }
                if (rs[r][i] == k) { sc = base[r] + i; shift = 1; break; }
            }
    }
    if (!sc) return 0;
    if (ctrl) o[n++] = 0x1D;
    if (shift) o[n++] = 0x2A;
    if (ext) o[n++] = 0xE0;
    o[n++] = (uint8_t)sc;
    if (ext) o[n++] = 0xE0;
    o[n++] = (uint8_t)(sc | 0x80);
    if (shift) o[n++] = 0xAA;
    if (ctrl) o[n++] = 0x9D;
    return n;
}

int core_init_emu(const char *save_path, void *img, long img_bytes, int tod_secs, core_pcm_cb pcm) {
    long need = (long)(EMU_SAVE_LBA + EMU_SAVE_SECT) * 512;
    if (!img || img_bytes < need) return -1;
    if (emu_save) { fclose(emu_save); emu_save = 0; }
    emu_img = img; emu_mode = 1; emu_err[0] = 0;
    ev_head = ev_tail = 0; cur_x = cur_y = cur_b = 0;
    /* the saved files live in their own small file; put them back into the disk image before the guest boots */
    if (save_path) {
        emu_save = fopen(save_path, "r+b");
        if (!emu_save) emu_save = fopen(save_path, "w+b");
        if (emu_save) {
            fseek(emu_save, 0, SEEK_END);
            if (ftell(emu_save) == (long)EMU_SAVE_SECT * 512) {
                fseek(emu_save, 0, SEEK_SET);
                if (fread(emu_img + (size_t)EMU_SAVE_LBA * 512, 512, EMU_SAVE_SECT, emu_save) != EMU_SAVE_SECT) { fclose(emu_save); emu_save = 0; }
            } else {                                                  /* new or damaged: start with an empty save area */
                memset(emu_img + (size_t)EMU_SAVE_LBA * 512, 0, (size_t)EMU_SAVE_SECT * 512);
                if (ftruncate(fileno(emu_save), 0) == 0 && fseek(emu_save, 0, SEEK_SET) == 0)
                    for (unsigned i = 0; i < EMU_SAVE_SECT; i++) fwrite(emu_img + (size_t)(EMU_SAVE_LBA + i) * 512, 512, 1, emu_save);
                fflush(emu_save);
            }
        }
    }
    if (emu_init(emu_img, (uint32_t)img_bytes, ASSET_SCREEN_W, ASSET_SCREEN_H, emu_on_write, pcm)) return -2;
    emu_tod0 = tod_secs; emu_set_time(tod_secs);
    emu_start_ms = emu_tick_ms = now_ms(); emu_last_gen = 0;
    return 0;
}
int core_is_emu(void) { return emu_mode; }
int core_changed(void) {
    if (!emu_mode) return 0;
    uint32_t g = emu_fb_gen(); int c = (int)g != emu_last_gen; emu_last_gen = (int)g; return c;
}
const char *core_error(void) { return emu_err[0] ? emu_err : 0; }
void core_flush(void) { if (emu_mode && emu_save && emu_save_dirty) { fsync(fileno(emu_save)); emu_save_dirty = 0; } }

static void emu_poll(void) {
    if (emu_err[0]) return;
    ev_flush();
    long now = now_ms(), deadline = now + 14;                   /* give the guest at most ~14 ms of each 25 ms frame */
    if (now - emu_tick_ms > 250) emu_tick_ms = now - 10;        /* we were paused: don't replay the missed seconds */
    for (;;) {
        if (emu_tick_ms + 10 <= now) { emu_irq0(); emu_tick_ms += 10; }
        long n = emu_run(20000);
        if (emu_state() == EMU_ERROR) { snprintf(emu_err, sizeof emu_err, "%s (eip %08x)", emu_error(), (unsigned)emu_eip()); return; }
        if (emu_state() == EMU_OFF) return;
        now = now_ms();
        if (n == 0 && emu_tick_ms + 10 > now) break;            /* the guest is waiting for the next timer tick */
        if (now >= deadline) break;
        if (n == 0) continue;
    }
    ev_flush();
    if (emu_save_dirty && emu_state() == EMU_IDLE) core_flush();
    emu_set_time((emu_tod0 + (int)((now - emu_start_ms) / 1000)) % 86400);
}

int core_width(void) { return ASSET_SCREEN_W; }
int core_height(void) { return ASSET_SCREEN_H; }
void core_boot_frame(int n) { if (!emu_mode) ui_boot_frame(n); }
void core_show_desktop(void) { if (!emu_mode) ui_show_desktop(); }
void core_tick(int s) { if (!emu_mode) ui_tick((uint32_t)s); }
void core_poll(void) { if (emu_mode) emu_poll(); else ui_poll(); }
void core_pointer(int x, int y) {
    if (!emu_mode) { ui_pointer_to(x, y); return; }
    cur_x = x; cur_y = y; ptr_event(0);
}
void core_button(int d) { if (!emu_mode) { ui_button(d); return; } cur_b = d ? (cur_b | 1) : (cur_b & ~1); ptr_event(0); }
void core_rbutton(int d) { if (!emu_mode) { ui_rbutton(d); return; } cur_b = d ? (cur_b | 2) : (cur_b & ~2); ptr_event(0); }
void core_key(int k) {
    if (!emu_mode) { ui_key(k); return; }
    ev_t e; memset(&e, 0, sizeof e); e.kind = 1;
    e.nsc = (uint8_t)key_scancodes(k, e.sc);
    if (e.nsc) ev_push(&e);
}
void core_wheel(int dz) { if (!emu_mode) { ui_wheel(dz); return; } ptr_event(dz < -8 ? -8 : dz > 7 ? 7 : dz); }
int core_is_off(void) { return emu_mode ? emu_state() == EMU_OFF : ui_is_off(); }
void core_render(uint32_t *dst, int stride) {
    for (int y = 0; y < ASSET_SCREEN_H; y++) {
        const uint32_t *s = (emu_mode ? emu_fb() : fb) + y * ASSET_SCREEN_W;
        uint32_t *d = dst + y * stride;
        for (int x = 0; x < ASSET_SCREEN_W; x++) {
            uint32_t v = s[x];                                        /* 0x00RRGGBB -> bytes R,G,B,255 */
            d[x] = 0xFF000000u | (v & 0x0000FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16);
        }
    }
}
