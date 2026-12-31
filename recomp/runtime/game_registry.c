// Runtime game registry: static descriptors, active game selection, hook registration,
// readiness check, and hot-swap request state.
#include "game_registry.h"

#include <stdio.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define SMM2_GAMELIB_NAME "smm2game.dll"
#define SM35_GAMELIB_NAME "sm35game.dll"
#elif defined(__APPLE__)
#define SMM2_GAMELIB_NAME "smm2game.dylib"
#define SM35_GAMELIB_NAME "sm35game.dylib"
#elif defined(__ANDROID__)
#define SMM2_GAMELIB_NAME "libsmm2game.so"
#define SM35_GAMELIB_NAME "libsm35game.so"
#else
#define SMM2_GAMELIB_NAME "smm2game.so"
#define SM35_GAMELIB_NAME "sm35game.so"
#endif

#ifndef SMM2_GAMELIB_ID
#ifdef GAMELIB_ID
#define SMM2_GAMELIB_ID GAMELIB_ID
#else
#define SMM2_GAMELIB_ID "smm2-dev"
#endif
#endif

#ifndef SM35_GAMELIB_ID
#define SM35_GAMELIB_ID "sm35-dev"
#endif

// Mirrors RT_REBOOT_GAME in runtime/rt.h without pulling rt.h into standalone tests.
#define REGISTRY_REBOOT_GAME 1

static GameDescriptor g_games[GAME_KIND_COUNT] = {
    [GAME_KIND_SMM2] = {
        .kind = GAME_KIND_SMM2,
        .id = "smm2",
        .title = "Super Mario Maker 2",
        .display_version = "3.0.3",
        .extracted_dir = "extracted",
        .save_dir = "save",
        .gamelib_name = SMM2_GAMELIB_NAME,
        .gamelib_id = SMM2_GAMELIB_ID,
        .patches_rel = "games/smm2/patches.py",
        .hle_rel = "games/smm2/hle_symbols.txt",
        .title_id = 0x01009B90006DC000ull,
        .hooks = NULL,
    },
    [GAME_KIND_SM35] = {
        .kind = GAME_KIND_SM35,
        .id = "sm35",
        .title = "Super Mario Bros. 35",
        .display_version = "1.0.2",
        .extracted_dir = "extracted-sm35",
        .save_dir = "save-sm35",
        .gamelib_name = SM35_GAMELIB_NAME,
        .gamelib_id = SM35_GAMELIB_ID,
        .patches_rel = "games/sm35/patches.py",
        .hle_rel = "games/sm35/hle_symbols.txt",
        .title_id = 0x0100277011F1A000ull,
        .hooks = NULL,
    },
};

static int g_active_game = GAME_KIND_SMM2;
static int g_pending_game = -1;

bool (*rt_game_ready_fn)(GameKind kind) = NULL;
void (*rt_game_reboot_fn)(int reboot_kind) = NULL;
bool (*rt_gamelib_present_fn)(GameKind kind, const char *game_dir) = NULL;

const GameDescriptor *rt_game_desc(GameKind kind) {
    if (kind < 0 || kind >= GAME_KIND_COUNT) return NULL;
    return &g_games[kind];
}

const GameDescriptor *rt_active_game(void) {
    int k = __atomic_load_n(&g_active_game, __ATOMIC_ACQUIRE);
    if (k < 0 || k >= GAME_KIND_COUNT) k = GAME_KIND_SMM2;
    return &g_games[k];
}

bool rt_is_smm2(void) {
    return rt_active_game()->kind == GAME_KIND_SMM2;
}

bool rt_is_sm35(void) {
    return rt_active_game()->kind == GAME_KIND_SM35;
}

void rt_register_game_hooks(GameKind kind, const GameHooks *hooks) {
    if (kind < 0 || kind >= GAME_KIND_COUNT) return;
    __atomic_store_n(&g_games[kind].hooks, hooks, __ATOMIC_RELEASE);
}

void rt_set_active_game(GameKind kind) {
    if (kind < 0 || kind >= GAME_KIND_COUNT) return;
    __atomic_store_n(&g_active_game, (int)kind, __ATOMIC_RELEASE);
}

bool rt_game_ready(GameKind kind) {
    if (kind < 0 || kind >= GAME_KIND_COUNT) return false;
    if (rt_game_ready_fn) return rt_game_ready_fn(kind);
    const GameDescriptor *desc = &g_games[kind];
    char main_nso[1100];
    snprintf(main_nso, sizeof main_nso, "%s/exefs/main", desc->extracted_dir);
    struct stat st;
    if (stat(main_nso, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    return rt_gamelib_present_fn ? rt_gamelib_present_fn(kind, desc->extracted_dir) : false;
}

bool rt_request_game_switch(GameKind target) {
    if (target < 0 || target >= GAME_KIND_COUNT) return false;
    if (!rt_game_ready(target)) return false;
    __atomic_store_n(&g_pending_game, (int)target, __ATOMIC_RELEASE);
    if (rt_game_reboot_fn) rt_game_reboot_fn(REGISTRY_REBOOT_GAME);
    return true;
}

GameKind rt_take_pending_game(void) {
    int p = __atomic_exchange_n(&g_pending_game, -1, __ATOMIC_ACQ_REL);
    if (p >= 0 && p < GAME_KIND_COUNT) return (GameKind)p;
    return rt_active_game()->kind;
}
