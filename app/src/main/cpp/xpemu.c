#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "xpemu.h"

#define RAM_SZ (32u << 20)
#define FB_BASE 0xE0000000u
#define KERNEL_LBA 17u
#define SAVE_LBA 16384u            /* the kernel is in sectors 17..SAVE_LBA-1 (layout.h) */

/* ------------------------------------------------------------------ state */
static uint8_t *ram;
static uint32_t *fbm;
static uint32_t fb_bytes, fb_w, fb_h, fb_gen;
static uint8_t *disk; static uint32_t disk_sectors;
static emu_disk_write_cb disk_cb; static emu_pcm_cb pcm_cb;

static uint32_t R[8];                         /* EAX ECX EDX EBX ESP EBP ESI EDI */
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
static uint32_t eip;
static int cf, pf, zf, sf, of, df, iff;
static uint32_t idt_base; static uint32_t idt_limit;
static int pending_irq, state_, time_fixed = -1;
static char errbuf[96];
static unsigned long total_insns;

/* x87 */
static double fst[8]; static int ftop; static uint16_t fcw = 0x37F, fsw;

static int fail(const char *what, uint32_t at, int op) {
    snprintf(errbuf, sizeof errbuf, "%s at eip=%08x (opcode %02x)", what, at, op);
    state_ = EMU_ERROR;
    return 0;
}
const char *emu_error(void) { return errbuf; }
int emu_state(void) { return state_; }
uint32_t emu_eip(void) { return eip; }
const uint32_t *emu_fb(void) { return fbm; }
uint32_t emu_fb_gen(void) { return fb_gen; }

/* ------------------------------------------------------------------ memory */
static inline uint8_t *mptr(uint32_t a, uint32_t n) {         /* host pointer for [a, a+n) if it is plain RAM or the screen */
    if (a < RAM_SZ && n <= RAM_SZ - a) return ram + a;
    if (a >= FB_BASE && a - FB_BASE < fb_bytes && n <= fb_bytes - (a - FB_BASE)) { fb_gen++; return (uint8_t *)fbm + (a - FB_BASE); }
    return 0;
}
static inline uint32_t rdn(uint32_t a, int n) {
    uint8_t *p = mptr(a, (uint32_t)n);
    uint32_t v = 0;
    if (p) memcpy(&v, p, (size_t)n);
    return v;
}
static inline void wrn(uint32_t a, int n, uint32_t v) {
    uint8_t *p = mptr(a, (uint32_t)n);
    if (p) memcpy(p, &v, (size_t)n);
}
#define RD8(a) rdn(a, 1)
#define RD16(a) rdn(a, 2)
#define RD32(a) rdn(a, 4)

/* ------------------------------------------------------------------ devices */
/* --- PS/2 --- */
static uint16_t outq[512]; static int oq_h, oq_t;                 /* bit 8 = byte comes from the mouse */
static void oq_push(int b, int mouse) { int n = (oq_t + 1) & 511; if (n == oq_h) return; outq[oq_t] = (uint16_t)(b | (mouse << 8)); oq_t = n; }
static int kbc_cfg = 0x45, kbc_expect_cfg, kbc_to_mouse;
static int mouse_id, mouse_stream, mouse_wait_arg, mouse_seq[3], mouse_state_cmd;
static int mpx = -1, mpy = -1;
int emu_mouse_ready(void) { return mouse_stream; }
int emu_input_room(void) { return (oq_h - oq_t - 1) & 511; }
static void mouse_byte(int b) {
    if (mouse_wait_arg) {
        mouse_wait_arg = 0;
        if (mouse_state_cmd == 0xF3) { mouse_seq[0] = mouse_seq[1]; mouse_seq[1] = mouse_seq[2]; mouse_seq[2] = b;
            if (mouse_seq[0] == 200 && mouse_seq[1] == 100 && mouse_seq[2] == 80) mouse_id = 3; }
        oq_push(0xFA, 1);
        return;
    }
    switch (b) {
    case 0xF3: mouse_wait_arg = 1; mouse_state_cmd = 0xF3; oq_push(0xFA, 1); break;
    case 0xF2: oq_push(0xFA, 1); oq_push(mouse_id, 1); break;
    case 0xF4: mouse_stream = 1; oq_push(0xFA, 1); break;
    case 0xF5: mouse_stream = 0; oq_push(0xFA, 1); break;
    case 0xF6: mouse_id = 0; mouse_seq[0] = mouse_seq[1] = mouse_seq[2] = 0; oq_push(0xFA, 1); break;
    case 0xFF: oq_push(0xFA, 1); oq_push(0xAA, 1); oq_push(0x00, 1); break;
    default: oq_push(0xFA, 1);
    }
}
void emu_key_scancode(int sc) { oq_push(sc & 255, 0); }
void emu_mouse_rel(int dx, int dy, int buttons, int wheel) {
    if (!mouse_stream) return;
    int first = 1;
    while (first || dx || dy || wheel) {
        int sx = dx > 255 ? 255 : dx < -256 ? -256 : dx, sy = dy > 256 ? 256 : dy < -255 ? -255 : dy;
        int sw = wheel > 7 ? 7 : wheel < -8 ? -8 : wheel;
        dx -= sx; dy -= sy; wheel -= sw; first = 0;
        int py = -sy;                                             /* PS/2: positive y is up */
        int b0 = 8 | (buttons & 7) | (sx < 0 ? 0x10 : 0) | (py < 0 ? 0x20 : 0);
        oq_push(b0, 1); oq_push(sx & 255, 1); oq_push(py & 255, 1);
        if (mouse_id == 3) oq_push(sw & 15, 1);
    }
}
void emu_pointer_abs(int x, int y, int buttons, int wheel) {
    if (!mouse_stream) return;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > (int)fb_w - 1) x = (int)fb_w - 1;
    if (y > (int)fb_h - 1) y = (int)fb_h - 1;
    if (mpx < 0) { emu_mouse_rel(-3000, -3000, buttons, 0); mpx = mpy = 0; }   /* pin the guest pointer to the corner once */
    emu_mouse_rel(x - mpx, y - mpy, buttons, wheel);
    mpx = x; mpy = y;
}

/* --- ATA (primary channel, master) --- */
static uint8_t ata_feat, ata_cnt, ata_lo, ata_mid, ata_hi, ata_head = 0xE0, ata_status = 0x50;
static uint16_t ata_buf[256]; static int ata_pos, ata_mode;        /* mode 0 idle, 1 reading out, 2 taking data in */
static int ata_left; static uint32_t ata_lba_cur;
static uint32_t ata_lba(void) { return ata_lo | (ata_mid << 8) | (ata_hi << 16) | ((uint32_t)(ata_head & 15) << 24); }
static void ata_load(void) {
    if (ata_lba_cur >= disk_sectors) { memset(ata_buf, 0, sizeof ata_buf); return; }
    memcpy(ata_buf, disk + (size_t)ata_lba_cur * 512, 512);
}
static void ata_command(int c) {
    if (ata_head & 0x10) { ata_status = 0; return; }              /* no slave */
    ata_pos = 0;
    if (c == 0xEC) {                                              /* IDENTIFY */
        memset(ata_buf, 0, sizeof ata_buf);
        ata_cnt = 1; ata_lo = 1; ata_mid = 0; ata_hi = 0;               /* an ATA (not ATAPI) drive shows this signature */
        ata_buf[0] = 0x0040; ata_buf[49] = 0x0200;
        ata_buf[60] = (uint16_t)disk_sectors; ata_buf[61] = (uint16_t)(disk_sectors >> 16);
        const char *model = "XPi virtual disk                         ";
        for (int i = 0; i < 20; i++) ata_buf[27 + i] = (uint16_t)((model[2 * i] << 8) | model[2 * i + 1]);
        ata_mode = 1; ata_left = 1; ata_status = 0x58;
    } else if (c == 0x20) {
        ata_lba_cur = ata_lba(); ata_left = ata_cnt ? ata_cnt : 256;
        ata_load(); ata_mode = 1; ata_status = 0x58;
    } else if (c == 0x30) {
        ata_lba_cur = ata_lba(); ata_left = ata_cnt ? ata_cnt : 256;
        ata_mode = 2; ata_status = 0x58;
    } else ata_status = 0x50;                                     /* flush etc.: done */
}
static uint32_t ata_data_in(int size) {
    if (ata_mode != 1) return 0xFFFF;
    uint32_t v = ata_buf[ata_pos++];
    (void)size;
    if (ata_pos >= 256) {
        ata_pos = 0;
        if (--ata_left > 0) { ata_lba_cur++; ata_load(); } else { ata_mode = 0; ata_status = 0x50; }
    }
    return v;
}
static void ata_data_out(uint32_t v) {
    if (ata_mode != 2) return;
    ata_buf[ata_pos++] = (uint16_t)v;
    if (ata_pos >= 256) {
        ata_pos = 0;
        if (ata_lba_cur < disk_sectors) {
            memcpy(disk + (size_t)ata_lba_cur * 512, ata_buf, 512);
            if (disk_cb) disk_cb(ata_lba_cur, (const uint8_t *)ata_buf);
        }
        if (--ata_left > 0) ata_lba_cur++; else { ata_mode = 0; ata_status = 0x50; }
    }
}

/* --- CMOS --- */
static int cmos_idx;
static uint32_t cmos_read(void) {
    time_t t = time(0); struct tm tmv; localtime_r(&t, &tmv);
    int h = tmv.tm_hour, m = tmv.tm_min, s = tmv.tm_sec;
    if (time_fixed >= 0) { h = time_fixed / 3600; m = time_fixed / 60 % 60; s = time_fixed % 60; }
    switch (cmos_idx & 0x7F) {
    case 0: return (uint32_t)s; case 2: return (uint32_t)m; case 4: return (uint32_t)h;
    case 6: return (uint32_t)tmv.tm_wday + 1; case 7: return (uint32_t)tmv.tm_mday; case 8: return (uint32_t)tmv.tm_mon + 1;
    case 9: return (uint32_t)tmv.tm_year % 100; case 0x0A: return 0; case 0x0B: return 0x06;    /* 24 hour, binary */
    default: return 0;
    }
}
void emu_set_time(int s) { time_fixed = s; }

/* --- AC97 sound card (PCI bus 0, device 4) --- */
#define NAM 0xC000u
#define NABM 0xC100u
static uint32_t pci_addr; static uint32_t pci_cmd = 0;
static uint16_t nam_reg[64]; static uint32_t bdbar; static uint8_t lvi, civ, cr; static uint32_t glob_cnt;
static uint32_t pci_cfg_read(int reg) {
    if (((pci_addr >> 8) & 0x00FFFFFFu) != (0x00u << 8 | 4u << 3 | 0u)) {            /* bus 0, dev 4, fn 0 only */
        if (((pci_addr >> 11) & 31) != 4 || ((pci_addr >> 16) & 255) != 0 || ((pci_addr >> 8) & 7) != 0) return 0xFFFFFFFFu;
    }
    switch (reg & 0xFC) {
    case 0x00: return 0x24158086u;                /* 82801AA AC97 */
    case 0x04: return pci_cmd;
    case 0x08: return 0x04010002u;                /* class: multimedia audio */
    case 0x10: return NAM | 1; case 0x14: return NABM | 1;
    case 0x2C: return 0x24158086u;
    default: return 0;
    }
}
static void ac97_run(void) {
    int16_t *pcm = malloc(4u << 20);
    if (!pcm) return;
    size_t n = 0, cap = (4u << 20) / 2;
    for (int i = 0; i <= lvi && i < 32; i++) {
        uint32_t addr = RD32(bdbar + (uint32_t)i * 8), cnt = RD16(bdbar + (uint32_t)i * 8 + 4);
        uint8_t *p = mptr(addr, cnt * 2);
        if (!p || n + cnt > cap) break;
        memcpy(pcm + n, p, cnt * 2); n += cnt;
    }
    if (pcm_cb && n) pcm_cb(pcm, (int)(n / 2), 48000);
    free(pcm);
}

static uint32_t port_in(uint32_t p, int sz) {
    uint32_t mask = sz == 4 ? 0xFFFFFFFFu : sz == 2 ? 0xFFFFu : 0xFFu, v = 0xFFFFFFFFu;
    if (p == 0x64) { int has = oq_h != oq_t; v = (uint32_t)((has ? 1 : 0) | (has && (outq[oq_h] & 0x100) ? 0x20 : 0)); }
    else if (p == 0x60) { if (oq_h != oq_t) { v = outq[oq_h] & 255; oq_h = (oq_h + 1) & 511; } else v = 0; }
    else if (p >= 0x1F0 && p <= 0x1F7) {
        switch (p - 0x1F0) {
        case 0: v = ata_data_in(sz); break; case 1: v = 0; break; case 2: v = ata_cnt; break; case 3: v = ata_lo; break;
        case 4: v = ata_mid; break; case 5: v = ata_hi; break; case 6: v = ata_head; break; default: v = ata_status;
        }
    } else if (p == 0x3F6) v = ata_status;
    else if (p == 0x71) v = cmos_read();
    else if (p == 0xCFC) v = pci_cfg_read((int)pci_addr) >> (8 * (pci_addr & 3));
    else if (p >= NAM && p < NAM + 0x100) v = nam_reg[(p - NAM) / 2 & 63] | (p == NAM + 0x26 ? 0x000F : 0);   /* power-down status: ready */
    else if (p >= NABM && p < NABM + 0x40) {
        switch (p - NABM) {
        case 0x30: v = glob_cnt & 2 ? 0x100 : 0; break;           /* primary codec ready */
        case 0x2C: v = glob_cnt; break;
        case 0x1B: v = cr; break; case 0x14: v = civ; break; case 0x15: v = lvi; break;
        case 0x16: v = 1; break;                                  /* DMA halted: the transfer is already handed to the host */
        default: v = 0;
        }
    }
    return v & mask;
}
static void port_out(uint32_t p, int sz, uint32_t v) {
    if (p == 0x64) {
        if (v == 0x20) oq_push(kbc_cfg, 0);
        else if (v == 0x60) kbc_expect_cfg = 1;
        else if (v == 0xD4) kbc_to_mouse = 1;
    } else if (p == 0x60) {
        if (kbc_expect_cfg) { kbc_cfg = (int)(v & 255); kbc_expect_cfg = 0; }
        else if (kbc_to_mouse) { kbc_to_mouse = 0; mouse_byte((int)(v & 255)); }
    } else if (p >= 0x1F0 && p <= 0x1F7) {
        switch (p - 0x1F0) {
        case 0: ata_data_out(v); break; case 1: ata_feat = (uint8_t)v; break; case 2: ata_cnt = (uint8_t)v; break;
        case 3: ata_lo = (uint8_t)v; break; case 4: ata_mid = (uint8_t)v; break; case 5: ata_hi = (uint8_t)v; break;
        case 6: ata_head = (uint8_t)v; break; default: ata_command((int)(v & 255));
        }
    } else if (p == 0x604 || p == 0xB004 || p == 0x4004) { if (sz >= 2 && (v & 0x2000)) state_ = EMU_OFF; }
    else if (p == 0x70) cmos_idx = (int)(v & 255);
    else if (p == 0xCF8) pci_addr = v;
    else if (p == 0xCFC) { if (((pci_addr >> 11) & 31) == 4 && (pci_addr & 0xFC) == 4) pci_cmd = v & 0xFFFF; }
    else if (p >= NAM && p < NAM + 0x100) nam_reg[(p - NAM) / 2 & 63] = (uint16_t)v;
    else if (p >= NABM && p < NABM + 0x40) {
        switch (p - NABM) {
        case 0x10: bdbar = v; break; case 0x15: lvi = (uint8_t)v; break;
        case 0x2C: glob_cnt = v; break;
        case 0x1B: if (v & 2) { cr = 0; civ = 0; } else { cr = (uint8_t)v; if (v & 1) ac97_run(); } break;
        }
    }
    (void)sz;
}

/* ------------------------------------------------------------------ CPU helpers */
static const uint8_t parity_tab[16] = {1,0,0,1,0,1,1,0,0,1,1,0,1,0,0,1};   /* even parity of a nibble */
static inline int par8(uint32_t v) { return parity_tab[v & 15] == parity_tab[(v >> 4) & 15]; }
#define MASK(sz) ((sz) == 4 ? 0xFFFFFFFFu : (sz) == 2 ? 0xFFFFu : 0xFFu)
#define MSB(sz) ((sz) == 4 ? 0x80000000u : (sz) == 2 ? 0x8000u : 0x80u)
static inline void setszp(uint32_t r, int sz) { zf = r == 0; sf = (r & MSB(sz)) != 0; pf = par8(r); }

static inline uint8_t fetch8(void) { uint8_t v = eip < RAM_SZ ? ram[eip] : 0; eip++; return v; }
static inline uint32_t fetch16(void) { uint32_t v = fetch8(); v |= (uint32_t)fetch8() << 8; return v; }
static inline uint32_t fetch32(void) { uint32_t v = fetch16(); v |= fetch16() << 16; return v; }

static inline uint32_t reg_get(int r, int sz) {
    if (sz == 4) return R[r];
    if (sz == 2) return R[r] & 0xFFFF;
    return r < 4 ? R[r] & 0xFF : (R[r - 4] >> 8) & 0xFF;
}
static inline void reg_set(int r, int sz, uint32_t v) {
    if (sz == 4) R[r] = v;
    else if (sz == 2) R[r] = (R[r] & 0xFFFF0000u) | (v & 0xFFFF);
    else if (r < 4) R[r] = (R[r] & 0xFFFFFF00u) | (v & 0xFF);
    else R[r - 4] = (R[r - 4] & 0xFFFF00FFu) | ((v & 0xFF) << 8);
}
typedef struct { int mod, reg, rm; uint32_t addr; } MR;
static void modrm(MR *m) {
    uint8_t b = fetch8();
    m->mod = b >> 6; m->reg = (b >> 3) & 7; m->rm = b & 7; m->addr = 0;
    if (m->mod == 3) return;
    uint32_t a = 0;
    if (m->rm == 4) {
        uint8_t sib = fetch8();
        int base = sib & 7, idx = (sib >> 3) & 7, sc = sib >> 6;
        if (base == 5 && m->mod == 0) a = fetch32(); else a = R[base];
        if (idx != 4) a += R[idx] << sc;
    } else if (m->rm == 5 && m->mod == 0) a = fetch32();
    else a = R[m->rm];
    if (m->mod == 1) a += (uint32_t)(int32_t)(int8_t)fetch8();
    else if (m->mod == 2) a += fetch32();
    m->addr = a;
}
static inline uint32_t rm_get(const MR *m, int sz) { return m->mod == 3 ? reg_get(m->rm, sz) : rdn(m->addr, sz); }
static inline void rm_set(const MR *m, int sz, uint32_t v) { if (m->mod == 3) reg_set(m->rm, sz, v); else wrn(m->addr, sz, v); }

static uint32_t alu(int op, uint32_t a, uint32_t b, int sz) {
    uint32_t mask = MASK(sz), msb = MSB(sz), r;
    uint64_t t;
    switch (op) {
    case 0: case 2: { uint32_t c = op == 2 ? (uint32_t)cf : 0; t = (uint64_t)a + b + c; r = (uint32_t)t & mask;
        cf = (int)((t >> (8 * sz)) & 1); of = ((a ^ r) & (b ^ r) & msb) != 0; break; }
    case 3: case 5: case 7: { uint32_t c = op == 3 ? (uint32_t)cf : 0; t = (uint64_t)a - b - c; r = (uint32_t)t & mask;
        cf = (uint64_t)a < (uint64_t)b + c; of = ((a ^ b) & (a ^ r) & msb) != 0; break; }
    case 1: r = a | b; cf = of = 0; break;
    case 4: r = a & b; cf = of = 0; break;
    default: r = a ^ b; cf = of = 0; break;
    }
    setszp(r, sz);
    return r;
}
static uint32_t shift(int op, uint32_t a, int cnt, int sz) {
    cnt &= 31;
    if (!cnt) return a;
    int bits = 8 * sz; uint32_t mask = MASK(sz), msb = MSB(sz), r = 0;
    switch (op) {
    case 4: case 6:
        cf = cnt <= bits ? (int)((a >> (bits - cnt)) & 1) : 0;
        r = cnt >= bits ? 0 : (a << cnt) & mask;
        of = ((r & msb) != 0) ^ cf; break;
    case 5:
        cf = (int)((a >> (cnt - 1)) & 1); r = cnt >= bits ? 0 : a >> cnt; of = (a & msb) != 0; break;
    case 7: {
        int32_t s = sz == 4 ? (int32_t)a : sz == 2 ? (int32_t)(int16_t)a : (int32_t)(int8_t)a;
        cf = (int)(((uint32_t)s >> (cnt - 1)) & 1); r = (uint32_t)(s >> cnt) & mask; of = 0; break; }
    case 0: { cnt %= bits; r = cnt ? ((a << cnt) | (a >> (bits - cnt))) & mask : a; cf = (int)(r & 1); of = ((r & msb) != 0) ^ cf; return r; }
    case 1: { cnt %= bits; r = cnt ? ((a >> cnt) | (a << (bits - cnt))) & mask : a; cf = (r & msb) != 0; of = ((r & msb) != 0) ^ ((r & (msb >> 1)) != 0); return r; }
    default: fail("unsupported shift", eip, op); return a;
    }
    setszp(r, sz);
    return r;
}
static int cond(int c) {
    switch (c & 15) {
    case 0: return of; case 1: return !of; case 2: return cf; case 3: return !cf; case 4: return zf; case 5: return !zf;
    case 6: return cf || zf; case 7: return !cf && !zf; case 8: return sf; case 9: return !sf; case 10: return pf; case 11: return !pf;
    case 12: return sf != of; case 13: return sf == of; case 14: return zf || sf != of; default: return !zf && sf == of;
    }
}
static uint32_t get_eflags(void) { return 2u | (uint32_t)cf | ((uint32_t)pf << 2) | ((uint32_t)zf << 6) | ((uint32_t)sf << 7) | ((uint32_t)iff << 9) | ((uint32_t)df << 10) | ((uint32_t)of << 11); }
static void set_eflags(uint32_t f) { cf = f & 1; pf = (f >> 2) & 1; zf = (f >> 6) & 1; sf = (f >> 7) & 1; iff = (f >> 9) & 1; df = (f >> 10) & 1; of = (f >> 11) & 1; }
static inline void push32(uint32_t v) { R[ESP] -= 4; wrn(R[ESP], 4, v); }
static inline uint32_t pop32(void) { uint32_t v = RD32(R[ESP]); R[ESP] += 4; return v; }

/* ------------------------------------------------------------------ x87 (a subset, in double precision) */
#define ST(i) fst[(ftop + (i)) & 7]
static void fpush(double v) { ftop = (ftop - 1) & 7; fst[ftop] = v; }
static double fpop(void) { double v = fst[ftop]; ftop = (ftop + 1) & 7; return v; }
static double farith(int op, double a, double b) {
    switch (op) { case 0: return a + b; case 1: return a * b; case 4: return a - b; case 5: return b - a; case 6: return a / b; default: return b / a; }
}
static double fround(double v) {
    switch ((fcw >> 10) & 3) { case 0: return rint(v); case 1: return floor(v); case 2: return ceil(v); default: return trunc(v); }
}
static uint32_t f2i32(double v) { v = fround(v); return v >= -2147483648.0 && v < 2147483648.0 ? (uint32_t)(int32_t)v : 0x80000000u; }
static void fcompare(double a, double b, int setflags) {
    if (a != a || b != b) { if (setflags) { zf = pf = cf = 1; } else fsw = (uint16_t)((fsw & ~0x4500) | 0x4500); }
    else if (a > b) { if (setflags) zf = pf = cf = 0; else fsw &= (uint16_t)~0x4500; }
    else if (a < b) { if (setflags) { zf = pf = 0; cf = 1; } else fsw = (uint16_t)((fsw & ~0x4500) | 0x0100); }
    else { if (setflags) { zf = 1; pf = cf = 0; } else fsw = (uint16_t)((fsw & ~0x4500) | 0x4000); }
    if (setflags) of = sf = 0;
}
static int fpu(int op) {
    MR m; modrm(&m);
    int r = m.reg;
    if (m.mod != 3) {                                               /* memory operand */
        switch (op) {
        case 0xD8: { float f; uint32_t u = RD32(m.addr); memcpy(&f, &u, 4);
            if (r == 2 || r == 3) { fcompare(ST(0), f, 0); if (r == 3) fpop(); } else ST(0) = farith(r, ST(0), f); return 1; }
        case 0xDC: { double d; uint64_t u = (uint64_t)RD32(m.addr) | ((uint64_t)RD32(m.addr + 4) << 32); memcpy(&d, &u, 8);
            if (r == 2 || r == 3) { fcompare(ST(0), d, 0); if (r == 3) fpop(); } else ST(0) = farith(r, ST(0), d); return 1; }
        case 0xDA: ST(0) = farith(r, ST(0), (double)(int32_t)RD32(m.addr)); return 1;
        case 0xDE: ST(0) = farith(r, ST(0), (double)(int16_t)RD16(m.addr)); return 1;
        case 0xD9:
            if (r == 0) { float f; uint32_t u = RD32(m.addr); memcpy(&f, &u, 4); fpush(f); return 1; }
            if (r == 2 || r == 3) { float f = (float)ST(0); uint32_t u; memcpy(&u, &f, 4); wrn(m.addr, 4, u); if (r == 3) fpop(); return 1; }
            if (r == 5) { fcw = (uint16_t)RD16(m.addr); return 1; }
            if (r == 7) { wrn(m.addr, 2, fcw); return 1; }
            break;
        case 0xDB:
            if (r == 0) { fpush((double)(int32_t)RD32(m.addr)); return 1; }
            if (r == 2 || r == 3) { wrn(m.addr, 4, f2i32(ST(0))); if (r == 3) fpop(); return 1; }
            break;
        case 0xDD:
            if (r == 0) { double d; uint64_t u = (uint64_t)RD32(m.addr) | ((uint64_t)RD32(m.addr + 4) << 32); memcpy(&d, &u, 8); fpush(d); return 1; }
            if (r == 2 || r == 3) { double d = ST(0); uint64_t u; memcpy(&u, &d, 8); wrn(m.addr, 4, (uint32_t)u); wrn(m.addr + 4, 4, (uint32_t)(u >> 32)); if (r == 3) fpop(); return 1; }
            if (r == 7) { wrn(m.addr, 2, (uint32_t)(ftop << 11) | (fsw & 0x4500)); return 1; }
            break;
        case 0xDF:
            if (r == 0) { fpush((double)(int16_t)RD16(m.addr)); return 1; }
            if (r == 2 || r == 3) { double v = fround(ST(0)); wrn(m.addr, 2, v >= -32768.0 && v < 32768.0 ? (uint32_t)(int32_t)v & 0xFFFF : 0x8000); if (r == 3) fpop(); return 1; }
            if (r == 5) { double v = (double)(int64_t)((uint64_t)RD32(m.addr) | ((uint64_t)RD32(m.addr + 4) << 32)); fpush(v); return 1; }
            if (r == 7) { double v = fround(ST(0)); int64_t q = fabs(v) < 9.2e18 ? (int64_t)v : INT64_MIN; wrn(m.addr, 4, (uint32_t)q); wrn(m.addr + 4, 4, (uint32_t)((uint64_t)q >> 32)); fpop(); return 1; }
            break;
        }
        return 0;
    }
    int i = m.rm;
    switch (op) {
    case 0xD8:
        if (r == 2 || r == 3) { fcompare(ST(0), ST(i), 0); if (r == 3) fpop(); } else ST(0) = farith(r, ST(0), ST(i));
        return 1;
    case 0xDC: ST(i) = farith(r == 4 ? 5 : r == 5 ? 4 : r == 6 ? 7 : r == 7 ? 6 : r, ST(i), ST(0)); return 1;
    case 0xDE:
        if (r == 3 && i == 1) { fcompare(ST(0), ST(1), 0); fpop(); fpop(); return 1; }          /* fcompp */
        ST(i) = farith(r == 4 ? 5 : r == 5 ? 4 : r == 6 ? 7 : r == 7 ? 6 : r, ST(i), ST(0)); fpop(); return 1;
    case 0xD9:
        if (r == 0) { fpush(ST(i)); return 1; }
        if (r == 1) { double t = ST(0); ST(0) = ST(i); ST(i) = t; return 1; }
        if (r == 2) return 1;                                                                    /* fnop */
        if (r == 4) { if (i == 0) ST(0) = -ST(0); else if (i == 1) ST(0) = fabs(ST(0)); else if (i == 4) fcompare(ST(0), 0.0, 0); else return 0; return 1; }
        if (r == 5) { if (i == 0) fpush(1.0); else if (i == 6) fpush(0.0); else return 0; return 1; }
        if (r == 7) { if (i == 2) ST(0) = sqrt(ST(0)); else if (i == 4) ST(0) = fround(ST(0)); else return 0; return 1; }
        return 0;
    case 0xDA:
        if (r == 5 && i == 1) { fcompare(ST(0), ST(1), 0); fpop(); fpop(); return 1; }          /* fucompp */
        if (r <= 3) { int c = r == 0 ? cf : r == 1 ? zf : r == 2 ? (cf || zf) : pf; if (c) ST(0) = ST(i); return 1; }
        return 0;
    case 0xDB:
        if (r <= 3) { int c = r == 0 ? !cf : r == 1 ? !zf : r == 2 ? (!cf && !zf) : !pf; if (c) ST(0) = ST(i); return 1; }
        if (r == 4) { if (i == 3) { ftop = 0; fcw = 0x37F; fsw = 0; } return i == 3 || i == 2; }   /* fninit / fnclex */
        if (r == 5 || r == 6) { fcompare(ST(0), ST(i), 1); return 1; }                           /* fucomi / fcomi */
        return 0;
    case 0xDD:
        if (r == 2) { ST(i) = ST(0); return 1; }
        if (r == 3) { ST(i) = ST(0); fpop(); return 1; }
        if (r == 4) { fcompare(ST(0), ST(i), 0); return 1; }
        if (r == 5) { fcompare(ST(0), ST(i), 0); fpop(); return 1; }
        if (r == 0) return 1;                                                                    /* ffree */
        return 0;
    case 0xDF:
        if (r == 4 && i == 0) { R[EAX] = (R[EAX] & 0xFFFF0000u) | (uint32_t)(ftop << 11) | (fsw & 0x4500); return 1; }
        if (r == 5 || r == 6) { fcompare(ST(0), ST(i), 1); fpop(); return 1; }                  /* fucomip / fcomip */
        return 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ interrupts and the main loop */
void emu_irq0(void) { pending_irq = 1; if (state_ == EMU_IDLE) state_ = EMU_RUNNING; }

static void deliver_irq(void) {
    uint32_t g = idt_base + 0x20 * 8;
    uint32_t lo = RD32(g), hi = RD32(g + 4);
    uint32_t target = (lo & 0xFFFF) | (hi & 0xFFFF0000u);
    push32(get_eflags()); push32(0x08); push32(eip);
    iff = 0; eip = target; pending_irq = 0;
}

static void movs_stos(int op, int sz, int rep) {
    uint32_t cnt = rep ? R[ECX] : 1;
    int step = df ? -sz : sz;
    if (rep && !cnt) return;
    if (!df && cnt) {                                               /* fast paths */
        uint32_t bytes = cnt * (uint32_t)sz;
        uint8_t *d = mptr(R[EDI], bytes);
        if (op == 0xAA || op == 0xAB) {
            if (d) {
                uint32_t v = R[EAX];
                if (sz == 1) memset(d, (int)(v & 255), bytes);
                else if (sz == 4 && v == 0) memset(d, 0, bytes);
                else if (sz == 4) { for (uint32_t i = 0; i < cnt; i++) memcpy(d + 4 * i, &v, 4); }
                else { for (uint32_t i = 0; i < cnt; i++) memcpy(d + 2 * i, &v, 2); }
                R[EDI] += bytes; if (rep) R[ECX] = 0; return;
            }
        } else {
            uint8_t *s = mptr(R[ESI], bytes);
            if (d && s && (d + bytes <= s || s + bytes <= d)) { memcpy(d, s, bytes); R[EDI] += bytes; R[ESI] += bytes; if (rep) R[ECX] = 0; return; }
        }
    }
    while (cnt--) {
        if (op == 0xAA || op == 0xAB) wrn(R[EDI], sz, R[EAX]);
        else { wrn(R[EDI], sz, rdn(R[ESI], sz)); R[ESI] += (uint32_t)step; }
        R[EDI] += (uint32_t)step;
        if (rep) R[ECX]--;
    }
}

static int exec_one(void) {
    uint32_t start = eip;
    int opsz = 4, rep = 0;
    uint8_t op;
    for (;;) {
        op = fetch8();
        if (op == 0x66) opsz = 2;
        else if (op == 0xF3 || op == 0xF2) rep = 1;
        else if (op == 0xF0 || op == 0x2E || op == 0x36 || op == 0x3E || op == 0x26 || op == 0x64 || op == 0x65) {}
        else break;
    }
    MR m;
    if (op < 0x40 && (op & 7) < 6) {                                 /* the 8 classic ALU ops, 6 forms each */
        int a = op >> 3, form = op & 7, sz = (form & 1) ? opsz : 1;
        uint32_t x, y;
        if (form < 4) {
            modrm(&m);
            if (form < 2) { x = rm_get(&m, sz); y = reg_get(m.reg, sz); uint32_t r = alu(a, x, y, sz); if (a != 7) rm_set(&m, sz, r); }
            else { x = reg_get(m.reg, sz); y = rm_get(&m, sz); uint32_t r = alu(a, x, y, sz); if (a != 7) reg_set(m.reg, sz, r); }
        } else {
            y = sz == 1 ? fetch8() : sz == 2 ? fetch16() : fetch32();
            x = reg_get(EAX, sz); uint32_t r = alu(a, x, y, sz); if (a != 7) reg_set(EAX, sz, r);
        }
        return 1;
    }
    if (op >= 0x40 && op <= 0x4F) {                                  /* inc / dec */
        int r = op & 7, sz = opsz; uint32_t a = reg_get(r, sz), v;
        if (op < 0x48) { v = (a + 1) & MASK(sz); of = v == MSB(sz); } else { v = (a - 1) & MASK(sz); of = a == MSB(sz); }
        reg_set(r, sz, v); setszp(v, sz); return 1;
    }
    if (op >= 0x50 && op <= 0x57) { push32(R[op & 7]); return 1; }
    if (op >= 0x58 && op <= 0x5F) { uint32_t v = pop32(); R[op & 7] = v; return 1; }
    if (op >= 0x70 && op <= 0x7F) { int8_t d = (int8_t)fetch8(); if (cond(op)) eip += (uint32_t)(int32_t)d; return 1; }
    if (op >= 0x91 && op <= 0x97) { uint32_t t = reg_get(op & 7, opsz); reg_set(op & 7, opsz, reg_get(EAX, opsz)); reg_set(EAX, opsz, t); return 1; }
    if (op >= 0xB0 && op <= 0xB7) { reg_set(op & 7, 1, fetch8()); return 1; }
    if (op >= 0xB8 && op <= 0xBF) { reg_set(op & 7, opsz, opsz == 2 ? fetch16() : fetch32()); return 1; }
    if (op >= 0xD8 && op <= 0xDF) { if (!fpu(op)) return fail("unsupported x87 instruction", start, op); return 1; }
    switch (op) {
    case 0x68: push32(fetch32()); return 1;
    case 0x6A: push32((uint32_t)(int32_t)(int8_t)fetch8()); return 1;
    case 0x69: case 0x6B: {
        modrm(&m); uint32_t b = rm_get(&m, opsz);
        int32_t imm = op == 0x6B ? (int32_t)(int8_t)fetch8() : opsz == 2 ? (int32_t)(int16_t)fetch16() : (int32_t)fetch32();
        int32_t a = opsz == 2 ? (int16_t)b : (int32_t)b; int64_t p = (int64_t)a * imm;
        reg_set(m.reg, opsz, (uint32_t)p); cf = of = opsz == 2 ? p != (int16_t)p : p != (int32_t)p; return 1; }
    case 0x80: case 0x81: case 0x83: {
        int sz = op == 0x80 ? 1 : opsz; modrm(&m);
        uint32_t imm = op == 0x81 ? (sz == 2 ? fetch16() : fetch32()) : (op == 0x80 ? fetch8() : ((uint32_t)(int32_t)(int8_t)fetch8() & MASK(sz)));
        uint32_t x = rm_get(&m, sz), r = alu(m.reg, x, imm & MASK(sz), sz); if (m.reg != 7) rm_set(&m, sz, r); return 1; }
    case 0x84: case 0x85: { int sz = op == 0x84 ? 1 : opsz; modrm(&m); alu(4, rm_get(&m, sz), reg_get(m.reg, sz), sz); return 1; }
    case 0x86: case 0x87: { int sz = op == 0x86 ? 1 : opsz; modrm(&m); uint32_t a = rm_get(&m, sz), b = reg_get(m.reg, sz); rm_set(&m, sz, b); reg_set(m.reg, sz, a); return 1; }
    case 0x88: case 0x89: { int sz = op == 0x88 ? 1 : opsz; modrm(&m); rm_set(&m, sz, reg_get(m.reg, sz)); return 1; }
    case 0x8A: case 0x8B: { int sz = op == 0x8A ? 1 : opsz; modrm(&m); reg_set(m.reg, sz, rm_get(&m, sz)); return 1; }
    case 0x8D: modrm(&m); reg_set(m.reg, opsz, m.addr); return 1;
    case 0x8F: { modrm(&m); uint32_t v = pop32(); rm_set(&m, 4, v); return 1; }
    case 0x90: return 1;
    case 0x98: if (opsz == 2) reg_set(EAX, 2, (uint32_t)(int32_t)(int8_t)R[EAX]); else R[EAX] = (uint32_t)(int32_t)(int16_t)R[EAX]; return 1;
    case 0x99: if (opsz == 2) reg_set(EDX, 2, (R[EAX] & 0x8000) ? 0xFFFF : 0); else R[EDX] = (R[EAX] & 0x80000000u) ? 0xFFFFFFFFu : 0; return 1;
    case 0x9C: push32(get_eflags()); return 1;
    case 0x9D: set_eflags(pop32()); return 1;
    case 0xA0: reg_set(EAX, 1, RD8(fetch32())); return 1;
    case 0xA1: reg_set(EAX, opsz, rdn(fetch32(), opsz)); return 1;
    case 0xA2: wrn(fetch32(), 1, R[EAX]); return 1;
    case 0xA3: wrn(fetch32(), opsz, R[EAX]); return 1;
    case 0xA4: movs_stos(0xA4, 1, rep); return 1;
    case 0xA5: movs_stos(0xA5, opsz, rep); return 1;
    case 0xA8: alu(4, reg_get(EAX, 1), fetch8(), 1); return 1;
    case 0xA9: alu(4, reg_get(EAX, opsz), opsz == 2 ? fetch16() : fetch32(), opsz); return 1;
    case 0xAA: movs_stos(0xAA, 1, rep); return 1;
    case 0xAB: movs_stos(0xAB, opsz, rep); return 1;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int sz = (op & 1) ? opsz : 1; modrm(&m);
        int cnt = op <= 0xC1 ? fetch8() : (op <= 0xD1 ? 1 : (int)(R[ECX] & 255));
        uint32_t r = shift(m.reg, rm_get(&m, sz), cnt, sz); if (state_ == EMU_ERROR) return 0; rm_set(&m, sz, r); return 1; }
    case 0xC2: { uint32_t n = fetch16(); eip = pop32(); R[ESP] += n; return 1; }
    case 0xC3: eip = pop32(); return 1;
    case 0xC6: case 0xC7: { int sz = op == 0xC6 ? 1 : opsz; modrm(&m); uint32_t v = sz == 1 ? fetch8() : sz == 2 ? fetch16() : fetch32(); rm_set(&m, sz, v); return 1; }
    case 0xC9: R[ESP] = R[EBP]; R[EBP] = pop32(); return 1;
    case 0xCC: return fail("int3 executed", start, op);
    case 0xCF: { uint32_t ne = pop32(); pop32(); uint32_t fl = pop32(); eip = ne; set_eflags(fl); return 1; }
    case 0xE4: reg_set(EAX, 1, port_in(fetch8(), 1)); return 1;
    case 0xE5: { uint32_t p = fetch8(); reg_set(EAX, opsz, port_in(p, opsz)); return 1; }
    case 0xE6: { uint32_t p = fetch8(); port_out(p, 1, R[EAX] & 255); return 1; }
    case 0xE7: { uint32_t p = fetch8(); port_out(p, opsz, R[EAX] & MASK(opsz)); return 1; }
    case 0xE8: { uint32_t d = fetch32(); push32(eip); eip += d; return 1; }
    case 0xE9: { uint32_t d = fetch32(); eip += d; return 1; }
    case 0xEB: { int8_t d = (int8_t)fetch8(); eip += (uint32_t)(int32_t)d; return 1; }
    case 0xEC: reg_set(EAX, 1, port_in(R[EDX] & 0xFFFF, 1)); return 1;
    case 0xED: reg_set(EAX, opsz, port_in(R[EDX] & 0xFFFF, opsz)); return 1;
    case 0xEE: port_out(R[EDX] & 0xFFFF, 1, R[EAX] & 255); return 1;
    case 0xEF: port_out(R[EDX] & 0xFFFF, opsz, R[EAX] & MASK(opsz)); return 1;
    case 0x6D: { uint32_t n = rep ? R[ECX] : 1; while (n--) { wrn(R[EDI], opsz, port_in(R[EDX] & 0xFFFF, opsz)); R[EDI] += (uint32_t)(df ? -opsz : opsz); if (rep) R[ECX]--; } return 1; }
    case 0x6F: { uint32_t n = rep ? R[ECX] : 1; while (n--) { port_out(R[EDX] & 0xFFFF, opsz, rdn(R[ESI], opsz)); R[ESI] += (uint32_t)(df ? -opsz : opsz); if (rep) R[ECX]--; } return 1; }
    case 0xF4: if (iff) state_ = EMU_IDLE; else return fail("hlt with interrupts off", start, op); return 1;
    case 0xF5: cf = !cf; return 1;
    case 0xF8: cf = 0; return 1;
    case 0xF9: cf = 1; return 1;
    case 0xFA: iff = 0; return 1;
    case 0xFB: iff = 1; return 1;
    case 0xFC: df = 0; return 1;
    case 0xFD: df = 1; return 1;
    case 0xF6: case 0xF7: {
        int sz = op == 0xF6 ? 1 : opsz; modrm(&m);
        uint32_t v = rm_get(&m, sz), mask = MASK(sz);
        switch (m.reg) {
        case 0: case 1: alu(4, v, sz == 1 ? fetch8() : sz == 2 ? fetch16() : fetch32(), sz); return 1;
        case 2: rm_set(&m, sz, ~v & mask); return 1;
        case 3: { uint32_t r = (0u - v) & mask; cf = v != 0; of = v == MSB(sz); setszp(r, sz); rm_set(&m, sz, r); return 1; }
        case 4: case 5: {
            int sg = m.reg == 5; int64_t p; uint64_t up;
            if (sz == 4) { if (sg) p = (int64_t)(int32_t)R[EAX] * (int32_t)v, up = (uint64_t)p; else up = (uint64_t)R[EAX] * v, p = (int64_t)up;
                R[EAX] = (uint32_t)up; R[EDX] = (uint32_t)(up >> 32); cf = of = sg ? p != (int32_t)p : R[EDX] != 0; }
            else if (sz == 2) { if (sg) p = (int64_t)(int16_t)R[EAX] * (int16_t)v; else p = (int64_t)((R[EAX] & 0xFFFF) * (v & 0xFFFF));
                reg_set(EAX, 2, (uint32_t)p); reg_set(EDX, 2, (uint32_t)((uint64_t)p >> 16)); cf = of = sg ? p != (int16_t)p : (p >> 16) != 0; }
            else { if (sg) p = (int64_t)(int8_t)R[EAX] * (int8_t)v; else p = (int64_t)((R[EAX] & 0xFF) * (v & 0xFF));
                reg_set(EAX, 2, (uint32_t)p); cf = of = sg ? p != (int8_t)p : (p >> 8) != 0; }
            return 1; }
        default: {
            int sg = m.reg == 7;
            if (!v) return fail("divide by zero", start, op);
            if (sz == 4) {
                if (sg) { int64_t n = (int64_t)(((uint64_t)R[EDX] << 32) | R[EAX]); int64_t d = (int32_t)v;
                    if (d == -1 && n == INT64_MIN) return fail("divide overflow", start, op);
                    int64_t q = n / d, rem = n % d; if (q != (int32_t)q) return fail("divide overflow", start, op); R[EAX] = (uint32_t)q; R[EDX] = (uint32_t)rem; }
                else { uint64_t n = ((uint64_t)R[EDX] << 32) | R[EAX]; uint64_t q = n / v, rem = n % v; if (q > 0xFFFFFFFFu) return fail("divide overflow", start, op); R[EAX] = (uint32_t)q; R[EDX] = (uint32_t)rem; }
            } else if (sz == 2) {
                if (sg) { int32_t n = (int32_t)(((R[EDX] & 0xFFFF) << 16) | (R[EAX] & 0xFFFF)); int32_t d = (int16_t)v; int32_t q = n / d, rem = n % d;
                    if (q != (int16_t)q) return fail("divide overflow", start, op);
                    reg_set(EAX, 2, (uint32_t)q); reg_set(EDX, 2, (uint32_t)rem); }
                else { uint32_t n = ((R[EDX] & 0xFFFF) << 16) | (R[EAX] & 0xFFFF); uint32_t q = n / v, rem = n % v; if (q > 0xFFFF) return fail("divide overflow", start, op); reg_set(EAX, 2, q); reg_set(EDX, 2, rem); }
            } else {
                if (sg) { int32_t n = (int16_t)R[EAX]; int32_t d = (int8_t)v; int32_t q = n / d, rem = n % d; if (q != (int8_t)q) return fail("divide overflow", start, op); reg_set(EAX, 1, (uint32_t)q); reg_set(4, 1, (uint32_t)rem); }
                else { uint32_t n = R[EAX] & 0xFFFF; uint32_t q = n / v, rem = n % v; if (q > 0xFF) return fail("divide overflow", start, op); reg_set(EAX, 1, q); reg_set(4, 1, rem); }
            }
            return 1; }
        } }
    case 0xFE: case 0xFF: {
        int sz = op == 0xFE ? 1 : opsz; modrm(&m);
        if (m.reg <= 1) { uint32_t a = rm_get(&m, sz), v; if (m.reg == 0) { v = (a + 1) & MASK(sz); of = v == MSB(sz); } else { v = (a - 1) & MASK(sz); of = a == MSB(sz); } rm_set(&m, sz, v); setszp(v, sz); return 1; }
        if (op == 0xFF) {
            if (m.reg == 2) { uint32_t t = rm_get(&m, 4); push32(eip); eip = t; return 1; }
            if (m.reg == 4) { eip = rm_get(&m, 4); return 1; }
            if (m.reg == 6) { push32(rm_get(&m, 4)); return 1; }
        }
        return fail("unsupported FE/FF form", start, op); }
    case 0x0F: {
        uint8_t o2 = fetch8();
        if (o2 >= 0x40 && o2 <= 0x4F) { modrm(&m); uint32_t v = rm_get(&m, opsz); if (cond(o2)) reg_set(m.reg, opsz, v); return 1; }
        if (o2 >= 0x80 && o2 <= 0x8F) { uint32_t d = fetch32(); if (cond(o2)) eip += d; return 1; }
        if (o2 >= 0x90 && o2 <= 0x9F) { modrm(&m); rm_set(&m, 1, cond(o2)); return 1; }
        switch (o2) {
        case 0x1F: modrm(&m); return 1;                                                  /* multi-byte nop */
        case 0x01: modrm(&m); if (m.reg == 3 && m.mod != 3) { idt_limit = RD16(m.addr); idt_base = RD32(m.addr + 2); return 1; } return fail("unsupported 0F 01", start, o2);
        case 0xA2: {
            uint32_t leaf = R[EAX]; static const char brand[] = "XPi virtual x86 (emulated on ARM)      ";
            R[EAX] = R[EBX] = R[ECX] = R[EDX] = 0;
            if (leaf == 0x80000000u) R[EAX] = 0x80000004u;
            else if (leaf >= 0x80000002u && leaf <= 0x80000004u) {
                uint32_t w[4]; memcpy(w, brand + 16 * (leaf - 0x80000002u), 16);
                R[EAX] = w[0]; R[EBX] = w[1]; R[ECX] = w[2]; R[EDX] = w[3];
            }
            return 1; }
        case 0xA3: case 0xBA: {
            uint32_t bit; modrm(&m);
            if (o2 == 0xBA) { bit = fetch8(); if (m.reg != 4) return fail("unsupported BA group", start, o2); }
            else bit = reg_get(m.reg, opsz);
            uint32_t v;
            if (m.mod == 3) { v = reg_get(m.rm, opsz); cf = (v >> (bit & (8u * (uint32_t)opsz - 1))) & 1; }
            else { uint32_t a = m.addr + (o2 == 0xA3 ? (uint32_t)((int32_t)bit >> 3) & ~3u : 0); v = RD32(a); cf = (v >> (bit & 31)) & 1; }
            return 1; }
        case 0xAF: { modrm(&m); uint32_t b = rm_get(&m, opsz), a = reg_get(m.reg, opsz);
            int64_t p = opsz == 2 ? (int64_t)(int16_t)a * (int16_t)b : (int64_t)(int32_t)a * (int32_t)b;
            reg_set(m.reg, opsz, (uint32_t)p); cf = of = opsz == 2 ? p != (int16_t)p : p != (int32_t)p; return 1; }
        case 0xB6: modrm(&m); reg_set(m.reg, opsz, rm_get(&m, 1)); return 1;
        case 0xB7: modrm(&m); reg_set(m.reg, opsz, rm_get(&m, 2)); return 1;
        case 0xBE: modrm(&m); reg_set(m.reg, opsz, (uint32_t)(int32_t)(int8_t)rm_get(&m, 1)); return 1;
        case 0xBF: modrm(&m); reg_set(m.reg, opsz, (uint32_t)(int32_t)(int16_t)rm_get(&m, 2)); return 1;
        }
        return fail("unsupported two-byte opcode", start, o2); }
    }
    return fail("unsupported opcode", start, op);
}

long emu_run(long maxn) {
    long n = 0;
    if (state_ != EMU_RUNNING && !(state_ == EMU_IDLE && pending_irq && iff)) return 0;
    state_ = EMU_RUNNING;
    while (n < maxn && state_ == EMU_RUNNING) {
        if (pending_irq && iff) deliver_irq();
        if (!exec_one() && state_ == EMU_ERROR) break;
        n++;
    }
    total_insns += (unsigned long)n;
    return n;
}

int emu_init(uint8_t *d, uint32_t bytes, int w, int h, emu_disk_write_cb dw, emu_pcm_cb pcm) {
    free(ram); free(fbm);
    ram = calloc(RAM_SZ, 1);
    fb_w = (uint32_t)w; fb_h = (uint32_t)h; fb_bytes = fb_w * fb_h * 4;
    fbm = calloc(1, fb_bytes);
    if (!ram || !fbm || bytes < (KERNEL_LBA + 1) * 512) return -1;
    disk = d; disk_sectors = bytes / 512; disk_cb = dw; pcm_cb = pcm;
    uint32_t klen = (SAVE_LBA - KERNEL_LBA) * 512;
    if (klen > bytes - KERNEL_LBA * 512) klen = bytes - KERNEL_LBA * 512;
    memcpy(ram + 0x100000, disk + KERNEL_LBA * 512, klen);
    uint32_t bi[6] = {0x38695058u, FB_BASE, fb_w * 4, fb_w, fb_h, 32};     /* what stage 2 would have left at 0x500 */
    memcpy(ram + 0x500, bi, sizeof bi);
    memset(R, 0, sizeof R); R[ESP] = 0x90000;
    eip = 0x100000; cf = pf = zf = sf = of = df = iff = 0;
    pending_irq = 0; state_ = EMU_RUNNING; errbuf[0] = 0;
    oq_h = oq_t = 0; kbc_cfg = 0x45; mouse_stream = 0; mouse_id = 0; mpx = mpy = -1;
    ata_mode = 0; ata_status = 0x50; ata_head = 0xE0; ata_feat = ata_cnt = ata_lo = ata_mid = ata_hi = 0; ata_pos = ata_left = 0; ata_lba_cur = 0;
    ftop = 0; fcw = 0x37F; fsw = 0; fb_gen = 1; bdbar = 0; glob_cnt = 0; cr = 0;
    return 0;
}
