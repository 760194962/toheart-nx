/* toheart-nx — ToHeart (Leaf, 1997, PC) engine reimplementation, SDL2.
 *
 * v0.2: runs the scenario bytecode from the start of the game: backgrounds,
 * event CGs, character sprites, messages, both kinds of choices.
 * Transitions are instant and music/sound effects are not played yet.
 */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include "pak.h"
#include "disc.h"
#include "formats.h"
#include "text.h"
#include "vm.h"
#include "audio.h"

#ifdef __SWITCH__
#include <switch.h>
#define DATA_DIR "sdmc:/switch/toheart"
#else
#define DATA_DIR "."
#endif

#define W 640
#define H 480
#define TEXT_X 16
#define TEXT_Y 10

static Pak dat, scnpak;
static uint8_t *font; static int font_count;
static uint8_t *chr_pal; static size_t chr_pal_len;

/* layers: clean background -> back (bg + characters) -> screen (what 45 showed)
 * -> text overlay (not affected by the message dimming) */
static uint32_t clean[W * H], back[W * H], screen[W * H], fb[W * H];
static uint32_t textl[W * H];            /* 0 = transparent */
static int cur_bg = -1;

/* Display palette state (0x436F87): what the player sees is the screen through
 * a palette that can be black, normal, white or dimmed to 2/3 (text colours
 * 0xE4+ are not dimmed). Fades interpolate linearly between two states. */
enum { D_BLACK, D_NORMAL, D_WHITE, D_DIM };
static int disp = D_BLACK, disp_from = D_BLACK;
static uint32_t anim_start, anim_dur;          /* anim_dur 0 = no animation */
static uint32_t now_ms;

typedef struct { int id; int order; } Slot;
static Slot slots[6];
static int slot_order;

static Vm vm;
static TextState ts;
static Scn *msg_scn;                      /* script whose block 1 holds the messages */
static int show_info = 1;
static char last_trace[96];

/* ---------------- drawing helpers ---------------- */

static uint32_t rgb(int r, int g, int b) { return 0xFF000000u | r << 16 | g << 8 | b; }


static void glyph_to(uint32_t *dst, int g, int x, int y, uint32_t color) {
    if (g < 0 || g >= font_count) return;
    const uint8_t *gl = font + g * 72;
    for (int yy = 0; yy < 24; yy++) {
        int py = y + yy;
        if (py < 0 || py >= H) continue;
        uint32_t row = ((uint32_t)gl[yy * 3] << 16) | (gl[yy * 3 + 1] << 8) | gl[yy * 3 + 2];
        for (int xx = 0; xx < 24; xx++) {
            int px = x + xx;
            if (px >= 0 && px < W && (row & (0x800000u >> xx))) dst[py * W + px] = color;
        }
    }
}

/* text colours 0xE4-0xEB (0x403430; 0xE6 is set twice, 127 then 159) */
static const uint32_t TEXT_PAL[8] = {
    0xFF000000, 0xFFFFFFFF, 0xFF9F9F9F, 0xFF3F3F3F, 0xFFFF0000, 0xFF007FFF, 0xFF00FF00, 0xFFFFFF00,
};
static uint32_t pal_text(int idx) { return idx >= 0xE4 && idx <= 0xEB ? TEXT_PAL[idx - 0xE4] : 0xFFFFFFFF; }
/* 0x414540: per pixel the shadow at (+2,+2), then the pixel, rows top to bottom --
 * the same as all shadows first */
static void glyph_cb(void *ctx, int g, int x, int y, int colour, int shadow) {
    (void)ctx;
    if (shadow >= 0) glyph_to(textl, g, x + 2, y + 2, pal_text(shadow));
    if (colour >= 0) glyph_to(textl, g, x, y, pal_text(colour));
}

/* the five names of the hero (codes D1-F2), 6 glyph values each: from the
 * system save LVNS3_99.SAV at 0xB4 (0x405060); these are the defaults on the CD */
static uint16_t names[30] = {
    0x69B, 0x672, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,  0x9EF, 0x6E0, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
    0x0AB, 0x0BB, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,  0x05A, 0x06A, 0x064, 0x046, 0xFFFF, 0xFFFF,
    0x0AB, 0x0BB, 0x0B5, 0x097, 0xFFFF, 0xFFFF,
};

static int chan(int state, int c, int is_text) {
    switch (state) {
    case D_BLACK: return 0;
    case D_WHITE: return 255;
    case D_DIM:   return is_text ? c : c * 10 / 15;   /* 0x40F230, level N*10/15 */
    default:      return c;
    }
}

static Disc disc;
static int use_disc;
static int shake_dx, shake_dy;                         /* quake offset, image coordinates */
static void weather_draw(uint32_t *out, const uint32_t *textlayer);
static int present_p = 256;
static int chan(int state, int c, int is_text);
static uint32_t disp_color(uint32_t c) {               /* a palette colour 0-227 as the display shows it now */
    int o[3];
    for (int k = 0; k < 3; k++) {
        int v = c >> (16 - 8 * k) & 0xFF, a0 = chan(disp_from, v, 0), a1 = chan(disp, v, 0);
        o[k] = a0 + (a1 - a0) * present_p / 256;
    }
    return 0xFF000000u | o[0] << 16 | o[1] << 8 | o[2];
}
static int zoom_dir = -1;                              /* effect 30: 1 in, 0 out, -1 off */
static int punch_mode = -1;
static uint32_t punch_t0;
static void punch_rect(int *x, int *y, int *w, int *h);
static uint32_t zoom_t0;

static void present(void) {
    int zx = 0, zy = 0;
    if (zoom_dir >= 0) {                               /* 0x41C640 / 0x40B8A0: StretchDIBits of a centred rect */
        uint32_t e = now_ms - zoom_t0;
        if (e > 1200) e = 1200;
        uint32_t r = zoom_dir ? 1200 - e : e;
        zx = (int)(r * 320 / 1200); zy = (int)(r * 240 / 1200);
    }
    int p = 256;                                       /* progress 0..256 */
    if (anim_dur) {
        uint32_t e = now_ms - anim_start;
        p = e >= anim_dur ? 256 : (int)(e * 256 / anim_dur);
    }
    for (int i = 0; i < W * H; i++) {
        int sx = i % W + shake_dx, sy = i / W - shake_dy;     /* quake offset */
        if (shake_dx || shake_dy) {
            if (sx < 0 || sx >= W || sy < 0 || sy >= H) { fb[i] = rgb(0, 0, 0); continue; }
        }
        int si = (shake_dx || shake_dy) ? sy * W + sx : i;
        if (punch_mode >= 0) {
            int px, py, pw, ph; punch_rect(&px, &py, &pw, &ph);
            if (pw <= 0 || ph <= 0) { fb[i] = rgb(0, 0, 0); continue; }
            si = (py + (i / W) * ph / H) * W + px + (i % W) * pw / W;
        } else if (zoom_dir >= 0) {
            int ww = W - 2 * zx, hh = H - 2 * zy;
            if (ww <= 0 || hh <= 0) { fb[i] = rgb(0, 0, 0); continue; }
            si = (zy + (i / W) * hh / H) * W + zx + (i % W) * ww / W;
        }
        uint32_t t = textl[si], c = t ? t : screen[si];
        int out[3];
        for (int k = 0; k < 3; k++) {
            int v = c >> (16 - 8 * k) & 0xFF;
            int a0 = chan(disp_from, v, t != 0), a1 = chan(disp, v, t != 0);
            out[k] = a0 + (a1 - a0) * p / 256;
        }
        fb[i] = rgb(out[0], out[1], out[2]);
    }
    present_p = p;
    weather_draw(fb, textl);
}

/* ---------------- images ---------------- */

static int load_lf2(const char *name, LF2Image *img) {
    size_t len;
    uint8_t *d = pak_read_name(&dat, name, &len);
    if (!d) return -1;
    int r = lf2_decode(d, len, img);
    free(d);
    return r;
}

static void blit(uint32_t *dst, const LF2Image *img, int x0, int y0, const uint8_t (*pal)[3]) {
    for (int y = 0; y < img->h; y++)
        for (int x = 0; x < img->w; x++) {
            int px = x0 + x, py = y0 + y;
            if (px < 0 || py < 0 || px >= W || py >= H) continue;
            uint8_t c = img->pixels[y * img->w + x];
            if ((int)c == img->trans || c >= img->npal) continue;
            dst[py * W + px] = rgb(pal[c][0], pal[c][1], pal[c][2]);
        }
}

static void fill(uint32_t *dst, uint32_t c) { for (int i = 0; i < W * H; i++) dst[i] = c; }

/* character palette from CHR_PAL.DAT: entry char*5 + time-of-day (0x4218F0) */
static void chr_palette(int chr, LF2Image *img) {
    if (!chr_pal || cur_bg < 0) return;
    int t = cur_bg / 50, n = cur_bg % 50;
    if (n == 0x19 || ((n == 0x1B || n == 0x25 || n == 0x1C) && t == 3)) t = 0;
    size_t off = (size_t)(chr * 5 + t) * 144;
    if (off + 144 > chr_pal_len) return;
    for (int i = 0; i < 48 && i < img->npal; i++) {
        img->pal[i][0] = chr_pal[off + i * 3 + 2];
        img->pal[i][1] = chr_pal[off + i * 3 + 1];
        img->pal[i][2] = chr_pal[off + i * 3 + 0];
    }
}

static const int POS_X[3] = {0, 320, 160};          /* 0x42E554 */

/* colour filter (0x406160) on palette entries 0-227, i.e. on everything but the
 * text: 1 sepia, 2/3/4 grey in red/green/blue, 5 negative, 6 darker (x10/15).
 * filter = 0x434D5A (kept for characters loaded later), filter_next = 0x434DEE
 * (set by 47, used by the next background/CG). */
static int filter, filter_next;
static void apply_filter(uint32_t *buf, int f) {
    if (f < 1 || f > 6) return;
    for (int i = 0; i < W * H; i++) {
        int r = buf[i] >> 16 & 0xFF, g = buf[i] >> 8 & 0xFF, b = buf[i] & 0xFF;
        int y = (r * 30 + g * 59 + b * 11 + 50) / 100;
        switch (f) {
        case 1: r = y; g = y * 230 / 255; b = y * 150 / 255; break;
        case 2: r = y; g = b = 0; break;
        case 3: g = y; r = b = 0; break;
        case 4: b = y; r = g = 0; break;
        case 5: r = 255 - r; g = 255 - g; b = 255 - b; break;
        case 6: r = r * 10 / 15; g = g * 10 / 15; b = b * 10 / 15; break;
        }
        buf[i] = rgb(r, g, b);
    }
}

static void compose(void) {
    memcpy(back, clean, sizeof back);
    for (int o = 0; o <= slot_order; o++)
        for (int s = 0; s < 6; s++) {
            if (slots[s].id < 0 || slots[s].order != o) continue;
            int id = slots[s].id, file = id;
            if ((id & 0xFF00) == 0) file = ((vm.var[1] & 1) ? (id | 0x80) : (id & 0xFF7F)) | 0x100;
            char name[16];
            snprintf(name, sizeof name, "C%04X.LF2", file & 0xFFFF);
            LF2Image img;
            if (load_lf2(name, &img) != 0) { snprintf(last_trace, sizeof last_trace, "missing %s", name); continue; }
            chr_palette(id >> 8, &img);
            int x = POS_X[s % 3];
            if (x + img.x + img.w > W) x = W - img.x - img.w;
            blit(back, &img, x + img.x, img.y, (const uint8_t (*)[3])img.pal);
            lf2_free(&img);
        }
    apply_filter(back, filter);
}

static void clear_slots(void) { for (int s = 0; s < 6; s++) slots[s].id = -1; slot_order = 0; }

/* ---------------- VM host callbacks ---------------- */

static int h_load_script(void *ctx, int id, Scn *out) {
    (void)ctx;
    char name[16];
    snprintf(name, sizeof name, "%04X.SCN", id);
    size_t len;
    uint8_t *d = pak_read_name(&scnpak, name, &len);
    if (!d) return -1;
    int r = scn_decode(d, len, out);
    free(d);
    return r;
}

static int shown_bg = 0xFF, shown_v = 0xFF, shown_h = 0xFF;   /* 0x434D4A / 4C / 4D, 0xFF after an out effect */
static void h_bg(int n) {                             /* 0x405930 */
    clear_slots();
    shown_bg = n;
    filter = filter_next; filter_next = 0;
    switch (n) {
    case 0x00: fill(clean, rgb(0, 0, 0)); break;
    case 0xFE: fill(clean, rgb(255, 255, 255)); break;
    case 0xFD: fill(clean, rgb(255, 0, 0)); break;
    case 0xFB: fill(clean, rgb(255, 0x78, 0)); break;
    case 0xFC: fill(clean, rgb(0, 0, 0)); break;     /* 0x4086A0: not analysed */
    default: {
        int num = n % 50, t = n / 50, day = vm.var[0xAB];
        static const char LETTER[] = "DENXZ";
        /* scenes that change with the day (0x405A78) */
        int a = (num == 0x11 || num == 0x12 || num == 0x21 || num == 0x22);
        int b = (num == 0x14 || num == 0x20 || num == 0x23 || num == 0x24);
        if (a || b) {
            if (day <= 0x1F) num = a ? 0x22 : 0x24;
            else if (day <= 0x2E) num = a ? 0x11 : 0x20;
            else if (day <= 0x3A) num = a ? 0x21 : 0x14;
            else num = a ? 0x12 : 0x23;
        }
        char name[16];
        snprintf(name, sizeof name, "S%02d%c.LF2", num, t < 5 ? LETTER[t] : 'D');
        LF2Image img;
        fill(clean, rgb(0, 0, 0));
        if (load_lf2(name, &img) == 0) {
            blit(clean, &img, img.x, img.y, (const uint8_t (*)[3])img.pal);
            lf2_free(&img);
        } else snprintf(last_trace, sizeof last_trace, "missing %s", name);
    }
    }
    cur_bg = n;
    compose();
}

static void h_bg_erase(int mode) {                     /* 0x405C40 */
    for (int s = 0; s < 6; s++)
        if (mode == 0 || s % 3 == mode - 1) slots[s].id = -1;
    compose();
}

static void h_fill(int c) {                             /* 0x405DD0, shown at once */
    clear_slots();
    fill(clean, c == 0 ? rgb(0, 0, 0) : rgb(255, 255, 255));
    compose();
    memcpy(screen, back, sizeof screen);
}

static void h_cg(int kind, int n) {
    filter = filter_next; filter_next = 0;
    if (kind == 'V') shown_v = n; else shown_h = n;
    char name[16];
    snprintf(name, sizeof name, "%c%02X.LF2", kind, n);
    clear_slots();
    fill(clean, rgb(0, 0, 0));
    if (n == 0) { compose(); return; }        /* 0 = black screen */
    LF2Image img;
    if (load_lf2(name, &img) == 0) {
        blit(clean, &img, img.x, img.y, (const uint8_t (*)[3])img.pal);
        lf2_free(&img);
    } else snprintf(last_trace, sizeof last_trace, "missing %s", name);
    compose();
}

/* The 8-bit original has room for two character palettes (indices 124-171 and
 * 172-219): pal_cur[0/1] = character (id & 0xFF00) using each (0x43BE28 / 0x43BE2C),
 * pal_old[] = the same before the current change (0x43B638 / 0x43B63C, set by
 * 0x4218C0). A third character cannot be loaded and is not drawn (0x421560). */
static int pal_cur[2] = {-1, -1}, pal_old[2] = {-1, -1};
static void pal_mark(int keep) {                       /* 0x4218C0 */
    if (keep) { pal_old[0] = pal_cur[0]; pal_old[1] = pal_cur[1]; }
    else pal_old[0] = pal_old[1] = -1;
}
static int pal_take(int c) {
    if (pal_cur[0] != -1 && pal_cur[0] == c) return 1;
    if (pal_cur[1] != -1 && pal_cur[1] == c) return 1;
    if (c == pal_old[0] && pal_cur[0] == -1) { pal_cur[0] = c; return 1; }
    if (c == pal_old[1] && pal_cur[1] == -1) { pal_cur[1] = c; return 1; }
    if (pal_old[0] == -1 && pal_cur[0] == -1) { pal_cur[0] = c; return 1; }
    if (pal_old[1] == -1 && pal_cur[1] == -1) { pal_cur[1] = c; return 1; }
    if (pal_cur[0] == -1) { pal_cur[0] = c; return 1; }
    if (pal_cur[1] == -1) { pal_cur[1] = c; return 1; }
    return 0;
}

static void h_chr(int slot, int id) {                 /* 0x421560 */
    if ((id & 0xFF) == 0xFF) return;
    if (!pal_take(id & 0xFF00)) { snprintf(last_trace, sizeof last_trace, "no palette for C%04X", id); return; }
    slot %= 6;
    slots[slot].id = id;
    slots[slot].order = ++slot_order;
    compose();
}

static void h_trace(void *ctx, const char *m) { (void)ctx; snprintf(last_trace, sizeof last_trace, "%s", m); }

/* ---------------- display steps (fades, waits, scene changes) ---------------- */

enum { ST_ANIM, ST_WAIT, ST_SCENE, ST_TRANS, ST_SET, ST_CLEAR, ST_MUSIC, ST_ACT, ST_ZOOM };
enum { ACT_SHOWBACK, ACT_ERASE, ACT_CHR, ACT_PALMARK, ACT_SHAKE, ACT_SE_LOAD, ACT_FRAME, ACT_SE_PLAY, ACT_SE_STOP, ACT_CLOCK, ACT_BLANK, ACT_PUNCH };
static void act_more(int act, int a, int b);
static void se_load(int n);
typedef struct { int kind, to, dur, op, n; } Step;
static Step q[32];
static int qh, qt, q_started;
static uint32_t q_start;

static int enqueue(int kind, int to, int dur, int op, int n) {
    if (qt < 32) q[qt++] = (Step){kind, to, dur, op, n};
    return dur;
}


/* ---------------- transitions (0x41A180 in, 0x408EE0 out) ----------------
 * Each effect copies part of a source image (the back buffer, or black for the
 * out effects) into the screen in passes, waiting between visible steps with
 * GetTickCount (0x404000: until more than n*10 ms have passed; the clock steps
 * every 15.625 ms, so 40 ms -> 46.9, 80 -> 93.8, 20 -> 31.3). */
enum { TR_INSTANT_R = 100 };
enum { TR_INSTANT, TR_COL16, TR_DITHER4, TR_WIPE_L, TR_WIPE_R, TR_DIAMOND, TR_DIAMOND_SWEEP, TR_STRETCH, TR_SQUASH };
static const uint16_t DITHER[16] = {0, 1282, 2, 1280, 641, 1923, 643, 1921, 1, 1283, 3, 1281, 640, 1922, 642, 1920}; /* 0x429FA0 */
static uint32_t black_buf[W * H];
static int tr_kind, tr_pass, tr_src;                   /* tr_src: 0 back, 1 black */
static int tr_x0 = 0, tr_x1 = 640;                     /* region of TR_DITHER4 (0x419820: one 320 px slot) */

static void tr_info(int kind, int *npass, int *per_step, int *step_ms);
/* first: passes drawn before the first visible step (default: per_step) */
static void tr_info2(int kind, int *npass, int *per_step, int *step_ms, int *first) {
    *first = 0;
    switch (kind) {
    /* in/out 3 (0x41ABB0 / 0x409930): k = 0..32, wait 30 ms after each step; on a
     * display deeper than 8 bpp only even k are shown (and waited for) */
    case TR_DIAMOND:       *npass = 33; *per_step = 2; *step_ms = 31; *first = 1; return;
    /* in/out 4 (0x41AEB0 / 0x409BD0): s = 0..51, only odd s shown at > 8 bpp */
    case TR_DIAMOND_SWEEP: *npass = 52; *per_step = 2; *step_ms = 31; *first = 2; return;
    /* in 9 (0x41B550): 200 ms, out 9 (0x40A280): 300 ms; levels 0..16 by GetTickCount */
    case TR_STRETCH:       *npass = 17; *per_step = 1; *step_ms = 204; *first = 1; return;
    case TR_SQUASH:        *npass = 17; *per_step = 1; *step_ms = 313; *first = 1; return;
    }
    int n, pp, m;
    tr_info(kind, &n, &pp, &m);
    *npass = n; *per_step = pp; *step_ms = m; *first = pp;
}

static void tr_info(int kind, int *npass, int *per_step, int *step_ms) {
    switch (kind) {
    case TR_COL16:   *npass = 16; *per_step = 2; *step_ms = 47; break;    /* 0x41B730 */
    case TR_DITHER4: *npass = 16; *per_step = 2; *step_ms = 94; break;    /* 0x4191A0 */
    case TR_WIPE_L: case TR_WIPE_R: *npass = 56; *per_step = 1; *step_ms = 31; break; /* 0x41B350 */
    default:         *npass = 1;  *per_step = 1; *step_ms = 0; break;
    }
}
static int tr_duration(int kind) {
    int n, p, m, f; tr_info2(kind, &n, &p, &m, &f);
    if (kind == TR_STRETCH || kind == TR_SQUASH) return m;
    return ((n - f) + p - 1) / p * m + m;
}

/* passes to have drawn t ms into the effect */
static int tr_target(int kind, uint32_t t) {
    int n, p, m, f; tr_info2(kind, &n, &p, &m, &f);
    if (kind == TR_STRETCH || kind == TR_SQUASH) {      /* level from the 15.625 ms clock */
        int total = kind == TR_STRETCH ? 200 : 300;
        uint32_t e = (uint32_t)(t * 64 / 1000) * 1000 / 64;
        if (e > (uint32_t)total) e = total;
        if (kind == TR_SQUASH) return 16 - (int)((total - e) * 16 / total) + 1;   /* 0x40A313 */
        return (int)(e * 16 / total) + 1;               /* passes 0..level (0x41B5E3) */
    }
    if (!m) return n;
    int r = (int)(t / m) * p + f;
    return r > n ? n : r;
}

/* 4 x 32 cells (0x41ABB0): ring k of the diamond around each cell's centre.
 * Memory rows are bottom-up; the centres are at memory (16 + 32j, 16 + 32i). */
static void diamond_ring(const uint32_t *src, int k, int col0, int col1) {
    int pts[4 * 33 + 1][2], n = 0;
    if (k == 0) { pts[n][0] = 0; pts[n][1] = 0; n++; }
    else {
        int dl = k, dh = 0;
        do { if (dl < 16 && dh < 16) { pts[n][0] = dl; pts[n][1] = dh; n++; } dh++; dl--; } while (dl != 0);
        do { if (dl >= -16 && dh < 16) { pts[n][0] = dl; pts[n][1] = dh; n++; } dl--; dh--; } while (dh != 0);
        do { if (dl >= -16 && dh >= -16) { pts[n][0] = dl; pts[n][1] = dh; n++; } dh--; dl++; } while (dl != 0);
        do { if (dl < 16 && dh >= -16) { pts[n][0] = dl; pts[n][1] = dh; n++; } dl++; dh++; } while (dh != 0);
    }
    for (int q = 0; q < n; q++)
        for (int i = 0; i < 15; i++) {
            int y = H - 1 - (32 * i + 16 + pts[q][1]);
            for (int j = col0; j < col1; j++) {
                int x = 32 * j + 16 + pts[q][0];
                screen[y * W + x] = src[y * W + x];
            }
        }
}

/* in 9 / out 9: the image squeezed into h rows in the middle, black around */
static void stretch_level(const uint32_t *src, int level) {
    int h = level * 480 / 16, r = H - h, top = r / 2;    /* top/bottom in memory rows */
    for (int m = 0; m < H; m++) {
        int y = H - 1 - m;
        if (m < top || m >= top + h) { for (int x = 0; x < W; x++) screen[y * W + x] = rgb(0, 0, 0); continue; }
        int sm = 480 * (m - top) / h, sy = H - 1 - sm;
        memcpy(&screen[y * W], &src[sy * W], W * 4);
    }
}

static void cell_copy(const uint32_t *src, int x0, int x1, int k) {   /* 4x4 dither cell order */
    int dx = DITHER[k] % 640, dy = 3 - DITHER[k] / 640;              /* the DIB is bottom-up */
    for (int y = dy; y < H; y += 4)
        for (int x = x0 + dx; x < x1; x += 4) screen[y * W + x] = src[y * W + x];
}

static void tr_apply(int kind, int k, const uint32_t *src) {
    switch (kind) {
    case TR_COL16:
        for (int y = 0; y < H; y++) for (int x = k; x < W; x += 16) screen[y * W + x] = src[y * W + x];
        break;
    case TR_DITHER4: cell_copy(src, tr_x0, tr_x1, k); break;
    case TR_INSTANT_R:
        for (int y = 0; y < H; y++) memcpy(&screen[y * W + tr_x0], &src[y * W + tr_x0], (tr_x1 - tr_x0) * 4);
        break;
    case TR_WIPE_L: case TR_WIPE_R:
        for (int j = 0; j < 16; j++) {
            int x0 = (k - j) * 16;
            if (x0 < 0 || x0 >= W) continue;
            if (kind == TR_WIPE_R) x0 = W - 16 - x0;
            cell_copy(src, x0, x0 + 16, j);
        }
        break;
    case TR_DIAMOND: diamond_ring(src, k, 0, 20); break;
    case TR_DIAMOND_SWEEP:                               /* column c runs k = s - c */
        for (int c = 0; c < 20; c++) if (k - c >= 0 && k - c <= 32) diamond_ring(src, k - c, c, c + 1);
        break;
    case TR_STRETCH: stretch_level(src, k); break;
    case TR_SQUASH: stretch_level(src, 16 - k); break;
    default: memcpy(screen, src, sizeof screen); break;
    }
}

/* in effect n -> queue; returns ms */
static int enqueue(int kind, int to, int dur, int op, int n);
static int in_effect(int n) {
    switch (n) {
    case 0: case 19: case 20: case 21:                   /* 0x41A370: black, show, fade from black */
        enqueue(ST_SET, D_BLACK, 0, 0, 0);
        enqueue(ST_TRANS, 0, 0, TR_INSTANT, 0);
        return enqueue(ST_ANIM, D_NORMAL, 800, 0, 0);
    case 10: enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, tr_duration(TR_COL16), TR_COL16, 0);
    case 5: case 12:
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, tr_duration(TR_DITHER4), TR_DITHER4, 0);
    case 8:
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, tr_duration(TR_WIPE_L), TR_WIPE_L, 0);
    case 3:                                              /* 0x41ABB0: diamonds on a 32 px grid */
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, tr_duration(TR_DIAMOND), TR_DIAMOND, 0);
    case 4:                                              /* 0x41AEB0: the same, column by column */
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, tr_duration(TR_DIAMOND_SWEEP), TR_DIAMOND_SWEEP, 0);
    case 9:                                              /* 0x41B550: opens from the middle line, 200 ms */
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, tr_duration(TR_STRETCH), TR_STRETCH, 0);
    case 31:                                             /* 0x41C9A0: copy, then wait 40 ms */
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); enqueue(ST_TRANS, 0, 0, TR_INSTANT, 0);
        return enqueue(ST_WAIT, 0, 47, 0, 0);
    default:                                             /* 11 and the rest: at once */
        enqueue(ST_SET, D_NORMAL, 0, 0, 0); return enqueue(ST_TRANS, 0, 0, TR_INSTANT, 0);
    }
}

/* out effect n: the screen goes to black, then both buffers are cleared */
static int out_effect(int n) {
    int ms = 0;
    switch (n) {
    /* switch at 0x408F2A, table 0x409088 */
    case 0: case 12: case 22: case 23: case 24: case 25: case 26: case 27: case 28: case 29:
    case 31:                                             /* 0x409110 / 0x40BC20: fade to black 1 or 4 units */
        ms += enqueue(ST_ANIM, D_BLACK, n == 31 ? 3200 : 800, 0, 0); break;
    case 5: ms += enqueue(ST_TRANS, 0, tr_duration(TR_DITHER4), TR_DITHER4, 1); break;   /* 0x409E40 */
    case 10: ms += enqueue(ST_TRANS, 0, tr_duration(TR_COL16), TR_COL16, 1); break;
    case 3: ms += enqueue(ST_TRANS, 0, tr_duration(TR_DIAMOND), TR_DIAMOND, 1); break;   /* 0x409930 */
    case 4: ms += enqueue(ST_TRANS, 0, tr_duration(TR_DIAMOND_SWEEP), TR_DIAMOND_SWEEP, 1); break; /* 0x409BD0 */
    case 8: ms += enqueue(ST_TRANS, 0, tr_duration(TR_WIPE_L), TR_WIPE_L, 1); break;     /* 0x40A090 */
    case 9:                                              /* 0x40A280: the back buffer squeezed to a line, 300 ms */
        enqueue(ST_SET, D_NORMAL, 0, 0, 0);
        ms += enqueue(ST_TRANS, 0, tr_duration(TR_SQUASH), TR_SQUASH, 0); break;
    default: break;                                      /* 11 etc.: straight to black */
    }
    ms += enqueue(ST_CLEAR, 0, 0, 0, 0);
    return ms;
}

/* ---------------- CD music (0x401230 and friends) ----------------
 * State as LVNS3.EXE keeps it: the current number (0x434D42, 0xFF = none),
 * the MCI state (0x434880: 0 stopped, 1 playing, 2 "finish": no more loops)
 * and the number queued by 87 for the next scene change (0x434DEC).
 * The audio side is told what to do; waits are returned to the VM. */
static int mus_cur = 0xFF, mus_state, mus_loop, mus_queue;
#define MUS_FADE_MS 960                               /* 0x401520: 32 volume steps, 30 ms each */

/* script music number -> CD track: byte table at 0x428540, +1 (0x4012ED),
 * +1 again (0x401392) -> track 2 for music 0. Entries 27-33 are reordered. */
static const uint8_t CD_MAP[40] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19,
    20, 21, 22, 23, 24, 25, 26, 29, 30, 31, 32, 33, 27, 28, 0, 0, 64, 76, 67, 0};
static int cd_track(int n) { return (n < 40 ? CD_MAP[n] : n) + 2; }

enum { MUS_NONE, MUS_FADE_PLAY, MUS_FADE_STOP, MUS_PLAY, MUS_STOP };
static void mus_do(int act, int n, int loop) {        /* the audible part */
    if (act == MUS_FADE_PLAY) {
        if (audio_music_fade_then_play(MUS_FADE_MS, cd_track(n), loop) != 0) snprintf(last_trace, sizeof last_trace, "no music track %d", cd_track(n));
    } else if (act == MUS_PLAY) {
        if (audio_music_play(cd_track(n), loop) != 0) snprintf(last_trace, sizeof last_trace, "no music track %d", cd_track(n));
    } else if (act == MUS_FADE_STOP) audio_music_fadeout(MUS_FADE_MS);
    else if (act == MUS_STOP) audio_music_stop();
}

/* 80/88 n: change music (0x40D627 / 0x40D6C7) */
static int mus_play(int n, int loop) {
    if (n == mus_cur) return 0;
    int fade = mus_cur != 0xFF;                       /* 0x401510, 0x401520, 0x401490 */
    mus_cur = 0xFF; mus_state = 0;
    if (n == 0xFF) { mus_do(fade ? MUS_FADE_STOP : MUS_STOP, 0, 0); return fade ? MUS_FADE_MS : 0; }
    mus_do(fade ? MUS_FADE_PLAY : MUS_PLAY, n, loop);
    mus_cur = n; mus_state = 1; mus_loop = loop;
    return fade ? MUS_FADE_MS : 0;
}

/* scene change, after loading the picture (0x412D09): returns the wait */
static int mus_scene(int *act, int *n) {
    int ms = 0;
    *act = MUS_NONE; *n = 0;
    if (mus_state == 2) {
        int fade = mus_cur != 0xFF;
        *act = fade ? MUS_FADE_STOP : MUS_STOP;
        if (fade) ms = MUS_FADE_MS;
        mus_cur = 0xFF; mus_state = 0;
        if (mus_queue) {
            *act = fade ? MUS_FADE_PLAY : MUS_PLAY; *n = mus_queue;
            mus_cur = mus_queue; mus_state = 1; mus_loop = 1;
        }
    }
    mus_queue = 0;
    return ms;
}

static void weather_set(int n);
static int weather_next;
static void scene_load(int op, int n) {               /* BD/BE/BF/C0 load part */
    weather_set(weather_next); weather_next = 0;          /* 0x412D37 */
    if (op == 0xBD || op == 0xBE) shown_bg = n; else if (op == 0xBF) shown_v = n; else shown_h = n;
    if (op == 0xBD) h_bg(n);
    else if (op == 0xBE) h_cg('V', n);
    else h_cg('H', n);
}

/* step region: 0 = whole screen, 1..3 = the 320 px column of slot n-1 (0x429FC8: 0, 320, 160) */
static void tr_region(int r) {
    if (r <= 0) { tr_x0 = 0; tr_x1 = W; }
    else { tr_x0 = POS_X[(r - 1) % 3]; tr_x1 = tr_x0 + 320; }
}

static void do_act(int act, int a, int b) {
    switch (act) {
    case ACT_SHOWBACK: memcpy(screen, back, sizeof screen); break;
    case ACT_ERASE: h_bg_erase(a); break;
    case ACT_CHR: h_chr(a, b); break;
    case ACT_PALMARK: pal_mark(a); break;
    case ACT_SHAKE: shake_dx = a; shake_dy = b; break;
    case ACT_SE_LOAD: se_load(a); break;
    default: act_more(act, a, b); break;
    }
}

static void steps_update(uint32_t now) {
    while (qh < qt) {
        Step *st = &q[qh];
        if (!q_started) {
            q_started = 1; q_start = now;
            if (st->kind == ST_ANIM) {
                disp_from = disp; disp = st->to; anim_start = now; anim_dur = st->dur;
            } else if (st->kind == ST_SCENE) scene_load(st->op, st->n);
            else if (st->kind == ST_MUSIC) mus_do(st->to, st->n, 1);
            else if (st->kind == ST_SET) { disp = disp_from = st->to; anim_dur = 0; }
            else if (st->kind == ST_CLEAR) { clear_slots(); pal_cur[0] = pal_cur[1] = -1; shown_bg = shown_v = shown_h = 0xFF; fill(clean, rgb(0,0,0)); fill(back, rgb(0,0,0)); fill(screen, rgb(0,0,0)); }
            else if (st->kind == ST_TRANS) { tr_kind = st->op; tr_src = st->n; tr_pass = 0; tr_region(st->to); }
            else if (st->kind == ST_ACT) do_act(st->to, st->op, st->n);
            else if (st->kind == ST_ZOOM) {                /* zoom + palette fade, 1200 ms */
                zoom_dir = st->op; zoom_t0 = now;
                disp_from = st->op ? D_BLACK : D_NORMAL; disp = st->op ? D_NORMAL : D_BLACK;
                anim_start = now; anim_dur = 1200;
            }
        }
        if (st->kind == ST_TRANS) {
            int target = tr_target(tr_kind, now - q_start);
            while (tr_pass < target) tr_apply(tr_kind, tr_pass++, tr_src ? black_buf : back);
        }
        if ((uint32_t)(now - q_start) < (uint32_t)st->dur) break;
        if (st->kind == ST_ANIM || st->kind == ST_ZOOM) { disp_from = disp; anim_dur = 0; }
        if (st->kind == ST_ZOOM) zoom_dir = -1;
        qh++; q_started = 0;
    }
    if (qh >= qt) qh = qt = 0;
}

static void steps_finish(void) {                       /* jump to the end of everything queued */
    while (qh < qt) {
        Step *st = &q[qh];
        if (!q_started && st->kind == ST_SCENE) scene_load(st->op, st->n);
        if (!q_started && st->kind == ST_MUSIC) mus_do(st->to, st->n, 1);
        if (!q_started && st->kind == ST_ACT) do_act(st->to, st->op, st->n);
        if (st->kind == ST_ZOOM) { disp = st->op ? D_NORMAL : D_BLACK; zoom_dir = -1; }
        if (!q_started && st->kind == ST_CLEAR) { clear_slots(); pal_cur[0] = pal_cur[1] = -1; shown_bg = shown_v = shown_h = 0xFF; fill(clean, rgb(0,0,0)); fill(back, rgb(0,0,0)); fill(screen, rgb(0,0,0)); }
        if (st->kind == ST_TRANS) {
            if (!q_started) { tr_kind = st->op; tr_src = st->n; tr_pass = 0; tr_region(st->to); }
            int np, per, sm, f; tr_info2(tr_kind, &np, &per, &sm, &f);
            while (tr_pass < np) tr_apply(tr_kind, tr_pass++, tr_src ? black_buf : back);
        }
        if (st->kind == ST_ANIM || st->kind == ST_SET) disp = st->to;
        qh++; q_started = 0;
    }
    disp_from = disp; anim_dur = 0; qh = qt = 0;
}

#define FADE_MS(n) ((n) * 800)                        /* 0x40F550 etc.: n*25*32 ms */

/* 0x4193A0 (b = 0, whole screen) / 0x419820 (slot b-1): 4x4 dither of the back
 * buffer in 16 passes; the wait (4) is doubled on true colour and only odd passes
 * are shown -> 8 steps of 93.75 ms. The 8-bit original also cross-fades the two
 * character palettes when a palette changed hands; with true colour each sprite
 * keeps its own colours, so only the dither is done. */
static int chr_fade(int b) {
    return enqueue(ST_TRANS, b, tr_duration(TR_DITHER4), TR_DITHER4, 0);
}

static int slot_id(int s) { return slots[s % 6].id < 0 ? 0xFFFF : slots[s % 6].id; }

/* C1 / C2 / C3 slot|0x80 hi lo: change a character inside a message (0x412DB5).
 * C1 replaces the one in the slot, C2 draws over it, C3 clears all of them first.
 * 0x80 in the slot byte: dissolve the whole screen instead of the slot's column. */
static int msg_chr(int op, const uint8_t *a) {
    int slot = a[0] & 15, whole = a[0] & 0x80, id = a[1] << 8 | a[2], ms = 0;
    int old = slot_id(slot);
    pal_mark(1);                                       /* the queue is empty here */
    if (op != 0xC3 && old == id) return 0;
    enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0);
    if (disp == D_DIM) ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);       /* pal_undim */
    ms += enqueue(ST_WAIT, 0, 200, 0, 0);
    int changes = id != 0xFFFF && old != 0xFFFF && (old >> 8) != (id >> 8);
    if (op == 0xC3) {
        whole = 0x80;
        enqueue(ST_ACT, ACT_ERASE, 0, 0, 0);
        if (changes) { ms += chr_fade(0); enqueue(ST_ACT, ACT_PALMARK, 0, 0, 0); }
    } else if (op == 0xC1) {
        enqueue(ST_ACT, ACT_ERASE, 0, slot + 1, 0);
        if (changes) { ms += chr_fade(slot + 1); enqueue(ST_ACT, ACT_PALMARK, 0, 0, 0); }
    }
    enqueue(ST_ACT, ACT_CHR, 0, slot, id);
    ms += chr_fade(whole ? 0 : slot + 1);
    if (a[2] != 0xFF) ms += enqueue(ST_WAIT, 0, 500, 0, 0);
    ms += enqueue(ST_ANIM, D_DIM, 300, 0, 0);
    enqueue(ST_ACT, ACT_PALMARK, 0, 0, 0);
    return ms;
}

/* C5 / C6 {slot hi lo} x 3: up to three characters at once (0x413090) */
static int msg_chr3(int op, const uint8_t *a) {
    int ms = 0;
    pal_mark(1);                                       /* the queue is empty here */
    enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0);
    if (disp == D_DIM) ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);
    ms += enqueue(ST_WAIT, 0, 200, 0, 0);
    enqueue(ST_ACT, ACT_ERASE, 0, 0, 0);
    if (op == 0xC5) {
        ms += chr_fade(0);
        for (int i = 0; i < 3; i++) {
            const uint8_t *e = a + i * 3;
            enqueue(ST_ACT, ACT_CHR, 0, e[0] & 15, e[1] << 8 | e[2]);
            ms += chr_fade(e[0] & 0x80 ? 0 : (e[0] & 15) + 1);
        }
    } else {
        /* characters whose palette is already on screen first, then the rest */
        int done[3] = {0, 0, 0}, more = 0;
        for (int i = 0; i < 3; i++) {
            const uint8_t *e = a + i * 3;
            int c = e[1] << 8 & 0xFF00;
            if (c == pal_old[0] || c == pal_old[1]) { enqueue(ST_ACT, ACT_CHR, 0, e[0] & 15, e[1] << 8 | e[2]); done[i] = 1; }
        }
        ms += chr_fade(0);
        enqueue(ST_ACT, ACT_PALMARK, 0, 1, 0);
        for (int i = 0; i < 3; i++) {
            const uint8_t *e = a + i * 3;
            if (e[2] != 0xFF && !done[i]) { more = 1; enqueue(ST_ACT, ACT_CHR, 0, e[0] & 15, e[1] << 8 | e[2]); }
        }
        if (more) ms += chr_fade(0);
    }
    ms += enqueue(ST_WAIT, 0, 500, 0, 0);
    ms += enqueue(ST_ANIM, D_DIM, 300, 0, 0);
    enqueue(ST_ACT, ACT_PALMARK, 0, 0, 0);
    return ms;
}

/* ---- sound-effect buffer (0x401A20): one effect loaded at a time ---- */
static int se_cur = 0xFF;                              /* 0x434D43 */
static void se_load(int n) {
    char name[20];
    snprintf(name, sizeof name, "TH_VD%02d.P16", n);
    size_t len;
    uint8_t *d = pak_read_name(&dat, name, &len);
    if (d) { audio_se_load((const int16_t *)d, len / 2); free(d); se_cur = n; }
}

/* ---- quake (0x408280): the whole screen, text included, jolted by 16 px steps
 * from a table (n % 10 picks it), 40 ms each (46.9 with GetTickCount), the
 * uncovered strip black; n / 10 picks a sound effect, after which the effect
 * that was loaded before is loaded again. */
static const int8_t QUAKE0[] = {16,16, -16,-16, 16,-16, -16,16, 16,16, 16,-16, 16,16, -16,-16, 16,-16, -16,16, 16,16, 16,-16, 0,0};
static const int8_t QUAKE1[] = {16,16, -16,-16, 16,-16, -16,16, 16,16, 16,-16, 0,0};
static const int8_t QUAKE2[] = {16,16, -16,-16, 16,-16, 0,0};
static const int8_t QUAKE3[] = {16,16, -16,-16, 0,0};
static const int8_t QUAKE_X[] = {0,16, 0,0};           /* 0x425F88: other n */
static int quake(int n) {
    static const int SE[10] = {-1, 18, 31, 3, 2, 1, 39, 39, 39, 39};
    const int8_t *t = n % 10 == 0 ? QUAKE0 : n % 10 == 1 ? QUAKE1 : n % 10 == 2 ? QUAKE2 : n % 10 == 3 ? QUAKE3 : QUAKE_X;
    int se = n / 10 < 10 ? SE[n / 10] : 39, prev = se_cur, ms = 0;
    if (se >= 0) { se_load(se); audio_se_play(1, 0); }
    for (;; t += 2) {
        int last = t[0] == 0 && t[1] == 0;
        /* memory offset dy*640+dx: the picture moves left by dx and down by dy */
        ms += enqueue(ST_ACT, ACT_SHAKE, last ? 0 : 47, t[0], t[1]);
        if (last) break;
    }
    if (se >= 0 && prev != 0xFF) enqueue(ST_ACT, ACT_SE_LOAD, 0, prev, 0);
    return ms;
}

/* ---------------- calendar (date_set 0x404650) and clock (time_set 0x4042F0) ----------------
 * The calendar is drawn the 8-bit way, in palette indices with the CBAK palette:
 * pages of 242 x 306 are made in the back buffer (day d at x = 0, d+1 at x = 242),
 * the page-turn frames CBAK_00..07 go onto the front and their pixels 209 / 211
 * are filled from page 0 / page 1 (0x404BB0). Frames are kept as pictures and
 * shown by the step queue, 100 ms apart (109.4 with GetTickCount). */
static uint8_t cal_front[W * H], cal_back[W * H], cal_pal[256][3];
static uint32_t *cal_frames[80];
static int cal_nframes;
static const int16_t CAL_POS[8][2] = {{192,80},{192,80},{192,80},{192,56},{192,24},{192,24},{440,24},{584,24}};  /* 0x425318 */

static void cal_draw(uint8_t *buf, const char *name, int x, int y, int setpal) {   /* 0x40BDA0 */
    LF2Image img;
    if (load_lf2(name, &img) != 0) { snprintf(last_trace, sizeof last_trace, "missing %s", name); return; }
    if (setpal) memcpy(cal_pal, img.pal, sizeof cal_pal);
    for (int yy = 0; yy < img.h; yy++)
        for (int xx = 0; xx < img.w; xx++) {
            int px = x + img.x + xx, py = y + img.y + yy;
            uint8_t c = img.pixels[yy * img.w + xx];
            if (px < 0 || py < 0 || px >= W || py >= H || (int)c == img.trans) continue;
            buf[py * W + px] = c;
        }
    lf2_free(&img);
}

/* 0x404C80: the page for day d (1 = March 1st) at x = slot * 242 of the back buffer */
static void cal_page(int d, int slot) {
    int x = slot * 242, month, day, red = 0;
    char name[20];
    if (d - 1 < 31) { month = 3; day = d; if (day == 20) red = 1; }            /* 春分の日 */
    else if (d - 32 < 30) { month = 4; day = d - 31; if (day == 29) red = 1; } /* 天皇誕生日 */
    else { month = 5; day = d - 61; if (day == 3 || day == 5) red = 1; }        /* 憲法記念日, こどもの日 */
    int wd = (d - 1 + 6) % 7, tens = day / 10, ones = day % 10;
    if (tens > 3) tens = 0;
    snprintf(name, sizeof name, "CMON_%02d.LF2", month); cal_draw(cal_back, name, x, 0, 0);
    if (!tens) { snprintf(name, sizeof name, "CLNO_%02d.LF2", ones); cal_draw(cal_back, name, x + 65, 106, 0); }
    else {
        snprintf(name, sizeof name, "CSNO_%02d.LF2", tens); cal_draw(cal_back, name, x + 36, 108, 0);
        snprintf(name, sizeof name, "CSNO_%02d.LF2", ones); cal_draw(cal_back, name, x + 122, 108, 0);
    }
    snprintf(name, sizeof name, "CWEEK_%02d.LF2", wd); cal_draw(cal_back, name, x + 82, 257, 0);
    int shift = (wd == 0 || red) ? 26 : wd == 6 ? 52 : 0;                     /* Sunday/holiday red, Saturday blue */
    if (shift)
        for (int y = 0; y < 306; y++)
            for (int xx = 0; xx < 242; xx++) { uint8_t *c = &cal_back[y * W + x + xx]; if (*c < 26) *c += shift; }
}

static void cal_frame(int k) {                         /* 0x404BB0 for k < 6, a plain draw for 6, 7 */
    char name[20];
    snprintf(name, sizeof name, "CBAK_%02d.LF2", k);
    cal_draw(cal_front, name, CAL_POS[k][0], CAL_POS[k][1], 0);
    if (k >= 6) return;
    for (int y = 0; y < 306; y++)                      /* front (199, 88): 209 -> page 0, 211 -> page 1 */
        for (int x = 0; x < 242; x++) {
            uint8_t *c = &cal_front[(88 + y) * W + 199 + x];
            if (*c == 209) *c = cal_back[y * W + x];
            else if (*c == 211) *c = cal_back[y * W + x + 242];
        }
}

static int cal_snap(void) {                            /* queue the front as it is now */
    if (cal_nframes >= 80) return 0;
    uint32_t *f = malloc(sizeof(uint32_t) * W * H);
    for (int i = 0; i < W * H; i++) {
        uint8_t c = cal_front[i];
        f[i] = c >= 0xE4 ? pal_text(c) : rgb(cal_pal[c][0], cal_pal[c][1], cal_pal[c][2]);
    }
    cal_frames[cal_nframes] = f;
    return enqueue(ST_ACT, ACT_FRAME, 0, cal_nframes++, 0);
}

static int se_enabled = 1;                             /* !0x434D44 */

static void act_more(int act, int a, int b) {
    (void)b;
    switch (act) {
    case ACT_FRAME: if (a < cal_nframes) memcpy(screen, cal_frames[a], sizeof screen); break;
    case ACT_SE_PLAY: audio_se_play(1, 0); break;
    case ACT_SE_STOP: audio_se_unload(); se_cur = 0xFF; break;
    case ACT_CLOCK: {                                  /* OC_nn into the back buffer at x 160 */
        char name[16]; LF2Image img;
        snprintf(name, sizeof name, "OC_%02d.LF2", a);
        if (load_lf2(name, &img) == 0) { blit(back, &img, 160 + img.x, img.y, (const uint8_t (*)[3])img.pal); lf2_free(&img); }
        break;
    }
    case ACT_PUNCH: punch_mode = a; punch_t0 = now_ms; break;
    case ACT_BLANK:                                    /* 0x403C40 / 0x403CB0 and pal_restore */
        fill(screen, rgb(0, 0, 0)); fill(back, rgb(0, 0, 0)); memset(textl, 0, sizeof textl);
        break;
    }
}

static int date_set(int n) {
    uint8_t *v = vm.var;
    if (n == 0xF0) { v[0xAB] = 3; v[0xAC] = 0; v[0xAD] = 1; return 0; }
    for (int i = 0; i < cal_nframes; i++) free(cal_frames[i]);
    cal_nframes = 0;
    int old = v[0xAB], ms = 0;
    if (n != 0) {
        if (n == 0xF1) n = old + 1;
        v[0xAB] = (uint8_t)n; v[0xAD] = (uint8_t)((n + 5) % 7);
        if (old >= n) { enqueue(ST_ACT, ACT_BLANK, 0, 0, 0); enqueue(ST_SET, D_NORMAL, 0, 0, 0); return 0; }
    }
    enqueue(ST_ACT, ACT_BLANK, 0, 0, 0);
    enqueue(ST_SET, D_BLACK, 0, 0, 0);                 /* 0x40FB80 */
    memset(cal_front, 0xE4, sizeof cal_front); memset(cal_back, 0xE4, sizeof cal_back);
    cal_page(n == 0 ? old : old, 0);
    cal_draw(cal_front, "CBAK.LF2", 0, 0, 1);
    cal_frame(0);
    cal_snap();
    ms += enqueue(ST_ZOOM, 0, 1200, 1, 0);            /* in 30 */
    if (n != 0) {
        int prev = se_cur;
        if (se_enabled) se_load(5);
        for (int d = old; d < n; d++) {
            memset(cal_back, 0xE4, sizeof cal_back);
            cal_page(d, 0); cal_page(d + 1, 1);
            for (int k = 0; k < 8; k++) {
                if (k == 3 && se_enabled) enqueue(ST_ACT, ACT_SE_PLAY, 0, 0, 0);
                cal_frame(k);
                cal_snap();
                ms += enqueue(ST_WAIT, 0, 110, 0, 0);
            }
        }
        if (se_enabled && prev != 0xFF) enqueue(ST_ACT, ACT_SE_LOAD, 0, prev, 0);
    }
    ms += enqueue(ST_WAIT, 0, 1200, 0, 0);            /* 0x4040A0(120): a click ends it */
    ms += enqueue(ST_ZOOM, 0, 1200, 0, 0);            /* out 30 */
    enqueue(ST_ACT, ACT_BLANK, 0, 0, 0);
    enqueue(ST_SET, D_NORMAL, 0, 0, 0);
    return ms;
}

/* chr_fade for the clock column with the wait argument w (0x419820(2, w)): 8 steps of
 * just over 2w x 10 ms */
static int clock_fade(int w) {
    int step = ((w * 2 * 10) * 64 / 1000 + 1) * 1000 / 64;
    return enqueue(ST_TRANS, 3, step * 8, TR_DITHER4, 0);
}

static int time_set(int n) {
    uint8_t *v = vm.var;
    static const uint8_t QUIET[] = {1, 4, 7, 10, 12, 14, 17};   /* no chime at these */
    int ms = 0, chime = 1, show;
    if (n == 0xF0) { v[0xAE] = 0; v[0xAF] = 0; return 0; }
    if (n == 0xF1) show = v[0xAE];
    else {
        int old = v[0xAE];
        v[0xAE] = (uint8_t)n;
        if (old >= n) return 0;
        if (disp == D_DIM) ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);
        for (int i = old; i <= n; i++) {
            enqueue(ST_ACT, ACT_CLOCK, 0, i, 0);
            if (i == old) { ms += clock_fade(4); ms += enqueue(ST_WAIT, 0, 300, 0, 0); }
            else ms += clock_fade(1);
        }
        show = n;
    }
    if (n == 0xF1) {
        if (disp == D_DIM) ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);
        enqueue(ST_ACT, ACT_CLOCK, 0, show, 0);
        ms += clock_fade(4);
    }
    for (size_t i = 0; i < sizeof QUIET; i++) if (QUIET[i] == show) chime = 0;
    if (chime && se_enabled) { se_load(23); audio_se_play(1, 0); }
    ms += enqueue(ST_WAIT, 0, 1200, 0, 0);
    if (chime && se_enabled) enqueue(ST_ACT, ACT_SE_STOP, 0, 0, 0);
    enqueue(ST_ACT, ACT_ERASE, 0, 3, 0);
    ms += clock_fade(4);
    return ms;
}

/* ---------------- weather (0x415F70 set, 0x4165D0 draw, 0x4166A0 rain, 0x416990 petals) ----------------
 * Drawn on the front buffer over everything but the text, moved every 80 ms.
 * 1-3 rain (60 streaks of 32 x 64 px; 2 starts from above, 3 stops falling in),
 * 4-6 petals (30), 7-9 petals (10; 5/8 start above, 6/9 stop). The petal
 * pictures are bytes in LVNS3.EXE (0x427AC0: 8 x 16x16, 0x4282C0: 8 x 8x8),
 * read from the EXE on the disc or in the folder. Weather ends at the next
 * scene change unless one is queued with F7 / 4B. */
static uint8_t *exe;
static size_t exe_len;
static int weather, weather_on = 1;      /* 0x434D30, 0x434E29, 0x43CA30 */
static int wx[60], wy[60], wframe;
static uint32_t wtick;
static uint8_t petal16[8][256], petal8[8][64];
static int have_petals;
static uint32_t wpal[8];
static uint32_t wrand = 1;
static int wrnd(void) { wrand = wrand * 1103515245u + 12345u; return (wrand >> 16) & 0xFF; }

static void load_exe_bits(const char *dir) {
    size_t len = 0;
    uint8_t *d = NULL;
    char path[1024];
    static const char *names[] = {"LVNS3.EXE", "LVNS3.org", "LVNS3.EX"};
    for (int i = 0; i < 3 && !d; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        d = malloc(206336); len = fread(d, 1, 206336, f); fclose(f);
        if (len != 206336) { free(d); d = NULL; }
    }
    if (!d && use_disc) d = disc_read_file(&disc, "LVNS3.EX", &len);
    if (d && len == 206336) {                          /* the 1997 EXE: .data raw 0x23000 = VA 0x425000 */
        memcpy(petal16, d + 0x25AC0, sizeof petal16);
        memcpy(petal8, d + 0x262C0, sizeof petal8);
        have_petals = 1;
        exe = d; exe_len = len;                        /* kept for the menu texts */
    } else free(d);
}

static void weather_set(int n) {                       /* 0x415F70 */
    if (!weather_on || n == weather) return;
    if (n == 0 || n == 0xFF) { if (n == 0 || (weather != 3 && weather != 6)) weather = 0; return; }
    static const uint8_t RAIN_DAY[8][3] = {{255,255,255},{239,247,255},{223,239,255},{207,231,255},{191,223,255},{175,215,255},{159,207,255},{143,199,255}};
    static const uint8_t RAIN_NIGHT[8][3] = {{159,159,159},{149,154,159},{139,149,159},{129,144,159},{119,139,159},{109,134,159},{99,129,159},{89,124,159}};
    static const uint8_t PETAL[8][3] = {{228,152,178},{231,154,190},{235,166,200},{239,179,211},{243,192,222},{247,205,233},{251,218,244},{255,231,255}};
    if (n >= 1 && n <= 3) {
        const uint8_t (*p)[3] = shown_bg != 0xFF && shown_bg / 50 >= 2 ? RAIN_NIGHT : RAIN_DAY;
        for (int i = 0; i < 8; i++) wpal[i] = rgb(p[i][0], p[i][1], p[i][2]);
        if (n != 3) {
            for (int i = 0; i < 60; i++) {
                wx[i] = wrnd() * 352 / 256 + (i & 1) * 320 - 32;
                wy[i] = n == 2 ? -496 * i : 16 * i;
            }
            if (n == 2) n = 1;
            wframe = 0;
        }
    } else if (n >= 4 && n <= 9) {
        for (int i = 0; i < 8; i++) wpal[i] = rgb(PETAL[i][0], PETAL[i][1], PETAL[i][2]);
        if (n != 6 && n != 9) {
            for (int i = 0; i < 30; i++) {
                wx[i] = wrnd() * 352 / 256 + ((i & 4) == 0) * 320 - 32;
                if (n == 4) wy[i] = 16 * i; else if (n == 5 || n == 8) wy[i] = -40 * i; else wy[i] = 48 * i;
            }
            if (n == 5) n = 4;
            if (n == 8) n = 7;
            wframe = 0;
        }
    } else return;
    weather = n;
    wtick = now_ms;
}

static void weather_step(void) {                       /* every 80 ms */
    if (weather >= 1 && weather <= 3) {
        for (int i = 0; i < 60; i++) {
            wx[i] += 32; wy[i] += 64;
            if (wx[i] >= 672) wx[i] -= 704;
            if (weather != 3 && wy[i] >= 544) wy[i] -= 608;
        }
    } else if (weather >= 4) {
        int n = weather >= 7 ? 10 : 30, c = wframe;
        static const int DX[4] = {16, 6, 12, 4}, DY[4] = {8, 3, 6, 2}, PH[4] = {0, 90, 45, 135}, KX[4] = {20, 8, 15, 5}, KY[4] = {4, 2, 3, 1};
        for (int j = 0; j < n; j++) {
            int g = j & 3;
            if ((j / 4) & 3) { wx[j] += DX[g]; wy[j] += DY[g]; }
            else {
                int ang = ((c + (j / 16) * 10) * 4 + PH[g]) % 180;
                int sv = (int)(sin(3.14159265358979 * ang / 180.0) * 32768);
                wx[j] += sv * KX[g] >> 15; wy[j] += (sv * KY[g] >> 15) + KY[g];
            }
            if (weather != 6 && weather != 9) {
                if (wx[j] >= 656) wx[j] -= 672;
                if (wy[j] >= 496) wy[j] -= 512;
            }
        }
    }
    wframe++;
}

/* draws onto the composed picture (fb space): not over text */
static void weather_draw(uint32_t *out, const uint32_t *textlayer) {
    if (!weather) return;
    while ((int32_t)(now_ms - wtick) >= 80) { wtick += 80; weather_step(); }
    if (weather <= 3) {
        for (int i = 0; i < 60; i++)
            for (int k = 0; k < 32; k++) {
                uint32_t c = wpal[(31 - k) >> 2];       /* m = 32 - k: colour 220 + (m-1)/4 */
                for (int h = 0; h < 2; h++) {
                    int x = wx[i] + k, y = wy[i] + 2 * k + h;
                    if (x < 0 || y < 0 || x >= W || y >= H || textlayer[y * W + x]) continue;
                    out[y * W + x] = disp_color(c);
                }
            }
        return;
    }
    if (!have_petals) return;
    int n = weather >= 7 ? 10 : 30;
    for (int i = 0; i < n; i++) {
        int f = (wframe / 2 + i) & 7, sz = (i & 1) ? 8 : 16;
        const uint8_t *spr = (i & 1) ? petal8[f] : petal16[f];
        for (int y = 0; y < sz; y++)
            for (int x = 0; x < sz; x++) {
                int v = spr[y * sz + x], px = wx[i] + x, py = wy[i] + y;
                if (!v || px < 0 || py < 0 || px >= W || py >= H || textlayer[py * W + px]) continue;
                out[py * W + px] = disp_color(wpal[(v - 1) & 7]);
            }
    }
}

/* ---- 0x408A20: a zoom that swells and returns along a sine over 1.2 s (n = 0, from
 * the centre) or 2 s (n = 1..5, anchored top-left, top-right, top, bottom, centre
 * at half strength), with sound effect 24 or 40. */
static int punch_dur;
static int punch(int n) {
    int se = n == 0 ? 24 : 40, prev = se_cur;
    punch_dur = n == 0 ? 1200 : 2000;
    if (se_enabled) { se_load(se); audio_se_play(1, 0); }
    int ms = enqueue(ST_ACT, ACT_PUNCH, punch_dur, n, 0);
    enqueue(ST_ACT, ACT_PUNCH, 0, -1, 0);
    if (se_enabled && prev != 0xFF) enqueue(ST_ACT, ACT_SE_LOAD, 0, prev, 0);
    return ms;
}
static void punch_rect(int *x, int *y, int *w, int *h) {   /* source rectangle, bottom-up y as in the EXE */
    uint32_t e = now_ms - punch_t0;
    if ((int)e > punch_dur) e = punch_dur;
    double s = sin(3.14159265358979 * (int)(e * 180 / punch_dur) / 180.0);
    int sx = (int)(s * 320), sy = (int)(s * 240);
    switch (punch_mode) {
    case 0: *x = (int)(s * 160); *y = (int)(s * 120); *w = W - 2 * *x; *h = H - 2 * *y; break;
    case 1: *x = 0; *y = sy; *w = W - sx; *h = H - sy; break;
    case 2: *x = sx; *w = W - sx; *y = sy; *h = H - sy; break;
    case 3: *w = W - sx; *x = sx / 2; *y = sy; *h = H - sy; break;
    case 4: *w = W - sx; *x = sx / 2; *y = 0; *h = H - sy; break;
    default: *w = W - sx; *x = sx / 2; *y = sy / 2; *h = H - sy; break;
    }
    *y = H - *y - *h;                                  /* to top-down */
}

/* one media/screen opcode, from the bytecode or from a message */
static int cmd(void *ctx, int op, const uint8_t *a) {
    (void)ctx;
    switch (op) {
    case 0x3C: h_bg(a[0]); return 0;
    case 0x3D: h_bg_erase(a[0]); return 0;
    case 0x3F: h_fill(a[0]); return 0;
    case 0x41: h_cg('H', a[0]); return 0;
    case 0x42: h_cg('V', a[0]); return 0;
    case 0x43: h_chr(a[0], a[1] << 8 | a[2]); return 0;     /* drawn into the back buffer only */
    case 0x44:                                         /* show (0x40D0..., 0x41242A) */
        if (a[0] == 0) {                               /* 0x418BB0 at once / 0x418C10 one slot at once */
            if (a[1] == 0) { enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0); return 0; }
            enqueue(ST_TRANS, a[1], 0, TR_INSTANT_R, 0); return 0;
        }
        if (a[0] == 2) return chr_fade(a[1]);         /* 0x4193A0 / 0x419820: dither, 4 ticks x2 */
        enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0); return 0;   /* 1, 3: not used by the scripts */
    case 0x45: return in_effect(a[0]);
    case 0x6B: memset(textl, 0, sizeof textl); enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0); return 0;   /* 0x418BB0 */
    case 0x40: return out_effect(a[0]);                /* 0x408EE0 */
    case 0x61: vm.var[a[0]] = a[1]; return 0;         /* in messages */
    case 0x62: vm.var[a[0]] += a[1]; return 0;
    case 0x70: case 0x76: disp = disp_from = D_NORMAL; anim_dur = 0; return 0;   /* 0x40FB30 */
    case 0x71: disp = disp_from = D_BLACK; anim_dur = 0; return 0;               /* 0x40FB80 */
    case 0x72: case 0x7C: if (disp == D_BLACK) return 0; return enqueue(ST_ANIM, D_BLACK, FADE_MS(a[0]), 0, 0);
    case 0x73: case 0x7B: if (disp == D_NORMAL) return 0; return enqueue(ST_ANIM, D_NORMAL, FADE_MS(a[0]), 0, 0);
    case 0x77: if (disp == D_WHITE) return 0; return enqueue(ST_ANIM, D_WHITE, FADE_MS(a[0]), 0, 0);
    case 0x78: if (disp == D_NORMAL) return 0; return enqueue(ST_ANIM, D_NORMAL, FADE_MS(a[0]), 0, 0);
    case 0x79: if (disp != D_DIM) return 0; return enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);          /* 0x40EFA0 */
    case 0x7A: if (disp != D_NORMAL && disp != D_WHITE) return 0; return enqueue(ST_ANIM, D_DIM, 300, 0, 0); /* 0x40ED00 */
    /* CD music (0x401230 and friends); current track = 0x434D42 */
    case 0x80: case 0x88: return mus_play(a[0], op == 0x80);
    case 0x81: mus_state = 2; audio_music_set_loop(0); return 0;     /* 0x401510 */
    case 0x82: mus_do(MUS_STOP, 0, 0); mus_cur = 0xFF; mus_state = 0; return 0;   /* 0x401490 */
    case 0x85: {                                       /* 0x401520: fade out, then stop */
        if (mus_state == 0) return 0;
        int fade = mus_cur != 0xFF;
        mus_do(fade ? MUS_FADE_STOP : MUS_STOP, 0, 0);
        mus_cur = 0xFF; mus_state = 0;
        return fade ? MUS_FADE_MS : 0;
    }
    case 0x86: {                                       /* 0x401610: wait for a one-shot track to end */
        if (mus_state != 1) return 0;
        int ms = 0;
        if (!mus_loop && mus_cur != 0xFF) {
            int left = audio_music_remaining_ms();     /* polled every 600 ms */
            if (left > 0) ms = (left + 599) / 600 * 600;
        }
        if (ms == 0) mus_do(MUS_STOP, 0, 0);          /* else it simply runs out */
        mus_cur = 0xFF; mus_state = 0;
        return ms;
    }
    case 0x87:                                         /* 0x40D692: queue for the next scene change */
        if (a[0] == mus_cur) { mus_queue = 0; if (mus_state == 2) { mus_state = 1; audio_music_set_loop(1); } }
        else mus_queue = a[0];
        return 0;
    /* sound effect buffer (0x401A20 ...) */
    case 0xA0: se_load(a[0]); return 0;
    case 0xA1: audio_se_unload(); se_cur = 0xFF; return 0;
    case 0xBC: case 0x92: return quake(a[0]);         /* 0x408280 */
    case 0x32: case 0xF5: return date_set(a[0]);
    case 0xCF: case 0x4A: weather_set(a[0]); return 0;   /* 0x415F70 */
    case 0xF7: case 0x4B: weather_next = a[0]; return 0;
    case 0x46: filter = a[0]; compose(); apply_filter(screen, a[0]); return 0;   /* filter, shown at once */
    case 0x47: filter_next = a[0]; return 0;
    case 0x48: filter = a[0]; compose(); return 0;
    case 0xF8: case 0x9A: return punch(a[0]);
    case 0x33: case 0xF6: return time_set(a[0]);
    case 0xA2: audio_se_play(a[0], 0); return 0;                 /* loops (0 = endless) */
    case 0xA7: audio_se_play(a[0], a[1] * 20); return 0;         /* with a fade-in */
    case 0xA3: { int ms = audio_se_remaining_ms(); return ms > 2000 ? 2000 : ms > 0 ? ms : 0; }
    case 0xA6: case 0xA8: audio_se_fadeout(1000); return 1000;
    case 0xBD: case 0xBE: case 0xBF: case 0xC0: {      /* scene change with transitions (0x412C42) */
        int n = a[0], out = a[1], in = a[2], ms = 0;
        /* nothing if it is already shown (0x434D4A / 4C / 4D; BE always runs) */
        if ((op == 0xBD && n == shown_bg) || (op == 0xBF && n == shown_v) || (op == 0xC0 && n == shown_h)) return 0;
        enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0);
        if (out != 0 && out != 0x0B) {                 /* pal_undim, then 200 ms either way */
            if (disp == D_DIM) ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);
            ms += enqueue(ST_WAIT, 0, 200, 0, 0);
        }
        if (out != 0xFF) ms += out_effect(out);
        ms += enqueue(ST_SCENE, 0, 0, op, n);
        { int act, mn, w = mus_scene(&act, &mn); if (act != MUS_NONE) ms += enqueue(ST_MUSIC, act, w, 0, mn); }
        if (in != 0xFF) ms += in_effect(in);
        if (n != 0) ms += enqueue(ST_WAIT, 0, 1000, 0, 0);
        ms += enqueue(ST_ANIM, D_DIM, 300, 0, 0);
        return ms;
    }
    case 0xC1: case 0xC2: case 0xC3: return msg_chr(op, a);
    case 0xC5: case 0xC6: return msg_chr3(op, a);
    case 0xC4: {                                       /* slot hi lo bg out in: background and character (0x412F60) */
        int out = a[4], in = a[5], ms = 0;
        enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0);
        if (out != 0 && out != 0x0B) {
            if (disp == D_DIM) ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0);
            ms += enqueue(ST_WAIT, 0, 200, 0, 0);
        }
        if (out != 0xFF) ms += out_effect(out);
        ms += enqueue(ST_SCENE, 0, 0, 0xBD, a[3]);
        enqueue(ST_ACT, ACT_CHR, 0, a[0], a[1] << 8 | a[2]);
        { int act, mn, w = mus_scene(&act, &mn); if (act != MUS_NONE) ms += enqueue(ST_MUSIC, act, w, 0, mn); }
        if (in != 0xFF) ms += in_effect(in);
        ms += enqueue(ST_WAIT, 0, 1000, 0, 0);
        ms += enqueue(ST_ANIM, D_DIM, 300, 0, 0);
        return ms;
    }
    default: return 0;
    }
}

/* control codes inside messages */
static int text_ctrl(void *ctx, int code, const uint8_t *a) { return cmd(ctx, code, a); }

/* ---------------- typing, waits, choices ---------------- */

#define CHAR_MS 10
#define TICK_US 15625
#define ICON_MS 30
static uint32_t next_after(uint32_t start, int ms) {   /* GetTickCount pacing, see docs */
    uint64_t t0 = (uint64_t)start * 1000 / TICK_US, t = t0 + 1;
    while ((t - t0) * TICK_US / 1000 <= (uint64_t)ms) t++;
    return (uint32_t)((t * TICK_US + 999) / 1000);
}

enum { S_TYPE, S_WAIT, S_PAGE, S_CHOICE, S_SLEEP, S_END, S_PAUSE };
static int state = S_END;
static uint32_t next_char, next_icon, sleep_until, pause_until;
static int icon_on, icon_tick, icon_x, icon_y, icon_glyph;
static uint32_t icon_save[26 * 26];
static int choice_cur, choice_y0;
static char status[160];

static void icon_area(int save) {
    for (int y = 0; y < 26; y++)
        for (int x = 0; x < 26; x++) {
            int px = icon_x + x, py = icon_y + y;
            if (px < 0 || py < 0 || px >= W || py >= H) continue;
            if (save) icon_save[y * 26 + x] = textl[py * W + px];
            else textl[py * W + px] = icon_save[y * 26 + x];
        }
}
static void icon_show(int g, uint32_t now) {
    icon_glyph = g; icon_x = ts.x; icon_y = ts.y;
    icon_area(1); glyph_cb(NULL, g, icon_x, icon_y, 0xE5, 0xE4);
    icon_on = 1; icon_tick = 0; next_icon = now + ICON_MS;
}
static void icon_hide(void) { if (icon_on) icon_area(0); icon_on = 0; }
static void icon_update(uint32_t now) {
    if (!icon_on) return;
    while ((int32_t)(now - next_icon) >= 0) {
        next_icon += ICON_MS;
        icon_tick = (icon_tick + 1) & 7;
        if ((icon_tick & 3) == 3) { if (icon_tick >= 4) glyph_cb(NULL, icon_glyph, icon_x, icon_y, 0xE5, 0xE4); else icon_area(0); }
    }
}

static void text_reset(void) {
    memset(textl, 0, sizeof textl);
    ts.x = ts.margin = TEXT_X; ts.y = TEXT_Y; ts.wrapped = 0;
    ts.glyph = glyph_cb; ts.ctrl = text_ctrl; ts.ctx = NULL;
    ts.colour = 0xE5; ts.shadow = 0xE4; ts.speed = 1; ts.noskip = 0; ts.typing = 1; ts.names = names;
}

static int menu_key(int act);
static void title_open(void);
static int msg_ok(int m) { return msg_scn && msg_scn->nblocks >= 2 && m >= 0 && m < msg_scn->block[1].nentries; }

static void gs_snapshot(void);
static void begin_message(int m, uint32_t now) {
    msg_scn = &vm.scn;
    gs_snapshot();                                     /* 0x40FCB0: what a save holds */
    icon_hide();
    text_reset();
    if (disp == D_NORMAL && !anim_dur) disp = disp_from = D_DIM;   /* 0x4025C0 dims at once */
    if (!msg_ok(m)) { state = S_END; snprintf(status, sizeof status, "missing message %d", m); return; }
    text_begin(&ts, msg_scn->block[1].entry[m], msg_scn->block[1].entry_len[m]);
    state = S_TYPE; next_char = now;
}

static void draw_choices(void) {
    /* clear the option area, then draw every option: current one white, others grey */
    for (int y = choice_y0; y < H; y++) memset(textl + y * W, 0, W * 4);
    TextState save = ts;
    for (int i = 0; i < vm.nchoices; i++) {
        ts.colour = i == choice_cur ? 0xE5 : 0xE6; ts.shadow = 0xE4;
        ts.x = ts.margin = TEXT_X; ts.y = choice_y0 + i * 30; ts.wrapped = 0;
        if (msg_ok(vm.choice_msg[i])) {
            text_begin(&ts, msg_scn->block[1].entry[vm.choice_msg[i]], msg_scn->block[1].entry_len[vm.choice_msg[i]]);
            ts.ctrl = NULL;
            while (text_run(&ts, 0) != TEXT_END) {}
        }
    }
    ts = save;
}

static void run_vm(uint32_t now);

static void after_text(uint32_t now) {               /* message finished */
    if (state == S_CHOICE) return;
    icon_hide();
    if (vm.msg_op != 0x69) { memset(textl, 0, sizeof textl); memcpy(screen, back, sizeof screen); }   /* 0x418BB0 */
    run_vm(now);
}

static void type_update(uint32_t now) {
    while (state == S_TYPE) {
        int slow = ts.typing && ts.speed > 0;            /* wait_ticks(v2) after each character */
        if (slow && (int32_t)(now - next_char) < 0) break;
        int r = text_run(&ts, slow);
        if (r == TEXT_CHAR) { next_char = next_after(next_char, ts.speed * CHAR_MS); if ((int32_t)(now - next_char) > 100) next_char = now; continue; }
        if (r == TEXT_PAUSE) { state = S_PAUSE; pause_until = now + ts.pause_ms; break; }
        if (r == TEXT_WAIT) { state = S_WAIT; icon_show(0xFA - 1, now); }
        else if (r == TEXT_PAGE) { state = S_PAGE; icon_show(0xFD - 1, now); }
        else {                                            /* TEXT_END */
            if (vm.nchoices && choice_y0 < 0) {           /* prompt of a choice done */
                choice_y0 = ts.y + 30 + 12; choice_cur = 0; state = S_CHOICE; draw_choices();
            } else after_text(now);
        }
    }
}

static void run_vm(uint32_t now) {
    vm.nchoices = 0;
    int r = vm_run(&vm);
    switch (r) {
    case VM_MSG: choice_y0 = 0; begin_message(vm.msg, now); break;
    case VM_CHOICE:
        choice_y0 = -1;                                  /* set after the prompt is typed */
        begin_message(vm.msg, now);
        break;
    case VM_WAIT: state = S_SLEEP; sleep_until = now + vm.wait_ms; break;
    case VM_END: title_open(); break;
    default: state = S_END; snprintf(status, sizeof status, "ERROR: %s", vm.error); break;
    }
}

static void press_a(uint32_t now) {
    switch (state) {
    case S_TYPE: if (!ts.noskip) ts.typing = 0; break;   /* 0x412299 */
    case S_WAIT: case S_PAGE:
        icon_hide();
        if (state == S_PAGE) { memset(textl, 0, sizeof textl); ts.x = ts.margin; ts.y = TEXT_Y; ts.wrapped = 0; }
        state = S_TYPE; next_char = now;
        break;
    case S_CHOICE:
        vm_choose(&vm, choice_cur);
        vm.nchoices = 0;
        state = S_END;
        after_text(now);
        break;
    default: break;
    }
}

static void move_choice(int d) {
    if (state != S_CHOICE || !vm.nchoices) return;
    choice_cur = (choice_cur + d + vm.nchoices) % vm.nchoices;
    draw_choices();
}

static void update(uint32_t now) {
    now_ms = now;
    steps_update(now);
    if (state == S_PAUSE && (int32_t)(now - pause_until) >= 0) { steps_finish(); state = S_TYPE; next_char = now; }
    if (state == S_SLEEP && (int32_t)(now - sleep_until) >= 0) { steps_finish(); state = S_END; run_vm(now); }
    type_update(now);
    icon_update(now);
}

/* ---------------- info bar ---------------- */

static int ascii_glyph(char c) {
    if (c >= 'A' && c <= 'Z') return 1 + (c - 'A');
    if (c >= 'a' && c <= 'z') return 27 + (c - 'a');
    if (c >= '0' && c <= '9') return 53 + (c - '0');
    return -1;
}

static void draw_info(void) {
    char s[64];
    snprintf(s, sizeof s, "%04X %d", vm.scn_id, vm.pos);
    for (int i = (H - 30) * W; i < W * H; i++) fb[i] = (fb[i] >> 2 & 0x3F3F3F) | 0xFF000000;
    int x = 6;
    for (const char *p = s; *p; p++, x += 24) { int g = ascii_glyph(*p); if (g >= 0) glyph_to(fb, g, x, H - 27, 0xFFFFFF00); }
}

/* ---------------- main ---------------- */

static void fatal(const char *msg) {
#ifdef __SWITCH__
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad; padInitializeDefault(&pad);
    printf("toheart-nx\n\n%s\n\nPress + to exit.\n", msg);
    while (appletMainLoop()) { padUpdate(&pad); if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break; consoleUpdate(NULL); }
    consoleExit(NULL);
#else
    fprintf(stderr, "%s\n", msg);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "toheart-nx", msg, NULL);
#endif
    exit(1);
}


static int ends_with_ci(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcasecmp(s + a - b, suf) == 0;
}

/* Opens the PAKs from a CD image: `path` is a .cue, or a folder holding one. */
static int try_disc(const char *path) {
    char cue[1024] = {0};
    if (ends_with_ci(path, ".cue")) snprintf(cue, sizeof cue, "%s", path);
    else {
        DIR *dp = opendir(path);
        if (!dp) return 0;
        struct dirent *e;
        while ((e = readdir(dp)) != NULL)
            if (ends_with_ci(e->d_name, ".cue")) { snprintf(cue, sizeof cue, "%s/%s", path, e->d_name); break; }
        closedir(dp);
        if (!cue[0]) return 0;
    }
    if (disc_open(&disc, cue) != 0) return 0;
    size_t dl = 0, sl = 0;
    uint8_t *d = disc_read_file(&disc, "LVNS3DAT.PAK", &dl);
    uint8_t *sc = d ? disc_read_file(&disc, "LVNS3SCN.PAK", &sl) : NULL;
    if (!d || !sc || pak_open_mem(&dat, d, dl) != 0 || pak_open_mem(&scnpak, sc, sl) != 0) {
        if (!dat.data) free(d);
        if (!scnpak.data) free(sc);
        pak_close(&dat); pak_close(&scnpak);
        return 0;
    }
    return 1;
}

/* LVNS3_xx.SAV (0x405390): 9028 bytes; bytes 0xB3.. are plain + key[i % 179] + i,
 * key = the first 179 bytes; u32 at 0x11C = byte sum of the plain file with it zeroed */
static int sav_decode(uint8_t *d, size_t len) {
    if (len != 9028) return 0;
    uint32_t want = d[0x11C] | d[0x11D] << 8 | d[0x11E] << 16 | (uint32_t)d[0x11F] << 24, sum = 0;
    for (size_t i = 0xB3; i < len; i++) d[i] = (uint8_t)(d[i] - d[i % 0xB3] - i);
    d[0x11C] = d[0x11D] = d[0x11E] = d[0x11F] = 0;
    for (size_t i = 0; i < len; i++) sum += d[i];
    return sum == want;
}

static void load_names(const char *dir) {
    size_t len = 0;
    uint8_t *d = NULL;
    char path[1024];
    snprintf(path, sizeof path, "%s/LVNS3_99.SAV", dir);
    FILE *f = fopen(path, "rb");
    if (f) {
        d = malloc(9028); len = fread(d, 1, 9028, f);
        if (fgetc(f) != EOF) len = 0;
        fclose(f);
    } else if (use_disc) d = disc_read_file(&disc, "LVNS3_99.SAV", &len);
    if (d && sav_decode(d, len))
        for (int i = 0; i < 30; i++) names[i] = d[0xB4 + i * 2] | d[0xB5 + i * 2] << 8;
    free(d);
}

static void open_data(const char *dir) {
    char path[1024], err[1400];
    use_disc = try_disc(dir);
    if (!use_disc) {
        snprintf(path, sizeof path, "%s/LVNS3DAT.PAK", dir);
        if (pak_open(&dat, path) != 0) {
            snprintf(err, sizeof err, "No ToHeart data in %s\nPut the CD image there (.cue + .bin),\nor LVNS3DAT.PAK and LVNS3SCN.PAK.", dir);
            fatal(err);
        }
        snprintf(path, sizeof path, "%s/LVNS3SCN.PAK", dir);
        if (pak_open(&scnpak, path) != 0) { snprintf(err, sizeof err, "Cannot open %s", path); fatal(err); }
    }
    load_names(dir);
    load_exe_bits(dir);
    size_t flen;
    font = pak_read_name(&dat, "KNJ_ALL.KNJ", &flen);
    if (!font) fatal("KNJ_ALL.KNJ not found in LVNS3DAT.PAK");
    font_count = (int)(flen / 72);
    chr_pal = pak_read_name(&dat, "CHR_PAL.DAT", &chr_pal_len);
}


/* ---------------- game state, saves, menus, title ----------------
 * A save is the game-state block of LVNS3.EXE (0x434C40, 9028 bytes) as it was
 * when the current message began (0x40FCB0), encrypted (0x405300). Offsets: 0xB4
 * names, 0xF0 weather, 0xF2 character draw order[6], 0xFE script position (the
 * message opcode), 0x100 script, 0x102 music, 0x103 sound effect, 0x10A..0x10D
 * background / V CG / H CG, 0x10E characters[6], 0x11A colour filter, 0x120
 * variables (0x1B2.. the save time), 0x1BA "not a normal save". Loading follows
 * 0x40FD10. Saves are LVNS3_00..04.SAV beside the data, the same files as the PC
 * version's. */
static char save_dir[1024] = ".";
static uint8_t gs_snap[9028], gs_extra[0x5E];          /* extra: flags past variable 0xFF (0x220..0x27D) */
static int gs_have;

static void put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static int get16(const uint8_t *p) { return p[0] | p[1] << 8; }

static void gs_snapshot(void) {
    uint8_t *g = gs_snap;
    memset(g, 0, sizeof gs_snap);
    for (int i = 0; i < 30; i++) put16(g + 0xB4 + i * 2, names[i]);
    g[0xF0] = (uint8_t)weather;
    for (int s = 0; s < 6; s++) {                      /* rank of each character in drawing order */
        int r = 0xFFFF;
        if (slots[s].id >= 0) { r = 0; for (int t = 0; t < 6; t++) if (slots[t].id >= 0 && slots[t].order < slots[s].order) r++; }
        put16(g + 0xF2 + s * 2, r);
    }
    put16(g + 0xFE, vm.op_pos); put16(g + 0x100, vm.scn_id);
    g[0x102] = (uint8_t)mus_cur; g[0x103] = (uint8_t)se_cur;
    g[0x10A] = (uint8_t)shown_bg; g[0x10B] = (uint8_t)shown_bg; g[0x10C] = (uint8_t)shown_v; g[0x10D] = (uint8_t)shown_h;
    for (int s = 0; s < 6; s++) put16(g + 0x10E + s * 2, slot_id(s));
    g[0x11A] = (uint8_t)filter;
    memcpy(g + 0x120, vm.var, 256);
    memcpy(g + 0x220, gs_extra, sizeof gs_extra);
    gs_have = 1;
}

static void sav_encode(uint8_t *d) {                    /* 0x405300 */
    uint32_t sum = 0;
    for (int i = 0; i < 0xB3; i++) d[i] = (uint8_t)wrnd();
    d[0x2343] = (uint8_t)wrnd();
    d[0x11C] = d[0x11D] = d[0x11E] = d[0x11F] = 0;
    for (int i = 0; i < 9028; i++) sum += d[i];
    for (int i = 0xB3; i < 9028; i++) d[i] = (uint8_t)(d[i] + d[i % 0xB3] + i);
    d[0x11C] = (uint8_t)sum; d[0x11D] = (uint8_t)(sum >> 8); d[0x11E] = (uint8_t)(sum >> 16); d[0x11F] = (uint8_t)(sum >> 24);
}

static int sav_read(int slot, uint8_t *d) {
    char path[1100];
    snprintf(path, sizeof path, "%s/LVNS3_%02d.SAV", save_dir, slot);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(d, 1, 9028, f);
    int extra = fgetc(f) != EOF;
    fclose(f);
    return n == 9028 && !extra && sav_decode(d, 9028) && !d[0x1BA];
}

static int game_save(int slot) {                        /* 0x405220 */
    if (!gs_have) return -1;
    uint8_t d[9028];
    memcpy(d, gs_snap, sizeof d);
    time_t t = time(NULL); struct tm *tm = localtime(&t);
    put16(d + 0x1B2, tm->tm_year + 1900);
    d[0x1B4] = (uint8_t)(tm->tm_mon + 1); d[0x1B5] = (uint8_t)tm->tm_mday;
    d[0x1B6] = (uint8_t)tm->tm_hour; d[0x1B7] = (uint8_t)tm->tm_min; d[0x1B8] = (uint8_t)tm->tm_sec;
    sav_encode(d);
    char path[1100];
    snprintf(path, sizeof path, "%s/LVNS3_%02d.SAV", save_dir, slot);
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(d, 1, 9028, f) == 9028;
    fclose(f);
    return ok ? 0 : -1;
}

static void run_vm(uint32_t now);
static int game_load(int slot) {                        /* 0x40FD10 */
    uint8_t g[9028];
    if (!sav_read(slot, g)) return -1;
    qh = qt = 0; q_started = 0;
    audio_music_stop(); mus_cur = 0xFF; mus_state = 0; mus_queue = 0;
    audio_se_unload(); se_cur = 0xFF;
    weather = 0; weather_next = 0; filter = filter_next = 0;
    clear_slots(); pal_cur[0] = pal_cur[1] = pal_old[0] = pal_old[1] = -1;
    fill(clean, rgb(0, 0, 0)); fill(back, rgb(0, 0, 0)); fill(screen, rgb(0, 0, 0)); memset(textl, 0, sizeof textl);
    for (int i = 0; i < 30; i++) names[i] = (uint16_t)get16(g + 0xB4 + i * 2);
    if (vm_resume(&vm, get16(g + 0x100), get16(g + 0xFE)) != 0) return -1;
    memcpy(vm.var, g + 0x120, 210);                    /* variables 0..0xD1 */
    memcpy(vm.var + 0xDE, g + 0x1FE, 0x22);            /* flags (0x434E3E, 128 bytes) */
    memcpy(gs_extra, g + 0x220, sizeof gs_extra);
    shown_bg = shown_v = shown_h = 0xFF;
    if (g[0x102] != 0xFF) mus_play(g[0x102], 1);
    if (g[0x10A] != 0xFF) { h_bg(g[0x10B]); shown_bg = g[0x10B]; }
    else if (g[0x10C] != 0xFF) { h_cg('V', g[0x10C]); shown_v = g[0x10C]; }
    else if (g[0x10D] != 0xFF) { h_cg('H', g[0x10D]); shown_h = g[0x10D]; }
    for (int l = 0; l < 6; l++)
        for (int s = 0; s < 6; s++)
            if (get16(g + 0xF2 + s * 2) == l && get16(g + 0x10E + s * 2) != 0xFFFF) h_chr(s, get16(g + 0x10E + s * 2));
    if (g[0x103] != 0xFF) se_load(g[0x103]);
    if (g[0x11A]) { filter = g[0x11A]; compose(); }
    weather_set(g[0xF0]);
    disp = disp_from = D_BLACK;
    in_effect(0);                                       /* fade in */
    enqueue(ST_WAIT, 0, 300, 0, 0);
    state = S_SLEEP; sleep_until = now_ms + 1100;
    return 0;
}

/* ---- menus: texts are the EXE's (glyph strings, .data) ---- */
static const uint8_t *exe_ptr(uint32_t va) {           /* .data VA 0x425000.. = file 0x23000.. */
    if (!exe || va < 0x425000 || va >= 0x425000 + 0xA400) return NULL;
    return exe + 0x23000 + (va - 0x425000);
}
static const uint8_t *exe_str(uint32_t table, int i) {
    const uint8_t *p = exe_ptr(table + 4 * i);
    if (!p) return NULL;
    return exe_ptr((uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24));
}
static void menu_text(const uint8_t *s, int x, int y, int colour) {   /* msg_run(x, y, s, colour, 0xE4, 0, 0) */
    if (!s) return;
    TextState t = ts;
    int len = 0;
    while (len < 400 && s[len] != 0xAF) len++;
    text_begin(&t, s, len + 1);
    t.x = t.margin = x; t.y = y; t.wrapped = 0; t.ctrl = NULL; t.colour = colour; t.shadow = 0xE4; t.names = names;
    while (text_run(&t, 0) != TEXT_END) {}
}

enum { M_NONE, M_RCLICK, M_SLOTS, M_TITLE, M_HIDE };
static int menu = M_NONE, menu_cur, menu_n, menu_slots_save, menu_ret;
static uint32_t textl_save[W * H];
static int menu_state_save;

static void menu_draw(void) {
    memset(textl, 0, sizeof textl);
    if (menu == M_RCLICK) {                            /* 0x415110: items at (240, 140), 34 px apart */
        for (int i = 0; i < menu_n; i++) {
            int en = i != 3 && i != 4 && i != 6;       /* 回想, 名前変更, アルバム: not done yet */
            menu_text(exe_str(0x429218, i), 240, 140 + i * 34, !en ? 0xE7 : i == menu_cur ? 0xE5 : 0xE6);
        }
    } else if (menu == M_SLOTS) {                      /* 0x414C30: five frames 86 px high from y 40 */
        menu_text(exe_str(0x4294B8, menu_slots_save ? 1 : 0), 64, 8, 0xE5);
        for (int k = 0; k < 5; k++) {
            uint32_t c = pal_text(k == menu_cur ? 0xE5 : 0xE6), sh = pal_text(0xE4);
            int y0 = 40 + k * 86;
            for (int pass = 0; pass < 2; pass++) {
                uint32_t col = pass ? c : sh; int o = pass ? 0 : 2;
                for (int x = 64 + o; x <= 575 + o; x++) for (int yy = 0; yy < 4; yy++) { textl[(y0 + o + yy) * W + x] = col; textl[(y0 + 78 + o + yy) * W + x] = col; }
                for (int y = y0 + 4 + o; y <= y0 + 81 + o; y++) for (int xx = 0; xx < 4; xx++) { textl[y * W + 64 + o + xx] = col; textl[y * W + 572 + o + xx] = col; }
            }
            menu_text(exe_str(0x4290D8, k), 96, 56 + k * 86, k == menu_cur ? 0xE5 : 0xE6);
            uint8_t d[9028];
            if (sav_read(k, d)) {                      /* name (0xCC) and the time it was saved */
                int x = 272;
                for (int i = 0; i < 6; i++, x += 24) { int v = get16(d + 0xCC + i * 2); if (v != 0xFFFF) glyph_cb(NULL, v - 1, x, 56 + k * 86, k == menu_cur ? 0xE5 : 0xE6, 0xE4); }
                char tbuf[32];
                snprintf(tbuf, sizeof tbuf, "%04d %02d %02d  %02d %02d", get16(d + 0x1B2), d[0x1B4], d[0x1B5], d[0x1B6], d[0x1B7]);
                int xx = 272;
                for (const char *q = tbuf; *q; q++, xx += 16) { int g = ascii_glyph(*q); if (g >= 0) glyph_cb(NULL, g, xx, 86 + k * 86, k == menu_cur ? 0xE5 : 0xE6, 0xE4); }
            } else menu_text(exe_ptr(0x429BC0), 272, (k + 1) * 86 - 22, k == menu_cur ? 0xE5 : 0xE6);
        }
    } else if (menu == M_TITLE) {                      /* 0x429150: 続きから / 初めから / おまけ / おまけ2 */
        for (int i = 0; i < 2; i++)
            menu_text(exe_str(0x429150, i), 236, 280 + i * 34, i == menu_cur ? 0xE5 : 0xE6);
    }
}

static void menu_open(int m) {
    if (menu == M_NONE) { memcpy(textl_save, textl, sizeof textl); menu_state_save = state; }
    menu = m; menu_cur = 0;
    menu_n = m == M_RCLICK ? 8 : m == M_SLOTS ? 5 : 2;
    menu_draw();
}
static void menu_close(void) {
    menu = M_NONE;
    memcpy(textl, textl_save, sizeof textl);
}

static void start_game(void);
static void font_cycle(void);

/* returns 1 if the key was used by a menu */
static int menu_key(int act) {                         /* act: 1 A, 2 up, 3 down, 4 B/menu */
    if (menu == M_NONE) return 0;
    if (menu == M_HIDE) { menu_close(); return 1; }
    if (act == 2) { menu_cur = (menu_cur + menu_n - 1) % menu_n; menu_draw(); return 1; }
    if (act == 3) { menu_cur = (menu_cur + 1) % menu_n; menu_draw(); return 1; }
    if (act == 4) {
        if (menu == M_SLOTS && menu_ret == M_RCLICK) { menu = M_RCLICK; menu_n = 8; menu_cur = menu_slots_save ? 2 : 1; menu_draw(); }
        else if (menu == M_SLOTS && menu_ret == M_TITLE) { menu = M_TITLE; menu_n = 2; menu_cur = 0; menu_draw(); }
        else if (menu != M_TITLE) menu_close();
        return 1;
    }
    if (act != 1) return 1;
    if (menu == M_RCLICK) {
        switch (menu_cur) {
        case 0: menu = M_HIDE; memset(textl, 0, sizeof textl); break;        /* 文字を消す */
        case 1: case 2: menu_slots_save = menu_cur == 2; menu_ret = M_RCLICK; menu = M_SLOTS; menu_n = 5; menu_cur = 0; menu_draw(); break;
        case 5: font_cycle(); menu_close(); break;
        case 7: menu_close(); title_open(); break;     /* ゲーム終了: back to the title */
        default: break;
        }
    } else if (menu == M_SLOTS) {
        int k = menu_cur;
        if (menu_slots_save) { game_save(k); menu_draw(); }
        else {
            uint8_t d[9028];
            if (sav_read(k, d)) { menu = M_NONE; memset(textl, 0, sizeof textl); memset(textl_save, 0, sizeof textl_save); game_load(k); }
        }
    } else if (menu == M_TITLE) {
        if (menu_cur == 0) { menu_slots_save = 0; menu_ret = M_TITLE; menu = M_SLOTS; menu_n = 5; menu_cur = 0; menu_draw(); }
        else { menu = M_NONE; memset(textl, 0, sizeof textl); start_game(); }
    }
    return 1;
}

/* フォント変更: Leaf font, then each LVNS3_01..07.KNJ that exists (0x4147F0) */
static int font_choice;
static void font_cycle(void) {
    for (int k = 1; k <= 8; k++) {
        int n = (font_choice + k) % 8;
        uint8_t *f = NULL; size_t len = 0;
        if (n == 0) f = pak_read_name(&dat, "KNJ_ALL.KNJ", &len);
        else {
            char path[1100]; snprintf(path, sizeof path, "%s/LVNS3_%02d.KNJ", save_dir, n);
            FILE *fp = fopen(path, "rb");
            if (fp) { f = malloc(199368); len = fread(f, 1, 199368, fp); fclose(fp); if (len != 199368) { free(f); f = NULL; } }
        }
        if (f) { free(font); font = f; font_count = (int)(len / 72); font_choice = n; return; }
    }
}

/* title (approximated: TITLE.LF2 on black with petals; the opening animation
 * 0x407BE0 and the Leaf logo 0x406810 are not done) */
static void title_open(void) {
    qh = qt = 0; q_started = 0;
    audio_music_stop(); mus_cur = 0xFF; mus_state = 0;
    audio_se_unload(); se_cur = 0xFF;
    clear_slots(); filter = filter_next = 0;
    fill(clean, rgb(0, 0, 0));
    LF2Image img;
    if (load_lf2("TITLE.LF2", &img) == 0) { blit(clean, &img, img.x, img.y, (const uint8_t (*)[3])img.pal); lf2_free(&img); }
    compose(); memcpy(screen, back, sizeof screen);
    memset(textl, 0, sizeof textl);
    weather = 0; weather_set(5);
    disp = disp_from = D_NORMAL; anim_dur = 0;
    state = S_END; status[0] = 0;
    menu = M_NONE; menu_open(M_TITLE);
}

static void start_game(void) {
    weather = 0; qh = qt = 0;
    vm.host = (VmHost){ NULL, h_load_script, cmd, h_trace };
    clear_slots();
    fill(clean, rgb(0, 0, 0)); fill(back, rgb(0, 0, 0)); fill(screen, rgb(0, 0, 0));
    if (vm_start(&vm, 0x0000, 1) != 0) { snprintf(status, sizeof status, "ERROR: %s", vm.error); state = S_END; return; }
    run_vm(SDL_GetTicks());
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : DATA_DIR;
    open_data(dir);
    {   /* saves beside the data (the folder of a .cue) */
        snprintf(save_dir, sizeof save_dir, "%s", dir);
        size_t l = strlen(save_dir);
        if (l > 4 && strcasecmp(save_dir + l - 4, ".cue") == 0) {
            char *sl = strrchr(save_dir, '/'), *bs = strrchr(save_dir, '\\');
            if (bs && (!sl || bs > sl)) sl = bs;
            if (sl) *sl = 0; else snprintf(save_dir, sizeof save_dir, ".");
        }
    }

#ifndef __SWITCH__
    /* test mode: toheart-nx DIR --trans IN|OUT N MS OUT.bmp: effect N on background 1, MS ms in */
    if (argc > 6 && strcmp(argv[2], "--trans") == 0) {
        int out = strcmp(argv[3], "OUT") == 0, n = atoi(argv[4]);
        uint32_t t = (uint32_t)atoi(argv[5]);
        clear_slots(); h_bg(1);
        if (out) { memcpy(screen, back, sizeof screen); disp = disp_from = D_NORMAL; out_effect(n); }
        else { fill(screen, rgb(0, 0, 0)); in_effect(n); }
        steps_update(1000); steps_update(1000 + t);
        present();
        SDL_Surface *s = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
        int r = SDL_SaveBMP(s, argv[6]);
        SDL_FreeSurface(s);
        return r;
    }
    /* test mode: toheart-nx DIR --cmd OP A0 A1 VARAB VARAE MS OUT.bmp: one command on background 1 */
    if (argc > 9 && strcmp(argv[2], "--cmd") == 0) {
        uint8_t a[8] = {0};
        a[0] = (uint8_t)strtol(argv[4], NULL, 0); a[1] = (uint8_t)strtol(argv[5], NULL, 0);
        vm.var[0xAB] = (uint8_t)atoi(argv[6]); vm.var[0xAE] = (uint8_t)atoi(argv[7]);
        clear_slots(); h_bg(1); memcpy(screen, back, sizeof screen); disp = disp_from = D_NORMAL;
        now_ms = 1000; cmd(NULL, (int)strtol(argv[3], NULL, 0), a);
        if (getenv("DUMPFRAMES"))
            for (int i = 0; i < cal_nframes; i++) {
                char fn[64]; snprintf(fn, sizeof fn, "/tmp/frame%02d.bmp", i);
                SDL_Surface *s = SDL_CreateRGBSurfaceFrom(cal_frames[i], W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
                SDL_SaveBMP(s, fn); SDL_FreeSurface(s);
            }
        steps_update(1000); steps_update(1000 + (uint32_t)atoi(argv[8]));
        now_ms = 1000 + (uint32_t)atoi(argv[8]);
        present();
        SDL_Surface *s = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
        int r = SDL_SaveBMP(s, argv[9]);
        SDL_FreeSurface(s);
        return r;
    }
    /* test mode: toheart-nx DIR --load SAVEDIR SLOT OUT.bmp: load an original save */
    if (argc > 5 && strcmp(argv[2], "--load") == 0) {
        vm.host = (VmHost){ NULL, h_load_script, cmd, h_trace };
        snprintf(save_dir, sizeof save_dir, "%s", argv[3]);
        printf("load %d\n", game_load(atoi(argv[4])));
        uint32_t t2 = 100000;
        for (int k = 0; k < 400 && state != S_WAIT && state != S_PAGE; k++) { ts.typing = 0; t2 += 500; update(t2); }
        now_ms = t2; steps_update(t2 + 5000);
        present();
        printf("scn %04X pos %d day %d | %s\n", vm.scn_id, vm.pos, vm.var[0xAB], last_trace);
        SDL_Surface *s = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
        int r = SDL_SaveBMP(s, argv[5]);
        SDL_FreeSurface(s);
        return r;
    }
    /* test mode: toheart-nx DIR --msg SCN M OUT.bmp: message M of script SCN on black */
    if (argc > 5 && strcmp(argv[2], "--msg") == 0) {
        vm.host = (VmHost){ NULL, h_load_script, cmd, h_trace };
        if (h_load_script(NULL, (int)strtol(argv[3], NULL, 16), &vm.scn) != 0) return 1;
        disp = disp_from = D_NORMAL;
        begin_message(atoi(argv[4]), 1000);
        for (int k = 0; k < 50 && state != S_END; k++) {
            ts.typing = 0; update(1000 + k * 5000);
            if (state == S_WAIT || state == S_PAGE) { icon_hide(); if (state == S_PAGE) break; state = S_TYPE; }
        }
        present();
        SDL_Surface *s = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
        int r = SDL_SaveBMP(s, argv[5]);
        SDL_FreeSurface(s);
        return r;
    }
    /* test mode: toheart-nx DIR --shot OUT.bmp PRESSES  (choices take the first option) */
    if (argc > 4 && strcmp(argv[2], "--shot") == 0) {
        start_game();
        for (int i = atoi(argv[4]); i > 0 && state != S_END; i--) {
            uint32_t t = 1000;
            for (int k = 0; k < 10000 && (state == S_TYPE || state == S_SLEEP || state == S_PAUSE); k++) { ts.typing = 0; t += 5000; update(t); }
            press_a(t);
            for (int k = 0; k < 10000 && (state == S_TYPE || state == S_SLEEP || state == S_PAUSE); k++) { ts.typing = 0; t += 5000; update(t); }
            now_ms = t + 5000; steps_update(now_ms);
        }
        if (getenv("SAVETEST")) {                      /* save to slot 4 in /tmp, load it back */
            snprintf(save_dir, sizeof save_dir, "/tmp");
            printf("save %d\n", game_save(4));
            start_game();
            printf("load %d\n", game_load(4));
            uint32_t t2 = now_ms + 100000;
            for (int k = 0; k < 400 && state != S_WAIT && state != S_PAGE; k++) { ts.typing = 0; t2 += 500; update(t2); }
            now_ms = t2; steps_update(t2 + 5000);
        }
        present();
        icon_hide();
        printf("state %d scn %04X pos %d disp %d  %s | %s\n", state, vm.scn_id, vm.pos, disp, status, last_trace);
        SDL_Surface *s = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
        int r = SDL_SaveBMP(s, argv[3]);
        SDL_FreeSurface(s);
        return r;
    }
#endif

#ifndef __SWITCH__
#ifdef SDL_HINT_WINDOWS_DPI_AWARENESS
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) != 0) fatal(SDL_GetError());
    if (audio_init(dir) != 0) snprintf(last_trace, sizeof last_trace, "no audio");
    if (use_disc) audio_use_disc(&disc);
#ifdef __SWITCH__
    SDL_Window *win = SDL_CreateWindow("toheart-nx", 0, 0, 1280, 720, 0);
#else
    int scale = 1;
    SDL_Rect ub;
    if (SDL_GetDisplayUsableBounds(0, &ub) == 0)
        while (W * (scale + 1) <= ub.w - 16 && H * (scale + 1) <= ub.h - 48) scale++;
    SDL_Window *win = SDL_CreateWindow("toheart-nx", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       W * scale, H * scale, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
#endif
    if (!win) fatal(SDL_GetError());
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_RenderSetLogicalSize(ren, W, H);
#ifdef __SWITCH__
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
#else
    SDL_RenderSetIntegerScale(ren, SDL_TRUE);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
#endif
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, W, H);

#ifdef __SWITCH__
    for (int i = 0; i < SDL_NumJoysticks(); i++) SDL_JoystickOpen(i);
#else
    for (int i = 0; i < SDL_NumJoysticks(); i++) if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
#endif

    title_open();

    int running = 1;
    while (running) {
        SDL_Event e;
        uint32_t now = SDL_GetTicks();
        while (SDL_PollEvent(&e)) {
            enum { NONE, ADV, UP, DOWN, INFO, QUIT, MENU } act = NONE;
            switch (e.type) {
            case SDL_QUIT: act = QUIT; break;
            case SDL_KEYDOWN:
                switch (e.key.keysym.sym) {
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_z: act = ADV; break;
                case SDLK_UP: act = UP; break;
                case SDLK_DOWN: act = DOWN; break;
                case SDLK_F1: act = INFO; break;
                case SDLK_x: case SDLK_BACKSPACE: act = MENU; break;
                case SDLK_ESCAPE: act = QUIT; break;
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT) act = ADV;
                else if (e.button.button == SDL_BUTTON_RIGHT) act = MENU;
                break;
            case SDL_FINGERDOWN: act = ADV; break;
#ifdef __SWITCH__
            case SDL_JOYBUTTONDOWN:   /* A0 B1 X2 Y3 L6 R7 ZL8 ZR9 +10 -11 dpad 12-15 */
                switch (e.jbutton.button) {
                case 0: act = ADV; break;
                case 1: case 2: act = MENU; break;
                case 13: act = UP; break;
                case 15: act = DOWN; break;
                case 3: act = INFO; break;
                case 10: act = QUIT; break;
                }
                break;
#else
            case SDL_CONTROLLERBUTTONDOWN:
                switch (e.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_A: act = ADV; break;
                case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_X: act = MENU; break;
                case SDL_CONTROLLER_BUTTON_DPAD_UP: act = UP; break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: act = DOWN; break;
                case SDL_CONTROLLER_BUTTON_Y: act = INFO; break;
                case SDL_CONTROLLER_BUTTON_START: act = QUIT; break;
                }
                break;
#endif
            }
            if (act == ADV && menu_key(1)) continue;
            if (act == UP && menu_key(2)) continue;
            if (act == DOWN && menu_key(3)) continue;
            if (act == MENU) {
                if (menu_key(4)) continue;
                if (state == S_WAIT || state == S_PAGE || state == S_CHOICE) menu_open(M_RCLICK);   /* 0x415110 */
                continue;
            }
            switch (act) {
            case ADV: press_a(now); break;
            case UP: move_choice(-1); break;
            case DOWN: move_choice(1); break;
            case INFO: show_info = !show_info; break;
            case QUIT: running = 0; break;
            default: break;
            }
        }
#ifdef __SWITCH__
        if (!appletMainLoop()) running = 0;
#endif
        update(SDL_GetTicks());
        present();
        if (show_info) draw_info();
        if (state == S_END && status[0]) {
            for (int i = 0; i < W * 30; i++) fb[i] = 0xFF400000;
            int x = 6;
            for (const char *p = status; *p && x < W - 24; p++, x += 16) { int g = ascii_glyph(*p); if (g >= 0) glyph_to(fb, g, x, 3, 0xFFFFFFFF); }
        }
        SDL_UpdateTexture(tex, NULL, fb, W * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    SDL_DestroyTexture(tex); SDL_DestroyRenderer(ren); SDL_DestroyWindow(win); SDL_Quit();
    audio_quit();
    vm_free(&vm);
    return 0;
}
