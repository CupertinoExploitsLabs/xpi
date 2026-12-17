/* XPi user interface: XP-style desktop with a RAM file system, Explorer, Notepad,
 * Command Prompt and a few small apps. Pure drawing + input logic, no hardware access,
 * so the same file runs on x86, on the Raspberry Pi and on a host (screenshot harness). */
#include <stdint.h>
#include "ui.h"
#include "cursors.h"
#include "font.h"
#include "assets.h"

typedef uint32_t u32;
typedef uint8_t u8;
void *memcpy(void *, const void *, unsigned long);
void *memmove(void *, const void *, unsigned long);

static u32 *FB;                    /* drawing target: the back buffer BB */
static int W, H, PX;               /* PX = back-buffer pitch in pixels (= W) */
static u32 *SCR;                   /* the real screen */
static int SPX;                    /* its pitch in pixels */
static const u32 *AS;
static sysinfo_t SI;
static int resizable(int app);
static void draw_window(int i);
static int bad;                    /* screen size does not match the assets: do nothing */
static u32 BB[ASSET_SCREEN_W * ASSET_SCREEN_H];

typedef struct { int x0, y0, x1, y1; } Box;      /* [x0,x1) x [y0,y1) */
static Box CL;                                    /* clip box: all drawing is limited to it */
static int box_empty(Box b) { return b.x1 <= b.x0 || b.y1 <= b.y0; }
static Box box_isect(Box a, Box b) {
    Box r = {a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1};
    if (r.x1 < r.x0) r.x1 = r.x0;
    if (r.y1 < r.y0) r.y1 = r.y0;
    return r;
}
static Box box_union(Box a, Box b) {
    if (box_empty(a)) return b;
    if (box_empty(b)) return a;
    return (Box){a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1};
}
static Box box_shift(Box a, int dx, int dy) { return (Box){a.x0 + dx, a.y0 + dy, a.x1 + dx, a.y1 + dy}; }
/* a minus b, as up to 4 boxes */
static int box_sub(Box a, Box b, Box *out) {
    if (box_empty(a)) return 0;
    Box i = box_isect(a, b);
    if (box_empty(i)) { out[0] = a; return 1; }
    int n = 0;
    if (i.y0 > a.y0) out[n++] = (Box){a.x0, a.y0, a.x1, i.y0};
    if (a.y1 > i.y1) out[n++] = (Box){a.x0, i.y1, a.x1, a.y1};
    if (i.x0 > a.x0) out[n++] = (Box){a.x0, i.y0, i.x0, i.y1};
    if (a.x1 > i.x1) out[n++] = (Box){i.x1, i.y0, a.x1, i.y1};
    return n;
}

#define RGB(r, g, b) (0xFF000000u | ((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))
#define TB_H 32
#define TB_Y (H - TB_H)
#define TITLE_H 29
#define BORDER 4
#define START_W 97
#define TRAY_W 92

/* ------------------------------------------------------------------ strings */
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int sicmp(const char *a, const char *b) {
    while (*a && lc((u8)*a) == lc((u8)*b)) { a++; b++; }
    return lc((u8)*a) - lc((u8)*b);
}
static void scopy(char *d, const char *s, int max) {
    int i = 0;
    for (; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void mzero(void *p, int n) { u8 *q = p; while (n-- > 0) *q++ = 0; }
static char *puts_(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *putu(char *p, unsigned v) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *p++ = t[--n];
    return p;
}
static char *padu(char *p, unsigned v, int w) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int k = n; k < w; k++) *p++ = ' ';
    while (n) *p++ = t[--n];
    return p;
}
static char *put2(char *p, int v) { *p++ = (char)('0' + v / 10 % 10); *p++ = (char)('0' + v % 10); return p; }

/* ------------------------------------------------------------------ drawing */
/* Everything is drawn into the back buffer BB, limited to the clip box CL. present()/flush()
 * then copy only the changed box to the real screen: no flicker, and small updates stay cheap. */
static inline void put(int x, int y, u32 c) {
    if (x >= CL.x0 && x < CL.x1 && y >= CL.y0 && y < CL.y1) FB[y * PX + x] = c;
}
static void fill(int x, int y, int w, int h, u32 c) {
    int x1 = x + w, y1 = y + h;
    if (x < CL.x0) x = CL.x0;
    if (y < CL.y0) y = CL.y0;
    if (x1 > CL.x1) x1 = CL.x1;
    if (y1 > CL.y1) y1 = CL.y1;
    for (int j = y; j < y1; j++) {
        u32 *p = FB + j * PX;
        for (int i = x; i < x1; i++) p[i] = c;
    }
}
static u32 mix(u32 a, u32 b, int t, int m) {
    if (m <= 0) return a;
    int r = (((a >> 16) & 255) * (m - t) + ((b >> 16) & 255) * t) / m;
    int g = (((a >> 8) & 255) * (m - t) + ((b >> 8) & 255) * t) / m;
    int bl = ((a & 255) * (m - t) + (b & 255) * t) / m;
    return RGB(r, g, bl);
}
static void gradv(int x, int y, int w, int h, u32 top, u32 bot) {
    for (int j = 0; j < h; j++) {
        if (y + j < CL.y0 || y + j >= CL.y1) continue;
        fill(x, y + j, w, 1, mix(top, bot, j, h > 1 ? h - 1 : 1));
    }
}
static void frame(int x, int y, int w, int h, u32 c) {
    fill(x, y, w, 1, c);
    fill(x, y + h - 1, w, 1, c);
    fill(x, y, 1, h, c);
    fill(x + w - 1, y, 1, h, c);
}
static void blit(int x, int y, int w, int h, const u32 *src) {
    int i0 = CL.x0 > x ? CL.x0 - x : 0, i1 = CL.x1 < x + w ? CL.x1 - x : w;
    int j0 = CL.y0 > y ? CL.y0 - y : 0, j1 = CL.y1 < y + h ? CL.y1 - y : h;
    for (int j = j0; j < j1; j++) {
        u32 *row = FB + (y + j) * PX + x;
        for (int i = i0; i < i1; i++) {
            u32 s = src[j * w + i];
            u32 a = s >> 24;
            if (!a) continue;
            if (a == 255) { row[i] = s | 0xFF000000u; continue; }
            u32 dv = row[i];
            u32 r = (((s >> 16) & 255) * a + ((dv >> 16) & 255) * (255 - a)) / 255;
            u32 g = (((s >> 8) & 255) * a + ((dv >> 8) & 255) * (255 - a)) / 255;
            u32 b = ((s & 255) * a + (dv & 255) * (255 - a)) / 255;
            row[i] = RGB(r, g, b);
        }
    }
}
static void glyph(int x, int y, int ch, u32 c, int bold) {
    if (ch < 32 || ch > 126) ch = '?';
    const u8 *g = bold ? font_bold[ch - 32] : font_regular[ch - 32];
    if (x >= CL.x0 && x + 8 <= CL.x1 && y >= CL.y0 && y + 16 <= CL.y1) {     /* fast path: fully inside */
        for (int j = 0; j < 16; j++) {
            u8 row = g[j];
            if (!row) continue;
            u32 *d = FB + (y + j) * PX + x;
            for (int i = 0; i < 8; i++) if (row & (0x80 >> i)) d[i] = c;
        }
        return;
    }
    for (int j = 0; j < 16; j++) {
        u8 row = g[j];
        if (!row) continue;
        for (int i = 0; i < 8; i++)
            if (row & (0x80 >> i)) put(x + i, y + j, c);
    }
}
static int text(int x, int y, const char *s, u32 c, int bold) {
    for (; *s; s++, x += 8) glyph(x, y, *s, c, bold);
    return x;
}
static void text_clip(int x, int y, const char *s, int maxw, u32 c, int bold) {
    int n = maxw / 8;
    for (int i = 0; s[i] && i < n; i++) glyph(x + i * 8, y, s[i], c, bold);
}
static void text_sh(int x, int y, const char *s, u32 c, u32 sh, int bold) {
    text(x + 1, y + 1, s, sh, bold);
    text(x, y, s, c, bold);
}
static void xp_button(int x, int y, int w, int h, const char *label, int disabled) {
    gradv(x, y, w, h, RGB(255, 255, 255), RGB(0xD6, 0xD0, 0xC5));
    frame(x, y, w, h, disabled ? RGB(0x9A, 0x98, 0x90) : RGB(0x00, 0x3C, 0x74));
    int tw = slen(label) * 8;
    text(x + (w - tw) / 2, y + (h - 16) / 2, label, disabled ? RGB(0x88, 0x88, 0x88) : RGB(0, 0, 0), 0);
}

typedef struct { int x, y, w, h; } R;
static int in_r(R r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
static int in_rect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* ------------------------------------------------------------------- icons */
enum { IC_COMPUTER, IC_RECYCLE, IC_FOLDER, IC_NOTEPAD, IC_HELP, IC_USER, IC_POWER,
       IC_CONTROL, IC_APP, IC_KEY, IC_CLOCK, IC_DISPLAY, IC_TERM, IC_CALC, IC_PAINT, IC_MINES, IC_SOUND };
static void icon32(int x, int y, int id) { blit(x, y, 32, 32, AS + A_ICON32_COMPUTER + id * 1024); }
static void icon16(int x, int y, int id) { blit(x, y, 16, 16, AS + A_ICON16_COMPUTER + id * 256); }

/* ------------------------------------------------------- RAM file system (C:) */
#define FS_N 96            /* nodes (files + folders) */
#define FS_FILES 48        /* files that can have data */
#define FSZ 4096           /* max bytes per file */
#define NMAX 24            /* name buffer, so names are up to 23 chars */
typedef struct { char name[NMAX]; short parent, size, slot; char dir, used; } Node;
static Node fs[FS_N];
static char fdata[FS_FILES][FSZ];
static char slot_used[FS_FILES];
static int docs_dir;

static int fs_find(int parent, const char *name) {
    for (int i = 0; i < FS_N; i++)
        if (fs[i].used && fs[i].parent == parent && !sicmp(fs[i].name, name)) return i;
    return -1;
}
static int fs_depth(int d) { int n = 0; while (d > 0) { n++; d = fs[d].parent; } return n; }
static int name_ok(const char *n) {
    int l = slen(n);
    if (l == 0 || l >= NMAX || n[0] == ' ') return 0;
    if (!sicmp(n, ".") || !sicmp(n, "..")) return 0;
    for (int i = 0; i < l; i++) {
        char c = n[i];
        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c < 32 || c > 126) return 0;
    }
    return 1;
}
static int fs_new(int parent, const char *name, int dir) {
    if (!name_ok(name) || parent < 0 || !fs[parent].used || !fs[parent].dir) return -1;
    if (fs_find(parent, name) >= 0) return -1;
    if (dir && fs_depth(parent) >= 6) return -1;
    int i = 1;
    while (i < FS_N && fs[i].used) i++;
    if (i == FS_N) return -1;
    int slot = -1;
    if (!dir) {
        for (int k = 0; k < FS_FILES; k++) if (!slot_used[k]) { slot = k; break; }
        if (slot < 0) return -1;
        slot_used[slot] = 1;
    }
    Node *n = &fs[i];
    n->used = 1; n->dir = (char)dir; n->parent = (short)parent; n->size = 0; n->slot = (short)slot;
    scopy(n->name, name, NMAX);
    return i;
}
static void fs_remove(int i) {
    if (i <= 0 || !fs[i].used) return;
    if (fs[i].dir) {
        for (int k = 1; k < FS_N; k++) if (fs[k].used && fs[k].parent == i) fs_remove(k);
    } else if (fs[i].slot >= 0) {
        slot_used[fs[i].slot] = 0;
    }
    fs[i].used = 0;
}
static void fs_write(int f, const char *d, int len, int append) {
    char *dst = fdata[fs[f].slot];
    int start = append ? fs[f].size : 0;
    if (len > FSZ - start) len = FSZ - start;
    for (int i = 0; i < len; i++) dst[start + i] = d[i];
    fs[f].size = (short)(start + len);
}
static void fs_path(int i, char *out) {
    int chain[16], n = 0;
    while (i > 0 && n < 16) { chain[n++] = i; i = fs[i].parent; }
    char *p = out;
    *p++ = 'C'; *p++ = ':'; *p++ = '\\';
    for (int k = n - 1; k >= 0; k--) {
        p = puts_(p, fs[chain[k]].name);
        if (k > 0) *p++ = '\\';
    }
    *p = 0;
}
/* resolve "a\b", "..\x", "C:\x", "\x" relative to cwd; -1 if it does not exist */
static int fs_resolve(int cwd, const char *path) {
    int cur = cwd;
    const char *p = path;
    if ((p[0] == 'C' || p[0] == 'c') && p[1] == ':') { p += 2; cur = 0; }
    if (*p == '\\' || *p == '/') { cur = 0; p++; }
    char comp[NMAX];
    while (*p) {
        int n = 0;
        while (*p && *p != '\\' && *p != '/') {
            if (n >= NMAX - 1) return -1;
            comp[n++] = *p++;
        }
        comp[n] = 0;
        while (*p == '\\' || *p == '/') p++;
        if (!n || !sicmp(comp, ".")) continue;
        if (!sicmp(comp, "..")) { if (cur > 0) cur = fs[cur].parent; continue; }
        if (!fs[cur].dir) return -1;
        int c = fs_find(cur, comp);
        if (c < 0) return -1;
        cur = c;
    }
    return cur;
}
/* split "dir\leaf" into the (existing) parent folder and the leaf name */
static int split_path(int cwd, const char *path, int *parent, char *leaf) {
    int n = slen(path), cut = -1;
    for (int i = 0; i < n; i++) if (path[i] == '\\' || path[i] == '/') cut = i;
    const char *l = path + cut + 1;
    int drive = (n >= 2 && path[1] == ':');
    if (drive && cut < 0) l = path + 2;
    if (slen(l) >= NMAX) return 0;
    scopy(leaf, l, NMAX);
    if (cut < 0) *parent = drive ? 0 : cwd;
    else if (cut == 0) *parent = 0;
    else {
        char dir[256];
        if (cut > 255) return 0;
        for (int i = 0; i < cut; i++) dir[i] = path[i];
        dir[cut] = 0;
        *parent = fs_resolve(cwd, dir);
    }
    return *parent >= 0 && fs[*parent].dir;
}
static int fs_less(int a, int b) {
    if (fs[a].dir != fs[b].dir) return fs[a].dir;
    return sicmp(fs[a].name, fs[b].name) < 0;
}
static int fs_list(int dir, int *out, int max) {
    int n = 0;
    for (int k = 1; k < FS_N && n < max; k++) if (fs[k].used && fs[k].parent == dir) out[n++] = k;
    for (int i = 1; i < n; i++) {
        int v = out[i], j = i - 1;
        while (j >= 0 && fs_less(v, out[j])) { out[j + 1] = out[j]; j--; }
        out[j + 1] = v;
    }
    return n;
}
static int mkfile(int dir, const char *name, const char *content) {
    int f = fs_new(dir, name, 0);
    if (f >= 0) fs_write(f, content, slen(content), 0);
    return f;
}
static void fs_init(void) {
    mzero(fs, sizeof fs);
    mzero(slot_used, sizeof slot_used);
    fs[0].used = 1; fs[0].dir = 1; fs[0].parent = -1; fs[0].slot = -1;
    scopy(fs[0].name, "C:", NMAX);
    docs_dir = fs_new(0, "My Documents", 1);
    int win = fs_new(0, "Windows", 1);
    fs_new(0, "Program Files", 1);
    mkfile(0, "readme.txt", "XPi 1.0 - a tiny operating system written from scratch.\n");
    mkfile(win, "system.ini", "[boot]\nshell=explorer\n");
    mkfile(docs_dir, "Welcome.txt",
           "Welcome to XPi!\n\nOpen files from Explorer, edit them in Notepad\n"
           "(Save and Save As are at the top), or open the\nCommand Prompt and type: help\n");
    mkfile(docs_dir, "Notes.txt", "Files are saved to the virtual disk,\nso they are still here after a restart.\n(About XPi shows the disk status.)\n");
}

/* ---------------------------------------------------------------- settings */
/* One 32-bit word, saved in the disk header: bits 0-3 wallpaper, bit 4 sounds off, bits 5-7 volume (0 = loudest).
 * All-zero is the default, so disks saved before the settings existed stay valid. */
#define NWALL 6
static u32 cfg;
#define CFG_WALL() ((int)(cfg & 15))
#define CFG_MUTE() ((int)((cfg >> 4) & 1))
#define CFG_VOL() ((int)((cfg >> 5) & 7))
#define CFG_K2 2246822519u
static void snd(int id) { if (!CFG_MUTE()) xp_sound(id); }
static const u32 wall_col[NWALL] = {0, 0, RGB(0x00, 0x4E, 0x98), RGB(0x3A, 0x7D, 0x2C), RGB(0x00, 0x80, 0x80), RGB(0, 0, 0)};
static const char *wall_name[NWALL] = {"Bliss", "Windows XP Professional", "Blue", "Green", "Teal", "Black"};
static u32 wall_px(int wl, int x, int y) {             /* one pixel of wallpaper number wl */
    if (wl < 2) return AS[(wl ? A_WALL1 : A_WALL) + y * W + x];
    return wall_col[wl];
}

/* ------------------------------------------------------- saving to the disk */
/* The platform (x86/kernel.c) gives us raw 512-byte sector access to a reserved area of the disk image.
 * Layout: sector 0 = header, sectors 1..7 = node table + slot map, then 8 sectors per file slot.
 * Every second (and at Log Off / Turn Off) fs_sync() compares checksums with what is on disk and writes
 * only what changed; the header is written last, so a half-finished save leaves the old data valid. */
int xp_disk_read(uint32_t lba, void *buf, int sectors);          /* 0 = ok */
int xp_disk_write(uint32_t lba, const void *buf, int sectors);   /* 0 = ok */
#define DK_MAGIC 0x53465058u                 /* 'XPFS' */
#define DK_META_SECT 7
#define DK_SLOT_SECT (FSZ / 512)
static int dk_base = -1;                     /* first sector of the save area, -1 = no disk */
static int dk_state;                         /* 0 none, 1 saving works, 2 error */
static int meta_valid;
static u32 meta_hash, slot_hash[FS_FILES];
static u32 hash_bytes(const void *p, int n) {
    const u8 *q = p; u32 h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ q[i]) * 16777619u;
    return h;
}
static void meta_pack(u8 *m) {
    mzero(m, DK_META_SECT * 512);
    memcpy(m, fs, sizeof fs);
    memcpy(m + sizeof fs, slot_used, sizeof slot_used);
}
static void fs_sync(void) {
    if (dk_base < 0) return;
    static u8 meta[DK_META_SECT * 512];
    static u8 hdr[512];
    meta_pack(meta);
    u32 mh = hash_bytes(meta, sizeof meta) ^ ((u32)docs_dir * 2654435761u) ^ (cfg * CFG_K2);
    int err = 0;
    for (int k = 0; k < FS_FILES; k++) {
        if (!slot_used[k]) continue;
        u32 h = hash_bytes(fdata[k], FSZ);
        if (h == slot_hash[k]) continue;
        if (xp_disk_write((uint32_t)(dk_base + 1 + DK_META_SECT + k * DK_SLOT_SECT), fdata[k], DK_SLOT_SECT)) err = 1;
        else slot_hash[k] = h;
    }
    if (!err && (!meta_valid || mh != meta_hash)) {
        mzero(hdr, sizeof hdr);
        uint32_t *hw = (uint32_t *)hdr;
        hw[0] = DK_MAGIC; hw[1] = 1; hw[2] = (uint32_t)docs_dir; hw[3] = mh; hw[4] = cfg;
        if (xp_disk_write((uint32_t)(dk_base + 1), meta, DK_META_SECT) || xp_disk_write((uint32_t)dk_base, hdr, 1)) err = 1;
        else { meta_hash = mh; meta_valid = 1; }
    }
    dk_state = err ? 2 : 1;
}
static int fs_valid(void) {                  /* is the node table we just read sane? */
    if (!fs[0].used || !fs[0].dir) return 0;
    for (int i = 0; i < FS_N; i++) {
        if (!fs[i].used) continue;
        if (fs[i].name[NMAX - 1] != 0) return 0;
        if (i > 0 && (fs[i].parent < 0 || fs[i].parent >= FS_N || !fs[fs[i].parent].used || !fs[fs[i].parent].dir)) return 0;
        if (!fs[i].dir) {
            if (fs[i].slot < 0 || fs[i].slot >= FS_FILES || !slot_used[fs[i].slot]) return 0;
            if (fs[i].size < 0 || fs[i].size > FSZ) return 0;
        }
    }
    return docs_dir > 0 && docs_dir < FS_N && fs[docs_dir].used && fs[docs_dir].dir;
}
void ui_mount(int lba) {
    if (bad) return;
    dk_base = -1; dk_state = 0; meta_valid = 0;
    for (int k = 0; k < FS_FILES; k++) slot_hash[k] = 0;
    if (lba < 0) return;
    static u8 hdr[512], meta[DK_META_SECT * 512];
    if (xp_disk_read((uint32_t)lba, hdr, 1)) { dk_state = 2; return; }
    dk_base = lba;
    uint32_t *hw = (uint32_t *)hdr;
    if (hw[0] != DK_MAGIC || hw[1] != 1) { dk_state = 1; return; }          /* blank disk: the defaults get written */
    if (xp_disk_read((uint32_t)(lba + 1), meta, DK_META_SECT)) { dk_state = 2; return; }
    if ((hash_bytes(meta, sizeof meta) ^ (hw[2] * 2654435761u) ^ (hw[4] * CFG_K2)) != hw[3]) { dk_state = 1; return; }
    static Node nfs[FS_N]; static char nslot[FS_FILES];
    memcpy(nfs, meta, sizeof nfs); memcpy(nslot, meta + sizeof nfs, sizeof nslot);
    Node ofs[FS_N]; char oslot[FS_FILES]; int odocs = docs_dir;
    memcpy(ofs, fs, sizeof fs); memcpy(oslot, slot_used, sizeof oslot);
    memcpy(fs, nfs, sizeof fs); memcpy(slot_used, nslot, sizeof nslot); docs_dir = (int)hw[2];
    if (!fs_valid()) { memcpy(fs, ofs, sizeof fs); memcpy(slot_used, oslot, sizeof oslot); docs_dir = odocs; dk_state = 1; return; }
    for (int k = 0; k < FS_FILES; k++) {
        if (!slot_used[k]) continue;
        if (xp_disk_read((uint32_t)(lba + 1 + DK_META_SECT + k * DK_SLOT_SECT), fdata[k], DK_SLOT_SECT)) {
            memcpy(fs, ofs, sizeof fs); memcpy(slot_used, oslot, sizeof oslot); docs_dir = odocs; dk_state = 2; dk_base = -1; return;
        }
        slot_hash[k] = hash_bytes(fdata[k], FSZ);
    }
    cfg = hw[4];
    if ((cfg & 15) >= NWALL || (cfg >> 8)) cfg = 0;                       /* not something we wrote */
    meta_hash = hash_bytes(meta, sizeof meta) ^ ((u32)docs_dir * 2654435761u) ^ (cfg * CFG_K2);
    meta_valid = 1; dk_state = 1;
    xp_sound_volume(CFG_VOL());
}

/* ------------------------------------------------------------------- state */
enum { APP_NOTEPAD, APP_ABOUT, APP_CLOCK, APP_HELP, APP_MSG, APP_EXPLORER, APP_TERM, APP_PROMPT, APP_CALC, APP_PAINT, APP_MINES, APP_CPANEL, APP_DISPLAY, APP_SOUND };
typedef struct { int used, app, x, y, w, h, min, max, sx, sy, sw, sh, st; } Win;
#define MAXW 10
static Win wins[MAXW];
static int zord[MAXW], nz;
static int menu_open, hover = -1, is_off, ptr_keys = 1;
static int pcx, pcy, cur_vis, lbtn;
static int logged_out, lo_hover;
static int cur_kind, cur_dk, cur_dx, cur_dy;
static u32 under[21 * 21];
static const char *msgtext = "";
static uint32_t uptime;

typedef struct { int used, file, len, dirty, sb, cur, want, follow; char buf[FSZ]; } NpState;
typedef struct { int used, dir, sel, scroll; } ExState;
#define TCOLS 80
#define TWRAP 78
#define TROWS 64
typedef struct {
    int used, cwd, cur, col, nl, pcol, ll, nh, hp, want_close, sb;
    char scr[TROWS][TCOLS];
    char line[96];
    char hist[6][96];
} TmState;
enum { PK_NEWDIR, PK_NEWFILE, PK_RENAME, PK_SAVEAS };
typedef struct { int used, kind, arg, len; char text[NMAX]; } PrState;
#define NNP 3
#define NEX 3
#define NTM 2
static NpState nps[NNP];
static ExState exs[NEX];
static TmState tms[NTM];
static PrState pr;
static TmState *T;                  /* terminal currently receiving output */

static int drag_win = -1, drag_dx, drag_dy, mv_mode, mv_edge, mv_sx, mv_sy, mv_dirty;
static Box mv_start, mv_old;
enum { MV_NONE, MV_DRAG, MV_SIZE };
enum { E_L = 1, E_R = 2, E_T = 4, E_B = 8 };
static void open_app(int app);
static void open_notepad(int file);
static void open_explorer(int dir);
static void open_terminal(void);
static void open_prompt(int kind, int arg, const char *def);
static void close_win(int w);
static void draw_all(void);
static void redraw_top(void);

static const char *const cur_arrow[16] = {
    "X          ", "XX         ", "X.X        ", "X..X       ", "X...X      ", "X....X     ",
    "X.....X    ", "X......X   ", "X.......X  ", "X........X ", "X.....XXXXX", "X..X..X    ",
    "X.X X..X   ", "XX  X..X   ", "X    X..X  ", "     XXX   "};
typedef struct { int w, h, hx, hy; const char *const *art; } Cursor;
enum { CUR_ARROW, CUR_EW, CUR_NS, CUR_NWSE, CUR_NESW };
static const Cursor curs[] = {
    {11, 16, 0, 0, cur_arrow},
    {CUR_EW_W, CUR_EW_H, CUR_EW_HX, CUR_EW_HY, cur_ew},
    {CUR_NS_W, CUR_NS_H, CUR_NS_HX, CUR_NS_HY, cur_ns},
    {CUR_NWSE_W, CUR_NWSE_H, CUR_NWSE_HX, CUR_NWSE_HY, cur_nwse},
    {CUR_NESW_W, CUR_NESW_H, CUR_NESW_HX, CUR_NESW_HY, cur_nesw}};

static void cursor_hide(void) {
    if (!cur_vis) return;
    const Cursor *c = &curs[cur_dk];
    for (int j = 0; j < c->h; j++)
        for (int i = 0; i < c->w; i++) {
            int xx = cur_dx + i, yy = cur_dy + j;
            if ((unsigned)xx < (unsigned)W && (unsigned)yy < (unsigned)H) SCR[yy * SPX + xx] = under[j * 21 + i];
        }
    cur_vis = 0;
}
static void cursor_show(void) {
    if (cur_vis) return;
    const Cursor *c = &curs[cur_kind];
    cur_dk = cur_kind; cur_dx = pcx - c->hx; cur_dy = pcy - c->hy;
    for (int j = 0; j < c->h; j++)
        for (int i = 0; i < c->w; i++) {
            int xx = cur_dx + i, yy = cur_dy + j;
            if ((unsigned)xx >= (unsigned)W || (unsigned)yy >= (unsigned)H) continue;
            under[j * 21 + i] = SCR[yy * SPX + xx];
            char ch = c->art[j][i];
            if (ch == 'X') SCR[yy * SPX + xx] = RGB(0, 0, 0);
            else if (ch == '.') SCR[yy * SPX + xx] = RGB(255, 255, 255);
        }
    cur_vis = 1;
}
/* copy a box of the back buffer to the screen (the pointer must be hidden around this) */
static void present(Box b) {
    b = box_isect(b, (Box){0, 0, W, H});
    if (box_empty(b)) return;
    for (int j = b.y0; j < b.y1; j++)
        memcpy(SCR + j * SPX + b.x0, FB + j * PX + b.x0, (unsigned long)(b.x1 - b.x0) * 4);
}
static void flush(Box b) { cursor_hide(); present(b); cursor_show(); }

/* ------------------------------------------------------------ small helpers */
static void fmt_time(char *out, int tod, int secs) {
    int h = tod / 3600 % 24, m = tod / 60 % 60, s = tod % 60;
    int h12 = h % 12 ? h % 12 : 12;
    char *p = out;
    p = putu(p, (unsigned)h12); *p++ = ':'; p = put2(p, m);
    if (secs) { *p++ = ':'; p = put2(p, s); }
    p = puts_(p, h >= 12 ? " PM" : " AM");
    *p = 0;
}
static int tod_now(void) { return SI.tod_secs + (int)uptime; }

static const int sinq[16] = {0, 105, 208, 309, 407, 500, 588, 669, 743, 809, 866, 914, 951, 978, 995, 1000};
static int s60(int a) {
    a = ((a % 60) + 60) % 60;
    if (a <= 15) return sinq[a];
    if (a <= 30) return sinq[30 - a];
    if (a <= 45) return -sinq[a - 30];
    return -sinq[60 - a];
}
static int c60(int a) { return s60(a + 15); }
static void line(int x0, int y0, int x1, int y1, u32 c, int thick) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        put(x0, y0, c);
        if (thick) { put(x0 + 1, y0, c); put(x0, y0 + 1, c); }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* -------------------------------------------------------------- start menu */
enum { ACT_NOTEPAD, ACT_CLOCK, ACT_ABOUT, ACT_HELP, ACT_MYDOCS, ACT_MYCOMP, ACT_CONTROL,
       ACT_RECYCLE, ACT_LOGOFF, ACT_OFF, ACT_EXPLORER, ACT_TERM, ACT_CALC, ACT_PAINT, ACT_MINES };
typedef struct { int x, y, w, h, act, icon, big; const char *label, *sub; } MItem;
static MItem mitems[16];
static int nmi, MX, MY, MW = 320, MH = 372;

static void mi_add(int x, int y, int w, int h, int act, int icon, int big, const char *l, const char *s) {
    MItem *m = &mitems[nmi++];
    m->x = x; m->y = y; m->w = w; m->h = h; m->act = act; m->icon = icon;
    m->big = big; m->label = l; m->sub = s;
}
static void menu_layout(void) {
    nmi = 0;
    MX = 0; MY = TB_Y - MH;
    int by = MY + 50;
    mi_add(MX + 4, by + 4, 154, 52, ACT_EXPLORER, IC_FOLDER, 1, "Explorer", "Browse files");
    mi_add(MX + 4, by + 58, 154, 52, ACT_TERM, IC_TERM, 1, "Terminal", "Command line");
    mi_add(MX + 4, by + 112, 154, 52, ACT_NOTEPAD, IC_NOTEPAD, 1, "Notepad", "Edit text");
    mi_add(MX + 4, by + 172, 154, 34, ACT_CALC, IC_CALC, 0, "Calculator", 0);
    mi_add(MX + 4, by + 208, 154, 34, ACT_PAINT, IC_PAINT, 0, "Paint", 0);
    mi_add(MX + 4, by + 244, 154, 34, ACT_MINES, IC_MINES, 0, "Minesweeper", 0);
    mi_add(MX + 162, by + 6, 154, 34, ACT_MYDOCS, IC_FOLDER, 0, "My Documents", 0);
    mi_add(MX + 162, by + 42, 154, 34, ACT_MYCOMP, IC_COMPUTER, 0, "My Computer", 0);
    mi_add(MX + 162, by + 78, 154, 34, ACT_CONTROL, IC_CONTROL, 0, "Control Panel", 0);
    mi_add(MX + 162, by + 114, 154, 34, ACT_RECYCLE, IC_RECYCLE, 0, "Recycle Bin", 0);
    mi_add(MX + 162, by + 150, 154, 34, ACT_CLOCK, IC_CLOCK, 0, "Clock", 0);
    mi_add(MX + 162, by + 186, 154, 34, ACT_HELP, IC_HELP, 0, "Help", 0);
    mi_add(MX + 162, by + 222, 154, 34, ACT_ABOUT, IC_DISPLAY, 0, "About XPi", 0);
    mi_add(MX + 90, MY + MH - 32, 96, 30, ACT_LOGOFF, IC_KEY, 0, "Log Off", 0);
    mi_add(MX + 188, MY + MH - 32, 128, 30, ACT_OFF, IC_POWER, 0, "Turn Off", 0);
}
static int menu_hit(int x, int y) {
    for (int i = 0; i < nmi; i++)
        if (in_rect(x, y, mitems[i].x, mitems[i].y, mitems[i].w, mitems[i].h)) return i;
    return -1;
}
static void draw_menu(void) {
    menu_layout();
    fill(MX, MY, MW, MH, RGB(255, 255, 255));
    fill(MX + 160, MY + 50, MW - 160, MH - 50 - 34, RGB(211, 229, 250));
    gradv(MX, MY, MW, 48, RGB(0x1B, 0x5E, 0xD8), RGB(0x4B, 0x8F, 0xF2));
    fill(MX, MY + 48, MW, 2, RGB(0xF3, 0xA1, 0x45));
    gradv(MX, MY + MH - 34, MW, 34, RGB(0x2D, 0x6B, 0xDC), RGB(0x1B, 0x4E, 0xC2));
    frame(MX, MY, MW, MH, RGB(0x0A, 0x3A, 0xB0));
    fill(MX + 6, MY + 5, 40, 38, RGB(255, 255, 255));
    icon32(MX + 10, MY + 8, IC_USER);
    text_sh(MX + 56, MY + 16, "User", RGB(255, 255, 255), RGB(0x0A, 0x2A, 0x70), 1);
    for (int i = 0; i < nmi; i++) {
        MItem *m = &mitems[i];
        int hv = (i == hover);
        int footer = m->act == ACT_LOGOFF || m->act == ACT_OFF;
        u32 fg = footer ? RGB(255, 255, 255) : RGB(0, 0, 0);
        if (hv) { fill(m->x, m->y, m->w, m->h, RGB(0x31, 0x6A, 0xC5)); fg = RGB(255, 255, 255); }
        else if (!m->big && !footer) fg = RGB(0x00, 0x2A, 0x80);
        if (m->big) {
            icon32(m->x + 8, m->y + 10, m->icon);
            text(m->x + 48, m->y + 8, m->label, fg, 1);
            text(m->x + 48, m->y + 27, m->sub, hv ? RGB(220, 230, 255) : RGB(0x70, 0x70, 0x70), 0);
        } else if (footer) {
            icon16(m->x + 6, m->y + 7, m->icon);
            text(m->x + 28, m->y + 7, m->label, fg, 0);
        } else {
            icon16(m->x + 8, m->y + 9, m->icon);
            text(m->x + 32, m->y + 9, m->label, fg, 1);
        }
    }
}

/* ------------------------------------------------------------ window basics */
static void client(const Win *w, int *x, int *y, int *cw, int *ch) {
    *x = w->x + BORDER; *y = w->y + TITLE_H; *cw = w->w - 2 * BORDER; *ch = w->h - TITLE_H - BORDER;
}
static int active_win(void) {
    for (int i = nz - 1; i >= 0; i--)
        if (!wins[zord[i]].min) return zord[i];
    return -1;
}
static void raise_win(int w) {
    int k = 0;
    while (k < nz && zord[k] != w) k++;
    if (k == nz) return;
    for (; k < nz - 1; k++) zord[k] = zord[k + 1];
    zord[nz - 1] = w;
}
static const char *pk_title(int k) {
    switch (k) {
    case PK_NEWDIR: return "New Folder";
    case PK_NEWFILE: return "New File";
    case PK_RENAME: return "Rename";
    default: return "Save As";
    }
}
static const char *win_title(const Win *w, char *buf) {
    char *p = buf;
    switch (w->app) {
    case APP_NOTEPAD: {
        NpState *n = &nps[w->st];
        if (n->dirty) *p++ = '*';
        p = puts_(p, n->file >= 0 && fs[n->file].used ? fs[n->file].name : "Untitled");
        p = puts_(p, " - Notepad");
        *p = 0;
        return buf;
    }
    case APP_EXPLORER: scopy(buf, exs[w->st].dir == 0 ? "C:\\" : fs[exs[w->st].dir].name, 64); return buf;
    case APP_TERM: return "Command Prompt";
    case APP_PROMPT: return pk_title(pr.kind);
    case APP_ABOUT: return "About XPi";
    case APP_CLOCK: return "Clock";
    case APP_HELP: return "Help and Support";
    case APP_MSG: return "XPi";
    case APP_CALC: return "Calculator";
    case APP_PAINT: return "Paint";
    case APP_MINES: return "Minesweeper";
    case APP_CPANEL: return "Control Panel";
    case APP_DISPLAY: return "Display Properties";
    case APP_SOUND: return "Sounds and Audio Devices";
    }
    return "XPi";
}
static int win_icon(int app) {
    switch (app) {
    case APP_NOTEPAD: return IC_NOTEPAD;
    case APP_ABOUT: return IC_COMPUTER;
    case APP_CLOCK: return IC_CLOCK;
    case APP_HELP: return IC_HELP;
    case APP_EXPLORER: return IC_FOLDER;
    case APP_TERM: return IC_TERM;
    case APP_CALC: return IC_CALC;
    case APP_PAINT: return IC_PAINT;
    case APP_MINES: return IC_MINES;
    case APP_CPANEL: return IC_CONTROL;
    case APP_DISPLAY: return IC_DISPLAY;
    case APP_SOUND: return IC_SOUND;
    default: return IC_APP;
    }
}
static int new_win(int app, int st, int w, int h, int x, int y) {
    for (int i = 0; i < MAXW; i++) {
        if (wins[i].used) continue;
        if (w > W) w = W;
        if (h > TB_Y) h = TB_Y;
        if (x + w > W) x = W - w;
        if (y + h > TB_Y) y = TB_Y - h;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        Win *o = &wins[i];
        o->used = 1; o->app = app; o->st = st; o->x = x; o->y = y; o->w = w; o->h = h; o->min = 0; o->max = 0;
        zord[nz++] = i;
        return i;
    }
    return -1;
}
static int cascade_x(void) { return 70 + 28 * (nz % 6); }
static int cascade_y(void) { return 24 + 26 * (nz % 6); }

static void free_state(const Win *w) {
    switch (w->app) {
    case APP_NOTEPAD: nps[w->st].used = 0; break;
    case APP_EXPLORER: exs[w->st].used = 0; break;
    case APP_TERM: tms[w->st].used = 0; break;
    case APP_PROMPT: pr.used = 0; break;
    }
}
static void close_win(int w) {
    if (drag_win == w) drag_win = -1;
    free_state(&wins[w]);
    wins[w].used = 0;
    int k = 0;
    for (int i = 0; i < nz; i++) if (zord[i] != w) zord[k++] = zord[i];
    nz = k;
}
/* after anything was deleted: make every window forget nodes that no longer exist */
static void fs_fix_refs(void) {
    for (int i = 0; i < NNP; i++) if (nps[i].used && nps[i].file >= 0 && !fs[nps[i].file].used) nps[i].file = -1;
    for (int i = 0; i < NEX; i++) if (exs[i].used) {
        if (!fs[exs[i].dir].used) exs[i].dir = 0;
        if (exs[i].sel >= 0 && !fs[exs[i].sel].used) exs[i].sel = -1;
    }
    for (int i = 0; i < NTM; i++) if (tms[i].used && !fs[tms[i].cwd].used) tms[i].cwd = 0;
}

/* ------------------------------------------------------------------ Notepad */
static const char *np_lbl[3] = {"New", "Save", "Save As"};
static void np_layout(const Win *w, R *b, R *e) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    int x = cx + 4;
    for (int k = 0; k < 3; k++) { int bw = slen(np_lbl[k]) * 8 + 14; b[k] = (R){x, cy + 3, bw, 20}; x += bw + 4; }
    *e = (R){cx + 2, cy + 27, cw - 4, ch - 29};
}
/* Where does the text cursor (before character idx) sit?  Same wrapping rule as the drawing code:
 * a newline ends the row; a row that is full wraps before the next character. */
static void np_pos(const NpState *n, int cols, int idx, int *pr, int *pc) {
    int r = 0, c = 0;
    for (int i = 0; i < idx; i++) {
        if (n->buf[i] == '\n') { r++; c = 0; continue; }
        if (c == cols) { r++; c = 0; }
        c++;
    }
    if (c == cols && (idx >= n->len || n->buf[idx] != '\n')) { r++; c = 0; }
    *pr = r; *pc = c;
}
/* the character index whose cursor position is on row trow, as far right as possible but not past column tcol */
static int np_index_at(const NpState *n, int cols, int trow, int tcol) {
    int r = 0, c = 0, best = n->len, found = 0;
    for (int i = 0; i <= n->len; i++) {
        int pr = r, pc = c;
        if (c == cols && (i >= n->len || n->buf[i] != '\n')) { pr = r + 1; pc = 0; }
        if (pr > trow) break;
        if (pr == trow && pc <= tcol) { best = i; found = 1; }
        if (i == n->len) break;
        if (n->buf[i] == '\n') { r++; c = 0; } else { if (c == cols) { r++; c = 0; } c++; }
    }
    return found ? best : n->len;
}
typedef struct { int cols, rows, top, cr, cc; } NpV;
/* sizes of the text area, the first visible row and the cursor's row/column;
 * adjust = scroll so that the cursor is visible */
static void np_view(NpState *n, R e, int adjust, NpV *v) {
    v->cols = (e.w - 8) / 8; v->rows = (e.h - 4) / 16;
    if (v->cols < 1) v->cols = 1;
    if (v->rows < 1) v->rows = 1;
    int er, ec;
    np_pos(n, v->cols, n->len, &er, &ec);
    int total = er + 1;
    int maxtop = total > v->rows ? total - v->rows : 0;
    if (n->sb > maxtop) n->sb = maxtop;
    if (n->sb < 0) n->sb = 0;
    v->top = maxtop - n->sb;
    np_pos(n, v->cols, n->cur, &v->cr, &v->cc);
    if (adjust) {
        if (v->cr < v->top) v->top = v->cr;
        else if (v->cr >= v->top + v->rows) v->top = v->cr - v->rows + 1;
        n->sb = maxtop - v->top;
    }
}
static void np_insert(NpState *n, char c) {
    n->want = -1; n->follow = 1;
    if (n->len < FSZ) {
        memmove(n->buf + n->cur + 1, n->buf + n->cur, (unsigned long)(n->len - n->cur));
        n->buf[n->cur++] = c; n->len++; n->dirty = 1;
    }
}
static void np_erase(NpState *n, int at) {          /* remove the character at index at */
    n->want = -1; n->follow = 1;
    if (at < 0 || at >= n->len) return;
    memmove(n->buf + at, n->buf + at + 1, (unsigned long)(n->len - at - 1));
    n->len--; n->dirty = 1;
    if (n->cur > at) n->cur--;
}
static void np_reset(NpState *n) { n->len = 0; n->cur = 0; n->file = -1; n->dirty = 0; n->sb = 0; n->want = -1; n->follow = 1; }
static void np_save_to(NpState *n, int f) {
    fs_write(f, n->buf, n->len, 0);
    n->file = f;
    n->dirty = 0;
}
static void np_save(NpState *n, int idx) {
    if (n->file >= 0 && fs[n->file].used) np_save_to(n, n->file);
    else open_prompt(PK_SAVEAS, idx, "Untitled.txt");
}
static void app_notepad(const Win *w, int focus) {
    NpState *n = &nps[w->st];
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    R b[3], e;
    np_layout(w, b, &e);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    for (int k = 0; k < 3; k++) xp_button(b[k].x, b[k].y, b[k].w, b[k].h, np_lbl[k], 0);
    fill(e.x, e.y, e.w, e.h, RGB(255, 255, 255));
    frame(e.x, e.y, e.w, e.h, RGB(0x7F, 0x9D, 0xB9));
    NpV v;
    np_view(n, e, n->follow, &v);
    int row = 0, col = 0;
    for (int i = 0; i < n->len; i++) {
        char c = n->buf[i];
        if (c == '\n') { row++; col = 0; continue; }
        if (col == v.cols) { row++; col = 0; }
        if (row >= v.top && row - v.top < v.rows) glyph(e.x + 4 + col * 8, e.y + 2 + (row - v.top) * 16, c, RGB(0, 0, 0), 0);
        col++;
    }
    if (focus && v.cr >= v.top && v.cr - v.top < v.rows) fill(e.x + 4 + v.cc * 8, e.y + 3 + (v.cr - v.top) * 16, 2, 14, RGB(0, 0, 0));
}
static void np_click(Win *w, int x, int y) {
    NpState *n = &nps[w->st];
    R b[3], e;
    np_layout(w, b, &e);
    if (in_r(b[0], x, y)) np_reset(n);
    else if (in_r(b[1], x, y)) np_save(n, w->st);
    else if (in_r(b[2], x, y)) open_prompt(PK_SAVEAS, w->st, n->file >= 0 && fs[n->file].used ? fs[n->file].name : "Untitled.txt");
    else if (in_r(e, x, y)) {                                    /* click in the text: put the cursor there */
        NpV v;
        np_view(n, e, 0, &v);
        int row = v.top + (y - (e.y + 2)) / 16, col = (x - (e.x + 4) + 4) / 8;
        if (y < e.y + 2 || row < v.top) row = v.top;
        if (col < 0) col = 0;
        n->cur = np_index_at(n, v.cols, row, col);
        n->want = -1; n->follow = 1;
    }
}

/* ----------------------------------------------------------------- Explorer */
typedef struct { R btn[5], addr, list, up, dn, stat; int rows; } ExL;
static const char *ex_lbl[5] = {"Up", "New Folder", "New File", "Rename", "Delete"};
static void ex_layout(const Win *w, ExL *L) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    int x = cx + 4;
    for (int i = 0; i < 5; i++) { int bw = slen(ex_lbl[i]) * 8 + 16; L->btn[i] = (R){x, cy + 4, bw, 22}; x += bw + 4; }
    L->addr = (R){cx + 70, cy + 31, cw - 74, 22};
    L->stat = (R){cx, cy + ch - 20, cw, 20};
    int ly = cy + 58, lh = cy + ch - 22 - ly;
    L->list = (R){cx + 4, ly, cw - 8 - 18, lh};
    L->up = (R){cx + cw - 4 - 16, ly, 16, 16};
    L->dn = (R){cx + cw - 4 - 16, ly + lh - 16, 16, 16};
    L->rows = (lh - 4) / 20;
    if (L->rows < 1) L->rows = 1;
}
static int ex_sel(const ExState *e) {
    return (e->sel > 0 && fs[e->sel].used && fs[e->sel].parent == e->dir) ? e->sel : -1;
}
static void app_explorer(const Win *w) {
    ExState *e = &exs[w->st];
    ExL L;
    ex_layout(w, &L);
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    int sel = ex_sel(e);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    for (int k = 0; k < 5; k++)
        xp_button(L.btn[k].x, L.btn[k].y, L.btn[k].w, L.btn[k].h, ex_lbl[k], (k >= 3 && sel < 0) || (k == 0 && e->dir == 0));
    text(cx + 6, cy + 34, "Address", RGB(0, 0, 0), 0);
    fill(L.addr.x, L.addr.y, L.addr.w, L.addr.h, RGB(255, 255, 255));
    frame(L.addr.x, L.addr.y, L.addr.w, L.addr.h, RGB(0x7F, 0x9D, 0xB9));
    char path[256];
    fs_path(e->dir, path);
    icon16(L.addr.x + 3, L.addr.y + 3, IC_FOLDER);
    text_clip(L.addr.x + 24, L.addr.y + 3, path, L.addr.w - 28, RGB(0, 0, 0), 0);
    fill(L.list.x, L.list.y, L.list.w, L.list.h, RGB(255, 255, 255));
    frame(L.list.x, L.list.y, L.list.w, L.list.h, RGB(0x7F, 0x9D, 0xB9));
    int items[FS_N];
    int n = fs_list(e->dir, items, FS_N);
    if (e->scroll > n - L.rows) e->scroll = n - L.rows;
    if (e->scroll < 0) e->scroll = 0;
    for (int k = 0; k < L.rows && e->scroll + k < n; k++) {
        int nd = items[e->scroll + k];
        int ry = L.list.y + 2 + k * 20;
        u32 fg = RGB(0, 0, 0);
        if (nd == sel) { fill(L.list.x + 1, ry, L.list.w - 2, 20, RGB(0x31, 0x6A, 0xC5)); fg = RGB(255, 255, 255); }
        icon16(L.list.x + 4, ry + 2, fs[nd].dir ? IC_FOLDER : IC_NOTEPAD);
        text_clip(L.list.x + 26, ry + 2, fs[nd].name, L.list.w - 26 - 112, fg, 0);
        char t[24], *p = t;
        if (fs[nd].dir) p = puts_(p, "File Folder");
        else { p = putu(p, (unsigned)fs[nd].size); p = puts_(p, " bytes"); }
        *p = 0;
        text(L.list.x + L.list.w - 106, ry + 2, t, fg, 0);
    }
    xp_button(L.up.x, L.up.y, 16, 16, "^", 0);
    xp_button(L.dn.x, L.dn.y, 16, 16, "v", 0);
    fill(L.stat.x, L.stat.y, L.stat.w, L.stat.h, RGB(0xEC, 0xE9, 0xD8));
    fill(L.stat.x, L.stat.y, L.stat.w, 1, RGB(0xAC, 0xA8, 0x99));
    char sb[64], *p = sb;
    p = putu(p, (unsigned)n); p = puts_(p, " object(s)");
    *p = 0;
    text(L.stat.x + 8, L.stat.y + 2, sb, RGB(0, 0, 0), 0);
    if (sel >= 0) text_clip(L.stat.x + 140, L.stat.y + 2, fs[sel].name, L.stat.w - 148, RGB(0, 0, 0), 0);
}
static void ex_open(Win *w, int node) {
    ExState *e = &exs[w->st];
    if (fs[node].dir) { e->dir = node; e->sel = -1; e->scroll = 0; }
    else open_notepad(node);
}
static void ex_action(Win *w, int k) {
    ExState *e = &exs[w->st];
    int sel = ex_sel(e);
    switch (k) {
    case 0: if (e->dir > 0) { e->dir = fs[e->dir].parent; e->sel = -1; e->scroll = 0; } break;
    case 1: open_prompt(PK_NEWDIR, e->dir, "New Folder"); break;
    case 2: open_prompt(PK_NEWFILE, e->dir, "New File.txt"); break;
    case 3: if (sel >= 0) open_prompt(PK_RENAME, sel, fs[sel].name); break;
    case 4: if (sel >= 0) { fs_remove(sel); fs_fix_refs(); e->sel = -1; } break;
    }
}
static void ex_click(Win *w, int x, int y) {
    ExState *e = &exs[w->st];
    ExL L;
    ex_layout(w, &L);
    for (int k = 0; k < 5; k++) if (in_r(L.btn[k], x, y)) { ex_action(w, k); return; }
    if (in_r(L.up, x, y)) { e->scroll -= 3; return; }
    if (in_r(L.dn, x, y)) { e->scroll += 3; return; }
    if (in_r(L.list, x, y)) {
        int items[FS_N];
        int n = fs_list(e->dir, items, FS_N);
        int row = (y - L.list.y - 2) / 20;
        int idx = (y - L.list.y - 2 < 0) ? -1 : e->scroll + row;
        if (idx >= 0 && idx < n) {
            int nd = items[idx];
            if (nd == ex_sel(e)) ex_open(w, nd);        /* second click on the same item opens it */
            else e->sel = nd;
        } else e->sel = -1;
    }
}
static int ex_key(int wi, int k) {
    Win *w = &wins[wi];
    ExState *e = &exs[w->st];
    int items[FS_N];
    int n = fs_list(e->dir, items, FS_N);
    if (k == KEY_UP || k == KEY_DOWN) {
        int idx = -1, sel = ex_sel(e);
        for (int i = 0; i < n; i++) if (items[i] == sel) idx = i;
        idx += (k == KEY_DOWN) ? 1 : -1;
        if (idx < 0) idx = 0;
        if (idx > n - 1) idx = n - 1;
        e->sel = n ? items[idx] : -1;
        ExL L;
        ex_layout(w, &L);
        if (idx < e->scroll) e->scroll = idx;
        if (idx >= e->scroll + L.rows) e->scroll = idx - L.rows + 1;
        draw_all();
        return 1;
    }
    if (k == KEY_ENTER) { if (ex_sel(e) >= 0) ex_open(w, ex_sel(e)); draw_all(); return 1; }
    if (k == KEY_BKSP) { ex_action(w, 0); draw_all(); return 1; }
    if (k == KEY_DELETE) { ex_action(w, 4); draw_all(); return 1; }
    return 0;
}

/* -------------------------------------------------------- name prompt dialog */
static void prompt_rects(const Win *w, R *box, R *ok, R *cancel) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    *box = (R){cx + 16, cy + 46, cw - 32, 22};
    *ok = (R){cx + cw - 16 - 80 - 8 - 80, cy + ch - 34, 80, 24};
    *cancel = (R){cx + cw - 16 - 80, cy + ch - 34, 80, 24};
}
static void app_prompt(const Win *w) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    R box, ok, cancel;
    prompt_rects(w, &box, &ok, &cancel);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    text(cx + 16, cy + 22, "Name:", RGB(0, 0, 0), 0);
    fill(box.x, box.y, box.w, box.h, RGB(255, 255, 255));
    frame(box.x, box.y, box.w, box.h, RGB(0x7F, 0x9D, 0xB9));
    text_clip(box.x + 4, box.y + 3, pr.text, box.w - 8, RGB(0, 0, 0), 0);
    glyph(box.x + 4 + pr.len * 8, box.y + 3, '_', RGB(0, 0, 0), 0);
    xp_button(ok.x, ok.y, ok.w, ok.h, "OK", 0);
    xp_button(cancel.x, cancel.y, cancel.w, cancel.h, "Cancel", 0);
}
static void prompt_close(void) {
    for (int i = 0; i < MAXW; i++) if (wins[i].used && wins[i].app == APP_PROMPT) { close_win(i); return; }
    pr.used = 0;
}
static void prompt_accept(void) {
    int kind = pr.kind, arg = pr.arg;
    char name[NMAX];
    scopy(name, pr.text, NMAX);
    prompt_close();
    const char *err = 0;
    if (!name_ok(name)) err = "That name is not valid.";
    else switch (kind) {
    case PK_NEWDIR:
        if (!fs[arg].used || fs_new(arg, name, 1) < 0) err = "Cannot create that folder (name exists or no room).";
        break;
    case PK_NEWFILE:
        if (!fs[arg].used || fs_new(arg, name, 0) < 0) err = "Cannot create that file (name exists or no room).";
        break;
    case PK_RENAME:
        if (fs[arg].used) {
            int ex = fs_find(fs[arg].parent, name);
            if (ex >= 0 && ex != arg) err = "A file with that name already exists.";
            else scopy(fs[arg].name, name, NMAX);
        }
        break;
    case PK_SAVEAS:
        if (nps[arg].used) {
            NpState *n = &nps[arg];
            int dir = (n->file >= 0 && fs[n->file].used) ? fs[n->file].parent : docs_dir;
            int f = fs_find(dir, name);
            if (f >= 0 && fs[f].dir) err = "That name belongs to a folder.";
            else {
                if (f < 0) f = fs_new(dir, name, 0);
                if (f < 0) err = "Cannot save the file (no room).";
                else np_save_to(n, f);
            }
        }
        break;
    }
    if (err) { msgtext = err; open_app(APP_MSG); }
}
static void open_prompt(int kind, int arg, const char *def) {
    prompt_close();
    pr.used = 1; pr.kind = kind; pr.arg = arg;
    scopy(pr.text, def, NMAX);
    pr.len = slen(pr.text);
    new_win(APP_PROMPT, 0, 330, 152, (W - 330) / 2, (TB_Y - 152) / 2);
}
static int prompt_key(int k) {
    if (k == KEY_ENTER) { prompt_accept(); draw_all(); return 1; }
    if (k == KEY_BKSP || k == KEY_DELETE) { if (pr.len) pr.text[--pr.len] = 0; redraw_top(); return 1; }
    if (k >= 32 && k < 127) { if (pr.len < NMAX - 1) { pr.text[pr.len++] = (char)k; pr.text[pr.len] = 0; } redraw_top(); return 1; }
    return 0;
}

/* ----------------------------------------------------------- Command Prompt */
static void tnl(void) {
    T->cur = (T->cur + 1) % TROWS;
    mzero(T->scr[T->cur], TCOLS);
    if (T->nl < TROWS) T->nl++;
    T->col = 0;
}
static void tputc(char c) {
    if (c == '\n') { tnl(); return; }
    if (c == '\r') return;
    if (T->col >= TWRAP) tnl();
    T->scr[T->cur][T->col++] = (c >= 32 && c < 127) ? c : '.';
}
static void tp(const char *s) { while (*s) tputc(*s++); }
static void tprompt(void) {
    char p[256], sh[64];
    fs_path(T->cwd, p);
    int l = slen(p);
    const char *s = p;
    if (l > 50) { sh[0] = sh[1] = sh[2] = '.'; scopy(sh + 3, p + l - 47, 61); s = sh; }
    tp(s);
    tputc('>');
    T->pcol = T->col;
    T->ll = 0;
}
static int tmax(void) { int m = TWRAP - T->pcol - 1; return m > 90 ? 90 : m; }
static void t_char(char c) {
    if (T->ll < tmax()) { T->line[T->ll++] = c; tputc(c); }
}
static void t_back(void) {
    if (T->ll > 0 && T->col > 0) { T->ll--; T->col--; T->scr[T->cur][T->col] = 0; }
}
static void t_setline(const char *s) {
    while (T->ll > 0) t_back();
    for (; *s; s++) t_char(*s);
}
static char *unquote(char *a) {
    int l = slen(a);
    if (l >= 1 && a[0] == '"') { a++; l--; if (l > 0 && a[l - 1] == '"') a[l - 1] = 0; }
    return a;
}
static char *tok(char **ps) {
    char *s = *ps, *start;
    while (*s == ' ') s++;
    start = s;
    if (*s == '"') { start = ++s; while (*s && *s != '"') s++; if (*s) *s++ = 0; }
    else { while (*s && *s != ' ') s++; if (*s) *s++ = 0; }
    *ps = s;
    return start;
}
static void t_help(void) {
    tp("Commands:\n"
       " dir [path]     list a folder        cd [path]    change folder\n"
       " md name        make a folder        rd name      remove empty folder\n"
       " del file       delete a file        type file    show a file\n"
       " copy a b       copy a file          ren a b      rename\n"
       " echo text [> file | >> file]        touch file   create empty file\n"
       " notepad [file] edit a file          explorer [path]  open Explorer\n"
       " cls  ver  time  uptime  mem  about  shutdown  exit\n"
       "Put names with spaces in quotes:  cd \"My Documents\"\n");
}
static void t_dir(char *arg) {
    char *a = unquote(arg);
    int d = a[0] ? fs_resolve(T->cwd, a) : T->cwd;
    if (d < 0) { tp("The system cannot find the path specified.\n"); return; }
    char ln[128], p[256];
    if (!fs[d].dir) {
        char *q = ln;
        q = padu(q, (unsigned)fs[d].size, 10); q = puts_(q, "  "); q = puts_(q, fs[d].name); *q = 0;
        tp(ln); tp("\n");
        return;
    }
    fs_path(d, p);
    tp(" Directory of "); tp(p); tp("\n\n");
    int items[FS_N];
    int n = fs_list(d, items, FS_N), nf = 0, nd = 0, bytes = 0;
    for (int k = 0; k < n; k++) {
        int c = items[k];
        char *q = ln;
        if (fs[c].dir) { q = puts_(q, "     <DIR>"); nd++; }
        else { q = padu(q, (unsigned)fs[c].size, 10); nf++; bytes += fs[c].size; }
        q = puts_(q, "  "); q = puts_(q, fs[c].name); *q = 0;
        tp(ln); tp("\n");
    }
    char *q = ln;
    q = padu(q, (unsigned)nf, 6); q = puts_(q, " File(s)"); q = padu(q, (unsigned)bytes, 9); q = puts_(q, " bytes\n");
    q = padu(q, (unsigned)nd, 6); q = puts_(q, " Dir(s)"); *q = 0;
    tp(ln); tp("\n");
}
static void t_echo(char *arg) {
    char *gt = 0;
    for (char *q = arg; *q; q++) if (*q == '>') { gt = q; break; }
    if (!gt) { tp(arg); tp("\n"); return; }
    int app = gt[1] == '>';
    char *fn = gt + (app ? 2 : 1);
    *gt = 0;
    int l = slen(arg);
    while (l > 0 && arg[l - 1] == ' ') arg[--l] = 0;
    while (*fn == ' ') fn++;
    fn = unquote(fn);
    int parent; char leaf[NMAX];
    if (!split_path(T->cwd, fn, &parent, leaf) || !name_ok(leaf)) { tp("The syntax of the command is incorrect.\n"); return; }
    int f = fs_find(parent, leaf);
    if (f >= 0 && fs[f].dir) { tp("Access is denied.\n"); return; }
    if (f < 0) f = fs_new(parent, leaf, 0);
    if (f < 0) { tp("Cannot create the file.\n"); return; }
    char buf[128];
    scopy(buf, arg, 120);
    l = slen(buf);
    buf[l++] = '\n';
    fs_write(f, buf, l, app);
}
static void t_exec(void) {
    char *s = T->line;
    T->line[T->ll] = 0;
    while (*s == ' ') s++;
    if (!*s) return;
    char cmd[16];
    int n = 0;
    while (*s && *s != ' ') {
        if (n == 2 && lc((u8)cmd[0]) == 'c' && lc((u8)cmd[1]) == 'd' && (*s == '.' || *s == '\\' || *s == '/')) break;
        if (n < 15) cmd[n++] = *s;
        s++;
    }
    cmd[n] = 0;
    while (*s == ' ') s++;
    char *arg = s;
    int al = slen(arg);
    while (al > 0 && arg[al - 1] == ' ') arg[--al] = 0;
    char p[256];

    if (!sicmp(cmd, "help") || !sicmp(cmd, "?")) t_help();
    else if (!sicmp(cmd, "cls") || !sicmp(cmd, "clear")) { T->cur = 0; T->nl = 1; T->col = 0; mzero(T->scr, sizeof T->scr); }
    else if (!sicmp(cmd, "dir") || !sicmp(cmd, "ls")) t_dir(arg);
    else if (!sicmp(cmd, "cd") || !sicmp(cmd, "chdir")) {
        if (!arg[0]) { fs_path(T->cwd, p); tp(p); tp("\n"); }
        else {
            int d = fs_resolve(T->cwd, unquote(arg));
            if (d < 0 || !fs[d].dir) tp("The system cannot find the path specified.\n");
            else T->cwd = d;
        }
    }
    else if (!sicmp(cmd, "md") || !sicmp(cmd, "mkdir")) {
        int parent; char leaf[NMAX];
        if (!split_path(T->cwd, unquote(arg), &parent, leaf) || !name_ok(leaf)) tp("The syntax of the command is incorrect.\n");
        else if (fs_new(parent, leaf, 1) < 0) tp("Cannot create that folder (it exists, or no room).\n");
    }
    else if (!sicmp(cmd, "rd") || !sicmp(cmd, "rmdir")) {
        int d = fs_resolve(T->cwd, unquote(arg));
        if (d <= 0 || !fs[d].dir) tp("The system cannot find the path specified.\n");
        else {
            int kids = 0;
            for (int k = 1; k < FS_N; k++) if (fs[k].used && fs[k].parent == d) kids++;
            if (kids) tp("The directory is not empty.\n");
            else { fs_remove(d); fs_fix_refs(); }
        }
    }
    else if (!sicmp(cmd, "del") || !sicmp(cmd, "rm") || !sicmp(cmd, "erase")) {
        int f = fs_resolve(T->cwd, unquote(arg));
        if (f <= 0 || fs[f].dir) tp("The system cannot find the file specified.\n");
        else { fs_remove(f); fs_fix_refs(); }
    }
    else if (!sicmp(cmd, "type") || !sicmp(cmd, "cat")) {
        int f = fs_resolve(T->cwd, unquote(arg));
        if (f <= 0 || fs[f].dir) tp("The system cannot find the file specified.\n");
        else {
            const char *d = fdata[fs[f].slot];
            for (int i = 0; i < fs[f].size; i++) tputc(d[i]);
            if (fs[f].size && d[fs[f].size - 1] != '\n') tp("\n");
        }
    }
    else if (!sicmp(cmd, "copy") || !sicmp(cmd, "cp")) {
        char *q = arg;
        char *a = tok(&q);
        char *b = tok(&q);
        int src = *a ? fs_resolve(T->cwd, a) : -1;
        if (!*b) tp("The syntax of the command is incorrect.\n");
        else if (src <= 0 || fs[src].dir) tp("The system cannot find the file specified.\n");
        else {
            int d = fs_resolve(T->cwd, b), parent; char leaf[NMAX];
            int ok = 1;
            if (d >= 0 && fs[d].dir) { parent = d; scopy(leaf, fs[src].name, NMAX); }
            else ok = split_path(T->cwd, b, &parent, leaf) && name_ok(leaf);
            if (!ok) tp("The syntax of the command is incorrect.\n");
            else {
                int f = fs_find(parent, leaf);
                if (f >= 0 && fs[f].dir) tp("Access is denied.\n");
                else {
                    if (f < 0) f = fs_new(parent, leaf, 0);
                    if (f < 0) tp("Cannot create the file.\n");
                    else { if (f != src) fs_write(f, fdata[fs[src].slot], fs[src].size, 0); tp("        1 file(s) copied.\n"); }
                }
            }
        }
    }
    else if (!sicmp(cmd, "ren") || !sicmp(cmd, "rename") || !sicmp(cmd, "mv")) {
        char *q = arg;
        char *a = tok(&q);
        char *b = tok(&q);
        int f = *a ? fs_resolve(T->cwd, a) : -1;
        if (f <= 0) tp("The system cannot find the file specified.\n");
        else if (!name_ok(b)) tp("The syntax of the command is incorrect.\n");
        else if (fs_find(fs[f].parent, b) >= 0) tp("A file with that name already exists.\n");
        else scopy(fs[f].name, b, NMAX);
    }
    else if (!sicmp(cmd, "echo")) t_echo(arg);
    else if (!sicmp(cmd, "touch")) {
        int parent; char leaf[NMAX];
        if (!split_path(T->cwd, unquote(arg), &parent, leaf) || !name_ok(leaf)) tp("The syntax of the command is incorrect.\n");
        else if (fs_find(parent, leaf) < 0 && fs_new(parent, leaf, 0) < 0) tp("Cannot create the file.\n");
    }
    else if (!sicmp(cmd, "ver")) tp("XPi [Version 1.0]\n");
    else if (!sicmp(cmd, "time")) { char b[24]; fmt_time(b, tod_now(), 1); tp("The current time is: "); tp(b); tp("\n"); }
    else if (!sicmp(cmd, "date")) tp("There is no calendar yet.\n");
    else if (!sicmp(cmd, "uptime")) {
        char b[32], *q = b;
        q = put2(q, (int)(uptime / 3600)); *q++ = ':'; q = put2(q, (int)(uptime / 60 % 60)); *q++ = ':'; q = put2(q, (int)(uptime % 60)); *q = 0;
        tp("Up for "); tp(b); tp("\n");
    }
    else if (!sicmp(cmd, "whoami")) tp("xpi\\user\n");
    else if (!sicmp(cmd, "hostname")) tp("XPI-PC\n");
    else if (!sicmp(cmd, "mem")) {
        int nf = 0, nd = 0, bytes = 0;
        for (int k = 1; k < FS_N; k++) if (fs[k].used) { if (fs[k].dir) nd++; else { nf++; bytes += fs[k].size; } }
        char b[96], *q = b;
        q = putu(q, (unsigned)nf); q = puts_(q, " files, "); q = putu(q, (unsigned)nd); q = puts_(q, " folders, ");
        q = putu(q, (unsigned)bytes); q = puts_(q, " bytes used (RAM disk)"); *q = 0;
        tp(b); tp("\n");
    }
    else if (!sicmp(cmd, "about") || !sicmp(cmd, "sysinfo")) { tp(SI.board); tp("\n"); tp(SI.cpu); tp("\n"); }
    else if (!sicmp(cmd, "notepad") || !sicmp(cmd, "edit")) {
        if (!arg[0]) open_notepad(-1);
        else {
            char *a = unquote(arg);
            int f = fs_resolve(T->cwd, a);
            if (f < 0) { int parent; char leaf[NMAX]; if (split_path(T->cwd, a, &parent, leaf) && name_ok(leaf)) f = fs_new(parent, leaf, 0); }
            if (f > 0 && !fs[f].dir) open_notepad(f); else tp("Cannot open that file.\n");
        }
    }
    else if (!sicmp(cmd, "explorer") || !sicmp(cmd, "start")) {
        int d = arg[0] ? fs_resolve(T->cwd, unquote(arg)) : T->cwd;
        if (d > 0 && !fs[d].dir) d = fs[d].parent;
        if (d < 0) tp("The system cannot find the path specified.\n"); else open_explorer(d);
    }
    else if (!sicmp(cmd, "exit")) T->want_close = 1;
    else if (!sicmp(cmd, "shutdown") || !sicmp(cmd, "poweroff")) { fs_sync(); snd(SND_SHUTDOWN); is_off = 1; }
    else { tp("'"); tp(cmd); tp("' is not recognized. Type help for a list of commands.\n"); }
}
static void t_enter(void) {
    T->line[T->ll] = 0;
    tnl();
    if (T->ll) {
        if (!(T->nh && !sicmp(T->hist[0], T->line))) {
            for (int i = 5; i > 0; i--) scopy(T->hist[i], T->hist[i - 1], 96);
            scopy(T->hist[0], T->line, 96);
            if (T->nh < 6) T->nh++;
        }
        t_exec();
    }
    T->hp = -1;
    if (!T->want_close && !is_off) tprompt();
}
static void open_terminal(void) {
    int s = -1;
    for (int i = 0; i < NTM; i++) if (!tms[i].used) { s = i; break; }
    if (s < 0) { msgtext = "Too many Command Prompt windows."; open_app(APP_MSG); return; }
    mzero(&tms[s], sizeof tms[s]);
    tms[s].used = 1; tms[s].cwd = docs_dir; tms[s].nl = 1; tms[s].hp = -1;
    if (new_win(APP_TERM, s, 640, 330, cascade_x(), cascade_y()) < 0) { tms[s].used = 0; return; }
    T = &tms[s];
    tp("XPi [Version 1.0]\nType help for a list of commands.\n\n");
    tprompt();
}
static void app_term(const Win *w, int focus) {
    TmState *t = &tms[w->st];
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    fill(cx, cy, cw, ch, RGB(0, 0, 0));
    int vis = (ch - 8) / 16, cols = (cw - 8) / 8;
    if (cols > TWRAP) cols = TWRAP;
    if (vis < 1) return;
    int maxsb = t->nl > vis ? t->nl - vis : 0;
    if (t->sb > maxsb) t->sb = maxsb;
    if (t->sb < 0) t->sb = 0;
    for (int r = 0; r < vis; r++) {
        int back = vis - 1 - r + t->sb;
        if (back >= t->nl) continue;
        int idx = (t->cur - back + TROWS) % TROWS;
        for (int c = 0; c < cols; c++)
            if (t->scr[idx][c]) glyph(cx + 4 + c * 8, cy + 4 + r * 16, t->scr[idx][c], RGB(0xC0, 0xC0, 0xC0), 0);
    }
    if (focus && t->sb == 0 && t->col < cols) glyph(cx + 4 + t->col * 8, cy + 4 + (vis - 1) * 16, '_', RGB(255, 255, 255), 0);
}
static int term_key(int wi, int k) {
    TmState *t = &tms[wins[wi].st];
    T = t;
    t->sb = 0;
    if (k == KEY_ENTER) {
        t_enter();
        if (t->want_close) close_win(wi);
        draw_all();
        return 1;
    }
    if (k == KEY_BKSP || k == KEY_DELETE) t_back();
    else if (k == KEY_UP) { if (t->nh > 0 && t->hp < t->nh - 1) { t->hp++; t_setline(t->hist[t->hp]); } }
    else if (k == KEY_DOWN) {
        if (t->hp > 0) { t->hp--; t_setline(t->hist[t->hp]); }
        else if (t->hp == 0) { t->hp = -1; t_setline(""); }
    }
    else if (k >= 32 && k < 127) t_char((char)k);
    else return 0;
    redraw_top();
    return 1;
}

/* ================================================================= Calculator */
static const char calc_ch[20] = {'C', 'B', 'N', 'S', '7', '8', '9', '/', '4', '5', '6', '*', '1', '2', '3', '-', '0', '.', '=', '+'};
static const char *const calc_lbl[20] = {"C", "<-", "+/-", "sqrt", "7", "8", "9", "/", "4", "5", "6", "*", "1", "2", "3", "-", "0", ".", "=", "+"};
static struct { double acc; int have, op, el, err; char ent[20]; } cs;
static R calc_btn(const Win *w, int k) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    return (R){cx + 8 + (k % 4) * 48, cy + 46 + (k / 4) * 38, 44, 34};
}
static double calc_parse(void) {
    double v = 0;
    int i = 0, neg = 0;
    if (cs.ent[0] == '-') { neg = 1; i = 1; }
    for (; i < cs.el && cs.ent[i] != '.'; i++) v = v * 10 + (cs.ent[i] - '0');
    if (i < cs.el) {
        double sc = 0.1;
        for (i++; i < cs.el; i++) { v += (cs.ent[i] - '0') * sc; sc *= 0.1; }
    }
    return neg ? -v : v;
}
static void fmt_num(double v, char *out) {         /* up to 6 decimals, trailing zeros removed */
    char *p = out;
    int neg = v < 0;
    if (neg) v = -v;
    int hi = (int)(v / 1e8);
    double rest = v - (double)hi * 1e8;
    int lo = (int)rest;
    int fr = (int)((rest - (double)lo) * 1e6 + 0.5);
    if (fr >= 1000000) { fr -= 1000000; lo++; if (lo >= 100000000) { lo -= 100000000; hi++; } }
    if (neg && (hi || lo || fr)) *p++ = '-';
    if (hi) {
        p = putu(p, (unsigned)hi);
        for (int d = 10000000; d > 0; d /= 10) *p++ = (char)('0' + lo / d % 10);
    } else p = putu(p, (unsigned)lo);
    if (fr) {
        char d[6];
        for (int i = 5; i >= 0; i--) { d[i] = (char)('0' + fr % 10); fr /= 10; }
        int n = 6;
        while (n > 0 && d[n - 1] == '0') n--;
        *p++ = '.';
        for (int i = 0; i < n; i++) *p++ = d[i];
    }
    *p = 0;
}
static void calc_reset(void) { mzero(&cs, sizeof cs); }
static void calc_set_acc(double v) {
    if (v >= 1e15 || v <= -1e15) cs.err = 1;
    cs.acc = v; cs.have = 1; cs.el = 0;
}
static void calc_key(char c) {
    if (c == 'C') { calc_reset(); return; }
    if (cs.err) return;
    if (c >= '0' && c <= '9') {
        if (cs.el == 1 && cs.ent[0] == '0') cs.el = 0;
        if (cs.el == 2 && cs.ent[0] == '-' && cs.ent[1] == '0') cs.el = 1;
        if (cs.el < 14) cs.ent[cs.el++] = c;
    } else if (c == '.') {
        for (int i = 0; i < cs.el; i++) if (cs.ent[i] == '.') return;
        if (cs.el == 0) cs.ent[cs.el++] = '0';
        else if (cs.el == 1 && cs.ent[0] == '-') cs.ent[cs.el++] = '0';
        if (cs.el < 14) cs.ent[cs.el++] = '.';
    } else if (c == 'B') {
        if (cs.el > 0) cs.el--;
        if (cs.el == 1 && cs.ent[0] == '-') cs.el = 0;
    } else if (c == 'N') {
        if (cs.el > 0) {
            if (cs.ent[0] == '-') { for (int i = 1; i < cs.el; i++) cs.ent[i - 1] = cs.ent[i]; cs.el--; }
            else if (cs.el < 14) { for (int i = cs.el; i > 0; i--) cs.ent[i] = cs.ent[i - 1]; cs.ent[0] = '-'; cs.el++; }
        } else cs.acc = -cs.acc;
    } else if (c == 'S') {
        double v = cs.el > 0 ? calc_parse() : cs.acc;
        if (v < 0) { cs.err = 1; return; }
        double x = v < 1 ? 1 : v;
        if (v == 0) x = 0;
        else for (int i = 0; i < 40; i++) x = 0.5 * (x + v / x);
        calc_set_acc(x);
    } else {                                           /* + - * / = */
        if (cs.el > 0) {
            double v = calc_parse();
            if (cs.op && cs.have) {
                double a = cs.acc;
                if (cs.op == '+') a += v;
                else if (cs.op == '-') a -= v;
                else if (cs.op == '*') a *= v;
                else { if (v == 0) { cs.err = 1; return; } a /= v; }
                calc_set_acc(a);
            } else calc_set_acc(v);
        } else if (!cs.have) { cs.acc = 0; cs.have = 1; }
        cs.op = (c == '=') ? 0 : c;
    }
}
static int calc_kbd(int k) {
    if (k == KEY_ENTER) calc_key('=');
    else if (k == KEY_BKSP || k == KEY_DELETE) calc_key('B');
    else if (k == 'c' || k == 'C') calc_key('C');
    else if ((k >= '0' && k <= '9') || k == '.' || k == '+' || k == '-' || k == '*' || k == '/' || k == '=') calc_key((char)k);
    else return 0;
    return 1;
}
static void calc_display(char *b) {
    if (cs.err) scopy(b, "Error", 40);
    else if (cs.el > 0) { for (int i = 0; i < cs.el; i++) b[i] = cs.ent[i]; b[cs.el] = 0; }
    else if (!cs.have) scopy(b, "0", 40);
    else fmt_num(cs.acc, b);
}
static void app_calc(const Win *w) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    fill(cx + 8, cy + 8, cw - 16, 30, RGB(255, 255, 255));
    frame(cx + 8, cy + 8, cw - 16, 30, RGB(0x7F, 0x9D, 0xB9));
    char b[40];
    calc_display(b);
    text(cx + cw - 14 - slen(b) * 8, cy + 15, b, RGB(0, 0, 0), 1);
    if (cs.op) glyph(cx + 14, cy + 15, cs.op, RGB(0x80, 0x80, 0x80), 1);
    for (int k = 0; k < 20; k++) { R r = calc_btn(w, k); xp_button(r.x, r.y, r.w, r.h, calc_lbl[k], 0); }
}
static void calc_click(const Win *w, int x, int y) {
    for (int k = 0; k < 20; k++) if (in_r(calc_btn(w, k), x, y)) { calc_key(calc_ch[k]); return; }
}

/* ===================================================================== Paint */
#define PW 400
#define PH 260
static u8 pcan[PH][PW];
static const u32 ppal[16] = {RGB(0, 0, 0), RGB(255, 255, 255), RGB(128, 128, 128), RGB(192, 192, 192), RGB(255, 0, 0), RGB(128, 0, 0),
                             RGB(255, 255, 0), RGB(128, 128, 0), RGB(0, 255, 0), RGB(0, 128, 0), RGB(0, 255, 255), RGB(0, 128, 128),
                             RGB(0, 0, 255), RGB(0, 0, 128), RGB(255, 0, 255), RGB(128, 0, 128)};
static const int psizes[3] = {1, 3, 7};
static struct { int color, size, tool, drag, lx, ly, ready; } pt;
static const char *const pt_lbl[7] = {"Pencil", "Eraser", "Fill", "Clear", "1", "3", "7"};
static void paint_clear(void) {
    for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) pcan[y][x] = 1;
}
typedef struct { R btn[7], pal[16], cur, canvas; } PtL;
static void paint_layout(const Win *w, PtL *L) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    int x = cx + 8;
    for (int k = 0; k < 7; k++) {
        int bw = slen(pt_lbl[k]) * 8 + 14;
        if (k == 4) x += 12;
        L->btn[k] = (R){x, cy + 4, bw, 22}; x += bw + 4;
    }
    for (int k = 0; k < 16; k++) L->pal[k] = (R){cx + 8 + k * 22, cy + 32, 20, 20};
    L->cur = (R){cx + 8 + 16 * 22 + 6, cy + 32, 34, 20};
    L->canvas = (R){cx + 8, cy + 58, PW, PH};
}
static void p_dab(int x, int y) {
    int s = psizes[pt.size] * (pt.tool == 1 ? 2 : 1);
    u8 c = (u8)(pt.tool == 1 ? 1 : pt.color);
    for (int j = 0; j < s; j++)
        for (int i = 0; i < s; i++) {
            int xx = x - s / 2 + i, yy = y - s / 2 + j;
            if ((unsigned)xx < PW && (unsigned)yy < PH) pcan[yy][xx] = c;
        }
}
static void p_line(int x0, int y0, int x1, int y1) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx - dy;
    for (;;) {
        p_dab(x0, y0);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}
static short pf_x[4096], pf_y[4096];
static void p_fill(int x, int y) {
    if ((unsigned)x >= PW || (unsigned)y >= PH) return;
    u8 t = pcan[y][x], c = (u8)pt.color;
    if (t == c) return;
    int sp = 0;
    pf_x[sp] = (short)x; pf_y[sp++] = (short)y;
    while (sp > 0) {
        sp--;
        int sx = pf_x[sp], sy = pf_y[sp];
        if (pcan[sy][sx] != t) continue;
        int l = sx, r = sx;
        while (l > 0 && pcan[sy][l - 1] == t) l--;
        while (r < PW - 1 && pcan[sy][r + 1] == t) r++;
        for (int i = l; i <= r; i++) pcan[sy][i] = c;
        for (int d = -1; d <= 1; d += 2) {
            int ny = sy + d;
            if (ny < 0 || ny >= PH) continue;
            int in = 0;
            for (int i = l; i <= r; i++) {
                if (pcan[ny][i] == t) { if (!in && sp < 4096) { pf_x[sp] = (short)i; pf_y[sp++] = (short)ny; } in = 1; }
                else in = 0;
            }
        }
    }
}
static void app_paint(const Win *w) {
    PtL L;
    paint_layout(w, &L);
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    for (int k = 0; k < 7; k++) {
        xp_button(L.btn[k].x, L.btn[k].y, L.btn[k].w, L.btn[k].h, pt_lbl[k], 0);
        int on = (k < 3 && pt.tool == k) || (k >= 4 && pt.size == k - 4);
        if (on) { frame(L.btn[k].x - 1, L.btn[k].y - 1, L.btn[k].w + 2, L.btn[k].h + 2, RGB(0xF0, 0x80, 0x10)); frame(L.btn[k].x, L.btn[k].y, L.btn[k].w, L.btn[k].h, RGB(0xF0, 0x80, 0x10)); }
    }
    for (int k = 0; k < 16; k++) {
        fill(L.pal[k].x, L.pal[k].y, 20, 20, ppal[k]);
        frame(L.pal[k].x, L.pal[k].y, 20, 20, k == pt.color ? RGB(0xF0, 0x80, 0x10) : RGB(0x60, 0x60, 0x60));
    }
    fill(L.cur.x, L.cur.y, L.cur.w, L.cur.h, ppal[pt.color]);
    frame(L.cur.x, L.cur.y, L.cur.w, L.cur.h, RGB(0, 0, 0));
    R c = L.canvas;
    frame(c.x - 1, c.y - 1, c.w + 2, c.h + 2, RGB(0x7F, 0x9D, 0xB9));
    int y0 = c.y > CL.y0 ? c.y : CL.y0, y1 = c.y + PH < CL.y1 ? c.y + PH : CL.y1;
    int x0 = c.x > CL.x0 ? c.x : CL.x0, x1 = c.x + PW < CL.x1 ? c.x + PW : CL.x1;
    for (int y = y0; y < y1; y++) {
        u32 *row = FB + y * PX;
        const u8 *src = pcan[y - c.y];
        for (int x = x0; x < x1; x++) row[x] = ppal[src[x - c.x]];
    }
}
static void paint_click(const Win *w, int x, int y) {
    PtL L;
    paint_layout(w, &L);
    for (int k = 0; k < 7; k++)
        if (in_r(L.btn[k], x, y)) {
            if (k < 3) pt.tool = k;
            else if (k == 3) paint_clear();
            else pt.size = k - 4;
            return;
        }
    for (int k = 0; k < 16; k++) if (in_r(L.pal[k], x, y)) { pt.color = k; if (pt.tool == 1) pt.tool = 0; return; }
    if (in_r(L.canvas, x, y)) {
        int px = x - L.canvas.x, py = y - L.canvas.y;
        if (pt.tool == 2) p_fill(px, py);
        else { pt.drag = 1; pt.lx = px; pt.ly = py; p_dab(px, py); }
    }
}

/* ================================================================ Minesweeper */
#define MS_N 9
#define MS_MINES 10
#define MS_CELL 20
static struct { u8 mine[MS_N * MS_N], st[MS_N * MS_N], adj[MS_N * MS_N]; int state, flags, secs, flagmode, boom, shown; uint32_t rng; } ms;
/* state: 0 ready, 1 running, 2 won, 3 lost;  st: 0 hidden, 1 open, 2 flag */
static uint32_t ms_rand(void) { ms.rng ^= ms.rng << 13; ms.rng ^= ms.rng >> 17; ms.rng ^= ms.rng << 5; return ms.rng; }
static void ms_new(void) {
    uint32_t seed = ms.rng, fm = (uint32_t)ms.flagmode;
    mzero(&ms, sizeof ms);
    ms.rng = seed ? seed : 2463534242u; ms.flagmode = (int)fm; ms.boom = -1;
}
static void ms_place(int avoid) {
    ms.rng ^= uptime * 2654435761u + (uint32_t)pcx * 7919u + (uint32_t)pcy * 104729u + (uint32_t)SI.tod_secs;
    if (!ms.rng) ms.rng = 1;
    for (int k = 0; k < MS_MINES;) {
        int c = (int)(ms_rand() % (MS_N * MS_N));
        if (c == avoid || ms.mine[c]) continue;
        ms.mine[c] = 1; k++;
    }
    for (int c = 0; c < MS_N * MS_N; c++) {
        int n = 0, r = c / MS_N, q = c % MS_N;
        for (int dr = -1; dr <= 1; dr++) for (int dq = -1; dq <= 1; dq++) {
            int rr = r + dr, qq = q + dq;
            if ((dr || dq) && rr >= 0 && rr < MS_N && qq >= 0 && qq < MS_N) n += ms.mine[rr * MS_N + qq];
        }
        ms.adj[c] = (u8)n;
    }
}
static void ms_open(int first) {
    int stack[MS_N * MS_N * 4], sp = 0;
    stack[sp++] = first;
    while (sp > 0) {
        int c = stack[--sp];
        if (ms.st[c] != 0) continue;
        ms.st[c] = 1;
        if (ms.mine[c]) {
            ms.state = 3; ms.boom = c; snd(SND_CRITICAL);
            for (int k = 0; k < MS_N * MS_N; k++) if (ms.mine[k] && ms.st[k] == 0) ms.st[k] = 1;
            return;
        }
        ms.shown++;
        if (ms.adj[c]) continue;
        int r = c / MS_N, q = c % MS_N;
        for (int dr = -1; dr <= 1; dr++) for (int dq = -1; dq <= 1; dq++) {
            int rr = r + dr, qq = q + dq;
            if ((dr || dq) && rr >= 0 && rr < MS_N && qq >= 0 && qq < MS_N && ms.st[rr * MS_N + qq] == 0 && sp < MS_N * MS_N * 4 - 1) stack[sp++] = rr * MS_N + qq;
        }
    }
    if (ms.shown == MS_N * MS_N - MS_MINES) {
        ms.state = 2; ms.flags = MS_MINES; snd(SND_NOTIFY);
        for (int k = 0; k < MS_N * MS_N; k++) if (ms.mine[k]) ms.st[k] = 2;
    }
}
typedef struct { R face, mode; int gx, gy; } MsL;
static void ms_layout(const Win *w, MsL *L) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    L->gx = cx + (cw - MS_N * MS_CELL) / 2; L->gy = cy + 48;
    L->face = (R){cx + cw / 2 - 13, cy + 11, 26, 26};
    L->mode = (R){cx + 8, L->gy + MS_N * MS_CELL + 8, cw - 16, 22};
}
static void ms_cell_click(int c, int right) {
    if (ms.state >= 2) return;
    int flag = right || ms.flagmode;
    if (flag) {
        if (ms.st[c] == 0) { ms.st[c] = 2; ms.flags++; }
        else if (ms.st[c] == 2) { ms.st[c] = 0; ms.flags--; }
        return;
    }
    if (ms.st[c] != 0) return;
    if (ms.state == 0) { ms_place(c); ms.state = 1; }
    ms_open(c);
}
static void ms_click(const Win *w, int x, int y, int right) {
    MsL L;
    ms_layout(w, &L);
    if (in_r(L.face, x, y) && !right) { ms_new(); return; }
    if (in_r(L.mode, x, y) && !right) { ms.flagmode = !ms.flagmode; return; }
    int c = (x - L.gx) / MS_CELL, r = (y - L.gy) / MS_CELL;
    if (x >= L.gx && y >= L.gy && c < MS_N && r < MS_N) ms_cell_click(r * MS_N + c, right);
}
static void ms_digits(int x, int y, int v) {
    fill(x, y, 42, 22, RGB(0, 0, 0));
    if (v > 999) v = 999;
    if (v < 0) v = 0;
    char b[4] = {(char)('0' + v / 100), (char)('0' + v / 10 % 10), (char)('0' + v % 10), 0};
    text(x + 9, y + 3, b, RGB(255, 40, 40), 1);
}
static void app_mines(const Win *w) {
    MsL L;
    ms_layout(w, &L);
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    ms_digits(cx + 10, cy + 13, MS_MINES - ms.flags);
    ms_digits(cx + cw - 52, cy + 13, ms.secs);
    xp_button(L.face.x, L.face.y, L.face.w, L.face.h, ms.state == 3 ? "X(" : ms.state == 2 ? "B)" : ":)", 0);
    static const u32 ncol[9] = {0, RGB(0, 0, 255), RGB(0, 128, 0), RGB(255, 0, 0), RGB(0, 0, 128), RGB(128, 0, 0), RGB(0, 128, 128), RGB(0, 0, 0), RGB(128, 128, 128)};
    for (int r = 0; r < MS_N; r++)
        for (int q = 0; q < MS_N; q++) {
            int c = r * MS_N + q, x = L.gx + q * MS_CELL, y = L.gy + r * MS_CELL;
            if (ms.st[c] == 1) {
                fill(x, y, MS_CELL, MS_CELL, c == ms.boom ? RGB(255, 0, 0) : RGB(0xC0, 0xC0, 0xC0));
                frame(x, y, MS_CELL, MS_CELL, RGB(0x80, 0x80, 0x80));
                if (ms.mine[c]) {
                    fill(x + 6, y + 6, 9, 9, RGB(0, 0, 0)); fill(x + 4, y + 9, 13, 3, RGB(0, 0, 0)); fill(x + 9, y + 4, 3, 13, RGB(0, 0, 0));
                    fill(x + 8, y + 8, 2, 2, RGB(255, 255, 255));
                } else if (ms.adj[c]) glyph(x + 6, y + 2, '0' + ms.adj[c], ncol[ms.adj[c]], 1);
            } else {
                fill(x, y, MS_CELL, MS_CELL, RGB(0xC0, 0xC0, 0xC0));
                fill(x, y, MS_CELL, 2, RGB(255, 255, 255)); fill(x, y, 2, MS_CELL, RGB(255, 255, 255));
                fill(x, y + MS_CELL - 2, MS_CELL, 2, RGB(0x70, 0x70, 0x70)); fill(x + MS_CELL - 2, y, 2, MS_CELL, RGB(0x70, 0x70, 0x70));
                if (ms.st[c] == 2) {
                    fill(x + 5, y + 4, 5, 4, RGB(255, 0, 0)); fill(x + 9, y + 4, 2, 10, RGB(0, 0, 0)); fill(x + 6, y + 13, 8, 2, RGB(0, 0, 0));
                }
            }
        }
    xp_button(L.mode.x, L.mode.y, L.mode.w, L.mode.h, ms.flagmode ? "Click mode: FLAG" : "Click mode: dig", 0);
}

/* ------------------------------------------------------------ small windows */
static R ok_r(const Win *w) { return (R){w->x + w->w - BORDER - 92, w->y + w->h - BORDER - 34, 80, 24}; }
static void app_about(const Win *w, int x, int y, int cw, int ch) {
    fill(x, y, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    gradv(x, y, 8, ch, RGB(0x1B, 0x5E, 0xD8), RGB(0x0A, 0x3A, 0xB0));
    icon32(x + 24, y + 16, IC_COMPUTER);
    int tx = x + 68, ty = y + 14, mw = cw - 76;
    char b[64], *p;
    text(tx, ty, "XPi 1.0", RGB(0, 0, 0), 1);
    text_clip(tx, ty + 20, "Bare-metal operating system", mw, RGB(0, 0, 0), 0);
    text_clip(tx, ty + 42, SI.board, mw, RGB(0, 0, 0), 0);
    text_clip(tx, ty + 60, SI.cpu, mw, RGB(0, 0, 0), 0);
    p = b; p = puts_(p, "Display: "); p = putu(p, (unsigned)W); *p++ = 'x'; p = putu(p, (unsigned)H); p = puts_(p, "x32"); *p = 0;
    text_clip(tx, ty + 78, b, mw, RGB(0, 0, 0), 0);
    p = b; p = puts_(p, "Uptime:  "); p = put2(p, (int)(uptime / 3600)); *p++ = ':'; p = put2(p, (int)(uptime / 60 % 60));
    *p++ = ':'; p = put2(p, (int)(uptime % 60)); *p = 0;
    text_clip(tx, ty + 96, b, mw, RGB(0, 0, 0), 0);
    text_clip(tx, ty + 114, dk_state == 1 ? "Disk: files are saved" : dk_state == 2 ? "Disk: error, not saving" : "Disk: none found (RAM only)", mw,
              dk_state == 1 ? RGB(0, 0x70, 0) : RGB(0xB0, 0, 0), 0);
    text_clip(tx, ty + 132, SI.sound ? "Sound: Intel AC97 found" : "Sound: none (choose AC97 in UTM)", mw,
              SI.sound ? RGB(0, 0x70, 0) : RGB(0xB0, 0, 0), 0);
    R o = ok_r(w);
    xp_button(o.x, o.y, o.w, o.h, "OK", 0);
}
static void app_clock(int x, int y, int cw, int ch) {
    fill(x, y, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    int r = (cw < ch - 30 ? cw : ch - 30) / 2 - 10;
    int cx = x + cw / 2, cy = y + 8 + r + 6;
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++) {
            int d = i * i + j * j;
            if (d > r * r) continue;
            put(cx + i, cy + j, d >= (r - 3) * (r - 3) ? RGB(0x0A, 0x3A, 0xB0) : RGB(255, 255, 255));
        }
    for (int k = 0; k < 60; k += 5) {
        int a = r - 6, b = r - 12;
        line(cx + s60(k) * a / 1000, cy - c60(k) * a / 1000, cx + s60(k) * b / 1000, cy - c60(k) * b / 1000, RGB(0, 0, 0), 0);
    }
    int t = tod_now(), hh = t / 3600 % 12, mm = t / 60 % 60, ss = t % 60;
    int ah = hh * 5 + mm / 12;
    line(cx, cy, cx + s60(ah) * (r * 5 / 10) / 1000, cy - c60(ah) * (r * 5 / 10) / 1000, RGB(0, 0, 0), 1);
    line(cx, cy, cx + s60(mm) * (r * 8 / 10) / 1000, cy - c60(mm) * (r * 8 / 10) / 1000, RGB(0, 0, 0), 1);
    line(cx, cy, cx + s60(ss) * (r * 9 / 10) / 1000, cy - c60(ss) * (r * 9 / 10) / 1000, RGB(0xD0, 0x10, 0x10), 0);
    char b[24];
    fmt_time(b, t, 1);
    text(cx - slen(b) * 4, y + ch - 24, b, RGB(0, 0, 0), 0);
}
static void app_help(int x, int y, int cw, int ch) {
    fill(x, y, cw, ch, RGB(255, 255, 255));
    static const char *L[] = {
        "Mouse or keyboard", "",
        "Click = select.  Click a file or folder twice to open it.",
        "Explorer: Up/Down select, Enter open, Backspace = parent.",
        "Notepad:  type, then Save / Save As (Ctrl+S, Ctrl+N).",
        "Terminal: type commands; Up/Down = history; try: help",
        "Mouse wheel scrolls lists, Notepad and the Terminal.",
        "Drag a title bar to move a window, an edge to resize it.",
        "Esc: Start menu.  Tab: next window.",
        "Your files are saved on the disk.  Log Off switches user."};
    for (int i = 0; i < 10; i++) text_clip(x + 10, y + 10 + i * 18, L[i], cw - 20, i == 0 ? RGB(0, 0x30, 0x99) : RGB(0, 0, 0), i == 0);
}
static void app_msg(const Win *w, int x, int y, int cw, int ch) {
    fill(x, y, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    icon32(x + 16, y + 18, IC_HELP);
    /* wrap the message over up to three lines */
    int cols = (cw - 72) / 8, len = slen(msgtext), pos = 0;
    for (int row = 0; row < 3 && pos < len; row++) {
        int n = len - pos < cols ? len - pos : cols;
        if (n == cols && pos + n < len) { int k = n; while (k > 0 && msgtext[pos + k] != ' ') k--; if (k > 0) n = k; }
        for (int i = 0; i < n; i++) glyph(x + 64 + i * 8, y + 14 + row * 18, msgtext[pos + i], RGB(0, 0, 0), 0);
        pos += n;
        while (msgtext[pos] == ' ') pos++;
    }
    R o = ok_r(w);
    xp_button(o.x, o.y, o.w, o.h, "OK", 0);
}


/* ------------------------------------------------------------ Control Panel */
typedef struct { int icon, app; const char *label; } CpItem;
static const CpItem cp_items[] = {
    {IC_DISPLAY, APP_DISPLAY, "Display"}, {IC_SOUND, APP_SOUND, "Sounds"}, {IC_COMPUTER, APP_ABOUT, "System"},
    {IC_CLOCK, APP_CLOCK, "Date and Time"}, {IC_HELP, APP_HELP, "Help"}};
#define NCP 5
static R cp_rect(const Win *w, int i) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    return (R){cx + 8 + (i % 3) * 112, cy + 12 + (i / 3) * 88, 108, 82};
}
static void app_cpanel(const Win *w) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    fill(cx, cy, cw, ch, RGB(255, 255, 255));
    for (int i = 0; i < NCP; i++) {
        R r = cp_rect(w, i);
        icon32(r.x + (r.w - 32) / 2, r.y + 8, cp_items[i].icon);
        int lw = slen(cp_items[i].label) * 8;
        text(r.x + (r.w - lw) / 2, r.y + 50, cp_items[i].label, RGB(0, 0, 0), 0);
    }
    text(cx + 8, cy + ch - 22, "Click an icon to open it.", RGB(0x50, 0x50, 0x50), 0);
}
static void cp_click(Win *w, int x, int y) {
    for (int i = 0; i < NCP; i++) if (in_r(cp_rect(w, i), x, y)) { open_app(cp_items[i].app); return; }
}

/* Display Properties: pick the desktop background */
static int dsp_sel;
typedef struct { R prev, list, ok, cancel, apply; } DspL;
static void dsp_layout(const Win *w, DspL *L) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    L->prev = (R){cx + (cw - 180) / 2, cy + 10, 180, 140};
    L->list = (R){cx + 12, cy + 176, cw - 24, NWALL * 20 + 4};
    int by = cy + ch - 34;
    L->apply = (R){cx + cw - 12 - 75, by, 75, 24};
    L->cancel = (R){L->apply.x - 81, by, 75, 24};
    L->ok = (R){L->cancel.x - 81, by, 75, 24};
}
static void dsp_apply(void) { cfg = (cfg & ~15u) | (u32)dsp_sel; }
static void app_display(const Win *w) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    DspL L;
    dsp_layout(w, &L);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    R p = L.prev;                                              /* a little monitor showing the chosen background */
    gradv(p.x, p.y, p.w, p.h - 14, RGB(0xE8, 0xE6, 0xDC), RGB(0xB4, 0xB0, 0xA4));
    frame(p.x, p.y, p.w, p.h - 14, RGB(0x60, 0x60, 0x60));
    fill(p.x + 8, p.y + 8, 164, 124 - 14, RGB(0, 0, 0));
    for (int y = 0; y < 120 - 14; y++)
        for (int x = 0; x < 160; x++) put(p.x + 10 + x, p.y + 10 + y, wall_px(dsp_sel, x * 5, y * 5));
    fill(p.x + 10, p.y + 10 + 120 - 14 - 8, 160, 8, RGB(0x24, 0x5E, 0xDC));
    fill(p.x + 10, p.y + 10 + 120 - 14 - 8, 26, 8, RGB(0x3C, 0x9C, 0x3C));
    fill(p.x + 70, p.y + p.h - 14, 40, 8, RGB(0xB4, 0xB0, 0xA4));
    fill(p.x + 50, p.y + p.h - 6, 80, 5, RGB(0xC8, 0xC4, 0xB8));
    text(cx + 12, cy + 158, "Background:", RGB(0, 0, 0), 0);
    fill(L.list.x, L.list.y, L.list.w, L.list.h, RGB(255, 255, 255));
    frame(L.list.x, L.list.y, L.list.w, L.list.h, RGB(0x7F, 0x9D, 0xB9));
    for (int i = 0; i < NWALL; i++) {
        int ry = L.list.y + 2 + i * 20, on = (i == dsp_sel);
        if (on) fill(L.list.x + 2, ry, L.list.w - 4, 20, RGB(0x31, 0x6A, 0xC5));
        text_clip(L.list.x + 8, ry + 2, wall_name[i], L.list.w - 16, on ? RGB(255, 255, 255) : RGB(0, 0, 0), 0);
    }
    xp_button(L.ok.x, L.ok.y, L.ok.w, L.ok.h, "OK", 0);
    xp_button(L.cancel.x, L.cancel.y, L.cancel.w, L.cancel.h, "Cancel", 0);
    xp_button(L.apply.x, L.apply.y, L.apply.w, L.apply.h, "Apply", dsp_sel == CFG_WALL());
}
static void dsp_click(Win *w, int i, int x, int y) {
    DspL L;
    dsp_layout(w, &L);
    if (in_r(L.list, x, y)) {
        int r = (y - L.list.y - 2) / 20;
        if (r >= 0 && r < NWALL) dsp_sel = r;
    } else if (in_r(L.ok, x, y)) { dsp_apply(); close_win(i); }
    else if (in_r(L.cancel, x, y)) close_win(i);
    else if (in_r(L.apply, x, y)) dsp_apply();
}
static int dsp_key(int a, int k) {
    if (ptr_keys) return 0;
    if (k == KEY_UP && dsp_sel > 0) dsp_sel--;
    else if (k == KEY_DOWN && dsp_sel < NWALL - 1) dsp_sel++;
    else if (k == KEY_ENTER) { dsp_apply(); close_win(a); }
    else return 0;
    return 1;
}

/* Sounds and Audio Devices: on/off, volume, test */
typedef struct { R chk, minus, plus, bar, test; } SndL;
static void snd_layout(const Win *w, SndL *L) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    (void)cw; (void)ch;
    L->chk = (R){cx + 16, cy + 62, 13, 13};
    L->minus = (R){cx + 16, cy + 118, 24, 22};
    L->bar = (R){cx + 46, cy + 118, 8 * 16 + 4, 22};
    L->plus = (R){L->bar.x + L->bar.w + 6, cy + 118, 24, 22};
    L->test = (R){cx + 16, cy + 156, 80, 24};
}
static void app_sound(const Win *w) {
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    SndL L;
    snd_layout(w, &L);
    fill(cx, cy, cw, ch, RGB(0xEC, 0xE9, 0xD8));
    icon32(cx + 16, cy + 8, IC_SOUND);
    text(cx + 58, cy + 8, "Sound card:", RGB(0, 0, 0), 1);
    text_clip(cx + 58, cy + 26, SI.sound ? SI.sound : "none found (no sound)", cw - 66, SI.sound ? RGB(0, 0x70, 0) : RGB(0xB0, 0, 0), 0);
    fill(L.chk.x, L.chk.y, L.chk.w, L.chk.h, RGB(255, 255, 255));
    frame(L.chk.x, L.chk.y, L.chk.w, L.chk.h, RGB(0x1C, 0x5A, 0x80));
    if (!CFG_MUTE()) { line(L.chk.x + 3, L.chk.y + 6, L.chk.x + 5, L.chk.y + 9, RGB(0x21, 0xA1, 0x21), 1); line(L.chk.x + 5, L.chk.y + 9, L.chk.x + 10, L.chk.y + 3, RGB(0x21, 0xA1, 0x21), 1); }
    text(L.chk.x + 22, L.chk.y - 2, "Play system sounds", RGB(0, 0, 0), 0);
    text(cx + 16, cy + 98, "Volume:", RGB(0, 0, 0), 0);
    xp_button(L.minus.x, L.minus.y, L.minus.w, L.minus.h, "-", CFG_VOL() >= 7);
    xp_button(L.plus.x, L.plus.y, L.plus.w, L.plus.h, "+", CFG_VOL() == 0);
    fill(L.bar.x, L.bar.y, L.bar.w, L.bar.h, RGB(255, 255, 255));
    frame(L.bar.x, L.bar.y, L.bar.w, L.bar.h, RGB(0x7F, 0x9D, 0xB9));
    for (int i = 0; i < 8; i++) {
        int on = i < 8 - CFG_VOL();
        fill(L.bar.x + 3 + i * 16, L.bar.y + 3, 14, 16, on ? RGB(0x31, 0x6A, 0xC5) : RGB(0xD8, 0xD8, 0xD0));
    }
    xp_button(L.test.x, L.test.y, L.test.w, L.test.h, "Test", 0);
    R o = ok_r(w);
    xp_button(o.x, o.y, o.w, o.h, "OK", 0);
}
static void snd_click(Win *w, int i, int x, int y) {
    SndL L;
    snd_layout(w, &L);
    R c = {L.chk.x - 4, L.chk.y - 4, 180, 22};
    if (in_r(c, x, y)) cfg ^= 16u;
    else if (in_r(L.minus, x, y)) { if (CFG_VOL() < 7) { cfg += 32u; xp_sound_volume(CFG_VOL()); } }
    else if (in_r(L.plus, x, y)) { if (CFG_VOL() > 0) { cfg -= 32u; xp_sound_volume(CFG_VOL()); } }
    else if (in_r(L.test, x, y)) xp_sound(SND_DING);
    else if (in_r(ok_r(w), x, y)) close_win(i);
}

static void draw_window(int i) {
    Win *w = &wins[i];
    int active = (active_win() == i);
    int x = w->x, y = w->y, ww = w->w, hh = w->h;
    u32 fc = active ? RGB(0, 84, 227) : RGB(122, 150, 223);
    int off = active ? 0 : TITLE_H;
    const u32 *mid = AS + A_TITLE_MID;
    for (int j = 0; j < TITLE_H; j++) fill(x + 8, y + j, ww - 16, 1, mid[off + j]);
    blit(x, y, 8, TITLE_H, AS + A_TITLE_LCAP + off * 8);
    blit(x + ww - 8, y, 8, TITLE_H, AS + A_TITLE_RCAP + off * 8);
    fill(x, y + TITLE_H, BORDER, hh - TITLE_H, fc);
    fill(x + ww - BORDER, y + TITLE_H, BORDER, hh - TITLE_H, fc);
    fill(x, y + hh - BORDER, ww, BORDER, fc);
    char tb[64];
    const char *title = win_title(w, tb);
    icon16(x + 6, y + 6, win_icon(w->app));
    text_clip(x + 26, y + 6, title, ww - 26 - 80, RGB(0x0A, 0x1E, 0x6E), 1);
    text_clip(x + 25, y + 5, title, ww - 26 - 80, RGB(255, 255, 255), 1);
    int cbx = x + ww - 26, mbx = cbx - 23, nbx = mbx - 22, by = y + 5;
    blit(nbx, by, 21, 21, AS + A_BTN_MIN_N);
    blit(mbx, by, 21, 21, AS + A_BTN_MAX_N);
    blit(cbx, by, 21, 21, AS + A_BTN_CLOSE_N);
    int cx, cy, cw, ch;
    client(w, &cx, &cy, &cw, &ch);
    switch (w->app) {
    case APP_NOTEPAD: app_notepad(w, active); break;
    case APP_ABOUT: app_about(w, cx, cy, cw, ch); break;
    case APP_CLOCK: app_clock(cx, cy, cw, ch); break;
    case APP_HELP: app_help(cx, cy, cw, ch); break;
    case APP_EXPLORER: app_explorer(w); break;
    case APP_TERM: app_term(w, active); break;
    case APP_PROMPT: app_prompt(w); break;
    case APP_CALC: app_calc(w); break;
    case APP_PAINT: app_paint(w); break;
    case APP_MINES: app_mines(w); break;
    case APP_CPANEL: app_cpanel(w); break;
    case APP_DISPLAY: app_display(w); break;
    case APP_SOUND: app_sound(w); break;
    default: app_msg(w, cx, cy, cw, ch); break;
    }
}

/* ------------------------------------------------------------ opening things */
static void open_app(int app) {
    for (int i = 0; i < MAXW; i++)
        if (wins[i].used && wins[i].app == app) { wins[i].min = 0; raise_win(i); return; }
    int w = 340, h = 230;
    switch (app) {
    case APP_ABOUT: w = 360; h = 240; break;
    case APP_CLOCK: w = 230; h = 270; break;
    case APP_HELP: w = 480; h = 250; break;
    case APP_CALC: w = 212; h = 276; break;
    case APP_PAINT: w = 424; h = 360; break;
    case APP_MINES: w = 204; h = 300; break;
    case APP_MSG: w = 360; h = 150; break;
    case APP_CPANEL: w = 360; h = 270; break;
    case APP_DISPLAY: w = 360; h = 384; break;
    case APP_SOUND: w = 340; h = 250; break;
    }
    if (app == APP_DISPLAY) dsp_sel = CFG_WALL();
    if (app == APP_MSG) snd(SND_EXCL);
    if (app == APP_CALC) calc_reset();
    if (app == APP_PAINT) { paint_clear(); mzero(&pt, sizeof pt); pt.size = 1; pt.ready = 1; }
    if (app == APP_MINES) ms_new();
    if (app == APP_MSG) new_win(app, 0, w, h, (W - w) / 2, (TB_Y - h) / 2 + 20);
    else new_win(app, 0, w, h, cascade_x(), cascade_y());
}
static void open_notepad(int file) {
    if (file >= 0)
        for (int i = 0; i < MAXW; i++)
            if (wins[i].used && wins[i].app == APP_NOTEPAD && nps[wins[i].st].file == file) { wins[i].min = 0; raise_win(i); return; }
    int s = -1;
    for (int i = 0; i < NNP; i++) if (!nps[i].used) { s = i; break; }
    if (s < 0) { msgtext = "Too many Notepad windows are open."; open_app(APP_MSG); return; }
    mzero(&nps[s], sizeof nps[s]);
    nps[s].used = 1; nps[s].file = file; nps[s].want = -1; nps[s].follow = 1;
    if (file >= 0) {
        nps[s].len = fs[file].size;
        const char *d = fdata[fs[file].slot];
        for (int i = 0; i < nps[s].len; i++) nps[s].buf[i] = d[i];
    }
    if (new_win(APP_NOTEPAD, s, 440, 300, cascade_x(), cascade_y()) < 0) nps[s].used = 0;
}
static void open_explorer(int dir) {
    int s = -1;
    for (int i = 0; i < NEX; i++) if (!exs[i].used) { s = i; break; }
    if (s < 0) { msgtext = "Too many Explorer windows are open."; open_app(APP_MSG); return; }
    mzero(&exs[s], sizeof exs[s]);
    exs[s].used = 1; exs[s].dir = dir; exs[s].sel = -1;
    if (new_win(APP_EXPLORER, s, 540, 340, cascade_x(), cascade_y()) < 0) exs[s].used = 0;
}

/* ------------------------------------------------------------- taskbar etc */
typedef struct { int x, w, win; } TBtn;
static TBtn tbtn[MAXW];
static int ntb;
static void tb_layout(void) {
    ntb = 0;
    int n = 0;
    for (int i = 0; i < MAXW; i++) if (wins[i].used) n++;
    if (!n) return;
    int avail = W - TRAY_W - START_W - 12;
    int bw = avail / n - 3;
    if (bw > 160) bw = 160;
    int x = START_W + 6;
    for (int i = 0; i < MAXW; i++) {
        if (!wins[i].used) continue;
        tbtn[ntb].x = x; tbtn[ntb].w = bw; tbtn[ntb].win = i; ntb++;
        x += bw + 3;
    }
}
static void draw_tray_clock(void) {
    int x = W - TRAY_W, y = TB_Y;
    gradv(x, y, TRAY_W, TB_H, RGB(0x1A, 0x9A, 0xEE), RGB(0x0B, 0x6C, 0xD2));
    fill(x, y, 1, TB_H, RGB(0x0B, 0x3F, 0x8E));
    char b[24];
    fmt_time(b, tod_now(), 0);
    text(x + (TRAY_W - slen(b) * 8) / 2, y + 8, b, RGB(255, 255, 255), 0);
}
static void draw_taskbar(void) {
    const u32 *g = AS + A_TASK_GRAD;
    for (int j = 0; j < TB_H; j++) fill(0, TB_Y + j, W, 1, g[j * 28 / TB_H]);
    int st = menu_open ? 2 : 0;
    blit(0, TB_Y, START_W, 31, AS + A_START_N + st * START_W * 31);
    blit(8, TB_Y + 5, 25, 20, AS + A_FLAG);
    text_sh(38, TB_Y + 7, "start", RGB(255, 255, 255), RGB(0x0A, 0x40, 0x0A), 1);
    tb_layout();
    int act = active_win();
    for (int k = 0; k < ntb; k++) {
        int wi = tbtn[k].win;
        int on = (wi == act);
        int x = tbtn[k].x, bw = tbtn[k].w, y = TB_Y + 3, bh = TB_H - 6;
        gradv(x, y, bw, bh, on ? RGB(0x1E, 0x52, 0xB7) : RGB(0x3C, 0x81, 0xF3), on ? RGB(0x2A, 0x62, 0xCC) : RGB(0x2B, 0x6A, 0xE0));
        frame(x, y, bw, bh, on ? RGB(0x16, 0x3C, 0x90) : RGB(0x1C, 0x4F, 0xC0));
        icon16(x + 4, y + 4, win_icon(wins[wi].app));
        char tb[64];
        if (bw > 40) text_clip(x + 24, y + 4, win_title(&wins[wi], tb), bw - 28, RGB(255, 255, 255), 0);
    }
    draw_tray_clock();
}
typedef struct { int icon, act; const char *label; } DIcon;
static const DIcon dicons[] = {
    {IC_COMPUTER, ACT_MYCOMP, "My Computer"}, {IC_RECYCLE, ACT_RECYCLE, "Recycle Bin"},
    {IC_FOLDER, ACT_MYDOCS, "Documents"}, {IC_NOTEPAD, ACT_NOTEPAD, "Notepad"},
    {IC_TERM, ACT_TERM, "Cmd Prompt"}};
#define NDI 5
#define DI_Y(i) (12 + (i) * 76)
static void draw_desktop(void) {
    int wl = CFG_WALL();
    if (wl >= NWALL) wl = 0;
    if (wl < 2) {
        for (int j = CL.y0; j < CL.y1; j++)
            memcpy(FB + j * PX + CL.x0, AS + (wl ? A_WALL1 : A_WALL) + j * W + CL.x0, (unsigned long)(CL.x1 - CL.x0) * 4);
    } else fill(CL.x0, CL.y0, CL.x1 - CL.x0, CL.y1 - CL.y0, wall_col[wl]);
    for (int i = 0; i < NDI; i++) {
        int cx = 52, y = DI_Y(i);
        if (CL.x0 >= 100 || CL.y1 <= y || CL.y0 >= y + 56) continue;
        icon32(cx - 16, y, dicons[i].icon);
        int lw = slen(dicons[i].label) * 8;
        text_sh(cx - lw / 2, y + 36, dicons[i].label, RGB(255, 255, 255), RGB(0, 0, 0), 0);
    }
}
/* ------------------------------------------------------------- logon screen */
static Box lo_tile(void) { return (Box){LOGON_TILE_X, LOGON_TILE_Y, LOGON_TILE_X + LOGON_TILE_W, LOGON_TILE_Y + LOGON_TILE_H}; }
static Box lo_off(void) { return (Box){LOGON_OFF_X, LOGON_OFF_Y, LOGON_OFF_X + LOGON_OFF_W, LOGON_OFF_Y + LOGON_OFF_H}; }
static int lo_hit(int x, int y) {
    Box t = lo_tile(), o = lo_off();
    if (x >= t.x0 && x < t.x1 && y >= t.y0 && y < t.y1) return 1;
    if (x >= o.x0 && x < o.x1 && y >= o.y0 && y < o.y1) return 2;
    return 0;
}
static void draw_logon(void) {
    for (int j = CL.y0; j < CL.y1; j++)
        memcpy(FB + j * PX + CL.x0, AS + A_LOGON + j * W + CL.x0, (unsigned long)(CL.x1 - CL.x0) * 4);
    if (lo_hover == 1) {                                   /* the tile lights up under the pointer */
        Box t = box_isect(lo_tile(), CL);
        for (int y = t.y0; y < t.y1; y++)
            for (int x = t.x0; x < t.x1; x++) {
                u32 c = FB[y * PX + x];
                FB[y * PX + x] = RGB((((c >> 16) & 255) * 85 + 255 * 15) / 100, (((c >> 8) & 255) * 85 + 255 * 15) / 100, ((c & 255) * 85 + 255 * 15) / 100);
            }
    }
    text_sh(LOGON_NAME_X, LOGON_NAME_Y, "User", RGB(255, 255, 255), RGB(0x0A, 0x1A, 0x60), 1);
    text(LOGON_NAME_X, LOGON_NAME_Y + 20, "Click to log on", RGB(0xDC, 0xE6, 0xFF), 0);
    text(44, LOGON_OFF_Y + 17, "Turn off computer", RGB(255, 255, 255), lo_hover == 2);
    if (lo_hover == 2) fill(44, LOGON_OFF_Y + 33, 17 * 8, 1, RGB(255, 255, 255));
    static const char *l1 = "After you log on, you can add or change accounts.";
    static const char *l2 = "Just go to Control Panel and click User Accounts.";
    text(W - 16 - slen(l1) * 8, LOGON_OFF_Y + 7, l1, RGB(255, 255, 255), 0);
    text(W - 16 - slen(l2) * 8, LOGON_OFF_Y + 25, l2, RGB(255, 255, 255), 0);
}
static void log_in(void) { logged_out = 0; lo_hover = 0; menu_open = 0; hover = -1; snd(SND_LOGON); }

static Box wbox(const Win *w) { return (Box){w->x, w->y, w->x + w->w, w->y + w->h}; }
/* repaint every layer inside box b into the back buffer (does not touch the screen) */
static void draw_scene(Box b) {
    b = box_isect(b, (Box){0, 0, W, H});
    if (box_empty(b)) return;
    CL = b;
    if (logged_out) { draw_logon(); CL = (Box){0, 0, W, H}; return; }
    draw_desktop();
    for (int k = 0; k < nz; k++) {
        const Win *w = &wins[zord[k]];
        if (w->min || box_empty(box_isect(wbox(w), b))) continue;
        draw_window(zord[k]);
    }
    if (b.y1 > TB_Y) draw_taskbar();
    if (menu_open) {
        menu_layout();
        if (!box_empty(box_isect((Box){MX, MY, MX + MW, MY + MH}, b))) draw_menu();
    }
    CL = (Box){0, 0, W, H};
}
static void draw_all(void) {
    Box f = {0, 0, W, H};
    draw_scene(f);
    flush(f);
}
static void redraw_top(void) {
    int a = active_win();
    if (a < 0) return;
    Box wb = wbox(&wins[a]);
    if (wb.y1 > TB_Y) { draw_scene(wb); flush(wb); return; }   /* overlaps the taskbar: do it properly */
    CL = box_isect(wb, (Box){0, 0, W, H});
    draw_window(a);
    CL = (Box){0, 0, W, H};
    flush(wb);
}
static void draw_off(void) {
    cursor_hide();
    fill(0, 0, W, H, RGB(0, 0, 0));
    const char *s = "It is now safe to turn off your computer.";
    text((W - slen(s) * 8) / 2, H / 2 - 8, s, RGB(0xFF, 0x9A, 0x1A), 0);
    present((Box){0, 0, W, H});
}

/* ------------------------------------------------------------------ actions */
static void do_action(int act) {
    switch (act) {
    case ACT_NOTEPAD: open_notepad(-1); break;
    case ACT_CLOCK: open_app(APP_CLOCK); break;
    case ACT_ABOUT: open_app(APP_ABOUT); break;
    case ACT_HELP: open_app(APP_HELP); break;
    case ACT_EXPLORER: case ACT_MYDOCS: open_explorer(docs_dir); break;
    case ACT_MYCOMP: open_explorer(0); break;
    case ACT_TERM: open_terminal(); break;
    case ACT_CALC: open_app(APP_CALC); break;
    case ACT_PAINT: open_app(APP_PAINT); break;
    case ACT_MINES: open_app(APP_MINES); break;
    case ACT_CONTROL: open_app(APP_CPANEL); break;
    case ACT_RECYCLE: msgtext = "The Recycle Bin is empty."; open_app(APP_MSG); snd(SND_RECYCLE); break;
    case ACT_LOGOFF:
        fs_sync();
        snd(SND_LOGOFF);
        for (int i = 0; i < MAXW; i++) wins[i].used = 0;
        nz = 0;
        for (int i = 0; i < NNP; i++) nps[i].used = 0;
        for (int i = 0; i < NEX; i++) exs[i].used = 0;
        for (int i = 0; i < NTM; i++) tms[i].used = 0;
        pr.used = 0; drag_win = -1; pt.drag = 0;
        logged_out = 1; menu_open = 0; hover = -1; lo_hover = 0;
        break;
    case ACT_OFF: fs_sync(); snd(SND_SHUTDOWN); is_off = 1; break;
    }
}
static void toggle_max(Win *w) {
    if (!resizable(w->app)) return;
    if (!w->max) {
        w->sx = w->x; w->sy = w->y; w->sw = w->w; w->sh = w->h;
        w->x = 0; w->y = 0; w->w = W; w->h = TB_Y; w->max = 1;
    } else {
        w->x = w->sx; w->y = w->sy; w->w = w->sw; w->h = w->sh; w->max = 0;
    }
}
static void app_click(int i, int x, int y) {
    Win *w = &wins[i];
    switch (w->app) {
    case APP_ABOUT: case APP_MSG:
        if (in_r(ok_r(w), x, y)) close_win(i);
        break;
    case APP_NOTEPAD: np_click(w, x, y); break;
    case APP_EXPLORER: ex_click(w, x, y); break;
    case APP_CALC: calc_click(w, x, y); break;
    case APP_PAINT: paint_click(w, x, y); break;
    case APP_MINES: ms_click(w, x, y, 0); break;
    case APP_CPANEL: cp_click(w, x, y); break;
    case APP_DISPLAY: dsp_click(w, i, x, y); break;
    case APP_SOUND: snd_click(w, i, x, y); break;
    case APP_PROMPT: {
        R box, ok, cancel;
        prompt_rects(w, &box, &ok, &cancel);
        if (in_r(ok, x, y)) prompt_accept();
        else if (in_r(cancel, x, y)) prompt_close();
        break;
    }
    }
}
static void on_click(int x, int y) {
    if (menu_open) {
        int i = menu_hit(x, y);
        if (i >= 0) { menu_open = 0; hover = -1; snd(SND_MENU); do_action(mitems[i].act); goto done; }
        if (in_rect(x, y, MX, MY, MW, MH)) return;
        menu_open = 0; hover = -1;
        if (in_rect(x, y, 0, TB_Y, START_W, TB_H)) goto done;
    }
    if (in_rect(x, y, 0, TB_Y, START_W, TB_H)) { menu_open = 1; hover = -1; goto done; }
    if (y >= TB_Y) {
        tb_layout();
        for (int k = 0; k < ntb; k++)
            if (in_rect(x, y, tbtn[k].x, TB_Y + 3, tbtn[k].w, TB_H - 6)) {
                int wi = tbtn[k].win;
                if (active_win() == wi) { wins[wi].min = 1; snd(SND_MINIMIZE); }
                else { if (wins[wi].min) snd(SND_RESTORE); wins[wi].min = 0; raise_win(wi); }
                goto done;
            }
        return;
    }
    for (int k = nz - 1; k >= 0; k--) {
        int i = zord[k];
        Win *w = &wins[i];
        if (w->min || !in_rect(x, y, w->x, w->y, w->w, w->h)) continue;
        raise_win(i);
        int cbx = w->x + w->w - 26, mbx = cbx - 23, nbx = mbx - 22, by = w->y + 5;
        if (in_rect(x, y, cbx, by, 21, 21)) { if (w->app == APP_PROMPT) prompt_close(); else close_win(i); }
        else if (in_rect(x, y, mbx, by, 21, 21)) toggle_max(w);
        else if (in_rect(x, y, nbx, by, 21, 21)) { w->min = 1; snd(SND_MINIMIZE); }
        else app_click(i, x, y);
        goto done;
    }
    for (int i = 0; i < NDI; i++)
        if (in_rect(x, y, 6, DI_Y(i), 92, 56)) { do_action(dicons[i].act); goto done; }
    return;
done:
    if (is_off) draw_off(); else draw_all();
}

/* ---------------------------------------------------------------- public API */
void ui_init(uint32_t *fb, int w, int h, int pitch_bytes, const sysinfo_t *si, const uint32_t *assets) {
    if (w != ASSET_SCREEN_W || h != ASSET_SCREEN_H) { bad = 1; return; }
    SCR = fb; SPX = pitch_bytes / 4; FB = BB; W = w; H = h; PX = w; AS = assets; SI = *si;
    CL = (Box){0, 0, w, h};
    pcx = w / 2; pcy = h / 2;
    cfg = 0; dsp_sel = 0;
    fs_init();
}
void ui_set_pointer_keys(int on) { ptr_keys = on; }
void ui_boot_frame(int n) {
    if (bad) return;
    int lw = A_BOOTLOGO_W, lh = A_BOOTLOGO_H;
    int lx = (W - lw) / 2, ly = H / 2 - lh / 2 - 30;
    int bw = 150, bh = 14, bx = (W - bw) / 2, by = ly + lh + 36;
    if (n == 0) {
        fill(0, 0, W, H, RGB(0, 0, 0));
        blit(lx, ly, lw, lh, AS + A_BOOTLOGO);
        text(16, H - 28, "XPi - bare-metal OS", RGB(0xC8, 0xC8, 0xC8), 0);
        frame(bx, by, bw, bh, RGB(0xB8, 0xB8, 0xB8));
        frame(bx + 1, by + 1, bw - 2, bh - 2, RGB(0x50, 0x50, 0x50));
    }
    fill(bx + 2, by + 2, bw - 4, bh - 4, RGB(0, 0, 0));
    int span = bw - 4;
    for (int k = 0; k < 3; k++) {
        int x = ((n * 6) - k * 11) % (span + 40);
        if (x < 0) x += span + 40;
        x -= 20;
        if (x < 0 || x + 8 > span) continue;
        u32 c = k == 0 ? RGB(0x5E, 0x92, 0xF5) : k == 1 ? RGB(0x35, 0x6C, 0xDD) : RGB(0x1E, 0x4A, 0xB8);
        gradv(bx + 2 + x, by + 3, 8, bh - 6, c, mix(c, RGB(0, 0, 0), 1, 3));
    }
    flush(n == 0 ? (Box){0, 0, W, H} : (Box){bx, by, bx + bw, by + bh});
}
void ui_show_desktop(void) {
    if (bad) return;
    cur_vis = 0;
    draw_all();
    snd(SND_STARTUP);
}
int ui_is_off(void) { return is_off; }

static int resizable(int app) { return app == APP_NOTEPAD || app == APP_EXPLORER || app == APP_TERM || app == APP_HELP; }
static void min_size(int app, int *mw, int *mh) {
    switch (app) {
    case APP_EXPLORER: *mw = 380; *mh = 200; break;
    case APP_TERM: *mw = 260; *mh = 120; break;
    case APP_HELP: *mw = 300; *mh = 140; break;
    default: *mw = 240; *mh = 140; break;
    }
}
/* which edges of the window is (px,py) on? (grab zone: 5px inside the border, 12px around corners) */
static int resize_zone(const Win *w, int px, int py) {
    int e = 0;
    if (px < w->x + 5) e |= E_L;
    if (px >= w->x + w->w - 5) e |= E_R;
    if (py >= w->y + w->h - 5) e |= E_B;
    if (py < w->y + 3) e |= E_T;
    if (!e) return 0;
    if ((e & (E_L | E_R)) && py >= w->y + w->h - 12) e |= E_B;
    if ((e & (E_L | E_R)) && py < w->y + 8) e |= E_T;
    if ((e & (E_T | E_B)) && px < w->x + 12) e |= E_L;
    if ((e & (E_T | E_B)) && px >= w->x + w->w - 12) e |= E_R;
    return e;
}
/* the pointer moved while a window is grabbed: update its rectangle and remember to redraw */
static void mv_update(void) {
    Win *w = &wins[drag_win];
    if (!w->used) { drag_win = -1; return; }
    if (mv_mode == MV_DRAG) {
        int nx = pcx - drag_dx, ny = pcy - drag_dy;
        if (ny < 0) ny = 0;
        if (ny > TB_Y - TITLE_H) ny = TB_Y - TITLE_H;        /* keep the title bar reachable */
        if (nx < 90 - w->w) nx = 90 - w->w;
        if (nx > W - 90) nx = W - 90;
        if (nx != w->x || ny != w->y) { w->x = nx; w->y = ny; mv_dirty = 1; }
        return;
    }
    int dx = pcx - mv_sx, dy = pcy - mv_sy, mw, mh;
    int x0 = mv_start.x0, y0 = mv_start.y0, x1 = mv_start.x1, y1 = mv_start.y1;
    if (mv_edge & E_L) x0 += dx;
    if (mv_edge & E_R) x1 += dx;
    if (mv_edge & E_T) y0 += dy;
    if (mv_edge & E_B) y1 += dy;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > TB_Y) y1 = TB_Y;
    min_size(w->app, &mw, &mh);
    if (x1 - x0 < mw) { if (mv_edge & E_L) x0 = x1 - mw; else x1 = x0 + mw; }
    if (y1 - y0 < mh) { if (mv_edge & E_T) y0 = y1 - mh; else y1 = y0 + mh; }
    if (x0 != w->x || y0 != w->y || x1 - x0 != w->w || y1 - y0 != w->h) {
        w->x = x0; w->y = y0; w->w = x1 - x0; w->h = y1 - y0; mv_dirty = 1;
    }
}
/* bring the screen up to date with the grabbed window's new rectangle */
static void apply_move(void) {
    mv_dirty = 0;
    if (drag_win < 0) return;
    Box ob = mv_old, nb = wbox(&wins[drag_win]);
    if (ob.x0 == nb.x0 && ob.y0 == nb.y0 && ob.x1 == nb.x1 && ob.y1 == nb.y1) return;
    if (mv_mode == MV_DRAG) {
        /* the window is topmost and unchanged, so move its pixels instead of redrawing it */
        int dx = nb.x0 - ob.x0, dy = nb.y0 - ob.y0;
        Box above = {0, 0, W, TB_Y};                          /* the taskbar is not part of the window */
        Box src = box_isect(ob, above);
        Box dst = box_isect(box_shift(src, dx, dy), above);
        if (!box_empty(dst)) {
            int n = (dst.x1 - dst.x0) * 4;
            int sx = dst.x0 - dx, sy = dst.y0 - dy;
            if (dy > 0) for (int j = dst.y1 - dst.y0 - 1; j >= 0; j--) memmove(FB + (dst.y0 + j) * PX + dst.x0, FB + (sy + j) * PX + sx, (unsigned long)n);
            else for (int j = 0; j < dst.y1 - dst.y0; j++) memmove(FB + (dst.y0 + j) * PX + dst.x0, FB + (sy + j) * PX + sx, (unsigned long)n);
        }
        Box r[8];
        int cnt = box_sub(ob, nb, r);                         /* uncovered background */
        cnt += box_sub(nb, dst, r + cnt);                     /* parts that were off screen or under the taskbar */
        for (int k = 0; k < cnt; k++) draw_scene(r[k]);
    } else {
        draw_scene(box_union(ob, nb));                        /* content changes with the size: redraw it */
    }
    flush(box_union(ob, nb));
    mv_old = nb;
}
static int topmost_at(int x, int y) {
    for (int k = nz - 1; k >= 0; k--) {
        Win *w = &wins[zord[k]];
        if (!w->min && in_rect(x, y, w->x, w->y, w->w, w->h)) return zord[k];
    }
    return -1;
}
/* which cursor belongs at (x,y): resize arrows over a window's edge, or while one is being resized */
static int cursor_for(int x, int y) {
    if (logged_out) return CUR_ARROW;
    int e = 0;
    if (drag_win >= 0) { if (mv_mode == MV_SIZE) e = mv_edge; }
    else if (!menu_open && y < TB_Y) {
        int i = topmost_at(x, y);
        if (i >= 0 && !wins[i].max && resizable(wins[i].app)) e = resize_zone(&wins[i], x, y);
    }
    if (!e) return CUR_ARROW;
    int h = e & (E_L | E_R), v = e & (E_T | E_B);
    if (h && v) return (((e & E_L) && (e & E_T)) || ((e & E_R) && (e & E_B))) ? CUR_NWSE : CUR_NESW;
    return h ? CUR_EW : CUR_NS;
}
static void cursor_update(void) {
    int k = cursor_for(pcx, pcy);
    if (k != cur_kind) { cursor_hide(); cur_kind = k; cursor_show(); }
}
/* the pointer moved with the button held in Paint: draw the stroke */
static void paint_move(int x, int y) {
    int a = active_win();
    if (a < 0 || wins[a].app != APP_PAINT) { pt.drag = 0; return; }
    PtL L;
    paint_layout(&wins[a], &L);
    int px = x - L.canvas.x, py = y - L.canvas.y;
    if (px == pt.lx && py == pt.ly) return;
    p_line(pt.lx, pt.ly, px, py);
    int x0 = (pt.lx < px ? pt.lx : px) - 8, x1 = (pt.lx > px ? pt.lx : px) + 9;
    int y0 = (pt.ly < py ? pt.ly : py) - 8, y1 = (pt.ly > py ? pt.ly : py) + 9;
    pt.lx = px; pt.ly = py;
    Box b = box_isect((Box){L.canvas.x + x0, L.canvas.y + y0, L.canvas.x + x1, L.canvas.y + y1}, (Box){L.canvas.x, L.canvas.y, L.canvas.x + PW, L.canvas.y + PH});
    if (box_empty(b)) return;
    CL = b; draw_window(a); CL = (Box){0, 0, W, H};
    flush(b);
}
void ui_pointer_to(int x, int y) {
    if (bad) return;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > W - 1) x = W - 1;
    if (y > H - 1) y = H - 1;
    cursor_hide();
    pcx = x; pcy = y;
    if (logged_out) {
        int hv = lo_hit(x, y);
        if (hv != lo_hover) { lo_hover = hv; draw_scene(box_union(lo_tile(), lo_off())); present(box_union(lo_tile(), lo_off())); }
        cursor_show();
        return;
    }
    if (drag_win >= 0) mv_update();
    else if (pt.drag && lbtn) paint_move(x, y);
    if (menu_open) {
        int hv = menu_hit(x, y);
        if (hv != hover) { hover = hv; draw_menu(); present((Box){MX, MY, MX + MW, MY + MH}); }
    }
    cur_kind = cursor_for(x, y);
    cursor_show();
}
void ui_button(int down) {
    if (bad || is_off) return;
    if (logged_out) {
        if (!down) return;
        int h = lo_hit(pcx, pcy);
        if (h == 1) { log_in(); draw_all(); }
        else if (h == 2) { fs_sync(); snd(SND_SHUTDOWN); is_off = 1; draw_off(); }
        return;
    }
    lbtn = down;
    if (!down) {
        if (mv_dirty) apply_move();
        drag_win = -1; pt.drag = 0;
        cursor_update();
        return;
    }
    if (!menu_open && pcy < TB_Y) {
        int i = topmost_at(pcx, pcy);
        if (i >= 0) {
            Win *w = &wins[i];
            int e = (!w->max && resizable(w->app)) ? resize_zone(w, pcx, pcy) : 0;
            int nbx = w->x + w->w - 26 - 23 - 22;                /* left edge of the minimize button */
            if (e || (pcy < w->y + TITLE_H && pcx < nbx && !w->max)) {
                raise_win(i);
                drag_win = i;
                mv_old = wbox(w);
                if (e) { mv_mode = MV_SIZE; mv_edge = e; mv_sx = pcx; mv_sy = pcy; mv_start = mv_old; }
                else { mv_mode = MV_DRAG; drag_dx = pcx - w->x; drag_dy = pcy - w->y; }
                draw_all();
                return;
            }
        }
    }
    on_click(pcx, pcy);
}
void ui_rbutton(int down) {                       /* right button: flag a mine */
    if (bad || is_off || logged_out || !down || menu_open) return;
    int i = topmost_at(pcx, pcy);
    if (i < 0 || wins[i].app != APP_MINES) return;
    raise_win(i);
    ms_click(&wins[i], pcx, pcy, 1);
    draw_all();
}
void ui_wheel(int dz) {                           /* dz > 0: wheel towards the user = scroll down */
    if (bad || is_off || logged_out || menu_open || !dz) return;
    int i = topmost_at(pcx, pcy);
    if (i < 0) return;
    Win *w = &wins[i];
    switch (w->app) {
    case APP_EXPLORER: exs[w->st].scroll += dz * 3; break;
    case APP_NOTEPAD: nps[w->st].sb -= dz * 3; nps[w->st].follow = 0; break;
    case APP_TERM: tms[w->st].sb -= dz * 3; break;
    default: return;
    }
    Box b = wbox(w);
    draw_scene(b);
    flush(b);
}
void ui_click(void) { ui_button(1); ui_button(0); }
void ui_poll(void) { if (!bad && mv_dirty) apply_move(); }

static int pointer_in_edit(int a) {
    R b[3], e;
    np_layout(&wins[a], b, &e);
    return in_r(e, pcx, pcy);
}
static void np_move_rows(NpState *n, R e, int drow) {      /* Up/Down/PgUp/PgDn keep the column */
    NpV v;
    np_view(n, e, 0, &v);
    int er, ec;
    np_pos(n, v.cols, n->len, &er, &ec);
    if (n->want < 0) n->want = v.cc;
    int tr = v.cr + drow;
    if (tr < 0) { if (drow < -1) tr = 0; else return; }
    if (tr > er) { if (drow > 1) tr = er; else return; }
    n->cur = np_index_at(n, v.cols, tr, n->want);
}
static int np_key(int a, int k) {
    NpState *n = &nps[wins[a].st];
    R b[3], e;
    np_layout(&wins[a], b, &e);
    if (k == KEY_CTRL_S) { np_save(n, wins[a].st); draw_all(); return 1; }
    if (k == KEY_CTRL_N) { np_reset(n); draw_all(); return 1; }
    if (k == KEY_BKSP) { np_erase(n, n->cur - 1); redraw_top(); return 1; }
    if (k == KEY_DELETE) { np_erase(n, n->cur); redraw_top(); return 1; }
    if (k == KEY_ENTER || k == ' ') {
        if (ptr_keys && !pointer_in_edit(a)) return 0;     /* keyboard-only: Enter outside the text area clicks */
        np_insert(n, k == KEY_ENTER ? '\n' : ' ');
        redraw_top();
        return 1;
    }
    if (k >= 32 && k < 127) { np_insert(n, (char)k); redraw_top(); return 1; }
    if (k == KEY_HOME || k == KEY_END || k == KEY_PGUP || k == KEY_PGDN || (!ptr_keys && k >= KEY_UP && k <= KEY_RIGHT)) {
        NpV v;
        np_view(n, e, 0, &v);
        if (k == KEY_LEFT) { if (n->cur > 0) n->cur--; n->want = -1; }
        else if (k == KEY_RIGHT) { if (n->cur < n->len) n->cur++; n->want = -1; }
        else if (k == KEY_UP) np_move_rows(n, e, -1);
        else if (k == KEY_DOWN) np_move_rows(n, e, 1);
        else if (k == KEY_PGUP) np_move_rows(n, e, -(v.rows - 1 > 1 ? v.rows - 1 : 2));
        else if (k == KEY_PGDN) np_move_rows(n, e, v.rows - 1 > 1 ? v.rows - 1 : 2);
        else if (k == KEY_HOME) { n->cur = np_index_at(n, v.cols, v.cr, 0); n->want = -1; }
        else { n->cur = np_index_at(n, v.cols, v.cr, v.cols); n->want = -1; }
        n->follow = 1;
        redraw_top();
        return 1;
    }
    return 0;
}
void ui_key(int k) {
    if (bad || is_off) return;
    if (logged_out) { if (k == KEY_ENTER || k == ' ') { log_in(); draw_all(); } return; }
    if (k >= KEY_UP_BIG && k <= KEY_RIGHT_BIG) {
        int dx = k == KEY_LEFT_BIG ? -40 : k == KEY_RIGHT_BIG ? 40 : 0;
        int dy = k == KEY_UP_BIG ? -40 : k == KEY_DOWN_BIG ? 40 : 0;
        ui_pointer_to(pcx + dx, pcy + dy);
        return;
    }
    if (k == KEY_ESC) {
        int a = active_win();
        if (!menu_open && a >= 0 && wins[a].app == APP_PROMPT) { prompt_close(); draw_all(); return; }
        menu_open = !menu_open; hover = -1; draw_all();
        return;
    }
    if (k == KEY_TAB) {
        int a = active_win();
        if (a >= 0 && nz > 1) {
            int k0 = 0;
            while (zord[k0] != a) k0++;
            for (int j = k0; j > 0; j--) zord[j] = zord[j - 1];
            zord[0] = a;   /* active window goes to the back, the next one comes forward */
            draw_all();
        }
        return;
    }
    int a = menu_open ? -1 : active_win();
    if (a >= 0) {
        switch (wins[a].app) {
        case APP_PROMPT: if (prompt_key(k)) return; break;
        case APP_TERM: if (term_key(a, k)) return; break;
        case APP_EXPLORER: if (ex_key(a, k)) return; break;
        case APP_NOTEPAD: if (np_key(a, k)) return; break;
        case APP_CALC: if (calc_kbd(k)) { redraw_top(); return; } break;
        case APP_DISPLAY: if (dsp_key(a, k)) { draw_all(); return; } break;
        }
    }
    if (!ptr_keys) return;
    switch (k) {
    case KEY_UP: ui_pointer_to(pcx, pcy - 8); break;
    case KEY_DOWN: ui_pointer_to(pcx, pcy + 8); break;
    case KEY_LEFT: ui_pointer_to(pcx - 8, pcy); break;
    case KEY_RIGHT: ui_pointer_to(pcx + 8, pcy); break;
    case KEY_ENTER: case ' ': ui_click(); break;
    }
}
void ui_tick(uint32_t up) {
    if (bad) return;
    uptime = up;
    fs_sync();
    if (is_off || logged_out) return;
    Box tray = {W - TRAY_W, TB_Y, W, H};
    CL = tray;
    draw_tray_clock();
    CL = (Box){0, 0, W, H};
    flush(tray);
    for (int i = 0; i < MAXW; i++)
        if (wins[i].used && wins[i].app == APP_MINES) { if (ms.state == 1 && ms.secs < 999) ms.secs++; break; }
    int a = active_win();
    if (!menu_open && a >= 0 && (wins[a].app == APP_CLOCK || wins[a].app == APP_ABOUT || wins[a].app == APP_MINES)) redraw_top();
}
