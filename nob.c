/* nob.c - build script for s8 (https://github.com/tsoding/nob.h).
 *
 * Bootstrap once:   cc -o nob nob.c
 * Then:             ./nob                  build libs8.a, song, play, editor
 *                   ./nob test             build and run all tests
 *                   ./nob golden           re-record the demo render hashes
 *                   ./nob install [--prefix /usr/local] [--destdir DIR]
 *                   ./nob uninstall [--prefix ...] [--destdir ...]
 *                   ./nob clean
 * nob rebuilds itself when nob.c changes. CC and CXX are honoured.
 */
#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "third_party/nob.h"

#define CFLAGS "-std=c99", "-O2", "-Wall", "-Wextra", "-Wpedantic"

/* The sound library: no dependencies, not even libm. */
static const char *LIB_SRC[] = { "gbapu.c", "gbtrack.c", "gbtsong.c", "midi.c" };
static const char *LIB_HDR[] = { "gbapu.h", "gbtrack.h", "midi.h" };
/* Every object is rebuilt when any of these change (simple and safe). */
static const char *ALL_HDR[] = { "gbapu.h", "gbtrack.h", "midi.h", "demo.h", "s8audio.h" };
#define LIB "libs8.a"
/* miniaudio needs these; the library itself does not */
#define AUDIO_LIBS "-lpthread", "-lm", "-ldl"

static const char *cc(void)  { const char *c = getenv("CC");  return c && *c ? c : "cc"; }
static const char *cxx(void) { const char *c = getenv("CXX"); return c && *c ? c : "c++"; }

static const char *obj_of(const char *src) {
    size_t n = strlen(src);
    return temp_sprintf("%.*s.o", (int)(n - 2), src);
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
static bool compile(Cmd *cmd, Procs *procs, const char *src, const char *std, bool strict) {
    const char *obj = obj_of(src);
    int r;
    if (!strict) {                                  /* third-party: own header only */
        const char *deps[] = { src, "third_party/miniaudio.h" };
        r = needs_rebuild(obj, deps, ARRAY_LEN(deps));
    } else if (!strcmp(src, "s8audio.c")) {
        const char *extra[] = { "third_party/miniaudio.h" };
        r = stale(obj, src, extra, 1);
    } else r = stale(obj, src, NULL, 0);
    if (r < 0) return false;
    if (r == 0) return true;
    cmd_append(cmd, cc());
    if (strict) cmd_append(cmd, CFLAGS);
    else cmd_append(cmd, "-O2");
    if (std) cmd_append(cmd, std);                  /* overrides -std=c99 */
    cmd_append(cmd, "-c", "-o", obj, src);
    return cmd_run(cmd, .async = procs);
}

static bool build_lib(Cmd *cmd) {
    Procs procs = {0};
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++)
        if (!compile(cmd, &procs, LIB_SRC[i], NULL, true)) return false;
    if (!compile(cmd, &procs, "demo.c", NULL, true)) return false;
    if (!compile(cmd, &procs, "s8audio.c", "-std=c11", true)) return false;   /* C11 atomics */
    if (!compile(cmd, &procs, "miniaudio_impl.c", NULL, false)) return false; /* third-party */
    if (!procs_wait_and_reset(&procs)) return false;

    const char *objs[ARRAY_LEN(LIB_SRC)];
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++) objs[i] = obj_of(LIB_SRC[i]);
    int r = needs_rebuild(LIB, objs, ARRAY_LEN(objs));
    if (r < 0) return false;
    if (r == 0) return true;
    if (file_exists(LIB) == 1) delete_file(LIB);    /* ar would keep stale members */
    cmd_append(cmd, "ar", "rcs", LIB);
    for (size_t i = 0; i < ARRAY_LEN(objs); i++) cmd_append(cmd, objs[i]);
    return cmd_run(cmd);
}

/* link a program: main source + extra objects + libs8.a [+ audio libs] */
static bool link_prog(Cmd *cmd, const char *out, const char *src, bool audio, bool cplusplus) {
    const char *extra[] = { LIB, "demo.o", "s8audio.o", "miniaudio_impl.o" };
    size_t n_extra = audio ? 4 : cplusplus ? 1 : 2;
    int r = stale(out, src, extra, n_extra);
    if (r < 0) return false;
    if (r == 0) return true;
    if (cplusplus) cmd_append(cmd, cxx(), "-std=c++11", "-Wall", "-Wextra");
    else cmd_append(cmd, cc(), CFLAGS);
    cmd_append(cmd, "-o", out, src);
    if (audio) cmd_append(cmd, "s8audio.o", "miniaudio_impl.o");
    if (!cplusplus) cmd_append(cmd, "demo.o");
    cmd_append(cmd, LIB);
    if (audio) cmd_append(cmd, AUDIO_LIBS);
    return cmd_run(cmd);
}

static bool build_all(Cmd *cmd) {
    return build_lib(cmd)
        && link_prog(cmd, "song", "song.c", false, false)        /* no -lm: libm-free */
        && link_prog(cmd, "play", "play.c", true, false)
        && link_prog(cmd, "editor", "editor.c", true, false);
}

static bool build_tests(Cmd *cmd) {
    return build_lib(cmd)
        && link_prog(cmd, "tests/run_tests", "tests/test.c", false, false)   /* no -lm */
        && link_prog(cmd, "tests/run_accuracy", "tests/accuracy.c", false, false)
        && link_prog(cmd, "tests/cxx_check", "tests/cxx_check.cpp", false, true);
}

static bool run_tests(Cmd *cmd) {
    if (!build_tests(cmd)) return false;
    cmd_append(cmd, "./tests/run_tests");    if (!cmd_run(cmd)) return false;
    cmd_append(cmd, "./tests/run_accuracy"); if (!cmd_run(cmd)) return false;
    cmd_append(cmd, "./tests/cxx_check");    return cmd_run(cmd);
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
        delete_file(temp_sprintf("%s/" LIB, lib));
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
    if (!copy_file(LIB, temp_sprintf("%s/" LIB, lib))) return false;

    String_Builder sb = {0};
    sb_appendf(&sb, "prefix=%s\nincludedir=${prefix}/include\nlibdir=${prefix}/lib\n\n"
                    "Name: s8\nDescription: Game Boy sound chip emulator and LSDJ-style tracker engine\n"
                    "Version: %s\nCflags: -I${includedir}\nLibs: -L${libdir} -ls8\n", prefix, version);
    bool ok = write_entire_file(temp_sprintf("%s/s8.pc", pc), sb.items, sb.count);
    sb_free(sb);
    if (ok) nob_log(INFO, "installed s8 %s into %s%s", version, destdir, prefix);
    return ok;
}

static void clean(void) {
    static const char *files[] = {
        "song", "play", "editor", "song.wav", LIB, "demo.o", "s8audio.o", "miniaudio_impl.o",
        "tests/run_tests", "tests/run_accuracy", "tests/cxx_check" };
    for (size_t i = 0; i < ARRAY_LEN(files); i++) if (file_exists(files[i]) == 1) delete_file(files[i]);
    for (size_t i = 0; i < ARRAY_LEN(LIB_SRC); i++) {
        const char *o = obj_of(LIB_SRC[i]);
        if (file_exists(o) == 1) delete_file(o);
    }
}

static int usage(const char *prog) {
    fprintf(stderr, "usage: %s [build | test | golden | install | uninstall | clean]\n"
                    "       install/uninstall options: --prefix DIR (default /usr/local), --destdir DIR\n", prog);
    return 2;
}

int main(int argc, char **argv) {
    NOB_GO_REBUILD_URSELF_PLUS(argc, argv, "third_party/nob.h");
    const char *prog = shift(argv, argc);
    const char *what = argc > 0 ? shift(argv, argc) : "build";
    const char *prefix = "/usr/local", *destdir = "";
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
        if (ok) { cmd_append(&cmd, "./tests/run_tests", "--write-golden"); ok = cmd_run(&cmd); }
    }
    else if (!strcmp(what, "install")) ok = install(&cmd, prefix, destdir, false);
    else if (!strcmp(what, "uninstall")) ok = install(&cmd, prefix, destdir, true);
    else if (!strcmp(what, "clean")) { clean(); ok = true; }
    else return usage(prog);
    return ok ? 0 : 1;
}
