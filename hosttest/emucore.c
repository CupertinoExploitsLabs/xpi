/* Tests the emulated mode of core.c the way the Android app uses it: real-time polling, touch and key events, saving, restart. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include "core.h"
static uint8_t *img; static long imglen; static const char *src;
static int pcm_calls;
static void on_pcm(const int16_t *p, int fr, int rate) { (void)p; (void)rate; (void)fr; pcm_calls++; }
static long ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void run_for(int msec) { long end = ms() + msec; while (ms() < end) { core_poll(); usleep(5000); } }
static void shot(const char *dir, const char *n) {
    static uint32_t px[800 * 480]; char p[512]; snprintf(p, sizeof p, "%s/%s.ppm", dir, n);
    core_render(px, 800); FILE *o = fopen(p, "wb"); fprintf(o, "P6\n800 480\n255\n");
    for (int i = 0; i < 800 * 480; i++) { uint8_t c[3] = {(uint8_t)px[i], (uint8_t)(px[i] >> 8), (uint8_t)(px[i] >> 16)}; fwrite(c, 1, 3, o); }
    fclose(o);
}
static void tap(int x, int y) { core_pointer(x, y); run_for(60); core_button(1); core_button(0); run_for(80); }
static void typestr(const char *s) { for (; *s; s++) { core_key((unsigned char)*s); run_for(25); } }
static int boot(const char *save) {
    FILE *f = fopen(src, "rb"); fseek(f, 0, SEEK_END); imglen = ftell(f); fseek(f, 0, SEEK_SET);
    free(img); img = malloc((size_t)imglen); if (fread(img, 1, (size_t)imglen, f) != (size_t)imglen) exit(2); fclose(f);
    return core_init_emu(save, img, imglen, 19 * 3600 + 32 * 60, on_pcm);
}
int main(int argc, char **argv) {
    src = argv[1]; const char *d = argv[2]; char save[512]; snprintf(save, sizeof save, "%s/xpi.dat", d); remove(save);
    if (boot(save)) { printf("init failed\n"); return 1; }
    printf("is_emu=%d size=%dx%d\n", core_is_emu(), core_width(), core_height());
    run_for(5000); shot(d, "c1_boot");
    printf("after 5 s: error=%s off=%d changed=%d pcm=%d\n", core_error() ? core_error() : "none", core_is_off(), core_changed(), pcm_calls);
    tap(50, 255); tap(50, 255); run_for(400);                                    /* open Notepad */
    typestr("Hello, World! 123 @#$ (Test) a-b=c; \"q\" 'x' /y\\z");
    core_key(0x103); run_for(50); core_key(0x103); run_for(50); core_key(0x109); run_for(100);   /* left, left, Delete */
    shot(d, "c2_typed");
    core_key(19); run_for(300); shot(d, "c3_ctrl_s");                              /* Ctrl+S -> Save As */
    core_key(13); run_for(1500); core_flush(); shot(d, "c4_saved");
    FILE *f = fopen(save, "rb"); long sz = 0, hit = 0;
    if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET); char *b = malloc((size_t)sz); if (fread(b, 1, (size_t)sz, b ? (FILE *)f : f) == 0) {} 
             fseek(f, 0, SEEK_SET); if (fread(b, 1, (size_t)sz, f)) {} for (long i = 0; i + 12 <= sz; i++) if (!memcmp(b + i, "Hello, World", 12)) hit++; free(b); fclose(f); }
    printf("save file: %ld bytes, text found %ld time(s)\n", sz, hit);
    /* restart from a fresh copy of the image + the save file */
    if (boot(save)) { printf("re-init failed\n"); return 1; }
    run_for(5000);
    tap(50, 330); tap(50, 330); run_for(500);                                      /* Cmd Prompt */
    typestr("dir\r"); core_key(13); run_for(500); shot(d, "c5_after_restart");
    /* Turn off */
    tap(40, 462); tap(246, 432);
    for (int i = 0; i < 200 && !core_is_off(); i++) run_for(100);
    printf("after Turn Off: is_off=%d error=%s pcm=%d\n", core_is_off(), core_error() ? core_error() : "none", pcm_calls);
    return 0;
}
