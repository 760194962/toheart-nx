/* toheart-nx — ToHeart (Leaf, 1997, PC) engine reimplementation, SDL2.
 *
 * v0.2: runs the scenario bytecode from the start of the game: backgrounds,
 * event CGs, character sprites, messages, both kinds of choices.
 * Transitions are instant and music/sound effects are not played yet.
 */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pak.h"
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

/* palette 0xE5 white text, 0xE4 black shadow at (+2,+2), 0xE6 grey (0x403430) */
static uint32_t text_color = 0xFFFFFFFF;
static void glyph_cb(void *ctx, int g, int x, int y) {
    (void)ctx;
    glyph_to(textl, g, x + 2, y + 2, 0xFF000000);
    glyph_to(textl, g, x, y, text_color);
}

static int chan(int state, int c, int is_text) {
    switch (state) {
    case D_BLACK: return 0;
    case D_WHITE: return 255;
    case D_DIM:   return is_text ? c : c * 10 / 15;   /* 0x40F230, level N*10/15 */
    default:      return c;
    }
}

static void present(void) {
    int p = 256;                                       /* progress 0..256 */
    if (anim_dur) {
        uint32_t e = now_ms - anim_start;
        p = e >= anim_dur ? 256 : (int)(e * 256 / anim_dur);
    }
    for (int i = 0; i < W * H; i++) {
        uint32_t t = textl[i], c = t ? t : screen[i];
        int out[3];
        for (int k = 0; k < 3; k++) {
            int v = c >> (16 - 8 * k) & 0xFF;
            int a0 = chan(disp_from, v, t != 0), a1 = chan(disp, v, t != 0);
            out[k] = a0 + (a1 - a0) * p / 256;
        }
        fb[i] = rgb(out[0], out[1], out[2]);
    }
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

static void h_bg(int n) {                             /* 0x405930 */
    clear_slots();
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

static void h_chr(int slot, int id) {                 /* 0x421560 */
    if ((id & 0xFF) == 0xFF) return;
    slot %= 6;
    slots[slot].id = id;
    slots[slot].order = ++slot_order;
    compose();
}

static void h_trace(void *ctx, const char *m) { (void)ctx; snprintf(last_trace, sizeof last_trace, "%s", m); }

/* ---------------- display steps (fades, waits, scene changes) ---------------- */

enum { ST_ANIM, ST_WAIT, ST_SCENE };
typedef struct { int kind, to, dur, op, n; } Step;
static Step q[16];
static int qh, qt, q_started;
static uint32_t q_start;

static int enqueue(int kind, int to, int dur, int op, int n) {
    if (qt < 16) q[qt++] = (Step){kind, to, dur, op, n};
    return dur;
}

static void show_back(void) { memcpy(screen, back, sizeof screen); }

static int queued_track;                              /* 87: play at the next scene change */

static void scene_load(int op, int n) {               /* BD/BE/BF/C0 load part */
    if (queued_track) { audio_music_play(queued_track, 1); queued_track = 0; }
    if (op == 0xBD) h_bg(n);
    else if (op == 0xBE) h_cg('V', n);
    else h_cg('H', n);
    show_back();                                      /* "in" transition: instant for now */
}

static void steps_update(uint32_t now) {
    while (qh < qt) {
        Step *st = &q[qh];
        if (!q_started) {
            q_started = 1; q_start = now;
            if (st->kind == ST_ANIM) {
                disp_from = disp; disp = st->to; anim_start = now; anim_dur = st->dur;
            } else if (st->kind == ST_SCENE) scene_load(st->op, st->n);
        }
        if ((uint32_t)(now - q_start) < (uint32_t)st->dur) break;
        if (st->kind == ST_ANIM) { disp_from = disp; anim_dur = 0; }
        qh++; q_started = 0;
    }
    if (qh >= qt) qh = qt = 0;
}

static void steps_finish(void) {                       /* jump to the end of everything queued */
    while (qh < qt) {
        Step *st = &q[qh];
        if (!q_started && st->kind == ST_SCENE) scene_load(st->op, st->n);
        if (st->kind == ST_ANIM) disp = st->to;
        qh++; q_started = 0;
    }
    disp_from = disp; anim_dur = 0; qh = qt = 0;
}

#define FADE_MS(n) ((n) * 800)                        /* 0x40F550 etc.: n*25*32 ms */

/* one media/screen opcode, from the bytecode or from a message */
static int cmd(void *ctx, int op, const uint8_t *a) {
    (void)ctx;
    /* palette operations re-output the whole back buffer through the new
     * palette (0x40FB30 -> 0x404190(0) when the desktop is above 8 bpp) */
    if (op >= 0x70 && op <= 0x7C && op != 0x74 && op != 0x75) show_back();
    switch (op) {
    case 0x3C: h_bg(a[0]); return 0;
    case 0x3D: h_bg_erase(a[0]); return 0;
    case 0x3F: h_fill(a[0]); return 0;
    case 0x41: h_cg('H', a[0]); return 0;
    case 0x42: h_cg('V', a[0]); return 0;
    case 0x43: h_chr(a[0], a[1] << 8 | a[2]); show_back(); return 0;
    case 0x45: show_back(); return 0;                 /* 33 transition effects: instant for now */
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
    case 0x80: case 0x88:
        if (a[0] == audio_music_track()) return 0;
        audio_music_stop();
        if (audio_music_play(a[0], op == 0x80) != 0) snprintf(last_trace, sizeof last_trace, "no music Track%02d", a[0]);
        return 0;
    case 0x81: return 0;                               /* 0x401510: mark for fade-out */
    case 0x82: audio_music_stop(); return 0;           /* 0x401490 */
    case 0x85:                                         /* 0x401520: 32 volume steps of ~30 ms, then stop */
        if (audio_music_track() < 0) return 0;
        audio_music_fadeout(1000); return 1000;
    case 0x86: {                                       /* 0x401610: wait for the track to end */
        int ms = audio_music_remaining_ms();
        return ms > 0 ? ms : 0;
    }
    case 0x87: queued_track = a[0] == audio_music_track() ? 0 : a[0]; return 0;
    /* sound effect buffer (0x401A20 ...) */
    case 0xA0: {
        char name[20];
        snprintf(name, sizeof name, "TH_VD%02d.P16", a[0]);
        size_t len;
        uint8_t *d = pak_read_name(&dat, name, &len);
        if (d) { audio_se_load((const int16_t *)d, len / 2); free(d); }
        return 0;
    }
    case 0xA1: audio_se_unload(); return 0;
    case 0xA2: audio_se_play(a[0], 0); return 0;                 /* loops (0 = endless) */
    case 0xA7: audio_se_play(a[0], a[1] * 20); return 0;         /* with a fade-in */
    case 0xA3: { int ms = audio_se_remaining_ms(); return ms > 2000 ? 2000 : ms > 0 ? ms : 0; }
    case 0xA6: case 0xA8: audio_se_fadeout(1000); return 1000;
    case 0xB7: return a[0] * 10;                       /* wait n*10 ms (0x403FA0) */
    case 0xBD: case 0xBE: case 0xBF: case 0xC0: {      /* scene change with transitions (0x412C42) */
        int n = a[0], out = a[1], in = a[2], ms = 0;
        if (op == 0xBD && n == cur_bg) return 0;
        if (out != 0 && out != 0x0B && disp == D_DIM) { ms += enqueue(ST_ANIM, D_NORMAL, 300, 0, 0); ms += enqueue(ST_WAIT, 0, 200, 0, 0); }
        ms += enqueue(ST_SCENE, 0, 0, op, n);
        (void)in;
        if (n != 0) ms += enqueue(ST_WAIT, 0, 1000, 0, 0);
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
static uint32_t next_after(uint32_t start) {          /* GetTickCount pacing, see docs */
    uint64_t t0 = (uint64_t)start * 1000 / TICK_US, t = t0 + 1;
    while ((t - t0) * TICK_US / 1000 <= CHAR_MS) t++;
    return (uint32_t)((t * TICK_US + 999) / 1000);
}

enum { S_TYPE, S_WAIT, S_PAGE, S_CHOICE, S_SLEEP, S_END, S_PAUSE };
static int state = S_END, instant;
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
    icon_area(1); glyph_cb(NULL, g, icon_x, icon_y);
    icon_on = 1; icon_tick = 0; next_icon = now + ICON_MS;
}
static void icon_hide(void) { if (icon_on) icon_area(0); icon_on = 0; }
static void icon_update(uint32_t now) {
    if (!icon_on) return;
    while ((int32_t)(now - next_icon) >= 0) {
        next_icon += ICON_MS;
        icon_tick = (icon_tick + 1) & 7;
        if ((icon_tick & 3) == 3) { if (icon_tick >= 4) glyph_cb(NULL, icon_glyph, icon_x, icon_y); else icon_area(0); }
    }
}

static void text_reset(void) {
    memset(textl, 0, sizeof textl);
    ts.x = ts.margin = TEXT_X; ts.y = TEXT_Y; ts.wrapped = 0;
    ts.glyph = glyph_cb; ts.ctrl = text_ctrl; ts.ctx = NULL;
}

static int msg_ok(int m) { return msg_scn && msg_scn->nblocks >= 2 && m >= 0 && m < msg_scn->block[1].nentries; }

static void begin_message(int m, uint32_t now) {
    msg_scn = &vm.scn;
    icon_hide();
    text_reset();
    if (disp == D_NORMAL && !anim_dur) disp = disp_from = D_DIM;   /* 0x4025C0 dims at once */
    text_color = 0xFFFFFFFF;
    if (!msg_ok(m)) { state = S_END; snprintf(status, sizeof status, "missing message %d", m); return; }
    text_begin(&ts, msg_scn->block[1].entry[m], msg_scn->block[1].entry_len[m]);
    state = S_TYPE; instant = 0; next_char = now;
}

static void draw_choices(void) {
    /* clear the option area, then draw every option: current one white, others grey */
    for (int y = choice_y0; y < H; y++) memset(textl + y * W, 0, W * 4);
    TextState save = ts;
    for (int i = 0; i < vm.nchoices; i++) {
        text_color = i == choice_cur ? 0xFFFFFFFF : 0xFF9F9F9F;
        ts.x = ts.margin = TEXT_X; ts.y = choice_y0 + i * 30; ts.wrapped = 0;
        if (msg_ok(vm.choice_msg[i])) {
            text_begin(&ts, msg_scn->block[1].entry[vm.choice_msg[i]], msg_scn->block[1].entry_len[vm.choice_msg[i]]);
            ts.ctrl = NULL;
            while (text_run(&ts, 0) != TEXT_END) {}
        }
    }
    ts = save;
    text_color = 0xFFFFFFFF;
}

static void run_vm(uint32_t now);

static void after_text(uint32_t now) {               /* message finished */
    if (state == S_CHOICE) return;
    icon_hide();
    memset(textl, 0, sizeof textl);
    run_vm(now);
}

static void type_update(uint32_t now) {
    while (state == S_TYPE) {
        if (!instant && (int32_t)(now - next_char) < 0) break;
        int r = text_run(&ts, !instant);
        if (r == TEXT_CHAR) { next_char = next_after(next_char); if ((int32_t)(now - next_char) > 100) next_char = now; continue; }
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
    case VM_END: state = S_END; snprintf(status, sizeof status, "END"); break;
    default: state = S_END; snprintf(status, sizeof status, "ERROR: %s", vm.error); break;
    }
}

static void press_a(uint32_t now) {
    switch (state) {
    case S_TYPE: instant = 1; break;
    case S_WAIT: case S_PAGE:
        icon_hide();
        if (state == S_PAGE) { memset(textl, 0, sizeof textl); ts.x = ts.margin; ts.y = TEXT_Y; ts.wrapped = 0; }
        state = S_TYPE; instant = 0; next_char = now;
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

static void open_data(const char *dir) {
    char path[1024], err[1400];
    snprintf(path, sizeof path, "%s/LVNS3DAT.PAK", dir);
    if (pak_open(&dat, path) != 0) { snprintf(err, sizeof err, "Cannot open %s\nCopy LVNS3DAT.PAK and LVNS3SCN.PAK there.", path); fatal(err); }
    snprintf(path, sizeof path, "%s/LVNS3SCN.PAK", dir);
    if (pak_open(&scnpak, path) != 0) { snprintf(err, sizeof err, "Cannot open %s", path); fatal(err); }
    size_t flen;
    font = pak_read_name(&dat, "KNJ_ALL.KNJ", &flen);
    if (!font) fatal("KNJ_ALL.KNJ not found in LVNS3DAT.PAK");
    font_count = (int)(flen / 72);
    chr_pal = pak_read_name(&dat, "CHR_PAL.DAT", &chr_pal_len);
}

static void start_game(void) {
    vm.host = (VmHost){ NULL, h_load_script, cmd, h_trace };
    clear_slots();
    fill(clean, rgb(0, 0, 0)); fill(back, rgb(0, 0, 0)); fill(screen, rgb(0, 0, 0));
    if (vm_start(&vm, 0x0000, 1) != 0) { snprintf(status, sizeof status, "ERROR: %s", vm.error); state = S_END; return; }
    run_vm(SDL_GetTicks());
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : DATA_DIR;
    open_data(dir);

#ifndef __SWITCH__
    /* test mode: toheart-nx DIR --shot OUT.bmp PRESSES  (choices take the first option) */
    if (argc > 4 && strcmp(argv[2], "--shot") == 0) {
        start_game();
        for (int i = atoi(argv[4]); i > 0 && state != S_END; i--) {
            uint32_t t = 1000;
            for (int k = 0; k < 10000 && (state == S_TYPE || state == S_SLEEP || state == S_PAUSE); k++) { instant = 1; t += 5000; update(t); }
            press_a(t);
            for (int k = 0; k < 10000 && (state == S_TYPE || state == S_SLEEP || state == S_PAUSE); k++) { instant = 1; t += 5000; update(t); }
            now_ms = t + 5000; steps_update(now_ms);
        }
        present();
        icon_hide();
        printf("state %d scn %04X pos %d  %s | %s\n", state, vm.scn_id, vm.pos, status, last_trace);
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

    start_game();

    int running = 1;
    while (running) {
        SDL_Event e;
        uint32_t now = SDL_GetTicks();
        while (SDL_PollEvent(&e)) {
            enum { NONE, ADV, UP, DOWN, INFO, QUIT } act = NONE;
            switch (e.type) {
            case SDL_QUIT: act = QUIT; break;
            case SDL_KEYDOWN:
                switch (e.key.keysym.sym) {
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_z: act = ADV; break;
                case SDLK_UP: act = UP; break;
                case SDLK_DOWN: act = DOWN; break;
                case SDLK_F1: act = INFO; break;
                case SDLK_ESCAPE: act = QUIT; break;
                }
                break;
            case SDL_MOUSEBUTTONDOWN: if (e.button.button == SDL_BUTTON_LEFT) act = ADV; break;
            case SDL_FINGERDOWN: act = ADV; break;
#ifdef __SWITCH__
            case SDL_JOYBUTTONDOWN:   /* A0 B1 X2 Y3 L6 R7 ZL8 ZR9 +10 -11 dpad 12-15 */
                switch (e.jbutton.button) {
                case 0: act = ADV; break;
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
                case SDL_CONTROLLER_BUTTON_DPAD_UP: act = UP; break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: act = DOWN; break;
                case SDL_CONTROLLER_BUTTON_Y: act = INFO; break;
                case SDL_CONTROLLER_BUTTON_START: act = QUIT; break;
                }
                break;
#endif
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
