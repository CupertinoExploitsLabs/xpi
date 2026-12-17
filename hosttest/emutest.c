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
    printf("boot: state=%d insns=%ld mouse=%d pcm_calls=%d\n", emu_state(), total, emu_mouse_ready(), pcm_calls);
    shot(d, "1_desktop"); printf("writes at boot: %d\n", writes);
    click(40, 462); shot(d, "2_start");
    key(0x01);                                   /* Esc closes the menu */
    click(50, 255); click(50, 255); run_ticks(30); shot(d, "3_notepad");   /* double-click the Notepad icon */
    key(0x23); key(0x12); key(0x26); key(0x26); key(0x18);                   /* h e l l o */
    run_ticks(20); shot(d, "4_typed");
    emu_key_scancode(0x1D); key(0x1F); emu_key_scancode(0x9D); run_ticks(20); shot(d, "5_saveas");   /* Ctrl+S */
    key(0x31); key(0x31); key(0x1C);                                          /* name "nn" Enter */
    run_ticks(30); shot(d, "6_saved");
    run_ticks(300);                                                           /* wait for the 1-second disk sync */
    printf("disk writes after save: %d\n", writes);
    { long hits = 0; for (long i = 16384L * 512; i + 5 <= imglen; i++) if (!memcmp(img + i, "hello", 5)) { hits++; printf("  'hello' found in save area at byte %ld (sector %ld)\n", i, i / 512); } if (!hits) printf("  'hello' NOT found in save area\n"); }
    /* "reboot": run the kernel again from the SAME image (which the emulator modified) and look for the file */
    int w0 = writes; boot();
    emu_pointer_abs(400, 240, 0, 0); run_ticks(10); shot(d, "7p");
    click(50, 179); shot(d, "7a"); click(50, 179); run_ticks(30); shot(d, "7_documents");  /* Documents icon */
    printf("reboot ok, new writes=%d\n", writes - w0);
    /* the save from the first session must be back: open the Explorer on C:\ and My Documents the quick way (Terminal) */
    click(40, 462); click(226, 366); run_ticks(30); shot(d, "9_about"); key(0x1C); run_ticks(10);
    click(50, 330); click(50, 330); run_ticks(40);                              /* Cmd Prompt icon */
    const int dir[] = {0x20, 0x17, 0x13, 0x1C};                                 /* d i r Enter */
    for (int i = 0; i < 4; i++) key(dir[i]);
    run_ticks(20); shot(d, "10_dir");
    return 0;
}
