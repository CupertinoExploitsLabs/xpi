/* Runs the real XPi kernel (from an 800x480 xpi.img) inside xpemu and writes screenshots. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xpemu.h"
static uint8_t *img; static long imglen;
static int writes;
static void on_dw(uint32_t lba, const uint8_t *s) { (void)lba; (void)s; writes++; }
static int pcm_frames, pcm_calls;
static void on_pcm(const int16_t *p, int fr, int rate) { (void)p; (void)rate; pcm_frames = fr; pcm_calls++; }
static void ppm(const char *f) {
    FILE *o = fopen(f, "wb"); const uint32_t *fb = emu_fb(); fprintf(o, "P6\n800 480\n255\n");
    for (int i = 0; i < 800 * 480; i++) { uint8_t c[3] = {(uint8_t)(fb[i] >> 16), (uint8_t)(fb[i] >> 8), (uint8_t)fb[i]}; fwrite(c, 1, 3, o); }
    fclose(o);
}
/* run for 'ticks' timer ticks (10 ms of guest time each), a tick every 'per' instructions at most */
static long total;
static void run_ticks(int ticks) {
    for (int t = 0; t < ticks; t++) {
        long n = 0;
        emu_irq0();
        while (emu_state() == EMU_RUNNING && n < 400000) n += emu_run(100000);
        total += n;
        if (emu_state() == EMU_ERROR) { printf("ERROR: %s\n", emu_error()); exit(1); }
        if (emu_state() == EMU_OFF) { printf("powered off after %ld instructions\n", total); return; }
    }
}

static void shot(const char *dir, const char *n) { char p[512]; snprintf(p, sizeof p, "%s/%s.ppm", dir, n); ppm(p); }
static void click(int x, int y) { emu_pointer_abs(x, y, 0, 0); run_ticks(5); emu_pointer_abs(x, y, 1, 0); run_ticks(5); emu_pointer_abs(x, y, 0, 0); run_ticks(10); }
static void key(int sc) { emu_key_scancode(sc); run_ticks(3); emu_key_scancode(sc | 0x80); run_ticks(3); }
static void boot(void) {
    if (emu_init(img, (uint32_t)imglen, 800, 480, on_dw, on_pcm)) { printf("init failed\n"); exit(1); }
    run_ticks(400);
}

int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); imglen = ftell(f); fseek(f, 0, SEEK_SET);
    img = malloc((size_t)imglen); if (fread(img, 1, (size_t)imglen, f) != (size_t)imglen) return 2; fclose(f);
    const char *d = argv[2];
    emu_set_time(19 * 3600 + 32 * 60);
    boot();
    click(40, 462); click(246, 432);                  /* Start -> Turn Off */
    for (int i = 0; i < 20 && emu_state() != EMU_OFF; i++) run_ticks(100);
    printf("Turn Off: state=%d (2 = off), pcm_calls=%d, last sound %d frames\n", emu_state(), pcm_calls, pcm_frames);
    shot(d, "11_off");
    return 0;
}
