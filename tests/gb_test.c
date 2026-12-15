/* tests/gb_test.c - ./gb itself, with no display or sound card: a made-up
 * game, key presses and a virtual controller. */
#define main gb_main
#include "../gb.c"
#undef main

static int checks, failures;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* copies the buttons to C000 (pad) and C001 (A, B...), and adds 1 to the battery RAM */
static const uint8_t GAME[] = {
    0x3E,0x0A, 0xEA,0x00,0x00,                                 /* RAM on */
    0x21,0x00,0xA0, 0x34,                                      /* INC (A000) */
    0x3E,0x20, 0xE0,0x00, 0xF0,0x00, 0xEA,0x00,0xC0,
    0x3E,0x10, 0xE0,0x00, 0xF0,0x00, 0xEA,0x01,0xC0,
    0x18,0xEC };                                               /* again from the buttons */

/* the slot of a virtual controller: real ones may be plugged in, too */
#if SDL_VERSION_ATLEAST(2, 0, 14)
static int slot_of(int device) {
    SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(device);
    for (int i = 0; i < MAX_PADS; i++)
        if (pad[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad[i])) == id) return i;
    return -1;
}
#endif

static int seen(void) {                                        /* after two frames: the buttons the game sees */
    events(); run_frame(1); run_frame(1);
    return (~sys.wram[0] & 15) | (~sys.wram[1] & 15) << 4;
}
static void press(SDL_Scancode key, SDL_Keycode sym, int down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.scancode = key; e.key.keysym.sym = sym;
    SDL_PushEvent(&e);
}

int main(int argc, char **argv) {
    static uint8_t rom[0x8000];
    const char *path = "tests_tmp.gb", *save = "tests_tmp.sav", *pads = "tests_tmp.pads", *state = "tests_tmp.state";
    char *args[] = { (char *)"gb", (char *)"--frames", (char *)"30", (char *)"--scale", (char *)"1", (char *)path, NULL };
    (void)argc; (void)argv;
    memcpy(rom + 0x150, GAME, sizeof GAME);
    memcpy(rom + 0x100, "\x00\xC3\x50\x01", 4);
    memcpy(rom + 0x134, "S8 TEST", 7);
    rom[0x147] = 0x03; rom[0x149] = 2;
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(rom, 1, sizeof rom, f) != sizeof rom || fclose(f)) { perror(path); return 1; }
    remove(save); remove(pads); remove(state);
    snprintf(pad_file, sizeof pad_file, "%s", pads);           /* not the user's */
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    static const char *const REAL[] = { "SDL_JOYSTICK_HIDAPI", "SDL_XINPUT_ENABLED", "SDL_DIRECTINPUT_ENABLED", "SDL_JOYSTICK_RAWINPUT", "SDL_JOYSTICK_WGI" };
    for (int i = 0; i < COUNT(REAL); i++) SDL_setenv(REAL[i], "0", 1);      /* leave the user's controllers alone */

    for (int i = 1; i <= 2; i++) {                             /* the whole program, twice */
        uint8_t b = 0;
        quit = 0;
        CHECK(gb_main(6, args) == 0, "runs");
        f = fopen(save, "rb");
        CHECK(f && fread(&b, 1, 1, f) == 1 && b == i, "battery RAM after run %d: %d", i, b);
        if (f) { fseek(f, 0, SEEK_END); CHECK(ftell(f) == 0x2000, "save of 8 KB"); fclose(f); }
    }

    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER)) { printf("SDL: %s\n", SDL_GetError()); return 1; }
    window = SDL_CreateWindow("test", 0, 0, 160, 144, 0);
    renderer = SDL_CreateRenderer(window, -1, 0);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, GB_SCREEN_W, GB_SCREEN_H);
    audio = 0;
    gb_rewind_init(&history, 1 << 20);
    sys.screen = screen;
    CHECK(open_game(path) == 0 && !strcmp(SDL_GetWindowTitle(window), "S8 TEST"), "title: %s", SDL_GetWindowTitle(window));
    CHECK(seen() == 0, "nothing is pressed");
    press(SDL_SCANCODE_X, SDLK_x, 1); press(SDL_SCANCODE_X, SDLK_x, 0);
    events(); run_frame(0);
    CHECK(sys.keys == GB_KEY_A, "a key pressed and released between two frames isn't lost");
    CHECK(seen() == 0, "released");
    press(SDL_SCANCODE_P, SDLK_p, 1); events(); CHECK(paused, "P pauses");
    press(SDL_SCANCODE_P, SDLK_p, 1); events(); CHECK(!paused, "and goes on");
    show();

    /* save states */
    uint64_t then;
    press(SDL_SCANCODE_F8, SDLK_F8, 1); events();
    CHECK(strstr(SDL_GetWindowTitle(window), "no saved state"), "title: %s", SDL_GetWindowTitle(window));
    press(SDL_SCANCODE_F5, SDLK_F5, 1); events(); then = sys.real_clock;
    CHECK(!strcmp(SDL_GetWindowTitle(window), "S8 TEST - state saved"), "title: %s", SDL_GetWindowTitle(window));
    for (int i = 0; i < 20; i++) run_frame(0);
    uint64_t later = sys.real_clock;
    paused = 1;
    press(SDL_SCANCODE_F8, SDLK_F8, 1); events();
    CHECK(sys.real_clock == then && !paused, "F8 goes back to it");
    CHECK(gb_rewind_pop(&history, &sys) == 1 && sys.real_clock == later, "and rewinding undoes that");
    notice_at -= 3000; show();
    CHECK(!strcmp(SDL_GetWindowTitle(window), "S8 TEST"), "the notice goes away");

#if SDL_VERSION_ATLEAST(2, 0, 14)
    int dev = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    if (dev < 0) printf("no virtual controller here: %s\n", SDL_GetError());
    else {
        SDL_Joystick *j;
        int got = seen(), at = slot_of(dev);
        CHECK(got == 0 && at >= 0, "the controller is found when it's plugged in");
        j = at >= 0 ? SDL_GameControllerGetJoystick(pad[at]) : NULL;
        for (int i = 0; i < COUNT(PAD) && j; i++) {
            SDL_JoystickSetVirtualButton(j, PAD[i].b, 1);
            got = seen();
            CHECK(got == PAD[i].button, "controller button %d gives %02X, want %02X", PAD[i].b, got, PAD[i].button);
            SDL_JoystickSetVirtualButton(j, PAD[i].b, 0);
            CHECK(seen() == 0, "released");
        }
        if (j) {
            SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTX, -30000);
            SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTY, 20000);
            CHECK(seen() == (GB_KEY_LEFT | GB_KEY_DOWN), "left stick");
            SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTX, 5000);
            SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_LEFTY, -5000);
            CHECK(seen() == 0, "its middle is dead");
            SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 1);
            seen();
            CHECK(fast, "right shoulder: fast");
            SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0);
            for (int i = 0; i < 60; i++) seen();
            uint64_t now = sys.real_clock;
            SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
            for (int i = 0; i < 20; i++) seen();               /* 40 steps of 2 frames */
            CHECK(rewinding && now - sys.real_clock > 70 * (uint64_t)FRAME && now - sys.real_clock < 90 * (uint64_t)FRAME,
                  "left trigger rewinds: %.1f frames", (double)(now - sys.real_clock) / FRAME);
            SDL_JoystickSetVirtualAxis(j, SDL_CONTROLLER_AXIS_TRIGGERLEFT, -32768);
            now = sys.real_clock; seen();
            CHECK(!rewinding && sys.real_clock > now, "and the game goes on from there");
            SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_LEFTSTICK, 1); events(); now = sys.real_clock; seen();
            SDL_JoystickSetVirtualButton(j, SDL_CONTROLLER_BUTTON_RIGHTSTICK, 1); events();
            CHECK(sys.real_clock == now, "pressing the sticks saves and loads the state");
        }
        SDL_JoystickDetachVirtual(dev);
        events();
        CHECK(at >= 0 && !pad[at] && paused, "unplugged: the game pauses");
    }

    /* a simple NES pad that SDL doesn't know: 2 axes, 10 buttons */
    dev = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_UNKNOWN, 2, 10, 0);
    if (dev >= 0) {
        paused = 0;
        int none = seen() == 0, at = slot_of(dev);
        CHECK(none && at >= 0, "an unknown controller is used too");
        SDL_Joystick *j = at >= 0 ? SDL_GameControllerGetJoystick(pad[at]) : NULL;
        static const int GUESS[4][2] = { { 1, GB_KEY_A }, { 0, GB_KEY_B }, { 8, GB_KEY_SELECT }, { 9, GB_KEY_START } };
        for (int i = 0; i < 4 && j; i++) {
            SDL_JoystickSetVirtualButton(j, GUESS[i][0], 1);
            int got = seen();
            CHECK(got == GUESS[i][1], "guess for button %d: %02X", GUESS[i][0], got);
            SDL_JoystickSetVirtualButton(j, GUESS[i][0], 0); seen();
        }
        if (j) {
            SDL_JoystickSetVirtualAxis(j, 0, -32768); CHECK(seen() == GB_KEY_LEFT, "its d-pad");
            SDL_JoystickSetVirtualAxis(j, 0, 0); seen();
            /* F2: A is button 5, B 4, no Select, Start 7, then the cross upside down */
            press(SDL_SCANCODE_F2, SDLK_F2, 1); events();
            CHECK(setup.step == 0, "setup begins");
            show();
            static const int B[4] = { 5, 4, -1, 7 };
            for (int i = 0; i < 4; i++) {
                if (B[i] < 0) { press(SDL_SCANCODE_SPACE, SDLK_SPACE, 1); events(); continue; }
                SDL_JoystickSetVirtualButton(j, B[i], 1); events(); events();
                SDL_JoystickSetVirtualButton(j, B[i], 0); events();
            }
            static const int AX[4][2] = { { 1, 32767 }, { 1, -32768 }, { 0, -32768 }, { 0, 32767 } };
            for (int i = 0; i < 4; i++) { SDL_JoystickSetVirtualAxis(j, AX[i][0], (Sint16)AX[i][1]); events(); SDL_JoystickSetVirtualAxis(j, AX[i][0], 0); events(); }
            CHECK(setup.step == -1, "setup is over (step %d)", setup.step);
            CHECK(seen() == 0, "nothing pressed after it");
            SDL_JoystickSetVirtualButton(j, 5, 1); CHECK(seen() == GB_KEY_A, "A as set up");
            SDL_JoystickSetVirtualButton(j, 5, 0); SDL_JoystickSetVirtualButton(j, 1, 1); CHECK(seen() == 0, "the guess is gone");
            SDL_JoystickSetVirtualButton(j, 1, 0); SDL_JoystickSetVirtualAxis(j, 1, 32767); CHECK(seen() == GB_KEY_UP, "up as set up");
        }
        CHECK(SDL_GameControllerAddMappingsFromFile(pads) >= 0 && (f = fopen(pads, "r")), "the layout is kept");
        if (f) fclose(f);
        SDL_JoystickDetachVirtual(dev);
        events();
    }
#endif
    gb_sys_free(&sys);
    gb_rewind_free(&history);
    SDL_Quit();
    remove(path); remove(save); remove(pads); remove(state);
    printf("%d/%d checks of ./gb passed\n", checks - failures, checks);
    return failures != 0;
}
