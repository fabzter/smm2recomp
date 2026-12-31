// Loads the recompiled game code library (runtime/gamelib.h).
#include "gamelib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "game_registry.h"
#include "paths.h"
#if defined(__x86_64__)
#include "platform/x86_cpu.h"
#endif
#include "rt.h"

static const GameLibTables *g_tables[GAME_KIND_COUNT];

#ifdef GAMELIB_STATIC
// iOS: one game's code is linked into the executable (tools/gamelib_entry.c; nothing is loaded at run time)
const GameLibTables *recomp_game_tables(void);

bool gamelib_present_for(GameKind kind, const char *game_dir) {
    (void)game_dir;
    const GameDescriptor *desc = rt_game_desc(kind);
    return desc != NULL && strcmp(desc->gamelib_id, GAMELIB_ID) == 0;
}

bool gamelib_load_for(GameKind kind, const char *game_dir, char *why, size_t why_size) {
    (void)game_dir;
    const GameDescriptor *desc = rt_game_desc(kind);
    if (!desc || strcmp(desc->gamelib_id, GAMELIB_ID) != 0) {
        if (why) snprintf(why, why_size, "%s is not linked into this single-game build", desc ? desc->title : "game");
        return false;
    }
    if (!g_tables[kind]) {
        const GameLibTables *t = recomp_game_tables();
        if (t && t->abi == GAMELIB_ABI && t->id && !strcmp(t->id, desc->gamelib_id)) {
            g_tables[kind] = t;
            LOG("[gamelib] %s linked in (%llu + %llu functions)\n", desc->id,
                (unsigned long long)*t->main_count, (unsigned long long)*t->sdk_count);
        }
    }
    if (!g_tables[kind] && why) snprintf(why, why_size, "the game code linked into this app was built for another version");
    return g_tables[kind] != NULL;
}
#else

static char g_error[GAME_KIND_COUNT][256];

static bool valid_kind(GameKind kind) {
    return kind >= 0 && kind < GAME_KIND_COUNT;
}

// The library's id file (<library>.id, written next to it by the build): its GAMELIB_ID, read without loading it. On
// x86-64 the CPU level it was built for follows ("x86-64-v3", "x86-64-v2", "forced"; gamebuild.c): a v3 build, or one
// from before the level was written (it may be v3), needs a CPU with AVX2 / FMA / BMI2, else it is built again.
static bool id_matches_for(GameKind kind, const char *lib) {
    const GameDescriptor *desc = rt_game_desc(kind);
    if (!desc) return false;
    char path[1100], id[160] = {0};
    snprintf(path, sizeof path, "%s.id", lib);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(id, 1, sizeof id - 1, f);
    fclose(f);
    while (n && (id[n - 1] == '\n' || id[n - 1] == '\r')) id[--n] = 0;
    char *level = strchr(id, ' ');
    if (level) *level++ = 0;
    if (strcmp(id, desc->gamelib_id)) return false;
#if defined(__x86_64__)
    if ((!level || !strcmp(level, "x86-64-v3")) && !x86_cpu_has_v3()) {
        LOG("[gamelib] the game code was built for a CPU with AVX2 (x86-64-v3); this one hasn't: building it again\n");
        return false;
    }
#endif
    return true;
}

static bool exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static const char *lib_env_for(GameKind kind) {
    return kind == GAME_KIND_SM35 ? getenv("LARECOMP_SM35_GAME_LIB") : getenv("LARECOMP_GAME_LIB");
}

// The places to look, in order (gamelib.h). Returns how many were filled.
static int candidates_for(GameKind kind, const char *game_dir, char out[3][1100]) {
    const GameDescriptor *desc = rt_game_desc(kind);
    if (!desc) return 0;
    int n = 0;
    const char *env = lib_env_for(kind);
#ifdef __ANDROID__
    // Android: the library in the APK, by its name (the app's library path finds it; it may stay inside the APK, so
    // there is no file or id file to look at: its own id decides, as with LARECOMP_GAME_LIB)
    (void)game_dir;
    snprintf(out[n++], 1100, "%s", env && *env ? env : desc->gamelib_name);
    return n;
#endif
    if (env && *env) snprintf(out[n++], 1100, "%s", env);
    char exe_side[1024];
    if (rt_resource(desc->gamelib_name, NULL, exe_side, sizeof exe_side) && exists(exe_side))
        snprintf(out[n++], 1100, "%s", exe_side);
    if (game_dir) snprintf(out[n++], 1100, "%s/%s", game_dir, desc->gamelib_name);
    return n;
}

bool gamelib_present_for(GameKind kind, const char *game_dir) {
    if (!valid_kind(kind)) return false;
    if (g_tables[kind]) return true;
#ifdef __ANDROID__
    (void)game_dir;
    return true;  // (packaged with the app)
#endif
    char c[3][1100];
    int n = candidates_for(kind, game_dir, c);
    for (int i = 0; i < n; i++)
        if (exists(c[i]) && id_matches_for(kind, c[i])) return true;
    return false;
}

static const GameLibTables *open_lib_for(GameKind kind, const char *path) {
    const GameDescriptor *desc = rt_game_desc(kind);
    if (!desc) return NULL;
#ifdef _WIN32
    HMODULE h = LoadLibraryA(path);
    if (!h) { snprintf(g_error[kind], sizeof g_error[kind], "can't load %s (error %lu)", path, GetLastError()); return NULL; }
    GameLibEntry entry = (GameLibEntry)(void *)GetProcAddress(h, GAMELIB_ENTRY);
#else
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { snprintf(g_error[kind], sizeof g_error[kind], "%s", dlerror()); return NULL; }
    GameLibEntry entry = (GameLibEntry)dlsym(h, GAMELIB_ENTRY);
#endif
    if (!entry) { snprintf(g_error[kind], sizeof g_error[kind], "%s: not game code", path); return NULL; }
    const GameLibTables *t = entry();
    if (!t || t->abi != GAMELIB_ABI || !t->id || strcmp(t->id, desc->gamelib_id)) {
        snprintf(g_error[kind], sizeof g_error[kind], "%s was built for another version", path);
        return NULL;  // (left loaded: nothing of it runs)
    }
    return t;
}

bool gamelib_load_for(GameKind kind, const char *game_dir, char *why, size_t why_size) {
    if (!valid_kind(kind)) {
        if (why) snprintf(why, why_size, "invalid game kind");
        return false;
    }
    const GameDescriptor *desc = rt_game_desc(kind);
    if (!g_tables[kind]) {
        snprintf(g_error[kind], sizeof g_error[kind],
                 "the game code for %s hasn't been built: put your game files in %s/ (exefs, romfs), and for the first-launch "
                 "build run setup.bat / setup.sh next to the program (tools/venv; zig/ and gamelib-src/ must be there too)",
                 desc->title, desc->extracted_dir);
        char c[3][1100];
        int n = candidates_for(kind, game_dir, c);
        const char *env = lib_env_for(kind);
        for (int i = 0; i < n && !g_tables[kind]; i++) {
#ifdef __ANDROID__
            bool given = true;  // (a name for the dynamic linker, not a path: candidates_for())
            (void)env;
#else
            if (!exists(c[i])) continue;
            bool given = i == 0 && env && *env;  // env override: loaded as given, the library's own id decides
#endif
            if (!given && !id_matches_for(kind, c[i])) {
                snprintf(g_error[kind], sizeof g_error[kind], "%s was built for another version", c[i]);
                continue;
            }
            // Loaded libraries are intentionally never dlclose'd so hot-swaps reuse them cleanly.
            g_tables[kind] = open_lib_for(kind, c[i]);
            if (g_tables[kind])
                LOG("[gamelib] %s: %s (%llu + %llu functions)\n", desc->id, c[i],
                    (unsigned long long)*g_tables[kind]->main_count, (unsigned long long)*g_tables[kind]->sdk_count);
        }
    }
    if (!g_tables[kind] && why) snprintf(why, why_size, "%s", g_error[kind]);
    return g_tables[kind] != NULL;
}

#endif  // GAMELIB_STATIC

bool gamelib_present(const char *game_dir) {
    return gamelib_present_for(rt_active_game()->kind, game_dir);
}

bool gamelib_load(const char *game_dir, char *why, size_t why_size) {
    return gamelib_load_for(rt_active_game()->kind, game_dir, why, why_size);
}

const GameLibTables *gamelib_tables(void) {
    return g_tables[rt_active_game()->kind];
}
