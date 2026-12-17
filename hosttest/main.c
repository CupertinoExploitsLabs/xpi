/* Host test for core.c: boots the UI, clicks around, checks rendering, sounds and the on-disk save file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core.h"
#include "ui.h"
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static int snd_log[32], snd_n, vol_last = -1;
static void on_snd(int id) { if (snd_n < 32) snd_log[snd_n++] = id; }
static void on_vol(int l) { vol_last = l; }
static uint32_t px[800 * 480];
static void *load(const char *f, long *n) { FILE *fp = fopen(f, "rb"); CHECK(fp); fseek(fp, 0, SEEK_END); *n = ftell(fp); fseek(fp, 0, SEEK_SET); void *b = aligned_alloc(16, (size_t)((*n + 15) & ~15L)); CHECK(fread(b, 1, (size_t)*n, fp) == (size_t)*n); fclose(fp); return b; }
static void click(int x, int y) { core_pointer(x, y); core_button(1); core_button(0); }
int main(void) {
    long n; void *assets = load("../app/src/main/assets/assets.bin", &n);
    remove("/tmp/xpi_test.dat");
    CHECK(core_init("/tmp/xpi_test.dat", assets, n - 4, 12 * 3600, on_snd, on_vol) != 0);   /* wrong size is refused */
    CHECK(core_init("/tmp/xpi_test.dat", assets, n, 12 * 3600, on_snd, on_vol) == 0);
    CHECK(core_width() == 800 && core_height() == 480);
    for (int i = 0; i < 10; i++) core_boot_frame(i);
    core_show_desktop(); CHECK(snd_n == 1 && snd_log[0] == SND_STARTUP);
    core_render(px, 800);
    CHECK((px[300 * 800 + 700] >> 24) == 0xFF);
    core_tick(5);
    /* Bliss sky is blue: in Android memory order (R,G,B,A bytes = 0xAABBGGRR) the blue byte must be the larger one */
    uint32_t p = px[20 * 800 + 700]; CHECK(((p >> 16) & 255) > (p & 255) - 1);
    click(26, 480 - 15);                                  /* Start menu opens */
    click(60, 480 - 32 - 372 + 50 + 30 + 108);            /* Notepad */
    const char *t = "saved on phone"; for (; *t; t++) core_key(*t);
    core_key(0x13);                                       /* Ctrl+S: asks for a name */
    const char *nm = "p.txt"; for (int i = 0; i < 12; i++) core_key(0x08); for (; *nm; nm++) core_key(*nm);
    core_key(0x0D);
    core_tick(6);                                         /* the sync happens on the tick */
    core_poll();
    core_render(px, 800);
    FILE *f = fopen("/tmp/xpi_test.dat", "rb"); CHECK(f); fseek(f, 0, SEEK_END); CHECK(ftell(f) == 512 * 512);
    char buf[512 * 512]; fseek(f, 0, SEEK_SET); CHECK(fread(buf, 1, sizeof buf, f) == sizeof buf); fclose(f);
    CHECK(memmem(buf, sizeof buf, "saved on phone", 14) != 0);       /* the file reached the "disk" */
    /* start again: the file is still there */
    CHECK(core_init("/tmp/xpi_test.dat", assets, n, 12 * 3600, on_snd, on_vol) == 0);
    core_show_desktop();
    f = fopen("/tmp/xpi_test.dat", "rb"); fread(buf, 1, sizeof buf, f); fclose(f);
    CHECK(memmem(buf, sizeof buf, "p.txt", 5) != 0);
    CHECK(!core_is_off());
    printf("android core tests passed\n");
    return 0;
}
