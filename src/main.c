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
static int show_info = 0;                         /* F1 / Y: script position */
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
static int scroll_on;
static uint32_t scroll_t0;
static void scroll_compose(void);
static void title_setup(void);
static void newgame_act(int a);
static void new_game(void);
static int op_waiting;
static void scroll_prepare(void);
static int name_step;
static uint32_t punch_t0;
static void punch_rect(int *x, int *y, int *w, int *h);
static uint32_t zoom_t0;

static void present(void) {
    if (scroll_on) scroll_compose();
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
    if (!scroll_on) weather_draw(fb, textl);     /* 0x407BE0 repaints the whole front each step */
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

enum { ST_ANIM, ST_WAIT, ST_SCENE, ST_TRANS, ST_SET, ST_CLEAR, ST_MUSIC, ST_ACT, ST_ZOOM, ST_UNTIL };
static uint32_t op_t0;                                 /* opening: 0x43DCA4, the clock 0x407380 waits on */
enum { ACT_SHOWBACK, ACT_ERASE, ACT_CHR, ACT_PALMARK, ACT_SHAKE, ACT_SE_LOAD, ACT_FRAME, ACT_SE_PLAY, ACT_SE_STOP, ACT_CLOCK, ACT_BLANK, ACT_PUNCH, ACT_LOGO, ACT_OPDRAW, ACT_SCROLL, ACT_TITLE_SHOW, ACT_OPENING_END, ACT_MUSIC, ACT_WEATHER, ACT_BG, ACT_OPT0, ACT_TITLE_BACK, ACT_TITLE_SETUP, ACT_OPWAIT, ACT_NEWGAME };
static void act_more(int act, int a, int b);
static void logo_frame(int kind, int k);
static void op_draw(int n);
static void title_logo(void);
static void opening_end(void);

static void se_load(int n);
typedef struct { int kind, to, dur, op, n; } Step;
static Step q[1024];
static int qh, qt, q_started;
static uint32_t q_start;

static int enqueue(int kind, int to, int dur, int op, int n) {
    if (qt < 1024) q[qt++] = (Step){kind, to, dur, op, n};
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
            else if (st->kind == ST_UNTIL) { int32_t left = (int32_t)(st->n - (now - op_t0)); st->dur = left > 0 ? left : 0; }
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

static int chr_fade_w(int b, int w) {                 /* 0x4193A0(w): 8 shown steps of just over 2w x 10 ms */
    int step = ((w * 2 * 10) * 64 / 1000 + 1) * 1000 / 64;
    return enqueue(ST_TRANS, b, step * 8, TR_DITHER4, 0);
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
    case ACT_LOGO: logo_frame(a, b); break;
    case ACT_OPDRAW: op_draw(a); break;
    case ACT_SCROLL:
        scroll_on = a; scroll_t0 = now_ms; name_step = -1;
        if (a) { scroll_prepare(); disp = disp_from = D_NORMAL; anim_dur = 0; weather_set(5); }
        break;
    case ACT_TITLE_SHOW: title_logo(); memcpy(screen, back, sizeof screen); break;
    case ACT_OPENING_END: opening_end(); break;
    case ACT_MUSIC: mus_cur = 0xFF; mus_play(a, b); break;   /* cd_play: no fade */
    case ACT_WEATHER: weather_set(a); break;
    case ACT_BG: h_bg(a); break;
    case ACT_OPT0: op_t0 = now_ms; break;
    case ACT_TITLE_BACK: title_logo(); break;
    case ACT_TITLE_SETUP: title_setup(); break;
    case ACT_OPWAIT: op_waiting = 1; break;
    case ACT_NEWGAME: newgame_act(a); break;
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
static void title_return(void);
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
/* the box a menu item covers, for the mouse (0x403B40 keeps it per item) */
static int mt_x0, mt_y0, mt_x1, mt_y1, mt_end_y;
static void mt_glyph(void *ctx, int g, int x, int y, int colour, int shadow) {
    if (x < mt_x0) mt_x0 = x;
    if (y < mt_y0) mt_y0 = y;
    if (x + 24 > mt_x1) mt_x1 = x + 24;
    if (y + 24 > mt_y1) mt_y1 = y + 24;
    glyph_cb(ctx, g, x, y, colour, shadow);
}
static void menu_text(const uint8_t *s, int x, int y, int colour) {   /* msg_run(x, y, s, colour, 0xE4, 0, 0) */
    mt_x0 = mt_y0 = 1 << 20; mt_x1 = mt_y1 = -1;
    if (!s) return;
    TextState t = ts;
    text_begin(&t, s, 256);                            /* the interpreter stops at the end code (0xAF) */
    t.x = t.margin = x; t.y = y; t.wrapped = 0; t.ctrl = NULL; t.colour = colour; t.shadow = 0xE4; t.names = names;
    t.glyph = mt_glyph;
    int lx = t.x, ly = t.y;
    while (t.p < t.end) {
        lx = t.x; ly = t.y;
        if (text_run(&t, 1) == TEXT_END) break;
    }
    (void)lx; (void)ly; mt_end_y = t.y;
    if (mt_x1 < 0) { mt_x0 = t.margin; mt_y0 = t.y - 30; mt_x1 = mt_x0 + 24; mt_y1 = mt_y0 + 24; }   /* the blank item */
}

enum { M_NONE, M_RCLICK, M_SLOTS, M_TITLE, M_HIDE, M_TOP, M_CONFIRM, M_NOTE };
static int menu = M_NONE, menu_cur, menu_n, menu_slots_save, menu_ret, game_slot, quit_req;
static uint32_t textl_save[W * H];
static int menu_state_save;
static int menu_rect[8][4];
static uint32_t confirm_q, note_msg; static int note_x, note_y, confirm_what;
static void menu_keep(int i) { menu_rect[i][0] = mt_x0; menu_rect[i][1] = mt_y0; menu_rect[i][2] = mt_x1; menu_rect[i][3] = mt_y1 + 6; }

static void menu_draw(void) {
    memset(textl, 0, sizeof textl);
    if (menu == M_RCLICK) {                            /* 0x415110: items at (240, 140), 34 px apart */
        for (int i = 0; i < menu_n; i++) {
            int en = i != 3 && i != 4 && i != 6;       /* 回想, 名前変更, アルバム: not done yet */
            menu_text(exe_str(0x429218, i), 240, 140 + i * 34, !en ? 0xE7 : i == menu_cur ? 0xE5 : 0xE6);
            menu_keep(i);
        }
    } else if (menu == M_SLOTS) {                      /* 0x414C30: five frames 86 px high from y 40 */
        menu_text(exe_str(0x4294B8, menu_slots_save ? 1 : 0), 64, 8, 0xE5);
        for (int k = 0; k < 5; k++) {
            uint32_t c = pal_text(k == menu_cur ? 0xE5 : 0xE6), sh = pal_text(0xE4);
            int y0 = 40 + k * 86;
            menu_rect[k][0] = 64; menu_rect[k][1] = y0; menu_rect[k][2] = 576; menu_rect[k][3] = y0 + 86;
            for (int pass = 0; pass < 2; pass++) {
                uint32_t col = pass ? c : sh; int o = pass ? 0 : 2;
                for (int x = 64 + o; x <= 575 + o; x++) for (int yy = 0; yy < 4; yy++) { textl[(y0 + o + yy) * W + x] = col; textl[(y0 + 78 + o + yy) * W + x] = col; }
                for (int y = y0 + 4 + o; y <= y0 + 81 + o; y++) for (int xx = 0; xx < 4; xx++) { textl[y * W + 64 + o + xx] = col; textl[y * W + 572 + o + xx] = col; }
            }
            menu_text(exe_str(0x4290D8, k), 96, 56 + k * 86, k == menu_cur ? 0xE5 : 0xE6);
            uint8_t d[9028];
            if (sav_read(k, d) && !d[0x1BA]) {         /* 0x404F40: name (0xCC) and the time it was saved */
                int x = 272;
                for (int i = 0; i < 6; i++, x += 24) { int v = get16(d + 0xCC + i * 2); if (v != 0xFFFF) glyph_cb(NULL, v - 1, x, 56 + k * 86, k == menu_cur ? 0xE5 : 0xE6, 0xE4); }
                /* 0x414980: "%!2d月%!2d日%!2d時%!2d分", digits space-padded to two cells */
                static const int SEP[4] = {0x02E6, 0x06CD, 0x0403, 0x0786};   /* 0x429BB2.. */
                int val[4] = {d[0x1B4], d[0x1B5], d[0x1B6], d[0x1B7]}, xx = 272, col = k == menu_cur ? 0xE5 : 0xE6;
                for (int j = 0; j < 4; j++) {
                    if (val[j] >= 10) glyph_cb(NULL, ascii_glyph('0' + val[j] / 10 % 10), xx, (k + 1) * 86, col, 0xE4);
                    glyph_cb(NULL, ascii_glyph('0' + val[j] % 10), xx + 24, (k + 1) * 86, col, 0xE4);
                    glyph_cb(NULL, SEP[j] - 1, xx + 48, (k + 1) * 86, col, 0xE4);
                    xx += 72;
                }
            } else menu_text(exe_ptr(0x429BC0), 272, (k + 1) * 86, k == menu_cur ? 0xE5 : 0xE6);
        }
    } else if (menu == M_TITLE) {                      /* 0x429150 at (236, 280): 続きから / 初めから */
        for (int i = 0; i < menu_n; i++) {
            menu_text(exe_str(0x429150, i), 236, 280 + i * 34, i == menu_cur ? 0xE5 : 0xE6);
            menu_keep(i);
        }
    } else if (menu == M_CONFIRM) {                    /* 0x410240: question, よろしいですか？, はい/いいえ */
        menu_text(exe_ptr(confirm_q), 224, 144, 0xE5);
        menu_text(exe_ptr(0x429370), 224, mt_end_y, 0xE5);
        int y = mt_end_y + 8;
        for (int i = 0; i < 2; i++) { menu_text(exe_str(0x4293A0, i), 272, y + i * 34, i == menu_cur ? 0xE5 : 0xE6); menu_keep(i); }
    } else if (menu == M_NOTE) {
        menu_text(exe_ptr(note_msg), note_x, note_y, 0xE5);
        menu_rect[0][0] = 0; menu_rect[0][1] = 0; menu_rect[0][2] = W; menu_rect[0][3] = H;
    } else if (menu == M_TOP) {                        /* 0x40DD40: 0x429070 at (240, 280); item 5 is blank at (416, 252) */
        for (int i = 0; i < menu_n; i++) {
            menu_text(exe_str(0x429070, i), 240, 280 + i * 34, i == menu_cur ? 0xE5 : 0xE6);
            menu_keep(i);
        }
    }
}

static void menu_open(int m) {
    if (menu == M_NONE) { memcpy(textl_save, textl, sizeof textl); menu_state_save = state; }
    menu = m; menu_cur = 0;
    menu_n = m == M_RCLICK ? 8 : m == M_SLOTS ? 5 : m == M_TOP ? 6 : 2;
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
        else if (menu == M_SLOTS && menu_ret == M_TOP) { menu = M_TOP; menu_n = 6; menu_cur = 0; menu_draw(); }
        else if (menu == M_TITLE) { menu = M_SLOTS; menu_n = 5; menu_cur = game_slot; menu_draw(); }
        else if (menu == M_CONFIRM || menu == M_NOTE) { menu = M_TOP; menu_n = 6; menu_cur = 0; menu_draw(); }
        else if (menu != M_TOP) menu_close();
        return 1;
    }
    if (act != 1) return 1;
    if (menu == M_RCLICK) {
        switch (menu_cur) {
        case 0: menu = M_HIDE; memset(textl, 0, sizeof textl); break;        /* 文字を消す */
        case 1: case 2: menu_slots_save = menu_cur == 2; menu_ret = M_RCLICK; menu = M_SLOTS; menu_n = 5; menu_cur = 0; menu_draw(); break;
        case 5: font_cycle(); menu_close(); break;
        case 7: menu_close(); mus_do(MUS_FADE_STOP, 0, 0); mus_cur = 0xFF; mus_state = 0; title_return(); break;   /* ゲーム終了 */
        default: break;
        }
    } else if (menu == M_SLOTS) {
        int k = menu_cur;
        if (menu_slots_save) { game_save(k); menu_draw(); }
        else if (menu_ret == M_TOP) {                  /* 0x406490: the slot this game will use */
            uint8_t d[9028];
            game_slot = k;
            if (sav_read(k, d) && !d[0x1BA]) { menu = M_TITLE; menu_n = 2; menu_cur = 0; menu_draw(); }
            else new_game();
        } else {
            uint8_t d[9028];
            if (sav_read(k, d) && !d[0x1BA]) { menu = M_NONE; memset(textl, 0, sizeof textl); memset(textl_save, 0, sizeof textl_save); game_load(k); }
        }
    } else if (menu == M_TITLE) {                      /* 続きから / 初めから for the chosen slot */
        menu = M_NONE; memset(textl, 0, sizeof textl); memset(textl_save, 0, sizeof textl_save);
        if (menu_cur == 0) game_load(game_slot); else new_game();
    } else if (menu == M_CONFIRM) {
        if (menu_cur == 0 && confirm_what == 1) {      /* 0x406A40: every slot and the system file back to new */
            /* 0x40FCB0 takes the current state into the save buffer (0x436F90), then the
             * variables (0x120, 208 bytes) and flags (0x1FE, 128) are cleared, 0x1AF and
             * 0x1BA ("no data") set to 1 and the default names put at 0xB4 */
            static uint8_t tpl[9028];
            if (gs_have) memcpy(tpl, gs_snap, sizeof tpl); else memset(tpl, 0, sizeof tpl);
            memset(tpl + 0x120, 0, 208); memset(tpl + 0x1FE, 0, 128);
            tpl[0x1AF] = 1; tpl[0x1BA] = 1;
            for (int k = 0; k < 5; k++) {
                const uint8_t *pp = exe_ptr(0x42ACF8 + k * 4);
                const uint8_t *dn = pp ? exe_ptr((uint32_t)(pp[0] | pp[1] << 8 | pp[2] << 16 | (uint32_t)pp[3] << 24)) : NULL;
                for (int j = 0; j < 6 && dn; j++) { int v = dn[j * 2] << 8 | dn[j * 2 + 1]; put16(tpl + 0xB4 + (k * 6 + j) * 2, v == 258 ? 0xFFFF : v); }
            }
            static const int SLOT[6] = {0, 1, 2, 3, 4, 99};
            for (int k = 0; k < 6; k++) {
                uint8_t d[9028]; memcpy(d, tpl, sizeof d);
                time_t tt = time(NULL); struct tm *tm = localtime(&tt);
                put16(d + 0x1B2, tm->tm_year + 1900);
                d[0x1B4] = (uint8_t)(tm->tm_mon + 1); d[0x1B5] = (uint8_t)tm->tm_mday;
                d[0x1B6] = (uint8_t)tm->tm_hour; d[0x1B7] = (uint8_t)tm->tm_min; d[0x1B8] = (uint8_t)tm->tm_sec;
                sav_encode(d);
                char path[1100]; snprintf(path, sizeof path, "%s/LVNS3_%02d.SAV", save_dir, SLOT[k]);
                FILE *f = fopen(path, "wb"); if (f) { fwrite(d, 1, 9028, f); fclose(f); }
            }
            for (int k = 0; k < 5; k++) {              /* 0x41FC10: the default names */
                const uint8_t *pp = exe_ptr(0x42ACF8 + k * 4);
                const uint8_t *dn = pp ? exe_ptr((uint32_t)(pp[0] | pp[1] << 8 | pp[2] << 16 | (uint32_t)pp[3] << 24)) : NULL;
                for (int j = 0; j < 6 && dn; j++) { int v = dn[j * 2] << 8 | dn[j * 2 + 1]; names[k * 6 + j] = v == 258 ? 0xFFFF : (uint16_t)v; }
            }
            game_slot = 0;
            note_msg = 0x4294A0; note_x = 216; note_y = 300;
            menu = M_NOTE; menu_n = 1; menu_cur = 0; menu_draw();
        } else { menu = M_TOP; menu_n = 6; menu_cur = 0; menu_draw(); }
    } else if (menu == M_NOTE) {
        menu = M_TOP; menu_n = 6; menu_cur = 0; menu_draw();
    } else if (menu == M_TOP) {                        /* 0x40DD80 */
        switch (menu_cur) {
        case 0: menu_slots_save = 0; menu_ret = M_TOP; menu = M_SLOTS; menu_n = 5; menu_cur = game_slot; menu_draw(); break;
        case 1: confirm_q = 0x429478; confirm_what = 1; menu = M_CONFIRM; menu_n = 2; menu_cur = 1; menu_draw(); break;
        case 3: font_cycle(); menu_draw(); break;     /* 0x4148F0 */
        case 4: quit_req = 1; break;
        default: break;                                /* 1 0x406A40, 2 0x410A90, 5 0x406C70: not done yet */
        }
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

/* ---------------- Leaf logo (0x406810) and opening (0x4073D0) ---------------- */
static uint8_t logo_idx[W * H];
static uint8_t logo_pal[16][3], logo_cyc[80][16][3];

static void logo_show(uint8_t (*pal)[3]) {
    for (int i = 0; i < W * H; i++) { const uint8_t *c = pal[logo_idx[i] & 15]; screen[i] = rgb(c[0], c[1], c[2]); }
}

/* kind 0: fade to white (k/50), 1: reveal from white, 2: colour cycle frame k,
 * 3: blinds frame k, 4: fade to black (k/50) */
static void logo_frame(int kind, int k) {
    uint8_t p[16][3];
    switch (kind) {
    case 0: for (int i = 0; i < 16; i++) p[i][0] = p[i][1] = p[i][2] = (uint8_t)(255 * k / 50); break;
    case 1:
        for (int i = 0; i < 16; i++)
            for (int c = 0; c < 3; c++) p[i][c] = i >= 5 ? 255 : (uint8_t)(255 + (logo_pal[i][c] - 255) * k / 50);
        break;
    case 2: memcpy(p, logo_cyc[k], sizeof p); break;
    case 3:
        for (int r = k * 6, j = 0; j < 6; j++, r -= 5)
            if (r >= 0) { memset(&logo_idx[r * W], 0, W); memset(&logo_idx[(479 - r) * W], 0, W); }
        memcpy(p, logo_cyc[79], sizeof p);
        break;
    default:
        for (int i = 0; i < 16; i++) for (int c = 0; c < 3; c++) p[i][c] = (uint8_t)(logo_cyc[79][i][c] * (50 - k) / 50);
        break;
    }
    logo_show(p);
}

static int logo_start(void) {                          /* returns its length in ms */
    size_t len;
    uint8_t *d = pak_read_name(&dat, "LEAF.LFG", &len);
    LF2Image img;
    const uint8_t *tbl = exe_ptr(0x428EF8);
    if (!d || lfg_decode(d, len, tbl, &img) != 0) { free(d); return 0; }
    free(d);
    memset(logo_idx, 15, sizeof logo_idx);             /* 0x403B60: fill with 15 */
    for (int y = 0; y < img.h; y++)
        for (int x = 0; x < img.w; x++) {
            int px = img.x + x, py = 40 + img.y + y, c = img.pixels[y * img.w + x];
            if (px < W && py < H && c != img.trans) logo_idx[py * W + px] = (uint8_t)c;
        }
    memcpy(logo_pal, img.pal, sizeof logo_pal);
    lf2_free(&img);
    /* colour cycle (0x4067B0): entries 5..13 start white and step through the
     * table at 0x425B80 on odd counts, entry 14 turns 208 grey at frame 50 */
    static const int8_t STEP[5][3] = {{0,0,-16},{-16,0,16},{16,-16,0},{0,0,-16},{-16,0,16}};
    uint8_t p[16][3];
    memcpy(p, logo_pal, sizeof p);
    for (int i = 5; i < 16; i++) p[i][0] = p[i][1] = p[i][2] = 255;
    for (int f = 0; f < 80; f++) {
        if (f == 50) p[14][0] = p[14][1] = p[14][2] = 208;
        for (int e = 5; e < 14; e++) {
            int v = f + e - 20;
            if (!(v & 1)) continue;
            int a = v / 2;
            if (a < 0) { p[e][0] = p[e][1] = p[e][2] = 255; continue; }
            if (a / 5 >= 5) continue;
            for (int c = 0; c < 3; c++) p[e][c] = (uint8_t)(p[e][c] + STEP[a / 5][c]);
        }
        memcpy(logo_cyc[f], p, sizeof p);
    }
    int ms = 0;
    enqueue(ST_SET, D_NORMAL, 0, 0, 0);
    enqueue(ST_ACT, ACT_LOGO, 0, 0, 0);
    enqueue(ST_ACT, ACT_MUSIC, 0, 0, 0);               /* cd_play(0): the Leaf jingle, once */
    for (int k = 1; k <= 50; k++) ms += enqueue(ST_ACT, ACT_LOGO, 32, 0, k);       /* 0x40F9B0(2) */
    ms += enqueue(ST_WAIT, 0, 110, 0, 0);
    for (int k = 0; k <= 50; k++) ms += enqueue(ST_ACT, ACT_LOGO, 32, 1, k);       /* 0x40F830(2) */
    for (int f = 0; f < 80; f++) ms += enqueue(ST_ACT, ACT_LOGO, 63, 2, f);        /* 50 ms -> 62.5 */
    for (int k = 0; k < 25; k++) ms += enqueue(ST_ACT, ACT_LOGO, 16, 3, k);
    ms += enqueue(ST_WAIT, 0, 910, 0, 0);
    for (int k = 1; k <= 50; k++) ms += enqueue(ST_ACT, ACT_LOGO, 32, 4, k);       /* 0x40F6C0(2) */
    enqueue(ST_ACT, ACT_BLANK, 0, 0, 0);
    return ms;
}


/* ---------------- opening part 2 (0x407BE0): the sky of S19 with three lens
 * flares (0x407F00) and the staff name (0x4080F0) rises off the top while the
 * background 0x11 comes up from below, 480 rows in 24 s. The original works
 * on the 8-bit indices of the sky: a flare lowers an index (brighter: the sky
 * palette runs from white at 1 downwards) and anything outside 1..44 becomes 1. */
static uint8_t *sky_idx, sky_pal[256][3], *light_px, *name_px;
static int name_x, name_y, name_w, name_h;
static uint8_t *frame_idx;

static void scroll_prepare(void) {
    LF2Image img;
    free(sky_idx); sky_idx = NULL;
    if (load_lf2("S19D.LF2", &img) == 0) {
        sky_idx = malloc(W * H); memset(sky_idx, 0, W * H);
        for (int y = 0; y < img.h && y < H; y++) memcpy(&sky_idx[y * W], &img.pixels[y * img.w], img.w < W ? img.w : W);
        memcpy(sky_pal, img.pal, sizeof sky_pal);
        lf2_free(&img);
    }
    free(light_px); light_px = NULL;
    size_t len; uint8_t *d = pak_read_name(&dat, "LIGHT.LFG", &len);
    const uint8_t *tbl = exe_ptr(0x428EF8);
    if (d && tbl && lfg_decode(d, len, tbl, &img) == 0) {
        light_px = calloc(W * H, 1);
        for (int y = 0; y < img.h && img.y + y < H; y++)
            for (int x = 0; x < img.w && img.x + x < W; x++) light_px[(img.y + y) * W + img.x + x] = img.pixels[y * img.w + x];
        lf2_free(&img);
    }
    free(d);
    free(name_px); name_px = NULL;
    if (load_lf2("OP_NAME.LF2", &img) == 0) {        /* drawn over 230 into a 4-aligned box */
        name_x = img.x; name_y = img.y; name_w = (img.w + 3) & ~3; name_h = img.h;
        if (name_x + name_w > W) name_w = W - name_x;
        name_px = malloc((size_t)name_w * name_h); memset(name_px, 230, (size_t)name_w * name_h);
        for (int y = 0; y < img.h; y++)
            for (int x = 0; x < img.w && x < name_w; x++) {
                int c = img.pixels[y * img.w + x];
                if (c != img.trans) name_px[y * name_w + x] = (uint8_t)c;
            }
        lf2_free(&img);
    }
    if (!frame_idx) frame_idx = malloc(W * H);
}

static void scroll_compose(void) {
    uint32_t e = now_ms - scroll_t0; if (e > 24000) e = 24000;
    int v = (int)(e * 480 / 24000), top = 480 - v;
    if (!sky_idx) { memcpy(screen, back, sizeof screen); return; }
    memcpy(frame_idx, sky_idx + v * W, (size_t)top * W);
    if (v <= 70 && light_px) {                         /* 0x407F00 */
        static const int LR[3][4] = {{0, 0, 320, 320}, {320, 0, 200, 200}, {520, 0, 120, 120}};   /* 0x425E10 */
        static const int LD[3][2] = {{-317, 243}, {-190, 145}, {-126, 97}};                         /* 0x425E40 */
        int sub = v * 15 / 70;
        for (int k = 0; k < 3; k++) {
            int w = LR[k][2], h = LR[k][3];
            int x0 = v * LD[k][0] / 70 - w / 2 + 531, y0 = v * LD[k][1] / 70 - h / 2 - v + 37;
            for (int j = 0; j < h; j++) {
                int y = y0 + j;
                if (y < 0 || y >= top) continue;
                for (int i = 0; i < w; i++) {
                    int x = x0 + i;
                    if (x < 0 || x >= W) continue;
                    uint8_t a = (uint8_t)(light_px[(LR[k][1] + j) * W + LR[k][0] + i] - sub);
                    if (a == 0 || a >= 16) continue;
                    uint8_t *px = &frame_idx[y * W + x], r = (uint8_t)(*px - a);
                    *px = (*px >= 45 || r == 0 || r >= 45) ? 1 : r;
                }
            }
        }
    }
    for (int i = 0; i < top * W; i++) { const uint8_t *c = sky_pal[frame_idx[i]]; screen[i] = rgb(c[0], c[1], c[2]); }
    memcpy(screen + top * W, back, (size_t)v * W * 4);
    if (v >= 1 && v <= 300 && name_px) {               /* 0x4080F0 */
        if (v > 270) {
            int st = (v - 270) * 256 / 480; if (st > 15) st = 15;
            const uint8_t *m = exe_ptr(0x425E60 + st * 16);
            if (st > name_step && m) {
                name_step = st;
                for (int y = 0; y < name_h; y++) for (int x = 0; x < name_w; x++) name_px[y * name_w + x] |= m[(y & 3) * 4 + (x & 3)];
            }
        }
        for (int y = 0; y < name_h; y++)
            for (int x = 0; x < name_w; x++) {
                uint8_t c = name_px[y * name_w + x];
                if (c < 2) screen[(name_y + y) * W + name_x + x] = rgb(sky_pal[c][0], sky_pal[c][1], sky_pal[c][2]);
            }
    }
    if (v < 60) {                                      /* 0x40F460: from white over the first 60 rows */
        int a = 256 * (60 - v) / 60;
        for (int i = 0; i < W * H; i++) {
            uint32_t c = screen[i]; int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
            r += a * (255 - r) / 256; g += a * (255 - g) / 256; b += a * (255 - b) / 256;
            screen[i] = rgb(r, g, b);
        }
    }
}

static LF2Image op_img[4];
static void op_draw(int n) {                           /* OPnn.LF2 into the back buffer at (120, 90) */
    if (n < 0) { compose(); return; }                  /* bg_erase(0) */
    blit(back, &op_img[n], 120 + op_img[n].x, 90 + op_img[n].y, (const uint8_t (*)[3])op_img[n].pal);
}

static void title_logo(void) {                         /* 0x407B60: TITLE.LF2 into the back buffer */
    LF2Image img;
    if (load_lf2("TITLE.LF2", &img) == 0) {           /* 0x40BDA0(..., colour key 0, palette at 124, keyed) */
        img.trans = 0;
        blit(back, &img, img.x, img.y, (const uint8_t (*)[3])img.pal); lf2_free(&img);
    }
}

enum { S_OPENING = 100 };
static void opening_end(void) {                        /* the menu of 0x40DD40 */
    state = S_END; status[0] = 0;
    menu = M_NONE; menu_open(M_TOP);
}

static void opening_start(void) {
    char name[16];
    qh = qt = 0; q_started = 0; text_reset(); op_waiting = 0;
    for (int i = 0; i < 4; i++) {
        snprintf(name, sizeof name, "OP%02d.LF2", i);
        lf2_free(&op_img[i]);
        if (load_lf2(name, &op_img[i]) != 0) memset(&op_img[i], 0, sizeof op_img[i]);
    }
    int t = logo_start();
    (void)t;
    /* part 1: OP00..03 on background 49, timed to the music (0x425C00) */
    enqueue(ST_SET, D_BLACK, 0, 0, 0);                 /* the logo left the palette black */
    enqueue(ST_ACT, ACT_BG, 0, 49, 0);
    enqueue(ST_ACT, ACT_OPDRAW, 0, 0, 0);
    enqueue(ST_ACT, ACT_WEATHER, 0, 4, 0);
    enqueue(ST_ACT, ACT_MUSIC, 0, 1, 0);               /* cd_play(1): the opening song */
    enqueue(ST_ACT, ACT_OPT0, 0, 0, 0);                /* 0x43DCA4 = GetTickCount() */
    static const int T1[] = {500, 2200, 3700, 6200, 7700, 10200, 11700, 13700};
    enqueue(ST_UNTIL, 0, 0, 0, T1[0]); in_effect(0); enqueue(ST_ACT, ACT_OPDRAW, 0, -1, 0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[1]); chr_fade(0); enqueue(ST_ACT, ACT_OPDRAW, 0, 1, 0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[2]); chr_fade(0); enqueue(ST_ACT, ACT_OPDRAW, 0, -1, 0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[3]); chr_fade(0); enqueue(ST_ACT, ACT_OPDRAW, 0, 2, 0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[4]); chr_fade(0); enqueue(ST_ACT, ACT_OPDRAW, 0, -1, 0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[5]); chr_fade(0); enqueue(ST_ACT, ACT_OPDRAW, 0, 3, 0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[6]); chr_fade(0);
    enqueue(ST_UNTIL, 0, 0, 0, T1[7]); out_effect(0);
    enqueue(ST_ACT, ACT_WEATHER, 0, 0, 0);
    /* part 2 (0x4075B0..): background 19 (sky) waits in the back buffer, the
     * screen turns white, then the sky rises off the top for 24 s with 0x11
     * coming up below (0x407BE0); the title is dissolved in at 41.7 s */
    enqueue(ST_ACT, ACT_BG, 0, 19, 0);
    enqueue(ST_UNTIL, 0, 0, 0, 15000);
    enqueue(ST_ANIM, D_WHITE, 800, 0, 0);              /* 0x40F9B0(1) */
    enqueue(ST_ACT, ACT_BG, 0, 0x11, 0);
    enqueue(ST_ACT, ACT_SCROLL, 0, 1, 0);
    enqueue(ST_WAIT, 0, 24000, 0, 0);
    enqueue(ST_ACT, ACT_SCROLL, 0, 0, 0);
    enqueue(ST_ACT, ACT_SHOWBACK, 0, 0, 0);
    enqueue(ST_ACT, ACT_TITLE_BACK, 0, 0, 0);          /* 0x407B60 */
    enqueue(ST_UNTIL, 0, 0, 0, 41700); in_effect(12);
    enqueue(ST_UNTIL, 0, 0, 0, 48500); out_effect(0);
    enqueue(ST_ACT, ACT_WEATHER, 0, 0, 0);
    /* part 3: eight backgrounds, three poses each (0x425C30 / 0x425D10) */
    static const int T3[40] = {50200,51200,52200,53200,56000, 57000,58000,59000,60000,62000, 63000,64000,65000,66000,68000,
        69000,70000,71000,72000,74000, 75000,76000,77000,78000,80000, 81000,82000,83000,84000,86000, 87000,88000,89000,90000,92000,
        93000,94000,95000,96000,99000};
    static const int G3[8][7] = {{35,1,0x181,1,0x182,1,0x186},{9,0,0x202,0,0x204,0,0x203},{15,1,0x301,1,0x303,1,0x302},
        {21,0,0x402,0,0x403,0,0x401},{29,1,0x501,1,0x508,1,0x50C},{10,0,0x604,0,0x603,0,0x602},{26,1,0x701,1,0x702,1,0x706},
        {14,0,0x801,0,0x802,0,0x803}};
    for (int k = 0; k < 8; k++) {
        enqueue(ST_ACT, ACT_BG, 0, G3[k][0], 0);
        enqueue(ST_UNTIL, 0, 0, 0, T3[k * 5]); in_effect(10);
        enqueue(ST_ACT, ACT_CHR, 0, G3[k][1], G3[k][2]);
        enqueue(ST_UNTIL, 0, 0, 0, T3[k * 5 + 1]); chr_fade_w(0, 3); enqueue(ST_ACT, ACT_ERASE, 0, 0, 0);
        enqueue(ST_ACT, ACT_CHR, 0, G3[k][3], G3[k][4]);
        enqueue(ST_UNTIL, 0, 0, 0, T3[k * 5 + 2]); chr_fade_w(0, 3); enqueue(ST_ACT, ACT_ERASE, 0, 0, 0);
        enqueue(ST_ACT, ACT_CHR, 0, G3[k][5], G3[k][6]);
        enqueue(ST_UNTIL, 0, 0, 0, T3[k * 5 + 3]); chr_fade_w(0, 3);
        enqueue(ST_UNTIL, 0, 0, 0, T3[k * 5 + 4]); out_effect(10);
    }
    /* part 4: seven V CGs in random order (0x425DF0, shuffled with 0x403860) */
    int cg[7] = {32, 49, 65, 80, 96, 112, 128};       /* 0x425DF0: V20, V31, V41, V50, V60, V70, V80 */
    for (int i = 0; i < 7; i++) { int j = wrnd() * 7 >> 8, x = cg[i]; cg[i] = cg[j]; cg[j] = x; }
    static const int T4[14] = {101000,103900,104900,107800,108800,111700,112700,115600,116600,119500,120500,123400,124400,126000};
    for (int i = 0; i < 7; i++) {
        enqueue(ST_SCENE, 0, 0, 0xBF, cg[i]);
        enqueue(ST_UNTIL, 0, 0, 0, T4[i * 2]); in_effect(10);
        enqueue(ST_UNTIL, 0, 0, 0, T4[i * 2 + 1]);
        if (i < 6) out_effect(10);
    }
    /* part 5: white, background 0x11 with the title logo, fade from white */
    enqueue(ST_ANIM, D_WHITE, 800, 0, 0);
    enqueue(ST_ACT, ACT_BG, 0, 0x11, 0);
    enqueue(ST_ACT, ACT_TITLE_SHOW, 0, 0, 0);
    enqueue(ST_ACT, ACT_WEATHER, 0, 4, 0);
    enqueue(ST_UNTIL, 0, 0, 0, 128000);
    enqueue(ST_ANIM, D_NORMAL, 2400, 0, 0);           /* 0x40F830(3) */
    enqueue(ST_ACT, ACT_OPWAIT, 0, 0, 0);              /* 0x404070: wait for a click */
    op_t0 = now_ms + (uint32_t)t;
    state = S_OPENING;
}

static void title_setup(void) {                        /* 0x40DD80 when the opening was cut short */
    clear_slots(); filter = filter_next = 0; scroll_on = 0;
    fill(screen, rgb(0, 0, 0));
    h_bg(0x11); title_logo();
    memset(textl, 0, sizeof textl);
    weather = 0; weather_set(4);
}

/* back to the title: black, background 0x11 with the logo fading in, then a click */
static void title_return(void) {
    qh = qt = 0; q_started = 0; menu = M_NONE;
    audio_se_unload(); se_cur = 0xFF;
    state = S_OPENING; op_waiting = 0; status[0] = 0;
    out_effect(0);
    enqueue(ST_ACT, ACT_TITLE_SETUP, 0, 0, 0);
    in_effect(0);
    enqueue(ST_ACT, ACT_OPWAIT, 0, 0, 0);
}

/* the mouse over menus (0x4157D0 hit-tests each item's box) and choices */
static int menu_hit(int x, int y) {
    if (menu == M_NONE || menu == M_HIDE) return -1;
    for (int i = 0; i < menu_n; i++)
        if (x >= menu_rect[i][0] && x < menu_rect[i][2] && y >= menu_rect[i][1] && y < menu_rect[i][3]) return i;
    return -1;
}
static int choice_hit(int x, int y) {
    if (menu != M_NONE || state != S_CHOICE || !vm.nchoices || choice_y0 < 0) return -1;
    if (x < TEXT_X || y < choice_y0) return -1;
    int i = (y - choice_y0) / 30;
    return i < vm.nchoices ? i : -1;
}
static int mouse_move(int x, int y) {                  /* returns 1 if something is under the pointer */
    int i = menu_hit(x, y);
    if (i >= 0) { if (i != menu_cur) { menu_cur = i; menu_draw(); } return 1; }
    i = choice_hit(x, y);
    if (i >= 0) { if (i != choice_cur) { choice_cur = i; draw_choices(); } return 1; }
    return 0;
}


/* ---------------- name entry (0x41F840, one name: 0x41FC60) ----------------
 * Everything is mouse driven: the six-character name at (176, 24), the buttons
 * ← → 削除 元に戻す (0x42AC48), the tabs かな / 読み / 画数 / 決定 at y 434
 * (0x42AC98), a 20 x 8 grid of characters at (32, 76) every 28 px with page
 * arrows in column 21, and for 読み/画数 the reading or stroke list at (32, 326).
 * Hovered items turn 0xE8. Order: family name, given name, nickname (kana
 * only), what friends call him; right click goes back one; then a summary with
 * はい / いいえ. The kana nickname also gives the katakana one (name 4). */
enum { S_NAMES = 101 };
static int nm_step, nm_idx, nm_kana, nm_cur, nm_mode, nm_page, nm_sel;
static uint16_t nm_buf[6], nm_work[4][6];
static int nm_hover_btn = -1, nm_hover_tab = -1, nm_hover_grid = -1, nm_hover_low = -1, nm_confirm, nm_ccur;
static uint16_t nm_grid[8 * 21], nm_low[60];
static int nm_btn_r[4][4], nm_tab_r[4][4], nm_conf_r[2][4];
static int ptr_x = 320, ptr_y = 240, ptr_pad, pad_dx, pad_dy;           /* the pointer; the pad moves it like 0x41FC60's keys */

static const int NM_ORDER[4] = {0, 1, 3, 2};             /* 0x41F840: names 0, 1, 3 (kana), 2 */

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void tl_rect(int x0, int y0, int x1, int y1, int c) {  /* 0x403B60 into the text layer */
    uint32_t col = pal_text(c);
    for (int y = y0; y <= y1 && y < H; y++) for (int x = x0; x <= x1 && x < W; x++) textl[y * W + x] = col;
}
static void nm_glyph(int x, int y, int v, int c) { if (v && v != 0xFFFF) glyph_cb(NULL, v - 1, x, y, c, 0xE4); }
static void nm_number(int x, int y, int n, int c) {      /* "%!2d": two digits, right aligned */
    if (n >= 10) glyph_cb(NULL, ascii_glyph('0' + n / 10), x, y, c, 0xE4);
    glyph_cb(NULL, ascii_glyph('0' + n % 10), x + 24, y, c, 0xE4);
}
static void nm_list(const uint8_t *list, int count) {    /* 0x421100 / 0x421260 / 0x4213E0 */
    memset(nm_grid, 0, sizeof nm_grid);
    int v = nm_page * 20;
    for (int r = 0; r < 8 && v < count; r++)
        for (int c = 0; c < 20 && v < count; c++, v++) nm_grid[r * 21 + c] = be16(list + v * 2);
    if (nm_page > 0) nm_grid[20] = 251;
    if (v < count) nm_grid[7 * 21 + 20] = 252;
}
static void nm_fill(void) {
    const uint8_t *list = NULL; int count = 0;
    if (nm_mode == 0) { list = exe_ptr(0x42AD10); count = 360; }
    else {
        uint32_t pt = nm_mode == 1 ? 0x42CE80 : 0x42E4E8, lt = nm_mode == 1 ? 0x42CDB8 : 0x42E488;
        const uint8_t *pp = exe_ptr(pt + nm_sel * 4), *lp = exe_ptr(lt + nm_sel * 4);
        if (pp && lp) { list = exe_ptr((uint32_t)(pp[0] | pp[1] << 8 | pp[2] << 16 | (uint32_t)pp[3] << 24)); count = (int)(lp[0] | lp[1] << 8) / 2; }
    }
    if (list) nm_list(list, count); else memset(nm_grid, 0, sizeof nm_grid);
    memset(nm_low, 0, sizeof nm_low);
    if (nm_mode == 1) { const uint8_t *r = exe_ptr(0x42AFE0); for (int i = 0; i < 60 && r; i++) nm_low[i] = be16(r + i * 2); }
}
static void nm_draw(void) {
    memset(textl, 0, sizeof textl);
    if (nm_confirm) {                                  /* 0x41F840 summary */
        static const uint32_t LBL[4] = {0x42AB9D, 0x42ABB5, 0x42ABE5, 0x42ABCD};
        static const int ROW[4] = {0, 1, 3, 2};
        for (int k = 0; k < 4; k++) {
            menu_text(exe_ptr(LBL[k]), 176, 90 + k * 40, 0xE5);
            for (int j = 0; j < 6; j++) { uint16_t v = nm_work[ROW[k]][j]; if (v != 258) nm_glyph(320 + j * 24, 90 + k * 40, v, 0xE5); }
        }
        menu_text(exe_ptr(0x429370), 224, 280, 0xE5);
        for (int i = 0; i < 2; i++) {
            menu_text(exe_str(0x4293A0, i), 272, 318 + i * 34, i == nm_ccur ? 0xE5 : 0xE6);
            nm_conf_r[i][0] = mt_x0; nm_conf_r[i][1] = mt_y0; nm_conf_r[i][2] = mt_x1; nm_conf_r[i][3] = mt_y1 + 6;
        }
        return;
    }
    menu_text(exe_str(0x42ABF8, nm_idx), 0, 0, 0xE5);
    for (int i = 0; i < 6; i++) nm_glyph(176 + i * 24, 24, nm_buf[i], i == nm_cur ? 0xE8 : 0xE5);   /* 0x420ED0 */
    tl_rect(18, 58, 625, 61, 0xE4); tl_rect(16, 56, 623, 59, 0xE5);
    tl_rect(18, 310, 625, 313, 0xE4); tl_rect(16, 308, 623, 311, 0xE5);
    if (nm_mode) { tl_rect(18, 422, 625, 425, 0xE4); tl_rect(16, 420, 623, 423, 0xE5); }
    for (int i = 0; i < 4; i++) {
        menu_text(exe_str(0x42AC48, i), 0, 0, i == nm_hover_btn ? 0xE8 : 0xE5);
        nm_btn_r[i][0] = mt_x0; nm_btn_r[i][1] = mt_y0; nm_btn_r[i][2] = mt_x1; nm_btn_r[i][3] = mt_y1;
    }
    for (int i = 0; i < 4; i++) {
        nm_tab_r[i][2] = -1;
        if (nm_kana && i != 0 && i != 3) continue;
        menu_text(exe_str(0x42AC98, i), 0, 0, i == nm_hover_tab ? 0xE8 : 0xE5);
        nm_tab_r[i][0] = mt_x0; nm_tab_r[i][1] = mt_y0; nm_tab_r[i][2] = mt_x1; nm_tab_r[i][3] = mt_y1;
        if (i == nm_mode) nm_glyph(mt_x0 - 24, mt_y0, 250, 0xE5);
    }
    for (int i = 0; i < 8 * 21; i++)
        if (nm_grid[i]) nm_glyph(32 + (i % 21) * 28, 76 + (i / 21) * 28, nm_grid[i], i == nm_hover_grid ? 0xE8 : 0xE5);
    if (nm_mode == 1)
        for (int i = 0; i < 60; i++) if (nm_low[i]) nm_glyph(32 + (i % 20) * 28, 326 + (i / 20) * 28, nm_low[i], i == nm_hover_low ? 0xE8 : 0xE5);
    if (nm_mode == 2)
        for (int i = 0; i < 24; i++) nm_number(32 + (i % 8) * 72, 326 + (i / 8) * 28, i + 1, i == nm_hover_low ? 0xE8 : 0xE5);
}
static int in_r(const int *r, int x, int y) { return r[2] >= 0 && x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]; }
static int nm_hit_grid(int x, int y) {
    if (x < 32 || x >= 620 || y < 76 || y >= 300 || (x - 32) % 28 >= 24 || (y - 76) % 28 >= 24) return -1;
    return (y - 76) / 28 * 21 + (x - 32) / 28;
}
static int nm_hit_low(int x, int y) {
    if (nm_mode == 1) {
        if (x < 32 || x >= 592 || y < 326 || y >= 410 || (x - 32) % 28 >= 24 || (y - 326) % 28 >= 24) return -1;
        int i = (y - 326) / 28 * 20 + (x - 32) / 28; return nm_low[i] ? i : -1;
    }
    if (nm_mode == 2) {
        if (x < 32 || x >= 608 || y < 326 || y >= 410 || (x - 32) % 72 >= 48 || (y - 326) % 28 >= 24) return -1;
        return (y - 326) / 28 * 8 + (x - 32) / 72;
    }
    return -1;
}
static void nm_begin_step(void) {
    nm_idx = NM_ORDER[nm_step]; nm_kana = nm_idx == 3;
    memcpy(nm_buf, nm_work[nm_idx], sizeof nm_buf);
    nm_cur = 0; nm_mode = 0; nm_page = 0; nm_sel = 0;
    nm_hover_btn = nm_hover_tab = nm_hover_grid = nm_hover_low = -1;
    nm_fill(); nm_draw();
}
static void names_finish(int store);
static void names_start(void) {                         /* 0x41F840 */
    for (int k = 0; k < 4; k++) for (int j = 0; j < 6; j++) nm_work[k][j] = names[k * 6 + j] == 0xFFFF ? 258 : names[k * 6 + j];
    nm_step = 0; nm_confirm = 0; state = S_NAMES;
    nm_begin_step();
}
static void names_mouse(int x, int y) {
    ptr_x = x; ptr_y = y;
    if (nm_confirm) {
        for (int i = 0; i < 2; i++) if (in_r(nm_conf_r[i], x, y) && nm_ccur != i) { nm_ccur = i; nm_draw(); }
        return;
    }
    int b = -1, t = -1, g = nm_hit_grid(x, y), l = nm_hit_low(x, y);
    for (int i = 0; i < 4; i++) { if (in_r(nm_btn_r[i], x, y)) b = i; if (in_r(nm_tab_r[i], x, y)) t = i; }
    if (g >= 0 && !nm_grid[g]) g = -1;
    if (b != nm_hover_btn || t != nm_hover_tab || g != nm_hover_grid || l != nm_hover_low) {
        nm_hover_btn = b; nm_hover_tab = t; nm_hover_grid = g; nm_hover_low = l; nm_draw();
    }
}
static void names_click(int right) {
    if (nm_confirm) {
        if (right) return;
        if (!in_r(nm_conf_r[nm_ccur], ptr_x, ptr_y) && !ptr_pad) return;
        if (nm_ccur == 0) { names_finish(1); return; }
        for (int k = 0; k < 4; k++) for (int j = 0; j < 6; j++) nm_work[k][j] = names[k * 6 + j] == 0xFFFF ? 258 : names[k * 6 + j];
        nm_confirm = 0; nm_step = 0; nm_begin_step(); return;       /* いいえ: from the start */
    }
    if (right) {                                       /* back one name; from the first, leave them as they were */
        if (nm_step == 0) { names_finish(0); return; }
        nm_step--; nm_begin_step(); return;
    }
    int x = ptr_x, y = ptr_y;
    names_mouse(x, y);
    if (nm_hover_btn >= 0) {
        switch (nm_hover_btn) {
        case 0: if (nm_cur > 0) nm_cur--; break;
        case 1: if (nm_cur < 5 && nm_buf[nm_cur] != 258) nm_cur++; break;
        case 2: if (nm_buf[nm_cur] != 258) { for (int i = nm_cur; i < 5; i++) nm_buf[i] = nm_buf[i + 1]; nm_buf[5] = 258; } break;
        case 3: { const uint8_t *pp = exe_ptr(0x42ACF8 + nm_idx * 4);   /* 元に戻す */
            const uint8_t *d = pp ? exe_ptr((uint32_t)(pp[0] | pp[1] << 8 | pp[2] << 16 | (uint32_t)pp[3] << 24)) : NULL;
            if (d) for (int i = 0; i < 6; i++) nm_buf[i] = be16(d + i * 2);
            nm_cur = 0; break; }
        }
        nm_draw(); return;
    }
    if (nm_hover_tab >= 0) {
        if (nm_hover_tab == 3) {                         /* 決定 */
            if (nm_buf[0] == 258) return;
            memcpy(nm_work[nm_idx], nm_buf, sizeof nm_buf);
            if (++nm_step < 4) nm_begin_step();
            else { nm_confirm = 1; nm_ccur = 0; nm_draw(); }
            return;
        }
        if (nm_hover_tab != nm_mode) { nm_mode = nm_hover_tab; nm_page = 0; nm_sel = 0; nm_fill(); }
        nm_draw(); return;
    }
    if (nm_hover_low >= 0 && nm_hover_low != nm_sel) { nm_sel = nm_hover_low; nm_page = 0; nm_fill(); nm_draw(); return; }
    if (nm_hover_grid >= 0) {
        uint16_t v = nm_grid[nm_hover_grid];
        if (v == 251) { nm_page--; nm_fill(); }
        else if (v == 252) { nm_page++; nm_fill(); }
        else { nm_buf[nm_cur] = v; if (nm_cur < 5) nm_cur++; }
        nm_hover_grid = -1; names_mouse(x, y); nm_draw();
    }
}


static void names_finish(int store) {
    if (store) {
        for (int k = 0; k < 4; k++) for (int j = 0; j < 6; j++) names[k * 6 + j] = nm_work[k][j] == 258 ? 0xFFFF : nm_work[k][j];
        for (int j = 0; j < 6; j++) {                  /* name 4: the nickname in katakana */
            int v = nm_work[3][j];
            if (v >= 64 && v <= 143) v += 81; else if (v >= 145 && v <= 224) v -= 81;
            names[24 + j] = v == 258 ? 0xFFFF : (uint16_t)v;
        }
    }
    memset(textl, 0, sizeof textl);
    state = S_OPENING; op_waiting = 0;                 /* the rest of 0x406490: out, then the script */
    qh = qt = 0; q_started = 0;
    out_effect(0);
    enqueue(ST_ACT, ACT_WEATHER, 0, 0, 0);
    enqueue(ST_ACT, ACT_BLANK, 0, 0, 0);
    enqueue(ST_ACT, ACT_NEWGAME, 0, 1, 0);
}

/* 0x406490 for a new game: song 2 on background 11 with petals, dim, names */
static void new_game(void) {
    qh = qt = 0; q_started = 0; menu = M_NONE; memset(textl, 0, sizeof textl);
    state = S_OPENING; op_waiting = 0;
    out_effect(0);
    enqueue(ST_ACT, ACT_WEATHER, 0, 0, 0);
    enqueue(ST_ACT, ACT_NEWGAME, 0, 0, 0);
    in_effect(0);
    enqueue(ST_WAIT, 0, 300, 0, 0);                    /* wait_ticks(30) */
    enqueue(ST_ANIM, D_DIM, 300, 0, 0);                /* pal_dim */
    enqueue(ST_ACT, ACT_NEWGAME, 0, 2, 0);
}
static void newgame_act(int a) {
    if (a == 0) { mus_cur = 0xFF; mus_play(2, 1); clear_slots(); h_bg(11); weather = 0; weather_set(4); }
    else if (a == 2) names_start();
    else { mus_do(MUS_FADE_STOP, 0, 0); mus_cur = 0xFF; mus_state = 0; start_game(); }
}

static void opening_click(void) {
    if (op_waiting) title_open();
    else { mus_do(MUS_FADE_STOP, 0, 0); mus_cur = 0xFF; mus_state = 0; title_return(); }
}

static void title_open(void) {                         /* after the click: dim (0x40F6C0-like) and the menu */
    qh = qt = 0; q_started = 0; op_waiting = 0;
    enqueue(ST_ANIM, D_DIM, 300, 0, 0);
    state = S_END; status[0] = 0;
    menu = M_NONE; menu_open(M_TOP);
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
    /* test mode: toheart-nx DIR --names OUT.bmp [X Y | r]...: the name entry after clicks */
    if (argc > 3 && strcmp(argv[2], "--names") == 0) {
        text_reset(); h_bg(11); memcpy(screen, back, sizeof screen); disp = disp_from = D_DIM;
        names_start();
        for (int i = 4; i < argc; i++) {
            if (strcmp(argv[i], "r") == 0) { names_click(1); continue; }
            if (i + 1 < argc) { names_mouse(atoi(argv[i]), atoi(argv[i + 1])); names_click(0); i++; }
        }
        now_ms = 100; present();
        SDL_Surface *sf = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
        SDL_SaveBMP(sf, argv[3]); SDL_FreeSurface(sf);
        for (int k = 0; k < 30; k++) printf("%X ", names[k]);
        printf("\nstate %d step %d\n", state, nm_step);
        return 0;
    }
    /* test mode: toheart-nx DIR --opening OUTPREFIX MS...: frames of the logo/opening */
    if (argc > 4 && strcmp(argv[2], "--opening") == 0) {
        vm.host = (VmHost){ NULL, h_load_script, cmd, h_trace };
        now_ms = 1000; opening_start();
        for (int i = 4; i < argc; i++) {
            if (strcmp(argv[i], "c") == 0) { if (state == S_OPENING) opening_click(); else menu_key(1); continue; }
            if (strcmp(argv[i], "d") == 0) { menu_key(3); continue; }
            uint32_t until = 1000 + (uint32_t)atoi(argv[i]);
            while (now_ms < until) { now_ms += 5; steps_update(now_ms); }
            present();
            char fn[256]; snprintf(fn, sizeof fn, "%s%s.bmp", argv[3], argv[i]);
            SDL_Surface *sf = SDL_CreateRGBSurfaceFrom(fb, W, H, 32, W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
            SDL_SaveBMP(sf, fn); SDL_FreeSurface(sf);
            printf("%s: state %d qh %d qt %d\n", argv[i], state, qh, qt);
        }
        return 0;
    }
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

    vm.host = (VmHost){ NULL, h_load_script, cmd, h_trace };
    opening_start();

    int running = 1;
    while (running) {
        SDL_Event e;
        uint32_t now = SDL_GetTicks();
        while (SDL_PollEvent(&e)) {
            enum { NONE, ADV, UP, DOWN, INFO, QUIT, MENU } act = NONE;
            {   /* held d-pad / stick for the name entry pointer */
                int b = -1, down = 0;
#ifdef __SWITCH__
                if (e.type == SDL_JOYBUTTONDOWN || e.type == SDL_JOYBUTTONUP) { b = e.jbutton.button; down = e.type == SDL_JOYBUTTONDOWN; b = b == 12 ? 0 : b == 13 ? 1 : b == 14 ? 2 : b == 15 ? 3 : -1; }
                if (e.type == SDL_JOYAXISMOTION && e.jaxis.axis < 2) {
                    int v = e.jaxis.value / 4096;
                    if (e.jaxis.axis == 0) pad_dx = v; else pad_dy = v;
                }
#else
                if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
                    down = e.type == SDL_CONTROLLERBUTTONDOWN;
                    switch (e.cbutton.button) {
                    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: b = 0; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_UP: b = 1; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: b = 2; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: b = 3; break;
                    }
                }
                if (e.type == SDL_CONTROLLERAXISMOTION && e.caxis.axis < 2) {
                    int v = e.caxis.value / 4096;
                    if (e.caxis.axis == 0) pad_dx = v; else pad_dy = v;
                }
#endif
                if (b == 0) pad_dx = down ? -8 : 0;
                if (b == 2) pad_dx = down ? 8 : 0;
                if (b == 1) pad_dy = down ? -8 : 0;
                if (b == 3) pad_dy = down ? 8 : 0;
            }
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
            case SDL_MOUSEMOTION:
                ptr_pad = 0;
                if (state == S_NAMES) names_mouse(e.motion.x, e.motion.y); else mouse_move(e.motion.x, e.motion.y);
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    act = ADV;
                    /* in a menu or at a choice the click has to be on an item */
                    if ((menu != M_NONE && menu != M_HIDE) || (menu == M_NONE && state == S_CHOICE))
                        if (!mouse_move(e.button.x, e.button.y)) act = NONE;
                }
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
            if (state == S_NAMES) {                    /* mouse, or the pad moving a pointer (0x41FC60) */
                if (e.type == SDL_MOUSEBUTTONDOWN) { ptr_pad = 0; ptr_x = e.button.x; ptr_y = e.button.y; }
                if (act == ADV) names_click(0);
                else if (act == MENU) names_click(1);
                else if (act == UP || act == DOWN) { ptr_pad = 1; }
                else if (act == QUIT) running = 0;
                continue;
            }
            if ((act == ADV || act == MENU) && state == S_OPENING) {    /* a click ends the opening (0x407380) */
                opening_click(); continue;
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
        if (quit_req) running = 0;
        if (state == S_NAMES) {                        /* held directions move the pointer 8 px per 10 ms */
            static uint32_t last_move;
            uint32_t tnow = SDL_GetTicks();
            if (tnow - last_move >= 10) {
                last_move = tnow;
                const uint8_t *ks = SDL_GetKeyboardState(NULL);
                int dx = 0, dy = 0;
                if (ks[SDL_SCANCODE_LEFT]) dx -= 8;
                if (ks[SDL_SCANCODE_RIGHT]) dx += 8;
                if (ks[SDL_SCANCODE_UP]) dy -= 8;
                if (ks[SDL_SCANCODE_DOWN]) dy += 8;
                dx += pad_dx; dy += pad_dy;
                if (dx || dy) {
                    ptr_pad = 1;
                    ptr_x += dx; ptr_y += dy;
                    ptr_x = ptr_x < 0 ? 0 : ptr_x > 639 ? 639 : ptr_x;
                    ptr_y = ptr_y < 0 ? 0 : ptr_y > 479 ? 479 : ptr_y;
                    names_mouse(ptr_x, ptr_y);
                }
            }
        }
        update(SDL_GetTicks());
        present();
        if (state == S_NAMES && ptr_pad)              /* a pointer for the pad */
            for (int j = 0; j < 16; j++) for (int i = 0; i <= j / 2 + 1 && i < 10; i++) {
                int x = ptr_x + i, y = ptr_y + j;
                if (x < W && y < H) fb[y * W + x] = (i == 0 || i == j / 2 + 1 || j == 15) ? 0xFF000000 : 0xFFFFFFFF;
            }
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
