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

static long burst(void) {        /* instructions the guest needs until it is idle again (one tick of work) */
    long n = 0; emu_irq0();
    while (emu_state() == EMU_RUNNING && n < 50000000) n += emu_run(100000);
    total += n; return n;
}
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); imglen = ftell(f); fseek(f, 0, SEEK_SET);
    img = malloc((size_t)imglen); if (fread(img, 1, (size_t)imglen, f) != (size_t)imglen) return 2; fclose(f);
    emu_set_time(19 * 3600 + 32 * 60);
    boot();
    long idle = 0; for (int i = 0; i < 50; i++) idle += burst(); printf("idle tick average: %ld instructions\n", idle / 50);
    click(50, 255); click(50, 255); run_ticks(30);
    /* drag the Notepad title bar */
    emu_pointer_abs(200, 40, 0, 0); run_ticks(5); emu_pointer_abs(200, 40, 1, 0); long mx = 0, sum = 0; int cnt = 0;
    for (int i = 1; i <= 30; i++) { emu_pointer_abs(200 + i * 8, 40 + i * 4, 1, 0); long n = burst(); sum += n; cnt++; if (n > mx) mx = n; run_ticks(1); }
    printf("window drag: %ld instructions per mouse step (max %ld)\n", sum / cnt, mx);
    emu_pointer_abs(440, 160, 0, 0); run_ticks(10);
    /* Start menu open */
    emu_pointer_abs(40, 462, 0, 0); run_ticks(5); emu_pointer_abs(40, 462, 1, 0); long o = burst(); emu_pointer_abs(40, 462, 0, 0); o += burst();
    printf("open Start menu: %ld instructions\n", o);
    return 0;
}
