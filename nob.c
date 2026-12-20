/* nob.c - build script for s8 (https://github.com/tsoding/nob.h).
 *
 * Bootstrap once:   cc -o nob nob.c
 * Then:             ./nob                  build libs8.a, song, play, editor, gbs,
 *                                          and gb if SDL2 is installed
 *                   ./nob test             build and run all tests
 *                   ./nob golden           re-record the demo render hashes
 *                   ./nob install [--prefix /usr/local] [--destdir DIR]
 *                   ./nob uninstall [--prefix ...] [--destdir ...]
 *                   ./nob clean
 *                   ./nob fetch-roms       download test ROMs (needs curl)
 *                   ./nob romtest          run the ROMs in tests/roms on the CPU
 *                   ./nob dist [NAME]      release folder dist/NAME: programs, docs
 *                   ./nob web              browser player: web/s8.wasm (clang, wasm32)
 *                   ./nob fuzz [SCALE]     malformed input to every parser, under
 *                                          AddressSanitizer + UBSan
 *                   ./nob fetch-sdl2       Windows: download SDL2, which ./gb needs
 * nob rebuilds itself when nob.c changes. CC and CXX are honoured.
 *
 * With Visual Studio, in its "x64 Native Tools Command Prompt":
 *                   cl nob.c
 *                   nob
 * The same with clang (clang -o nob.exe nob.c). A nob built by cl or clang uses
 * that compiler; "set CC=clang" or "set CC=cl" changes it. Run "nob clean"
 * after changing. Every command but fuzz works.
 */
#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "third_party/nob.h"


/* The sound library: no dependencies, not even libm. */
static const char *LIB_SRC[] = { "gbapu.c", "gbtrack.c", "gbtsong.c", "gbtsong2.c", "gbtarr.c", "midi.c", "gbcpu.c", "gbsys.c", "gbvideo.c", "gbstate.c", "gbrip.c", "m3u.c", "speech.c",
                                 "inflate.c", "vgm.c", "gbtexport.c", "gbtsynth.c" };
static const char *LIB_HDR[] = { "gbapu.h", "gbtrack.h", "midi.h", "gbcpu.h", "gbsys.h", "gbstate.h", "gbrip.h", "m3u.h", "inflate.h", "vgm.h", "speech.h" };
/* Every object is rebuilt when any of these change (simple and safe). */
static const char *ALL_HDR[] = { "gbvideo.h", "gbapu.h", "gbtrack.h", "midi.h", "gbcpu.h", "gbsys.h", "gbstate.h", "gbrip.h", "m3u.h", "inflate.h", "vgm.h", "speech.h",
                                 "demo.h", "s8audio.h", "editor.h", "term.h", "msvc.h", "gbtsong.h" };
/* the terminal layer (terminal programs with sound) and the editors' other files */
static const char *TERM_SRC[] = { "term.c" };
static const char *EDITOR_SRC[] = { "edit.c", "draw.c" };
static const char *STUDIO_SRC[] = { "studio_ui.c", "studio_os.c", "font.h", "studio.h" };

#if defined(_MSC_VER) && !defined(__clang__)
#define DEFAULT_CC  "cl"
#define DEFAULT_CXX "cl"
#elif defined(_WIN32) && defined(__clang__)
#define DEFAULT_CC  "clang"
#define DEFAULT_CXX "clang++"
#else
#define DEFAULT_CC  "cc"
#define DEFAULT_CXX "c++"
#endif
static const char *cc(void)  { const char *c = getenv("CC");  return c && *c ? c : DEFAULT_CC; }
static const char *cxx(void) {                        /* alone, CC decides for C++ too */
    const char *c = getenv("CXX"), *name = getenv("CC");
    if (c && *c) return c;
    return !name || !*name ? DEFAULT_CXX : !strcmp(name, "clang") ? "clang++" : !strcmp(name, "gcc") ? "g++" : !strcmp(name, "cl") ? "cl" : DEFAULT_CXX;
}

/* Microsoft's compiler: its own options, .obj files and s8.lib */
static bool msvc(void) {
    const char *c = cc(), *name = c;
    for (; *c; c++) if (*c == '/' || *c == '\\') name = c + 1;
    return !strcmp(name, "cl") || !strcmp(name, "cl.exe");
}
/* Clang with Visual Studio's headers and libraries (MSYS2's uses MinGW's; its
   nob isn't built with _MSC_VER) */
static bool clang_vs(void) {
#ifdef _MSC_VER
    return !msvc() && strstr(cc(), "clang") != NULL;
#else
    return false;
#endif
}
static const char *ar(void)  { const char *c = getenv("AR");  return c && *c ? c : clang_vs() ? "llvm-ar" : "ar"; }
#define LIB (msvc() ? "s8.lib" : "libs8.a")
#define MSVC_OBJ "msvc_obj"                           /* programs' own .obj files */

/* building for Windows: natively, or cross-compiling with a MinGW CC
   (CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar ./nob) */
static bool windows(void) {
#ifdef _WIN32
    return true;
#else
    return strstr(cc(), "mingw") != NULL;
#endif
}
static const char *exe(const char *name) { return windows() ? temp_sprintf("%s.exe", name) : name; }

/* run a program we built; S8_RUNNER (e.g. "wine") runs cross-compiled ones */
static void run_prog(Cmd *cmd, const char *path) {
    const char *r = getenv("S8_RUNNER");
    if (r && *r) cmd_append(cmd, r);
    cmd_append(cmd, exe(path));
}

static const char *obj_of(const char *src) {
    size_t n = strlen(src);
    return temp_sprintf("%.*s%s", (int)(n - 2), src, msvc() ? ".obj" : ".o");
}

/* the compiler and our options; atomics: the file uses C11's */
static void append_cc(Cmd *cmd, bool atomics) {
    cmd_append(cmd, cc());
    if (msvc()) {
        cmd_append(cmd, "/nologo", "/std:c11", "/O2", "/W3", "/utf-8", "/fp:precise",
                   "/D_CRT_SECURE_NO_WARNINGS", "/D_CRT_NONSTDC_NO_WARNINGS");
        if (atomics) cmd_append(cmd, "/experimental:c11atomics");
    } else cmd_append(cmd, atomics ? "-std=c11" : "-std=c99", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-ffp-contract=off");
    if (clang_vs()) cmd_append(cmd, "-D_CRT_SECURE_NO_WARNINGS", "-D_CRT_NONSTDC_NO_WARNINGS");
}
/* the program to make; with cl, its .obj files go into MSVC_OBJ */
static void append_out(Cmd *cmd, const char *out) {
    if (msvc()) {
        if (file_exists(MSVC_OBJ) != 1) mkdir_if_not_exists(MSVC_OBJ);
        cmd_append(cmd, temp_sprintf("/Fe:%s", out), "/Fo:" MSVC_OBJ "\\");
    } else cmd_append(cmd, "-o", out);
}

/* does `out` need rebuilding from `src` (+ all headers, + extra deps)? */
static int stale(const char *out, const char *src, const char **extra, size_t n_extra) {
    const char *deps[32];
    size_t n = 0;
    if (src) deps[n++] = src;
    for (size_t i = 0; i < ARRAY_LEN(ALL_HDR); i++) deps[n++] = ALL_HDR[i];
    for (size_t i = 0; i < n_extra && n < ARRAY_LEN(deps); i++) deps[n++] = extra[i];
    return needs_rebuild(out, deps, n);
}

/* compile src -> obj, in parallel into `procs` */
static bool compile(Cmd *cmd, Procs *procs, const char *src, bool atomics, bool strict) {
    const char *obj = obj_of(src);
    int r;
    if (!strict) {                                  /* third-party: own file only */
        const char *deps[] = { src };
        r = needs_rebuild(obj, deps, ARRAY_LEN(deps));
    } else r = stale(obj, src, NULL, 0);
    if (r < 0) return false;
    if (r == 0) return true;
    if (strict || msvc() || clang_vs()) append_cc(cmd, atomics);
    else cmd_append(cmd, cc(), "-O2");
    if (msvc()) cmd_append(cmd, "/c", temp_sprintf("/Fo:%s", obj), src);
    else cmd_append(cmd, "-c", "-o", obj, src);
    return cmd_run(cmd, .async = procs);
}

static bool build_lib(Cmd *cmd) {
    Procs procs = {0};
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++)
        if (!compile(cmd, &procs, LIB_SRC[i], false, true)) return false;
    if (!compile(cmd, &procs, "demo.c", false, true)) return false;
    if (!procs_wait_and_reset(&procs)) return false;

    const char *objs[ARRAY_LEN(LIB_SRC)];
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++) objs[i] = obj_of(LIB_SRC[i]);
    int r = needs_rebuild(LIB, objs, ARRAY_LEN(objs));
    if (r < 0) return false;
    if (r == 0) return true;
    if (file_exists(LIB) == 1) delete_file(LIB);    /* ar would keep stale members */
    if (msvc()) cmd_append(cmd, "lib", "/nologo", temp_sprintf("/OUT:%s", LIB));
    else cmd_append(cmd, ar(), "rcs", LIB);
    for (size_t i = 0; i < ARRAY_LEN(objs); i++) cmd_append(cmd, objs[i]);
    return cmd_run(cmd);
}

/* SDL2's own packages for Windows, for cl and for MinGW */
#define SDL2_URL "https://github.com/libsdl-org/SDL/releases/download/release-2.32.4/SDL2-devel-2.32.4-"
#define SDL2_DIR "third_party/SDL2-2.32.4"
static bool sdl2_vc(void) { return msvc() || clang_vs(); }
static const char *sdl2_dir(const char *what) {       /* what: bin (the DLL), lib or include */
    if (!sdl2_vc()) return temp_sprintf(SDL2_DIR "/x86_64-w64-mingw32/%s", what);
    return strcmp(what, "include") ? SDL2_DIR "/lib/x64" : SDL2_DIR "/include";
}
static bool fetch_sdl2(Cmd *cmd) {
    const char *dll = temp_sprintf("%s/SDL2.dll", sdl2_dir("bin")), *file = sdl2_vc() ? "sdl2.zip" : "sdl2.tar.gz";
    if (!windows()) { nob_log(ERROR, "this is for Windows; elsewhere install SDL2 with the package manager"); return false; }
    if (file_exists(dll) != 1) {
        cmd_append(cmd, "curl", "-fsSL", "-o", file, sdl2_vc() ? SDL2_URL "VC.zip" : SDL2_URL "mingw.tar.gz");
        if (!cmd_run(cmd)) return false;
        cmd_append(cmd, "tar", "-xf", file, "-C", "third_party");      /* Windows' own tar reads .zip too */
        if (!cmd_run(cmd)) return false;
        delete_file(file);
    }
    return copy_file(dll, "SDL2.dll") && copy_file(dll, "tests/SDL2.dll");
}

/* SDL2's compiler options: $S8_SDL2 ("-I... -L... -lSDL2"), what fetch-sdl2
   downloaded, pkg-config or sdl2-config. NULL: not there, and ./gb isn't built. */
static const char *sdl2(Cmd *cmd) {
    static const char *const ask[][4] = { { "pkg-config", "--cflags", "--libs", "sdl2" }, { "sdl2-config", "--cflags", "--libs", NULL } };
    static bool asked;
    static const char *cached;
    if (asked) return cached;
    asked = true;
    const char *env = getenv("S8_SDL2"), *out = "sdl2.tmp", *found = NULL;
    if (env && *env) return cached = env;
    if (windows() && file_exists(temp_sprintf("%s/SDL2.dll", sdl2_dir("bin"))) == 1)
        return cached = strdup(temp_sprintf("-I%s%s -L%s -lSDL2", sdl2_dir("include"), sdl2_vc() ? "" : "/SDL2", sdl2_dir("lib")));
    if (sdl2_vc()) return NULL;
#ifndef _WIN32
    if (windows()) return NULL;                     /* those would answer for this system */
#endif
    Log_Level level = minimal_log_level;
    for (size_t i = 0; i < ARRAY_LEN(ask) && !found; i++) {
        String_Builder sb = {0};
        for (size_t k = 0; k < 4 && ask[i][k]; k++) cmd_append(cmd, ask[i][k]);
        minimal_log_level = NO_LOGS;
        if (cmd_run(cmd, .stdout_path = out, .stderr_path = "sdl2err.tmp") && read_entire_file(out, &sb)) {
            sb_append_null(&sb);
            found = strdup(sb.items);
        }
        cmd->count = 0;
        sb_free(sb);
    }
    if (file_exists(out) == 1) delete_file(out);
    if (file_exists("sdl2err.tmp") == 1) delete_file("sdl2err.tmp");
    minimal_log_level = level;
    return cached = found;
}

/* append the options that gb.c needs; not e.g. -Dmain=SDL_main or -mwindows */
static void append_sdl2(Cmd *cmd, const char *flags, bool libs) {
    char *copy = temp_strdup(flags);
    for (char *w = strtok(copy, " \t\r\n"); w; w = strtok(NULL, " \t\r\n")) {
        bool lib = !strncmp(w, "-L", 2) || !strcmp(w, "-lSDL2") || !strncmp(w, "-Wl,-rpath", 10);
        if (!(lib ? libs : !libs && !strncmp(w, "-I", 2))) continue;
        if (!msvc() || w[1] == 'I') cmd_append(cmd, w);
        else if (w[1] == 'L') cmd_append(cmd, temp_sprintf("/LIBPATH:%s", w + 2));
        else if (w[1] == 'l') cmd_append(cmd, "SDL2.lib");
    }
}

/* link a program: main source + extra sources + libs8.a. Programs that
   play sound use SDL2's audio (P_AUDIO, P_GBS, P_STUDIO); without SDL2
   they are not built. */
enum { P_PLAIN = 0, P_AUDIO = 1, P_CXX = 2, P_GBS = 4, P_EDITOR = 8, P_STUDIO = 16 };
static bool link_prog(Cmd *cmd, const char *out, const char *src, int kind) {
    bool sdl = kind & (P_AUDIO | P_GBS | P_STUDIO), tracker = kind & (P_AUDIO | P_STUDIO), term = kind & (P_AUDIO | P_GBS);
    bool cplusplus = kind & P_CXX, demo = !cplusplus && !(kind & P_GBS);
    const char *flags = sdl ? sdl2(cmd) : NULL;
    if (sdl && !flags) {
        nob_log(WARNING, "SDL2 not found: ./%s is not built (%s)", out,
                windows() ? "nob fetch-sdl2 gets it" : "Debian, Ubuntu: apt install libsdl2-dev");
        return true;
    }
    const char *extra[12];
    size_t n_extra = 0;
    extra[n_extra++] = LIB;
    if (demo) extra[n_extra++] = obj_of("demo.c");
    if (tracker) extra[n_extra++] = "s8audio.c";
    if (term) extra[n_extra++] = TERM_SRC[0];
    if (kind & P_EDITOR)
        for (size_t i = 0; i < ARRAY_LEN(EDITOR_SRC); i++) extra[n_extra++] = EDITOR_SRC[i];
    if (kind & P_STUDIO)
        for (size_t i = 0; i < ARRAY_LEN(STUDIO_SRC); i++) extra[n_extra++] = STUDIO_SRC[i];
    out = exe(out);
    int r = stale(out, src, extra, n_extra);
    if (r < 0) return false;
    if (r == 0) return true;
    if (cplusplus && msvc()) cmd_append(cmd, cxx(), "/nologo", "/EHsc", "/W3", "/utf-8");
    else if (cplusplus) cmd_append(cmd, cxx(), clang_vs() ? "-std=c++14" : "-std=c++11", "-Wall", "-Wextra");
    else append_cc(cmd, sdl);                       /* the audio code uses C11 atomics */
    if (sdl) append_sdl2(cmd, flags, false);
    append_out(cmd, out);
    cmd_append(cmd, src);
    if (term) cmd_append(cmd, TERM_SRC[0]);
    if (kind & P_EDITOR)
        for (size_t i = 0; i < ARRAY_LEN(EDITOR_SRC); i++) cmd_append(cmd, EDITOR_SRC[i]);
    if (kind & P_STUDIO) cmd_append(cmd, STUDIO_SRC[0], STUDIO_SRC[1]);
    if (tracker) cmd_append(cmd, "s8audio.c");
    if (demo) cmd_append(cmd, obj_of("demo.c"));
    cmd_append(cmd, LIB);
    bool window = (kind & P_STUDIO) && windows();   /* a window, no console */
    if (msvc()) {
        cmd_append(cmd, "/link");
        if (window) cmd_append(cmd, "/SUBSYSTEM:WINDOWS", "/ENTRY:mainCRTStartup");
    } else if (window && clang_vs()) cmd_append(cmd, "-Wl,/SUBSYSTEM:WINDOWS", "-Wl,/ENTRY:mainCRTStartup");
    else if (window) cmd_append(cmd, "-mwindows");
    if (sdl) append_sdl2(cmd, flags, true);
    if (tracker && windows()) cmd_append(cmd, msvc() ? "winmm.lib" : "-lwinmm");          /* MIDI input */
    if ((kind & P_STUDIO) && windows()) cmd_append(cmd, msvc() ? "comdlg32.lib" : "-lcomdlg32");   /* file dialogs */
    if (tracker && !windows()) cmd_append(cmd, "-lpthread");                              /* its thread */
    if ((kind & P_GBS) && !windows()) cmd_append(cmd, "-lm");                             /* its tone filters */
#ifdef __APPLE__
    if (tracker) cmd_append(cmd, "-framework", "CoreMIDI", "-framework", "CoreFoundation");
#endif
    return cmd_run(cmd);
}

/* the game player, if SDL2 is there; gb_test includes gb.c */
static bool build_gb(Cmd *cmd, const char *out, const char *src, bool *built) {
    const char *flags = sdl2(cmd), *extra[] = { LIB, "gb.c", "palettes.h" };
    *built = flags != NULL;
    if (!flags) {
        nob_log(WARNING, "SDL2 not found: ./gb is not built (%s)",
                windows() ? "nob fetch-sdl2 gets it" : "Debian, Ubuntu: apt install libsdl2-dev");
        return true;
    }
    out = exe(out);
    int r = stale(out, src, extra, ARRAY_LEN(extra));
    if (r <= 0) return r == 0;
    append_cc(cmd, false);
    append_sdl2(cmd, flags, false);
    append_out(cmd, out);
    cmd_append(cmd, src, LIB);
    bool no_console = windows() && !strcmp(src, "gb.c");
    if (msvc()) {
        cmd_append(cmd, "/link");
        if (no_console) cmd_append(cmd, "/SUBSYSTEM:WINDOWS", "/ENTRY:mainCRTStartup");
    } else if (no_console && clang_vs()) cmd_append(cmd, "-Wl,/SUBSYSTEM:WINDOWS", "-Wl,/ENTRY:mainCRTStartup");
    else if (no_console) cmd_append(cmd, "-mwindows");
    append_sdl2(cmd, flags, true);
    return cmd_run(cmd);
}

static bool build_all(Cmd *cmd) {
    bool gb;
    return build_lib(cmd)
        && link_prog(cmd, "song", "song.c", P_PLAIN)              /* no -lm: libm-free */
        && link_prog(cmd, "play", "play.c", P_AUDIO)
        && link_prog(cmd, "editor", "editor.c", P_AUDIO | P_EDITOR)
        && link_prog(cmd, "gbs", "gbs.c", P_GBS)
        && link_prog(cmd, "studio", "studio.c", P_STUDIO)
        && build_gb(cmd, "gb", "gb.c", &gb);
}

static bool have_gb;                                /* SDL2 is there */
static bool build_tests(Cmd *cmd) {
    return build_lib(cmd)
        && build_gb(cmd, "tests/gb_test", "tests/gb_test.c", &have_gb)
        && link_prog(cmd, "tests/run_tests", "tests/test.c", P_PLAIN)         /* no -lm */
        && link_prog(cmd, "tests/run_accuracy", "tests/accuracy.c", P_PLAIN)
        && link_prog(cmd, "tests/romtest", "tests/romtest.c", P_PLAIN)
        && link_prog(cmd, "tests/cxx_check", "tests/cxx_check.cpp", P_CXX);
}

static bool run_tests(Cmd *cmd) {
    if (!build_tests(cmd)) return false;
    run_prog(cmd, "./tests/run_tests");    if (!cmd_run(cmd)) return false;
    run_prog(cmd, "./tests/run_accuracy"); if (!cmd_run(cmd)) return false;
    run_prog(cmd, "./tests/cxx_check");    if (!cmd_run(cmd)) return false;
    if (!have_gb) return true;
    run_prog(cmd, "./tests/gb_test");      if (!cmd_run(cmd)) return false;
    /* the studio's editing (choosing, moving, pasting notes, kits), without a window */
    if (!link_prog(cmd, "studio", "studio.c", P_STUDIO)) return false;
    run_prog(cmd, "./studio");
    cmd_append(cmd, "examples/first_song.s8", "--selftest", "tests/studio_selftest.s8");
    return cmd_run(cmd);
}

/* ---------------- install ---------------- */
static bool mkdir_p(const char *path) {
    String_Builder sb = {0};
    for (const char *p = path; ; p++) {
        if ((*p == '/' || !*p) && sb.count > 0) {
            sb_append_null(&sb);
            if (!mkdir_if_not_exists(sb.items)) { sb_free(sb); return false; }
            sb.count--;
        }
        if (!*p) break;
        da_append(&sb, *p);
    }
    sb_free(sb);
    return true;
}

/* S8_VERSION from gbtrack.h, so the version lives in one place */
static const char *lib_version(void) {
    String_Builder sb = {0};
    if (!read_entire_file("gbtrack.h", &sb)) return NULL;
    sb_append_null(&sb);
    const char *key = "#define S8_VERSION \"";
    char *p = strstr(sb.items, key);
    if (!p) { sb_free(sb); return NULL; }
    p += strlen(key);
    char *e = strchr(p, '"');
    const char *v = e ? temp_sprintf("%.*s", (int)(e - p), p) : NULL;
    sb_free(sb);
    return v;
}

static bool install(Cmd *cmd, const char *prefix, const char *destdir, bool remove) {
    const char *inc = temp_sprintf("%s%s/include/s8", destdir, prefix);
    const char *lib = temp_sprintf("%s%s/lib", destdir, prefix);
    const char *pc  = temp_sprintf("%s%s/lib/pkgconfig", destdir, prefix);
    if (remove) {
        for (size_t i = 0; i < ARRAY_LEN(LIB_HDR); i++) delete_file(temp_sprintf("%s/%s", inc, LIB_HDR[i]));
        delete_file(temp_sprintf("%s/%s", lib, LIB));
        delete_file(temp_sprintf("%s/s8.pc", pc));
        nob_log(INFO, "removed s8 from %s%s", destdir, prefix);
        return true;
    }
    if (!build_lib(cmd)) return false;
    const char *version = lib_version();
    if (!version) { nob_log(ERROR, "S8_VERSION not found in gbtrack.h"); return false; }
    if (!mkdir_p(inc) || !mkdir_p(pc)) return false;
    for (size_t i = 0; i < ARRAY_LEN(LIB_HDR); i++)
        if (!copy_file(LIB_HDR[i], temp_sprintf("%s/%s", inc, LIB_HDR[i]))) return false;
    if (!copy_file(LIB, temp_sprintf("%s/%s", lib, LIB))) return false;

    String_Builder sb = {0};
    sb_appendf(&sb, "prefix=%s\nincludedir=${prefix}/include\nlibdir=${prefix}/lib\n\n"
                    "Name: s8\nDescription: Game Boy sound chip emulator and LSDJ-style tracker engine\n"
                    "Version: %s\nCflags: -I${includedir}\nLibs: -L${libdir} -ls8\n", prefix, version);
    bool ok = write_entire_file(temp_sprintf("%s/s8.pc", pc), sb.items, sb.count);
    sb_free(sb);
    if (ok) nob_log(INFO, "installed s8 %s into %s%s", version, destdir, prefix);
    return ok;
}

/* ---------------- test ROMs ---------------- */
#define ROM_BASE "https://raw.githubusercontent.com/retrio/gb-test-roms/master/"
static const char *ROMS[][3] = {   /* local name, path in blargg's gb-test-roms or URL, hash of the screen */
    { "ppu-dmg-acid2.gb", "https://github.com/mattcurrie/dmg-acid2/releases/download/v1.0/dmg-acid2.gb", "9BDD26B3" },
    { "ppu-cgb-acid2.gbc", "https://github.com/mattcurrie/cgb-acid2/releases/download/v1.1/cgb-acid2.gbc", "056E37EF" },
    { "cpu-01-special.gb", "cpu_instrs/individual/01-special.gb" },
    { "cpu-02-interrupts.gb", "cpu_instrs/individual/02-interrupts.gb" },
    { "cpu-03-op sp,hl.gb", "cpu_instrs/individual/03-op%20sp,hl.gb" },
    { "cpu-04-op r,imm.gb", "cpu_instrs/individual/04-op%20r,imm.gb" },
    { "cpu-05-op rp.gb", "cpu_instrs/individual/05-op%20rp.gb" },
    { "cpu-06-ld r,r.gb", "cpu_instrs/individual/06-ld%20r,r.gb" },
    { "cpu-07-jr,jp,call,ret,rst.gb", "cpu_instrs/individual/07-jr,jp,call,ret,rst.gb" },
    { "cpu-08-misc instrs.gb", "cpu_instrs/individual/08-misc%20instrs.gb" },
    { "cpu-09-op r,r.gb", "cpu_instrs/individual/09-op%20r,r.gb" },
    { "cpu-10-bit ops.gb", "cpu_instrs/individual/10-bit%20ops.gb" },
    { "cpu-11-op a,(hl).gb", "cpu_instrs/individual/11-op%20a,(hl).gb" },
    { "cpu-instr_timing.gb", "instr_timing/instr_timing.gb" },
    { "cpu-01-read_timing.gb", "mem_timing/individual/01-read_timing.gb" },
    { "cpu-02-write_timing.gb", "mem_timing/individual/02-write_timing.gb" },
    { "cpu-03-modify_timing.gb", "mem_timing/individual/03-modify_timing.gb" },
    { "cpu-halt_bug.gb", "halt_bug.gb" },
    { "snd-01-registers.gb", "dmg_sound/rom_singles/01-registers.gb" },
    { "snd-02-len ctr.gb", "dmg_sound/rom_singles/02-len%20ctr.gb" },
    { "snd-03-trigger.gb", "dmg_sound/rom_singles/03-trigger.gb" },
    { "snd-04-sweep.gb", "dmg_sound/rom_singles/04-sweep.gb" },
    { "snd-05-sweep details.gb", "dmg_sound/rom_singles/05-sweep%20details.gb" },
    { "snd-06-overflow on trigger.gb", "dmg_sound/rom_singles/06-overflow%20on%20trigger.gb" },
    { "snd-07-len sweep period sync.gb", "dmg_sound/rom_singles/07-len%20sweep%20period%20sync.gb" },
    { "snd-08-len ctr during power.gb", "dmg_sound/rom_singles/08-len%20ctr%20during%20power.gb" },
    { "snd-09-wave read while on.gb", "dmg_sound/rom_singles/09-wave%20read%20while%20on.gb" },
    { "snd-10-wave trigger while on.gb", "dmg_sound/rom_singles/10-wave%20trigger%20while%20on.gb" },
    { "snd-11-regs after power.gb", "dmg_sound/rom_singles/11-regs%20after%20power.gb" },
    { "snd-12-wave write while on.gb", "dmg_sound/rom_singles/12-wave%20write%20while%20on.gb" },
};

static bool fetch_roms(Cmd *cmd) {
    if (!mkdir_p("tests/roms")) return false;
    for (size_t i = 0; i < ARRAY_LEN(ROMS); i++) {
        const char *out = temp_sprintf("tests/roms/%s", ROMS[i][0]);
        if (file_exists(out) == 1) continue;
        cmd_append(cmd, "curl", "-fsSL", "-o", out, strncmp(ROMS[i][1], "https:", 6) ? temp_sprintf(ROM_BASE "%s", ROMS[i][1]) : ROMS[i][1]);
        if (!cmd_run(cmd)) return false;
    }
    nob_log(INFO, "%zu test ROMs in tests/roms", ARRAY_LEN(ROMS));
    return true;
}

static bool rom_tests(Cmd *cmd) {
    if (!build_tests(cmd)) return false;
    int passed = 0, ran = 0;
    for (size_t i = 0; i < ARRAY_LEN(ROMS); i++) {
        const char *rom = temp_sprintf("tests/roms/%s", ROMS[i][0]);
        if (file_exists(rom) != 1) continue;
        ran++;
        run_prog(cmd, "./tests/romtest");
        if (ROMS[i][2]) cmd_append(cmd, rom, "--screen", ROMS[i][2]);
        else cmd_append(cmd, rom, "60");
        if (cmd_run(cmd)) passed++;
    }
    if (!ran) { nob_log(ERROR, "no ROMs in tests/roms: run ./nob fetch-roms first"); return false; }
    nob_log(INFO, "%d/%d test ROMs passed", passed, ran);
    return passed == ran;
}

/* every parser under the sanitizers, built straight from the sources */
static bool fuzz(Cmd *cmd, const char *scale) {
    if (msvc()) { nob_log(ERROR, "fuzz needs GCC or Clang"); return false; }
    cmd_append(cmd, cc(), "-std=c99", "-O1", "-g", "-fno-omit-frame-pointer",
               "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
               "-o", "tests/fuzz", "tests/fuzz.c", "demo.c");
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++) cmd_append(cmd, LIB_SRC[i]);
    if (!cmd_run(cmd)) return false;
    cmd_append(cmd, "./tests/fuzz", scale);
    return cmd_run(cmd);
}

/* the browser player: web/s8.wasm, built with plain clang for wasm32 (no
   Emscripten, no WASI: web/libc.c is the C library), and the example song */
static bool web(Cmd *cmd) {
    const char *clang = getenv("CLANG");
    cmd_append(cmd, clang && *clang ? clang : "clang", "--target=wasm32", "-std=c99", "-O2",
               "-Wall", "-Wextra", "-ffp-contract=off", "-ffreestanding", "-nostdlib", "-nostdlibinc",
               "-Iweb/libc", "-Wl,--no-entry", "-Wl,--strip-all", "-Wl,-z,stack-size=1048576", "-o", "web/s8.wasm",
               "web/s8web.c", "web/libc.c", "gbapu.c", "gbtrack.c", "gbtsong.c", "gbtsong2.c", "gbtarr.c", "speech.c", "gbcpu.c", "gbsys.c", "gbvideo.c", "gbstate.c", "gbrip.c",
               "vgm.c", "inflate.c", "gbtsynth.c");
    if (!cmd_run(cmd)) return false;
    return copy_file("examples/first_song.s8", "web/first_song.s8");
}

/* a release folder: dist/NAME with the programs, docs and examples */
static bool dist(Cmd *cmd, const char *name) {
    if (!build_all(cmd)) return false;
    const char *dir = temp_sprintf("dist/%s", name);
    if (!mkdir_if_not_exists("dist") || !mkdir_if_not_exists(dir) ||
        !mkdir_if_not_exists(temp_sprintf("%s/docs", dir)) ||
        !mkdir_if_not_exists(temp_sprintf("%s/examples", dir))) return false;
    static const char *progs[] = { "song", "studio", "play", "editor", "gbs", "gb" };
    for (size_t i = 0; i < ARRAY_LEN(progs); i++)
        if (i < 1 || file_exists(exe(progs[i])) == 1)           /* the rest need SDL2 */
        if (!copy_file(exe(progs[i]), temp_sprintf("%s/%s", dir, exe(progs[i])))) return false;
    if (windows() && file_exists("SDL2.dll") == 1 && !copy_file("SDL2.dll", temp_sprintf("%s/SDL2.dll", dir))) return false;
    return copy_file("README.md", temp_sprintf("%s/README.md", dir))
        && copy_file("LICENSE", temp_sprintf("%s/LICENSE", dir))
        && copy_file("docs/TUTORIAL.md", temp_sprintf("%s/docs/TUTORIAL.md", dir))
        && copy_file("examples/first_song.s8", temp_sprintf("%s/examples/first_song.s8", dir));
}

static void clean(void) {
    static const char *files[] = {
        "song", "play", "editor", "gbs", "song.wav", "libs8.a", "s8.lib", "nob.obj",
        "demo.o", "s8audio.o", "miniaudio_impl.o", "demo.obj", "s8audio.obj", "miniaudio_impl.obj", "studio",
        "tests/run_tests", "tests/run_accuracy", "tests/romtest", "tests/cxx_check", "tests/fuzz", "gb", "tests/gb_test" };
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        if (file_exists(files[i]) == 1) delete_file(files[i]);
        const char *e = temp_sprintf("%s.exe", files[i]);
        if (file_exists(e) == 1) delete_file(e);
    }
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++) {
        const char *o = temp_sprintf("%.*so", (int)strlen(LIB_SRC[i]) - 1, LIB_SRC[i]);
        if (file_exists(o) == 1) delete_file(o);
        o = temp_sprintf("%sbj", o);
        if (file_exists(o) == 1) delete_file(o);
    }
    File_Paths objs = {0};
    if (file_exists(MSVC_OBJ) == 1 && read_entire_dir(MSVC_OBJ, &objs)) {
        for (size_t i = 0; i < objs.count; i++)
            if (objs.items[i][0] != '.') delete_file(temp_sprintf(MSVC_OBJ "/%s", objs.items[i]));
        delete_file(MSVC_OBJ);
    }
}

static int usage(const char *prog) {
    fprintf(stderr, "usage: %s [build | test | golden | install | uninstall | clean | fetch-roms | romtest | fuzz [N] | dist [NAME] | web | fetch-sdl2]\n"
                    "       install/uninstall options: --prefix DIR (default /usr/local), --destdir DIR\n", prog);
    return 2;
}

int main(int argc, char **argv) {
    NOB_GO_REBUILD_URSELF_PLUS(argc, argv, "third_party/nob.h");
    const char *prog = shift(argv, argc);
    const char *what = argc > 0 ? shift(argv, argc) : "build";
    const char *prefix = "/usr/local", *destdir = "", *argc_rest = NULL;
    if (!strcmp(what, "fuzz") && argc > 0) argc_rest = shift(argv, argc);    /* ./nob fuzz SCALE */
    if (!strcmp(what, "dist") && argc > 0) argc_rest = shift(argv, argc);    /* ./nob dist NAME */
    while (argc > 0) {
        const char *opt = shift(argv, argc);
        if (!strcmp(opt, "--prefix") && argc > 0) prefix = shift(argv, argc);
        else if (!strcmp(opt, "--destdir") && argc > 0) destdir = shift(argv, argc);
        else return usage(prog);
    }

    Cmd cmd = {0};
    bool ok;
    if (!strcmp(what, "build")) ok = build_all(&cmd);
    else if (!strcmp(what, "test")) ok = run_tests(&cmd);
    else if (!strcmp(what, "golden")) {
        ok = build_tests(&cmd);
        if (ok) { run_prog(&cmd, "./tests/run_tests"); cmd_append(&cmd, "--write-golden"); ok = cmd_run(&cmd); }
    }
    else if (!strcmp(what, "install")) ok = install(&cmd, prefix, destdir, false);
    else if (!strcmp(what, "uninstall")) ok = install(&cmd, prefix, destdir, true);
    else if (!strcmp(what, "clean")) { clean(); ok = true; }
    else if (!strcmp(what, "fetch-roms")) ok = fetch_roms(&cmd);
    else if (!strcmp(what, "romtest")) ok = rom_tests(&cmd);
    else if (!strcmp(what, "fuzz")) ok = fuzz(&cmd, argc_rest ? argc_rest : "1");
    else if (!strcmp(what, "dist")) ok = dist(&cmd, argc_rest ? argc_rest : "s8");
    else if (!strcmp(what, "fetch-sdl2")) ok = fetch_sdl2(&cmd);
    else if (!strcmp(what, "web")) ok = web(&cmd);
    else return usage(prog);
    return ok ? 0 : 1;
}
