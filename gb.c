/* gb.c - play Game Boy and Game Boy Color games: window, sound, keyboard and
 * game controllers with SDL2.
 *
 *   ./gb [options] GAME.gb        (or drop a ROM on the window)
 *
 * Sound sets the pace: a frame is run whenever the sound queue gets short, so
 * the game runs at the Game Boy's 59.73 pictures a second on any display.
 * Battery saves go to GAME.sav next to the ROM, save states to GAME.state.
 */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "gbsys.h"
#include "gbstate.h"
#include "palettes.h"

#define RATE      48000
#define FRAME     70224                /* clocks in a picture */
#define QUEUE_MS  50                   /* sound kept ready */
#define FAST      4                    /* times the speed, as in the browser */
#define FAST_PIECE 2                   /* fast: frames of sound played in a row, before some are left out */
#define FADE      240                  /* samples from one such piece to the next: no click */
#define MAX_PADS  8
#define DEAD_ZONE 12000                /* of a stick's 32767 */
#define REWIND_EVERY 2                 /* frames between two steps back */
#define REWIND_MEMORY (32 << 20)

static GbSys sys;
static uint16_t screen[GB_SCREEN_W * GB_SCREEN_H];
static uint32_t pixels[GB_SCREEN_W * GB_SCREEN_H];
static uint32_t rgb[3][32768];         /* 15-bit colour to the display's: plain, the GBC's screen, the GBA's */
static char rom_path[4096];
static int loaded, machine, palette, lcd_colors = 1, paused, muted, fast, quit;
static int tapped;                     /* pressed since the last frame: not lost, however short */
static GbRewind history;
static int rewinding;                  /* held: the game runs backwards */
static const char *notice;             /* in the title for 2 seconds */
static uint32_t notice_at;
static uint32_t save_at;               /* when to write the .sav: 2 seconds after a change */

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static SDL_AudioDeviceID audio;
static SDL_GameController *pad[MAX_PADS];
static char pad_file[4096];            /* the layouts set up with F2 */
static struct { int step, axis_rest[16]; SDL_JoystickID id; char map[512]; } setup = { -1, { 0 }, 0, "" };

/* ---------------- colours ---------------- */

static void make_colors(void) {
    for (int i = 0; i < 32768; i++) {
        rgb[0][i] = 0xFF000000u | gb_sys_rgb((uint16_t)i, 0);
        rgb[1][i] = 0xFF000000u | gb_sys_rgb((uint16_t)i, 1);
        rgb[2][i] = 0xFF000000u | gb_sys_rgb((uint16_t)i, 2);
    }
}

static void set_palette(int n) {
    palette = (n + N_PALETTES) % N_PALETTES;
    memcpy(sys.dmg_colors, PALETTES[palette].c, sizeof sys.dmg_colors);
}

static void draw_setup(void);
static void set_title(void);
static void tell(const char *text) { notice = text; notice_at = SDL_GetTicks(); set_title(); }
static void show(void) {
    if (notice && SDL_GetTicks() - notice_at > 2000) { notice = NULL; set_title(); }
    const uint32_t *map = rgb[sys.color && lcd_colors ? (sys.gba ? 2 : 1) : 0];
    for (int i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++) pixels[i] = map[screen[i] & 0x7FFF];
    if (setup.step >= 0) draw_setup();
    SDL_UpdateTexture(texture, NULL, pixels, GB_SCREEN_W * 4);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

static const char *setup_title(void);
static void set_title(void) {
    char name[17] = "", text[160];
    if (loaded)
        for (int i = 0; i < 16; i++) {                         /* CGB titles are shorter */
            int c = sys.rom[0x134 + i];
            if (c < 0x20 || c > 0x7E) break;
            name[i] = (char)c;
        }
    snprintf(text, sizeof text, "%s%s%s%s%s", loaded ? name[0] ? name : "Game Boy" : "s8 - drop a Game Boy ROM here",
             paused && loaded ? " (paused)" : "", muted ? " (muted)" : "", notice ? " - " : "", notice ? notice : "");
    SDL_SetWindowTitle(window, setup.step >= 0 ? setup_title() : text);
}

/* ---------------- files ---------------- */
static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    long n = -1;
    uint8_t *p = NULL;
    if (!f) return NULL;
    if (!fseek(f, 0, SEEK_END)) n = ftell(f);
    if (n > 0 && n <= 16 << 20 && !fseek(f, 0, SEEK_SET) && (p = malloc((size_t)n)) && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        p = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return p;
}

/* GAME.gb -> GAME.sav */
static void beside(char *out, size_t size, const char *ext) {
    size_t n = strlen(rom_path), dot = n;
    for (size_t i = n; i-- > 0 && rom_path[i] != '/' && rom_path[i] != '\\'; )
        if (rom_path[i] == '.') { dot = i; break; }
    snprintf(out, size, "%.*s%s", (int)dot, rom_path, ext);
}

static void problem(const char *text, const char *path) {
    char line[4400];
    snprintf(line, sizeof line, "%s: %s", path, text);
    fprintf(stderr, "%s\n", line);
    if (window) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "s8", line, window);
}

static int write_file(const char *path, const uint8_t *data, size_t n) {
    char part[4210];
    snprintf(part, sizeof part, "%s.tmp", path);               /* never leave half a file behind */
    FILE *f = fopen(part, "wb");
    int ok = f && fwrite(data, 1, n, f) == n;
    if (f && fclose(f)) ok = 0;
#ifdef _WIN32
    if (ok) remove(path);                                      /* rename doesn't replace there */
#endif
    return ok && !rename(part, path) ? 0 : -1;
}

static void save_game(void) {
    static uint8_t data[GB_SAVE_MAX];
    char path[4200];
    size_t n = loaded ? gb_sys_save(&sys, data, (int64_t)time(NULL)) : 0;
    save_at = 0;
    if (!n) { sys.ram_dirty = 0; return; }
    beside(path, sizeof path, ".sav");
    if (write_file(path, data, n)) {
        static int told;
        if (!told++) problem("can't write the saved game", path);
    }
    sys.ram_dirty = 0;
}

static void save_state(void) {
    char path[4200];
    size_t n = loaded ? gb_state_save(&sys, NULL) : 0;
    uint8_t *data = n ? malloc(n) : NULL;
    if (!data) return;
    gb_state_save(&sys, data);
    beside(path, sizeof path, ".state");
    if (write_file(path, data, n)) problem("can't write the save state", path);
    else tell("state saved");
    free(data);
}

static void load_state(void) {
    char path[4200];
    size_t n;
    if (!loaded) return;
    beside(path, sizeof path, ".state");
    uint8_t *data = read_file(path, &n);
    if (!data) { tell("no saved state (S saves one)"); return; }
    gb_rewind_push(&history, &sys);                            /* loaded by mistake? rewind */
    int r = gb_state_load(&sys, data, n);
    free(data);
    if (r) { problem(r == -2 ? "this state is of another game" : "this state is damaged, or of another version of s8", path); return; }
    if (audio) SDL_ClearQueuedAudio(audio);
    paused = 0;
    tell("state loaded");
}

static int open_game(const char *path) {
    size_t size, n;
    uint8_t *data = read_file(path, &size), *save;
    char sav[4200];
    if (!data) { problem("can't read this file", path); return -1; }
    if (size < 0x8000 || size > 8 << 20) { free(data); problem("not a Game Boy ROM", path); return -1; }
    if (loaded && sys.ram_dirty) save_game();
    gb_sys_set_cgb(&sys, machine);
    if (gb_sys_load_rom(&sys, data, size, RATE)) { free(data); problem("not a Game Boy ROM", path); return -1; }
    free(data);
    loaded = 1; paused = 0; save_at = 0;
    gb_rewind_clear(&history);
    snprintf(rom_path, sizeof rom_path, "%s", path);
    if (!gb_sys_supported(&sys)) problem("this cartridge has hardware that s8 doesn't know; the game may not work", path);
    beside(sav, sizeof sav, ".sav");
    if (gb_sys_save(&sys, NULL, 0) && (save = read_file(sav, &n))) {
        gb_sys_load_save(&sys, save, n, (int64_t)time(NULL));
        free(save);
    }
    if (audio) SDL_ClearQueuedAudio(audio);
    set_title();
    return 0;
}

/* the picture as a .png, not compressed (70 KB): each line is a block of its own */
static uint8_t *be32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); return p + 4; }
static int png_chunk(FILE *f, const char *type, uint8_t *data, size_t n) {    /* data: with 4 bytes free before and after */
    uint8_t size[4];
    uint32_t crc = 0xFFFFFFFF;
    be32(size, (uint32_t)n);
    memcpy(data - 4, type, 4);
    for (size_t i = 0; i < n + 4; i++) {
        crc ^= data[(ptrdiff_t)i - 4];
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
    }
    be32(data + n, ~crc);
    return fwrite(size, 1, 4, f) == 4 && fwrite(data - 4, 1, n + 8, f) == n + 8;
}
static int save_png(const char *path) {
    enum { LINE = 1 + 3 * GB_SCREEN_W };
    static uint8_t buf[4 + 2 + GB_SCREEN_H * (5 + LINE) + 4 + 4];
    uint8_t *data = buf + 4, *p = data;
    uint32_t a = 1, b = 0;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite("\x89PNG\r\n\x1A\n", 1, 8, f) == 8;
    p = be32(be32(p, GB_SCREEN_W), GB_SCREEN_H);
    memcpy(p, "\x08\x02\0\0\0", 5);                           /* 8 bits each of red, green, blue */
    ok &= png_chunk(f, "IHDR", data, 13);
    p = data;
    *p++ = 0x78; *p++ = 0x01;
    for (int y = 0; y < GB_SCREEN_H; y++) {
        *p++ = y == GB_SCREEN_H - 1;                           /* the last block */
        *p++ = LINE & 255; *p++ = LINE >> 8; *p++ = ~LINE & 255; *p++ = (~LINE >> 8) & 255;
        uint8_t *line = p;
        *p++ = 0;
        for (int x = 0; x < GB_SCREEN_W; x++) {
            uint32_t c = pixels[y * GB_SCREEN_W + x];
            *p++ = (uint8_t)(c >> 16); *p++ = (uint8_t)(c >> 8); *p++ = (uint8_t)c;
        }
        for (; line < p; line++) { a = (a + *line) % 65521; b = (b + a) % 65521; }
    }
    p = be32(p, b << 16 | a);
    ok &= png_chunk(f, "IDAT", data, (size_t)(p - data));
    ok &= png_chunk(f, "IEND", data, 0);
    return fclose(f) || !ok ? -1 : 0;
}

static void screenshot(void) {
    char path[4300], ext[40];
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    if (!loaded || !now) return;
    strftime(ext, sizeof ext, "-%Y%m%d-%H%M%S.png", now);
    beside(path, sizeof path, ext);
    if (save_png(path)) problem("can't save the screenshot", path);
    else printf("saved %s\n", path);
}

/* ---------------- buttons ---------------- */
/* the keys and controller buttons are the browser player's, too: web/index.html */
static const struct { SDL_Scancode key; int button; } KEYS[] = {
    { SDL_SCANCODE_RIGHT, GB_KEY_RIGHT }, { SDL_SCANCODE_LEFT, GB_KEY_LEFT }, { SDL_SCANCODE_UP, GB_KEY_UP },
    { SDL_SCANCODE_DOWN, GB_KEY_DOWN }, { SDL_SCANCODE_X, GB_KEY_A }, { SDL_SCANCODE_Z, GB_KEY_B },
    { SDL_SCANCODE_RETURN, GB_KEY_START }, { SDL_SCANCODE_KP_ENTER, GB_KEY_START },
    { SDL_SCANCODE_RSHIFT, GB_KEY_SELECT }, { SDL_SCANCODE_BACKSPACE, GB_KEY_SELECT } };
static const struct { SDL_GameControllerButton b; int button; } PAD[] = {
    { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, GB_KEY_RIGHT }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, GB_KEY_LEFT },
    { SDL_CONTROLLER_BUTTON_DPAD_UP, GB_KEY_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, GB_KEY_DOWN },
    { SDL_CONTROLLER_BUTTON_A, GB_KEY_A }, { SDL_CONTROLLER_BUTTON_Y, GB_KEY_A },
    { SDL_CONTROLLER_BUTTON_B, GB_KEY_B }, { SDL_CONTROLLER_BUTTON_X, GB_KEY_B },
    { SDL_CONTROLLER_BUTTON_START, GB_KEY_START }, { SDL_CONTROLLER_BUTTON_BACK, GB_KEY_SELECT } };
#define COUNT(a) (int)(sizeof (a) / sizeof *(a))

static int held_buttons(void) {
    const uint8_t *k = SDL_GetKeyboardState(NULL);
    int b = tapped;
    tapped = 0;
    fast = rewinding = 0;
    if (!(SDL_GetModState() & (KMOD_ALT | KMOD_CTRL | KMOD_GUI))) {
        fast = k[SDL_SCANCODE_F];
        rewinding = k[SDL_SCANCODE_R];
        for (int i = 0; i < COUNT(KEYS); i++) if (k[KEYS[i].key]) b |= KEYS[i].button;
    }
    for (int p = 0; p < MAX_PADS; p++) {
        if (!pad[p]) continue;
        for (int i = 0; i < COUNT(PAD); i++) if (SDL_GameControllerGetButton(pad[p], PAD[i].b)) b |= PAD[i].button;
        int x = SDL_GameControllerGetAxis(pad[p], SDL_CONTROLLER_AXIS_LEFTX), y = SDL_GameControllerGetAxis(pad[p], SDL_CONTROLLER_AXIS_LEFTY);
        b |= (x > DEAD_ZONE ? GB_KEY_RIGHT : x < -DEAD_ZONE ? GB_KEY_LEFT : 0) | (y > DEAD_ZONE ? GB_KEY_DOWN : y < -DEAD_ZONE ? GB_KEY_UP : 0);
        fast |= SDL_GameControllerGetButton(pad[p], SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        rewinding |= SDL_GameControllerGetAxis(pad[p], SDL_CONTROLLER_AXIS_TRIGGERLEFT) > DEAD_ZONE;
    }
    if ((b & 3) == 3) b &= ~3;                                 /* a real cross can't do these */
    if ((b & 12) == 12) b &= ~12;
    return b;
}

/* ---------------- controllers that SDL doesn't know ---------------- */
/* "GUID,name," as a layout begins; without the checksum of the name in it */
static void layout_start(char *out, size_t size, SDL_JoystickGUID guid, const char *name) {
    char id[40], clean[64];
    size_t n = 0;
    guid.data[2] = guid.data[3] = 0;
    SDL_JoystickGetGUIDString(guid, id, sizeof id);
    for (; name && *name && n + 1 < sizeof clean; name++) if (*name != ',' && *name != '\n') clean[n++] = *name;
    clean[n] = 0;
    snprintf(out, size, "%s,%s,", id, n ? clean : "controller");
}

/* a guess that suits most simple USB pads: d-pad on the first axes or the hat,
   Select and Start last */
static int guess_layout(int device) {
    char map[512];
    SDL_Joystick *j = SDL_JoystickOpen(device);
    if (!j) return -1;
    int buttons = SDL_JoystickNumButtons(j), hat = SDL_JoystickNumHats(j) > 0, ok = buttons >= 2 && (hat || SDL_JoystickNumAxes(j) >= 2);
    int start = buttons >= 10 ? 9 : buttons - 1;
    layout_start(map, sizeof map, SDL_JoystickGetDeviceGUID(device), SDL_JoystickNameForIndex(device));
    size_t n = strlen(map);
    n += (size_t)snprintf(map + n, sizeof map - n, "%s", hat ? "dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8," :
                                                               "dpup:-a1,dpdown:+a1,dpleft:-a0,dpright:+a0,");
    n += (size_t)snprintf(map + n, sizeof map - n, "a:b1,x:b0,");
    if (buttons >= 6) n += (size_t)snprintf(map + n, sizeof map - n, "b:b2,y:b3,");
    if (buttons >= 4) snprintf(map + n, sizeof map - n, "back:b%d,start:b%d,", start - 1, start);
    SDL_JoystickClose(j);
    return ok && SDL_GameControllerAddMapping(map) >= 0 ? 0 : -1;
}

static const struct { const char *name, *field; int x, y, w, h; } STEPS[] = {     /* and where it is in the picture */
    { "A", "a", 128, 78, 12, 12 }, { "B", "b", 108, 78, 12, 12 }, { "SELECT", "back", 64, 82, 14, 5 }, { "START", "start", 84, 82, 14, 5 },
    { "UP", "dpup", 32, 60, 10, 10 }, { "DOWN", "dpdown", 32, 80, 10, 10 }, { "LEFT", "dpleft", 22, 70, 10, 10 }, { "RIGHT", "dpright", 42, 70, 10, 10 } };

static void box(int x, int y, int w, int h, uint32_t c) {
    for (int i = y; i < y + h; i++) for (int k = x; k < x + w; k++) pixels[i * GB_SCREEN_W + k] = c;
}
static void draw_setup(void) {
    box(0, 0, GB_SCREEN_W, GB_SCREEN_H, 0xFF202830);
    box(10, 44, 140, 60, 0xFFB8B8B0);
    box(14, 52, 132, 48, 0xFF303030);
    box(32, 70, 10, 10, 0xFF101010);
    for (int i = 0; i < COUNT(STEPS); i++)
        box(STEPS[i].x, STEPS[i].y, STEPS[i].w, STEPS[i].h,
            i == setup.step ? (SDL_GetTicks() / 250 % 2 ? 0xFFFFFFFF : 0xFFFF3030) : i < setup.step ? 0xFF40A040 : i < 2 ? 0xFF802020 : 0xFF101010);
}
static const char *setup_title(void) {
    static char text[80];
    snprintf(text, sizeof text, "Controller: press %s  (Space: skip, Esc: cancel)", STEPS[setup.step].name);
    return text;
}

static void setup_begin(void) {
    SDL_GameController *c = NULL;
    for (int i = MAX_PADS; i-- > 0; ) if (pad[i]) c = pad[i];
    if (!c) { problem("no controller found", "F2"); return; }
    SDL_Joystick *j = SDL_GameControllerGetJoystick(c);
    setup.step = 0;
    setup.id = SDL_JoystickInstanceID(j);
    for (int i = 0; i < COUNT(setup.axis_rest); i++) setup.axis_rest[i] = SDL_JoystickGetAxis(j, i);
    layout_start(setup.map, sizeof setup.map, SDL_JoystickGetGUID(j), SDL_JoystickName(j));
    set_title();
}

/* the button of this step is `what` ("b3", "-a1", "h0.4"), or NULL: there is none */
static void setup_take(const char *what) {
    size_t n = strlen(setup.map);
    if (what) {
        char with_colon[16];
        snprintf(with_colon, sizeof with_colon, ":%s,", what);
        if (strstr(setup.map, with_colon)) return;             /* that one is taken: still held down */
        snprintf(setup.map + n, sizeof setup.map - n, "%s:%s,", STEPS[setup.step].field, what);
    }
    if (++setup.step == COUNT(STEPS)) {
        setup.step = -1;
        if (SDL_GameControllerAddMapping(setup.map) < 0) problem(SDL_GetError(), "controller");
        FILE *f = pad_file[0] ? fopen(pad_file, "a") : NULL;   /* the last line for a controller counts */
        int ok = f && fprintf(f, "%splatform:%s,\n", setup.map, SDL_GetPlatform()) > 0;
        if (f && fclose(f)) ok = 0;
        if (!ok) problem("can't save the controller's layout", pad_file);
        tapped = 0;
    }
    set_title();
}

static void setup_event(const SDL_Event *e) {
    char what[16];
    if (e->type == SDL_JOYBUTTONDOWN && e->jbutton.which == setup.id) snprintf(what, sizeof what, "b%d", e->jbutton.button);
    else if (e->type == SDL_JOYHATMOTION && e->jhat.which == setup.id && e->jhat.value && !(e->jhat.value & (e->jhat.value - 1)))
        snprintf(what, sizeof what, "h%d.%d", e->jhat.hat, e->jhat.value);
    else if (e->type == SDL_JOYAXISMOTION && e->jaxis.which == setup.id && e->jaxis.axis < COUNT(setup.axis_rest) &&
             abs(e->jaxis.value) > 16000 && abs(e->jaxis.value - setup.axis_rest[e->jaxis.axis]) > 16000)
        snprintf(what, sizeof what, "%ca%d", e->jaxis.value < 0 ? '-' : '+', e->jaxis.axis);
    else return;
    setup_take(what);
}

static void pad_added(int device) {
    if (!SDL_IsGameController(device)) {
        if (guess_layout(device)) { printf("%s: can't be used as a controller\n", SDL_JoystickNameForIndex(device)); return; }
        printf("%s: unknown controller, guessing its buttons; press F2 to set them up\n", SDL_JoystickNameForIndex(device));
    }
    SDL_GameController *c = SDL_GameControllerOpen(device);
    if (!c) return;
    for (int i = 0; i < MAX_PADS; i++) if (pad[i] == c) { SDL_GameControllerClose(c); return; }    /* have it */
    for (int i = 0; i < MAX_PADS; i++)
        if (!pad[i]) { pad[i] = c; printf("controller: %s\n", SDL_GameControllerName(c)); return; }
    SDL_GameControllerClose(c);
}

static void pad_removed(SDL_JoystickID id) {
    for (int i = 0; i < MAX_PADS; i++)
        if (pad[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad[i])) == id) {
            SDL_GameControllerClose(pad[i]);
            pad[i] = NULL;
            if (setup.step >= 0 && id == setup.id) { setup.step = -1; set_title(); }
            if (loaded && !paused) { paused = 1; set_title(); }      /* its battery ran out? */
        }
}

static void rumble(int on) {
    static int was;
    if (!on && !was) return;
    was = on;
    for (int i = 0; i < MAX_PADS; i++) if (pad[i]) SDL_GameControllerRumble(pad[i], on ? 0xA000 : 0, on ? 0xA000 : 0, on ? 100 : 0);
}

static int is_full(void) { return (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0; }
static void full_screen(void) { SDL_SetWindowFullscreen(window, is_full() ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP); }

static void key(const SDL_KeyboardEvent *e) {
    int ctrl = e->keysym.mod & (KMOD_CTRL | KMOD_GUI), alt = e->keysym.mod & KMOD_ALT;
    if (e->repeat) return;
    if (setup.step >= 0) {
        if (e->keysym.sym == SDLK_SPACE) setup_take(NULL);
        else if (e->keysym.sym == SDLK_ESCAPE || e->keysym.sym == SDLK_F2) { setup.step = -1; set_title(); }
        return;
    }
    if (!ctrl && !alt)
        for (int i = 0; i < COUNT(KEYS); i++) if (e->keysym.scancode == KEYS[i].key) { tapped |= KEYS[i].button; return; }
    switch (e->keysym.sym) {
    case SDLK_ESCAPE: if (is_full()) full_screen(); else quit = 1; break;
    case SDLK_p: paused = !paused; set_title(); break;
    case SDLK_m: muted = !muted; set_title(); break;
    case SDLK_c:
        if (sys.color) lcd_colors = !lcd_colors;
        else set_palette(palette + 1);
        break;
    case SDLK_r: if (ctrl && loaded) { gb_sys_restart(&sys); paused = 0; set_title(); } break;
    case SDLK_F2: setup_begin(); break;
    case SDLK_s: if (!ctrl && !alt) save_state(); break;
    case SDLK_l: if (!ctrl && !alt) load_state(); break;
    case SDLK_F12: screenshot(); break;
    case SDLK_RETURN: case SDLK_KP_ENTER: if (alt) full_screen(); break;
    case SDLK_F11: full_screen(); break;
    }
}

static void events(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (setup.step >= 0) {
            setup_event(&e);
            if (e.type == SDL_CONTROLLERBUTTONDOWN) continue;
        }
        switch (e.type) {
        case SDL_QUIT: quit = 1; break;
        case SDL_KEYDOWN: key(&e.key); break;
        case SDL_MOUSEBUTTONDOWN: if (e.button.button == SDL_BUTTON_LEFT && e.button.clicks == 2) full_screen(); break;
        case SDL_CONTROLLERDEVICEADDED: pad_added(e.cdevice.which); break;
        case SDL_JOYDEVICEADDED: if (!SDL_IsGameController(e.jdevice.which)) pad_added(e.jdevice.which); break;
        case SDL_CONTROLLERDEVICEREMOVED: pad_removed(e.cdevice.which); break;
        case SDL_CONTROLLERBUTTONDOWN:
            for (int i = 0; i < COUNT(PAD); i++) if (e.cbutton.button == PAD[i].b) tapped |= PAD[i].button;
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER ||
                (paused && e.cbutton.button == SDL_CONTROLLER_BUTTON_START)) { paused = !paused; tapped = 0; set_title(); }
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK) save_state();
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSTICK) load_state();
            break;
        case SDL_DROPFILE: open_game(e.drop.file); SDL_free(e.drop.file); break;
        }
    }
}

/* ---------------- main loop ---------------- */
/* Queue a frame's sound, or leave it out. Where frames were left out, what would
   have come next fades into what does: fast games keep their music, at its pitch. */
static void queue_sound(int16_t *sound, int n, int play) {
    static int16_t next[FADE * 2];
    static int played;
    if (!audio) return;
    if (played && !play) {
        memset(next, 0, sizeof next);
        memcpy(next, sound, sizeof *sound * 2 * (size_t)(n < FADE ? n : FADE));
    }
    if (play && !played)
        for (int i = 0; i < 2 * FADE && i < 2 * n; i++)
            sound[i] = (int16_t)((sound[i] * (i / 2) + next[i] * (FADE - i / 2)) / FADE);
    if (play) SDL_QueueAudio(audio, sound, (Uint32)n * 4);
    played = play;
}
static int queue_low(void) { return audio && SDL_GetQueuedAudioSize(audio) < RATE * 4 / 1000 * QUEUE_MS; }

static void run_frame(int with_sound) {
    static int16_t sound[4096 * 2];
    static int count;
    int keys = held_buttons(), back = rewinding && gb_rewind_pop(&history, &sys) >= 0;
    if (!back) gb_sys_set_keys(&sys, keys);                    /* else those of back then */
    int n = gb_sys_run_frame(&sys, sound, 4096);
    if (!back && ++count % REWIND_EVERY == 0) gb_rewind_push(&history, &sys);
    if (muted || back) memset(sound, 0, sizeof sound);
    queue_sound(sound, n, with_sound);
    if (sys.ram_dirty) { sys.ram_dirty = 0; if (!save_at) save_at = (SDL_GetTicks() + 2000) | 1; }
    if (save_at && (int32_t)(SDL_GetTicks() - save_at) >= 0) { sys.ram_dirty = 1; save_game(); }
    rumble(sys.rumble);
}

static void main_loop(int frames) {
    uint64_t per_second = SDL_GetPerformanceFrequency(), frame = per_second * FRAME / GB_CPU_HZ;
    uint64_t next = SDL_GetPerformanceCounter();
    int piece = 0;                                             /* frames of sound still to play in a row */
    for (int done = 0; !quit && (frames < 0 || done < frames); ) {
        events();
        if (loaded && paused) held_buttons();                  /* rewinding works in a pause */
        if (!loaded || (paused && !rewinding) || setup.step >= 0) { tapped = 0; rumble(0); show(); SDL_Delay(15); next = SDL_GetPerformanceCounter(); continue; }
        int ran = 0;
        if (audio && !fast) {
            while (queue_low() && ran < 5) { run_frame(1); ran++; }
            next = SDL_GetPerformanceCounter();
        } else if (SDL_GetPerformanceCounter() >= next) {      /* fast, or no sound: by the clock */
            for (int n = fast ? FAST : 1; n > 0; n--) {
                if (!piece && queue_low()) piece = FAST_PIECE;
                run_frame(piece > 0); ran++;
                if (piece) piece--;
            }
            next += frame;
            if (SDL_GetPerformanceCounter() > next + 10 * frame) next = SDL_GetPerformanceCounter();
        }
        done += ran;
        if (ran) show(); else SDL_Delay(1);
    }
}

static int usage(void) {
    static const char text[] =
        "usage: gb [options] [GAME.gb | GAME.gbc]\n"
        "  --dmg, --cgb      run as a Game Boy, or as a Game Boy Color\n"
        "  --gba             run as a Game Boy Advance plays Game Boy games: some\n"
        "                    Color games then add extras and brighten their colours\n"
        "  --scale N         window size, 1-10 (default 4)\n"
        "  --fullscreen\n"
        "  --palette NAME    colours of black and white games: gray, green, color\n"
        "keys: arrows, X = A, Z = B, Enter = Start, right Shift or Backspace = Select,\n"
        "  F (hold) fast, R (hold) rewind, P pause, S save the state, L load it,\n"
        "  M mute, C colours, F12 screenshot, F2 controller setup, Ctrl+R restart,\n"
        "  F11, Alt+Enter or a double click full screen, Esc leaves it or quits\n"
        "controller: d-pad or left stick, A/Y = A, B/X = B, Start, Back = Select,\n"
        "  right shoulder (hold) fast, left shoulder pause, left trigger (hold) rewind,\n"
        "  press the left stick to save the state, the right one to load it\n";
    fputs(text, stderr);
#ifdef _WIN32
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "s8", text, NULL);      /* it has no console */
#endif
    return 2;
}

int main(int argc, char **argv) {
    const char *game = NULL;
    int scale = 4, full = 0, first_palette = 0, frames = -1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--dmg")) machine = -1;
        else if (!strcmp(a, "--cgb")) machine = 1;
        else if (!strcmp(a, "--gba")) machine = 2;
        else if (!strcmp(a, "--fullscreen")) full = 1;
        else if (!strcmp(a, "--scale") && v) { scale = atoi(v); i++; if (scale < 1 || scale > 10) return usage(); }
        else if (!strcmp(a, "--frames") && v) { frames = atoi(v); i++; }      /* for tests: stop after so many */
        else if (!strcmp(a, "--palette") && v) {
            for (first_palette = 0; first_palette < N_PALETTES && strcmp(PALETTES[first_palette].name, v); first_palette++) {}
            if (first_palette == N_PALETTES) return usage();
            i++;
        } else if (a[0] == '-' || game) return usage();
        else game = a;
    }

    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_GameControllerAddMappingsFromFile("gamecontrollerdb.txt");    /* optional: more controllers */
    if (!pad_file[0]) {
        char *dir = SDL_GetPrefPath("s8", "gb");
        if (dir) snprintf(pad_file, sizeof pad_file, "%scontrollers.txt", dir);
        SDL_free(dir);
    }
    if (pad_file[0]) SDL_GameControllerAddMappingsFromFile(pad_file);
#ifdef __linux__
    FILE *v = SDL_NumJoysticks() ? NULL : fopen("/proc/sys/kernel/osrelease", "r");
    char release[100] = "";
    if (v) { if (fgets(release, sizeof release, v) && strstr(release, "microsoft")) printf("WSL doesn't see USB controllers: use the Windows gb.exe for those\n"); fclose(v); }
#endif
    window = SDL_CreateWindow("s8", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, GB_SCREEN_W * scale, GB_SCREEN_H * scale,
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    renderer = window ? SDL_CreateRenderer(window, -1, 0) : NULL;
    texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, GB_SCREEN_W, GB_SCREEN_H) : NULL;
    if (!texture) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); SDL_Quit(); return 1; }
    SDL_RenderSetLogicalSize(renderer, GB_SCREEN_W, GB_SCREEN_H);
    if (!full) SDL_SetWindowMinimumSize(window, GB_SCREEN_W, GB_SCREEN_H);

    SDL_AudioSpec want = { 0 };
    want.freq = RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 512;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) audio = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (audio) SDL_PauseAudioDevice(audio, 0);
    else fprintf(stderr, "no sound: %s\n", SDL_GetError());

    make_colors();
    if (gb_rewind_init(&history, REWIND_MEMORY)) fprintf(stderr, "no memory to rewind\n");
    sys.screen = screen;
    set_palette(first_palette);
    set_title();
    int r = game ? open_game(game) != 0 : 0;
    if (!r) main_loop(frames);

    if (loaded && (save_at || sys.ram_dirty)) save_game();
    rumble(0);
    for (int i = 0; i < MAX_PADS; i++) if (pad[i]) { SDL_GameControllerClose(pad[i]); pad[i] = NULL; }
    gb_sys_free(&sys);
    gb_rewind_free(&history);
    loaded = 0;
    SDL_Quit();
    return r;
}
