/* toheart-nx v0.1 — format test viewer.
 *
 * Not the game yet: it opens the original LVNS3DAT.PAK / LVNS3SCN.PAK,
 * shows a background and pages through the scenario text with the original
 * font and the original line-layout rules, so the formats can be checked on
 * PC and on Switch.
 */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pak.h"
#include "formats.h"
#include "text.h"

#ifdef __SWITCH__
#include <switch.h>
#define DATA_DIR "sdmc:/switch/toheart"
#else
#define DATA_DIR "."
#endif

#define SCREEN_W 640
#define SCREEN_H 480
#define TEXT_X 16
#define TEXT_Y 10

static Pak dat, scnpak;
static uint8_t *font;               /* KNJ_ALL.KNJ: 24x24, 1 bpp, 72 bytes per glyph */
static int font_count;
static uint32_t fb[SCREEN_W * SCREEN_H];
static uint32_t bg[SCREEN_W * SCREEN_H];

static int *bg_list, bg_count, bg_cur;
static int scn_cur, msg_cur, show_info = 1;
static Scn scn;
static TextState ts;
static int text_state = TEXT_END;

/* ---------- drawing ---------- */

static void draw_glyph_color(int g, int x, int y, uint32_t color) {
    if (g < 0 || g >= font_count) return;
    const uint8_t *gl = font + g * 72;
    for (int yy = 0; yy < 24; yy++) {
        int py = y + yy;
        if (py < 0 || py >= SCREEN_H) continue;
        uint32_t row = ((uint32_t)gl[yy * 3] << 16) | (gl[yy * 3 + 1] << 8) | gl[yy * 3 + 2];
        for (int xx = 0; xx < 24; xx++) {
            int px = x + xx;
            if (px < 0 || px >= SCREEN_W) continue;
            if (row & (0x800000u >> xx)) fb[py * SCREEN_W + px] = color;
        }
    }
}

/* 0x414540 draws the shadow colour at (+2, +2) first, then the text colour.
 * In-game text uses palette 0xE5 (white) with shadow 0xE4 (black), both set
 * in the fixed system palette at 0x403430. */
static void glyph_cb(void *ctx, int g, int x, int y) {
    (void)ctx;
    draw_glyph_color(g, x + 2, y + 2, 0xFF000000);
    draw_glyph_color(g, x, y, 0xFFFFFFFF);
}

static int ascii_glyph(char c) {
    if (c >= 'A' && c <= 'Z') return 1 + (c - 'A');
    if (c >= 'a' && c <= 'z') return 27 + (c - 'a');
    if (c >= '0' && c <= '9') return 53 + (c - '0');
    return -1;
}

static void draw_ascii(const char *s, int x, int y) {
    for (; *s; s++, x += 24) {
        int g = ascii_glyph(*s);
        if (g >= 0) { draw_glyph_color(g, x + 1, y + 1, 0xFF000000); draw_glyph_color(g, x, y, 0xFFFFFF00); }
    }
}

static void load_bg(int idx) {
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) bg[i] = 0xFF000000;
    size_t len;
    uint8_t *d = pak_read(&dat, idx, &len);
    LF2Image img;
    if (d && lf2_decode(d, len, &img) == 0) {
        for (int y = 0; y < img.h; y++)
            for (int x = 0; x < img.w; x++) {
                int px = img.x + x, py = img.y + y;
                if (px >= SCREEN_W || py >= SCREEN_H) continue;
                uint8_t c = img.pixels[y * img.w + x];
                if ((int)c == img.trans || c >= img.npal) continue;
                bg[py * SCREEN_W + px] = 0xFF000000u | (img.pal[c][0] << 16) | (img.pal[c][1] << 8) | img.pal[c][2];
            }
        lf2_free(&img);
    }
    free(d);
}

/* While a message is shown, 0x4025C0 -> 0x40F230 scales palette entries
 * 0x00-0xE3 (all background/character colours) by level/N with
 * level = N*10/15, i.e. to 2/3 brightness. Entries 0xE4+ (text white 0xE5,
 * shadow black 0xE4, cursors) are left as they are. */
static uint32_t dim(uint32_t c) {
    uint32_t r = (c >> 16 & 0xFF) * 10 / 15, g = (c >> 8 & 0xFF) * 10 / 15, b = (c & 0xFF) * 10 / 15;
    return 0xFF000000u | r << 16 | g << 8 | b;
}

static void clear_page(void) {
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) fb[i] = dim(bg[i]);
    ts.x = ts.margin = TEXT_X;
    ts.y = TEXT_Y;
    ts.wrapped = 0;
    ts.glyph = glyph_cb;
    ts.ctx = NULL;
}

/* ---------- scenario navigation ---------- */

static void open_scn(int idx) {
    scn_free(&scn);
    if (idx < 0) idx = scnpak.count - 1;
    if (idx >= scnpak.count) idx = 0;
    scn_cur = idx;
    size_t len;
    uint8_t *d = pak_read(&scnpak, idx, &len);
    if (d) scn_decode(d, len, &scn);
    free(d);
}

static int msg_count(void) { return scn.nblocks >= 2 ? scn.block[1].nentries : 0; }

/* ---------- typing and the wait icon ----------
 * 0x4135D8: after each character the screen is updated and the engine waits
 * byte[0x434878] * 10 ms (only ever set to 1 -> 10 ms) by polling GetTickCount
 * until it has moved on by more than 10. GetTickCount only steps every
 * 15.625 ms on Windows NT and later, so the real pace is one character per
 * tick; next_char_after() reproduces that. A click while typing
 * shows the rest up to the next wait at once (0x4122A7).
 * 0x414270: the wait icon is a font glyph (B2 -> 0xFA "▶", B3 -> 0xFD page icon)
 * drawn at the text cursor; every 30 ms a counter advances (0-7) and on 3 the
 * saved 26x26 background is put back, on 7 the icon is drawn again. */
#define CHAR_MS 10
#define TICK_US 15625               /* GetTickCount step on Windows NT+ */
#define ICON_MS 30

/* first time after `start` at which a GetTickCount-style clock has advanced
 * by more than CHAR_MS */
static uint32_t next_char_after(uint32_t start) {
    uint64_t t0 = (uint64_t)start * 1000 / TICK_US;   /* tick index at start */
    uint64_t t = t0 + 1;
    while ((t - t0) * TICK_US / 1000 <= CHAR_MS) t++;
    return (uint32_t)((t * TICK_US + 999) / 1000);
}
static uint32_t next_char_ms, next_icon_ms;
static int instant, icon_on, icon_tick, icon_x, icon_y, icon_glyph;
static uint32_t icon_save[26 * 26];

static void icon_area(int save) {
    for (int y = 0; y < 26; y++)
        for (int x = 0; x < 26; x++) {
            int px = icon_x + x, py = icon_y + y;
            if (px < 0 || py < 0 || px >= SCREEN_W || py >= SCREEN_H) continue;
            if (save) icon_save[y * 26 + x] = fb[py * SCREEN_W + px];
            else fb[py * SCREEN_W + px] = icon_save[y * 26 + x];
        }
}

static void icon_show(int glyph, uint32_t now) {
    icon_glyph = glyph; icon_x = ts.x; icon_y = ts.y;
    icon_area(1);
    glyph_cb(NULL, icon_glyph, icon_x, icon_y);
    icon_on = 1; icon_tick = 0; next_icon_ms = now + ICON_MS;
}

static void icon_hide(void) {
    if (icon_on) icon_area(0);
    icon_on = 0;
}

static void icon_update(uint32_t now) {
    if (!icon_on) return;
    while ((int32_t)(now - next_icon_ms) >= 0) {
        next_icon_ms += ICON_MS;
        icon_tick = (icon_tick + 1) & 7;
        if ((icon_tick & 3) == 3) {
            if (icon_tick >= 4) glyph_cb(NULL, icon_glyph, icon_x, icon_y);
            else icon_area(0);
        }
    }
}

static void start_msg(int m);

static void enter_state(int r, uint32_t now) {
    text_state = r;
    if (r == TEXT_WAIT) icon_show(0xFA - 1, now);
    else if (r == TEXT_PAGE) icon_show(0xFD - 1, now);
}

/* run the typewriter up to `now` */
static void type_update(uint32_t now) {
    while (text_state == TEXT_RUN) {
        if (instant) { enter_state(text_run(&ts, 0), now); break; }
        if ((int32_t)(now - next_char_ms) < 0) break;
        int r = text_run(&ts, 1);
        if (r == TEXT_CHAR) {
            next_char_ms = next_char_after(next_char_ms);
            if ((int32_t)(now - next_char_ms) > 100) next_char_ms = now;
        } else enter_state(r, now);
    }
    if (text_state == TEXT_END) {          /* message done: go on to the next one */
        int next = msg_cur + 1;
        if (next >= msg_count()) { open_scn(scn_cur + 1); next = 0; }
        start_msg(next);
    }
}

static void start_msg(int m) {
    int n = msg_count();
    icon_hide();
    if (n == 0) { msg_cur = 0; text_state = TEXT_WAIT; clear_page(); return; }
    if (m < 0) m = n - 1;
    if (m >= n) m = 0;
    msg_cur = m;
    clear_page();
    text_begin(&ts, scn.block[1].entry[m], scn.block[1].entry_len[m]);
    text_state = TEXT_RUN; instant = 0; next_char_ms = SDL_GetTicks();
}

static void advance(void) {
    uint32_t now = SDL_GetTicks();
    if (text_state == TEXT_RUN) {
        instant = 1;                        /* show the rest of this part at once */
    } else if (text_state == TEXT_WAIT || text_state == TEXT_PAGE) {
        icon_hide();
        if (text_state == TEXT_PAGE) clear_page();
        text_state = TEXT_RUN; instant = 0; next_char_ms = now;
    }
}

/* finish everything up to the next wait at once (screenshot mode) */
static void advance_now(void) {
    advance();
    instant = 1;
    type_update(SDL_GetTicks());
}

/* ---------- main ---------- */

static void fatal(const char *msg) {
#ifdef __SWITCH__
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    printf("toheart-nx\n\n%s\n\nPress + to exit.\n", msg);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
#else
    fprintf(stderr, "%s\n", msg);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "toheart-nx", msg, NULL);
#endif
    exit(1);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : DATA_DIR;
    char path[1024], err[1400];

    snprintf(path, sizeof path, "%s/LVNS3DAT.PAK", dir);
    if (pak_open(&dat, path) != 0) {
        snprintf(err, sizeof err, "Cannot open %s\nCopy LVNS3DAT.PAK and LVNS3SCN.PAK there.", path);
        fatal(err);
    }
    snprintf(path, sizeof path, "%s/LVNS3SCN.PAK", dir);
    if (pak_open(&scnpak, path) != 0) {
        snprintf(err, sizeof err, "Cannot open %s", path);
        fatal(err);
    }
    size_t flen;
    font = pak_read_name(&dat, "KNJ_ALL.KNJ", &flen);
    if (!font) fatal("KNJ_ALL.KNJ not found in LVNS3DAT.PAK");
    font_count = (int)(flen / 72);

    bg_list = calloc(dat.count, sizeof(int));
    for (int i = 0; i < dat.count; i++) {
        const char *n = dat.entries[i].name;
        if ((n[0] == 'S' || n[0] == 'V' || n[0] == 'H') && strstr(n, ".LF2")) bg_list[bg_count++] = i;
    }
    int s01 = pak_find(&dat, "S01D.LF2");
    for (int i = 0; i < bg_count; i++) if (bg_list[i] == s01) bg_cur = i;

#ifndef __SWITCH__
    /* test mode: toheart-nx DIR --shot OUT.bmp SCN MSG ADVANCES [BG] */
    if (argc > 6 && strcmp(argv[2], "--shot") == 0) {
        if (argc > 7) { int b = pak_find(&dat, argv[7]); for (int i = 0; i < bg_count; i++) if (bg_list[i] == b) bg_cur = i; }
        load_bg(bg_list[bg_cur]);
        open_scn(pak_find(&scnpak, argv[4]));
        start_msg(atoi(argv[5]));
        instant = 1; type_update(0);
        for (int i = atoi(argv[6]); i > 0; i--) advance_now();
        SDL_Surface *s = SDL_CreateRGBSurfaceFrom(fb, SCREEN_W, SCREEN_H, 32, SCREEN_W * 4,
                                                  0xFF0000, 0xFF00, 0xFF, 0);
        int r = SDL_SaveBMP(s, argv[3]);
        SDL_FreeSurface(s);
        return r == 0 ? 0 : 1;
    }
#endif

#ifndef __SWITCH__
    /* Draw in real pixels: without this, Windows display scaling (125 %, 150 %)
     * stretches the whole window again and blurs the text. */
#ifdef SDL_HINT_WINDOWS_DPI_AWARENESS
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) != 0) fatal(SDL_GetError());
#ifdef __SWITCH__
    SDL_Window *win = SDL_CreateWindow("toheart-nx", 0, 0, 1280, 720, 0);
#else
    /* largest whole-number multiple of 640x480 that fits on the desktop */
    int scale = 1;
    SDL_Rect ub;
    if (SDL_GetDisplayUsableBounds(0, &ub) == 0)
        while (SCREEN_W * (scale + 1) <= ub.w - 16 && SCREEN_H * (scale + 1) <= ub.h - 48) scale++;
    SDL_Window *win = SDL_CreateWindow("toheart-nx", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       SCREEN_W * scale, SCREEN_H * scale,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
#endif
    if (!win) fatal(SDL_GetError());
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_RenderSetLogicalSize(ren, SCREEN_W, SCREEN_H);
#ifdef __SWITCH__
    /* 480 -> 720 is 1.5x: nearest would make strokes uneven, so filter */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
#else
    /* whole-number scaling only, so every source pixel gets the same size */
    SDL_RenderSetIntegerScale(ren, SDL_TRUE);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
#endif
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, SCREEN_W, SCREEN_H);

#ifdef __SWITCH__
    for (int i = 0; i < SDL_NumJoysticks(); i++) SDL_JoystickOpen(i);
#else
    for (int i = 0; i < SDL_NumJoysticks(); i++) if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
#endif

    load_bg(bg_list[bg_cur]);
    open_scn(pak_find(&scnpak, "0005.SCN") >= 0 ? pak_find(&scnpak, "0005.SCN") : 0);
    start_msg(0);

    int running = 1;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            enum { NONE, ADV, NEXT_SCN, PREV_SCN, NEXT_MSG, PREV_MSG, NEXT_BG, INFO, QUIT } act = NONE;
            switch (e.type) {
            case SDL_QUIT: act = QUIT; break;
            case SDL_KEYDOWN:
                switch (e.key.keysym.sym) {
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_z: act = ADV; break;
                case SDLK_RIGHT: case SDLK_PAGEDOWN: act = NEXT_SCN; break;
                case SDLK_LEFT: case SDLK_PAGEUP: act = PREV_SCN; break;
                case SDLK_DOWN: act = NEXT_MSG; break;
                case SDLK_UP: act = PREV_MSG; break;
                case SDLK_x: act = NEXT_BG; break;
                case SDLK_F1: act = INFO; break;
                case SDLK_ESCAPE: act = QUIT; break;
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT) act = ADV;
                break;
            case SDL_FINGERDOWN: act = ADV; break;
#ifdef __SWITCH__
            case SDL_JOYBUTTONDOWN:
                /* libnx SDL2 joystick buttons: A0 B1 X2 Y3 L6 R7 ZL8 ZR9 +10 -11 dpad 12-15 */
                switch (e.jbutton.button) {
                case 0: act = ADV; break;
                case 7: case 14: act = NEXT_SCN; break;
                case 6: case 12: act = PREV_SCN; break;
                case 15: act = NEXT_MSG; break;
                case 13: act = PREV_MSG; break;
                case 2: act = NEXT_BG; break;
                case 3: act = INFO; break;
                case 10: act = QUIT; break;
                }
                break;
#else
            case SDL_CONTROLLERBUTTONDOWN:
                switch (e.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_A: act = ADV; break;
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: act = NEXT_SCN; break;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: case SDL_CONTROLLER_BUTTON_DPAD_LEFT: act = PREV_SCN; break;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: act = NEXT_MSG; break;
                case SDL_CONTROLLER_BUTTON_DPAD_UP: act = PREV_MSG; break;
                case SDL_CONTROLLER_BUTTON_X: act = NEXT_BG; break;
                case SDL_CONTROLLER_BUTTON_Y: act = INFO; break;
                case SDL_CONTROLLER_BUTTON_START: act = QUIT; break;
                }
                break;
#endif
            }
            switch (act) {
            case ADV: advance(); break;
            case NEXT_SCN: open_scn(scn_cur + 1); start_msg(0); break;
            case PREV_SCN: open_scn(scn_cur - 1); start_msg(0); break;
            case NEXT_MSG: start_msg(msg_cur + 1); break;
            case PREV_MSG: start_msg(msg_cur - 1); break;
            case NEXT_BG:
                bg_cur = (bg_cur + 1) % bg_count; load_bg(bg_list[bg_cur]); start_msg(msg_cur); break;
            case INFO: show_info = !show_info; break;
            case QUIT: running = 0; break;
            default: break;
            }
        }
#ifdef __SWITCH__
        if (!appletMainLoop()) running = 0;
#endif
        type_update(SDL_GetTicks());
        icon_update(SDL_GetTicks());
        SDL_UpdateTexture(tex, NULL, fb, SCREEN_W * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        if (show_info) {
            /* info line drawn into a scratch copy so the page is not disturbed */
            static uint32_t save[SCREEN_W * 30];
            memcpy(save, fb + (SCREEN_H - 30) * SCREEN_W, sizeof save);
            for (int i = (SCREEN_H - 30) * SCREEN_W; i < SCREEN_W * SCREEN_H; i++) fb[i] = (fb[i] >> 2 & 0x3F3F3F) | 0xFF000000;
            char info[96];
            const char *sn = scnpak.entries[scn_cur].name;
            const char *bn = dat.entries[bg_list[bg_cur]].name;
            snprintf(info, sizeof info, "%.4s %d %d %.*s", sn, msg_cur, msg_count(), (int)(strchr(bn, '.') ? strchr(bn, '.') - bn : 8), bn);
            draw_ascii(info, 6, SCREEN_H - 27);
            SDL_UpdateTexture(tex, NULL, fb, SCREEN_W * 4);
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex, NULL, NULL);
            memcpy(fb + (SCREEN_H - 30) * SCREEN_W, save, sizeof save);
        }
        SDL_RenderPresent(ren);
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    scn_free(&scn);
    free(font); free(bg_list);
    pak_close(&dat); pak_close(&scnpak);
    return 0;
}
