/* gb.c - play Game Boy and Game Boy Color games: window, sound, keyboard and
 * game controllers with SDL2.
 *
 *   ./gb [options] GAME.gb        (or drop a ROM on the window)
 *
 * Sound sets the pace: a frame is run whenever the sound queue gets short, so
 * the game runs at the Game Boy's 59.73 pictures a second on any display.
 * Battery saves go to GAME.sav next to the ROM.
 */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "gbsys.h"

#define RATE      48000
#define FRAME     70224                /* clocks in a picture */
#define QUEUE_MS  50                   /* sound kept ready */
#define MAX_PADS  8
#define DEAD_ZONE 12000                /* of a stick's 32767 */

static GbSys sys;
static uint16_t screen[GB_SCREEN_W * GB_SCREEN_H];
static uint32_t pixels[GB_SCREEN_W * GB_SCREEN_H];
static uint32_t rgb[2][32768];         /* 15-bit colour to the display's: plain, like the real LCD */
static char rom_path[4096];
static int loaded, machine, palette, lcd_colors = 1, paused, muted, fast, quit;
static uint32_t save_at;               /* when to write the .sav: 2 seconds after a change */

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static SDL_AudioDeviceID audio;
static SDL_GameController *pad[MAX_PADS];

/* ---------------- colours ---------------- */
#define C(r, g, b) ((uint16_t)((r) >> 3 | (g) >> 3 << 5 | (b) >> 3 << 10))
static const struct { const char *name; uint16_t c[3][4]; } PALETTES[] = {
    { "gray",  { { C(255,255,255), C(170,170,170), C(85,85,85), C(0,0,0) },
                 { C(255,255,255), C(170,170,170), C(85,85,85), C(0,0,0) },
                 { C(255,255,255), C(170,170,170), C(85,85,85), C(0,0,0) } } },
    { "green", { { C(200,208,80), C(144,160,64), C(72,104,56), C(24,48,32) },
                 { C(200,208,80), C(144,160,64), C(72,104,56), C(24,48,32) },
                 { C(200,208,80), C(144,160,64), C(72,104,56), C(24,48,32) } } },
    { "color", { { C(255,255,255), C(123,255,49), C(0,99,197), C(0,0,0) },       /* objects stand out */
                 { C(255,255,255), C(255,132,132), C(148,58,58), C(0,0,0) },
                 { C(255,255,255), C(255,173,99), C(131,49,0), C(0,0,0) } } },
};
#define N_PALETTES (int)(sizeof PALETTES / sizeof *PALETTES)

static void make_colors(void) {
    for (int i = 0; i < 32768; i++) {
        int r = i & 31, g = i >> 5 & 31, b = i >> 10;
        rgb[0][i] = 0xFF000000u | (uint32_t)((r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2));
        /* the colour LCD mixes its subpixels and never gets very bright */
        int R = r * 26 + g * 4 + b * 2, G = g * 24 + b * 8, B = r * 6 + g * 4 + b * 22;
        R = (R > 960 ? 960 : R) >> 2; G = (G > 960 ? 960 : G) >> 2; B = (B > 960 ? 960 : B) >> 2;
        rgb[1][i] = 0xFF000000u | (uint32_t)(R << 16 | G << 8 | B);
    }
}

static void set_palette(int n) {
    palette = (n + N_PALETTES) % N_PALETTES;
    memcpy(sys.dmg_colors, PALETTES[palette].c, sizeof sys.dmg_colors);
}

static void show(void) {
    const uint32_t *map = rgb[sys.color && lcd_colors];
    for (int i = 0; i < GB_SCREEN_W * GB_SCREEN_H; i++) pixels[i] = map[screen[i] & 0x7FFF];
    SDL_UpdateTexture(texture, NULL, pixels, GB_SCREEN_W * 4);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

static void set_title(void) {
    char name[17] = "", text[128];
    if (loaded)
        for (int i = 0; i < 16; i++) {                         /* CGB titles are shorter */
            int c = sys.rom[0x134 + i];
            if (c < 0x20 || c > 0x7E) break;
            name[i] = (char)c;
        }
    snprintf(text, sizeof text, "%s%s%s", loaded ? name[0] ? name : "Game Boy" : "s8 - drop a Game Boy ROM here",
             paused && loaded ? " (paused)" : "", muted ? " (muted)" : "");
    SDL_SetWindowTitle(window, text);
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

static void save_game(void) {
    static uint8_t data[GB_SAVE_MAX];
    char path[4200], part[4210];
    size_t n = loaded ? gb_sys_save(&sys, data, (int64_t)time(NULL)) : 0;
    save_at = 0;
    if (!n) { sys.ram_dirty = 0; return; }
    beside(path, sizeof path, ".sav");
    snprintf(part, sizeof part, "%s.tmp", path);               /* never leave half a save behind */
    FILE *f = fopen(part, "wb");
    int ok = f && fwrite(data, 1, n, f) == n;
    if (f && fclose(f)) ok = 0;
#ifdef _WIN32
    if (ok) remove(path);                                      /* rename doesn't replace there */
#endif
    if (!ok || rename(part, path)) {
        static int told;
        if (!told++) problem("can't write the saved game", path);
    }
    sys.ram_dirty = 0;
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

static void screenshot(void) {
    char path[4300], ext[40];
    time_t t = time(NULL);
    struct tm *now = localtime(&t);
    if (!loaded || !now) return;
    strftime(ext, sizeof ext, "-%Y%m%d-%H%M%S.bmp", now);
    beside(path, sizeof path, ext);
    SDL_Surface *s = SDL_CreateRGBSurfaceFrom(pixels, GB_SCREEN_W, GB_SCREEN_H, 32, GB_SCREEN_W * 4, 0xFF0000, 0xFF00, 0xFF, 0);
    if (s && !SDL_SaveBMP(s, path)) printf("saved %s\n", path);
    SDL_FreeSurface(s);
}

/* ---------------- buttons ---------------- */
static const struct { SDL_Scancode key; int button; } KEYS[] = {
    { SDL_SCANCODE_RIGHT, GB_KEY_RIGHT }, { SDL_SCANCODE_LEFT, GB_KEY_LEFT }, { SDL_SCANCODE_UP, GB_KEY_UP },
    { SDL_SCANCODE_DOWN, GB_KEY_DOWN }, { SDL_SCANCODE_X, GB_KEY_A }, { SDL_SCANCODE_Z, GB_KEY_B },
    { SDL_SCANCODE_RETURN, GB_KEY_START }, { SDL_SCANCODE_RSHIFT, GB_KEY_SELECT }, { SDL_SCANCODE_BACKSPACE, GB_KEY_SELECT } };
static const struct { SDL_GameControllerButton b; int button; } PAD[] = {
    { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, GB_KEY_RIGHT }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, GB_KEY_LEFT },
    { SDL_CONTROLLER_BUTTON_DPAD_UP, GB_KEY_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, GB_KEY_DOWN },
    { SDL_CONTROLLER_BUTTON_A, GB_KEY_A }, { SDL_CONTROLLER_BUTTON_Y, GB_KEY_A },
    { SDL_CONTROLLER_BUTTON_B, GB_KEY_B }, { SDL_CONTROLLER_BUTTON_X, GB_KEY_B },
    { SDL_CONTROLLER_BUTTON_START, GB_KEY_START }, { SDL_CONTROLLER_BUTTON_BACK, GB_KEY_SELECT } };
#define COUNT(a) (int)(sizeof (a) / sizeof *(a))

static int tapped;                     /* pressed since the last frame: not lost, however short */

static int held_buttons(void) {
    const uint8_t *k = SDL_GetKeyboardState(NULL);
    int b = tapped;
    tapped = 0;
    fast = k[SDL_SCANCODE_TAB];
    if (!(SDL_GetModState() & (KMOD_ALT | KMOD_CTRL | KMOD_GUI)))
        for (int i = 0; i < COUNT(KEYS); i++) if (k[KEYS[i].key]) b |= KEYS[i].button;
    for (int p = 0; p < MAX_PADS; p++) {
        if (!pad[p]) continue;
        for (int i = 0; i < COUNT(PAD); i++) if (SDL_GameControllerGetButton(pad[p], PAD[i].b)) b |= PAD[i].button;
        int x = SDL_GameControllerGetAxis(pad[p], SDL_CONTROLLER_AXIS_LEFTX), y = SDL_GameControllerGetAxis(pad[p], SDL_CONTROLLER_AXIS_LEFTY);
        b |= (x > DEAD_ZONE ? GB_KEY_RIGHT : x < -DEAD_ZONE ? GB_KEY_LEFT : 0) | (y > DEAD_ZONE ? GB_KEY_DOWN : y < -DEAD_ZONE ? GB_KEY_UP : 0);
        fast |= SDL_GameControllerGetButton(pad[p], SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    }
    if ((b & 3) == 3) b &= ~3;                                 /* a real cross can't do these */
    if ((b & 12) == 12) b &= ~12;
    return b;
}

static void pad_added(int device) {
    if (!SDL_IsGameController(device)) {
        printf("%s: no button layout known for this joystick; put one in gamecontrollerdb.txt\n", SDL_JoystickNameForIndex(device));
        return;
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
            if (loaded && !paused) { paused = 1; set_title(); }      /* its battery ran out? */
        }
}

static void rumble(int on) {
    static int was;
    if (!on && !was) return;
    was = on;
    for (int i = 0; i < MAX_PADS; i++) if (pad[i]) SDL_GameControllerRumble(pad[i], on ? 0xA000 : 0, on ? 0xA000 : 0, on ? 100 : 0);
}

static void key(const SDL_KeyboardEvent *e) {
    int ctrl = e->keysym.mod & (KMOD_CTRL | KMOD_GUI), alt = e->keysym.mod & KMOD_ALT;
    if (e->repeat) return;
    if (!ctrl && !alt)
        for (int i = 0; i < COUNT(KEYS); i++) if (e->keysym.scancode == KEYS[i].key) { tapped |= KEYS[i].button; return; }
    switch (e->keysym.sym) {
    case SDLK_ESCAPE: quit = 1; break;
    case SDLK_p: paused = !paused; set_title(); break;
    case SDLK_m: muted = !muted; set_title(); break;
    case SDLK_c:
        if (sys.color) lcd_colors = !lcd_colors;
        else set_palette(palette + 1);
        break;
    case SDLK_r: if (ctrl && loaded) { gb_sys_restart(&sys); paused = 0; set_title(); } break;
    case SDLK_F12: screenshot(); break;
    case SDLK_RETURN: if (!alt) break;                         /* fall through */
    case SDLK_F11:
        SDL_SetWindowFullscreen(window, SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        break;
    }
}

static void events(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) switch (e.type) {
        case SDL_QUIT: quit = 1; break;
        case SDL_KEYDOWN: key(&e.key); break;
        case SDL_CONTROLLERDEVICEADDED: pad_added(e.cdevice.which); break;
        case SDL_JOYDEVICEADDED: if (!SDL_IsGameController(e.jdevice.which)) pad_added(e.jdevice.which); break;
        case SDL_CONTROLLERDEVICEREMOVED: pad_removed(e.cdevice.which); break;
        case SDL_CONTROLLERBUTTONDOWN:
            for (int i = 0; i < COUNT(PAD); i++) if (e.cbutton.button == PAD[i].b) tapped |= PAD[i].button;
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER ||
                (paused && e.cbutton.button == SDL_CONTROLLER_BUTTON_START)) { paused = !paused; tapped = 0; set_title(); }
            break;
        case SDL_DROPFILE: open_game(e.drop.file); SDL_free(e.drop.file); break;
    }
}

/* ---------------- main loop ---------------- */
static void run_frame(int with_sound) {
    static int16_t sound[4096 * 2];
    gb_sys_set_keys(&sys, held_buttons());
    int n = gb_sys_run_frame(&sys, sound, 4096);
    if (muted) memset(sound, 0, sizeof sound);
    if (audio && with_sound) SDL_QueueAudio(audio, sound, (Uint32)n * 4);
    if (sys.ram_dirty) { sys.ram_dirty = 0; if (!save_at) save_at = (SDL_GetTicks() + 2000) | 1; }
    if (save_at && (int32_t)(SDL_GetTicks() - save_at) >= 0) { sys.ram_dirty = 1; save_game(); }
    rumble(sys.rumble);
}

static void main_loop(int frames) {
    uint64_t per_second = SDL_GetPerformanceFrequency(), frame = per_second * FRAME / GB_CPU_HZ;
    uint64_t next = SDL_GetPerformanceCounter();
    for (int done = 0; !quit && (frames < 0 || done < frames); ) {
        events();
        if (!loaded || paused) { tapped = 0; rumble(0); show(); SDL_Delay(15); next = SDL_GetPerformanceCounter(); continue; }
        int ran = 0;
        if (fast) {                                            /* as fast as it goes, showing 60 a second */
            uint64_t until = SDL_GetPerformanceCounter() + frame;
            do { run_frame(0); ran++; } while (fast && SDL_GetPerformanceCounter() < until);
            next = SDL_GetPerformanceCounter();
        } else if (audio) {
            while (SDL_GetQueuedAudioSize(audio) < RATE * 4 / 1000 * QUEUE_MS && ran < 5) { run_frame(1); ran++; }
        } else if (SDL_GetPerformanceCounter() >= next) {      /* no sound: by the clock */
            run_frame(0); ran++;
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
        "  --scale N         window size, 1-10 (default 4)\n"
        "  --fullscreen\n"
        "  --palette NAME    colours of black and white games: gray, green, color\n"
        "keys: arrows, X = A, Z = B, Enter = Start, right Shift or Backspace = Select,\n"
        "  Tab (hold) fast, P pause, M mute, C colours, F11 full screen, F12 screenshot,\n"
        "  Ctrl+R restart, Esc quit\n"
        "controller: d-pad or left stick, A/Y = A, B/X = B, Start, Back = Select,\n"
        "  right shoulder (hold) fast, left shoulder pause\n";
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
    sys.screen = screen;
    set_palette(first_palette);
    set_title();
    int r = game ? open_game(game) != 0 : 0;
    if (!r) main_loop(frames);

    if (loaded && (save_at || sys.ram_dirty)) save_game();
    rumble(0);
    for (int i = 0; i < MAX_PADS; i++) if (pad[i]) { SDL_GameControllerClose(pad[i]); pad[i] = NULL; }
    gb_sys_free(&sys);
    loaded = 0;
    SDL_Quit();
    return r;
}
