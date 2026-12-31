// Runtime game registry: descriptors, per-game hook dispatch, and in-place hot-swap lifecycle.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GAME_KIND_SMM2 = 0,
    GAME_KIND_SM35 = 1,
    GAME_KIND_COUNT
} GameKind;

typedef struct GameHooks {
    void (*modules_loaded)(void);
    void (*post_dispatch_init)(void);
    const char *(*romfs_overlay)(void);
    bool (*stick_as_dpad)(void);
    bool (*net_config)(const char *key, char *out, size_t cap);
    void (*net_config_set)(const char *key, const char *val);
    int (*net_default_backend)(void);
    const char *(*net_backend_label)(int b);
    const char *(*net_backend_desc)(int b);
    void (*ingame_option_btn_state)(bool *vis, float *alpha, bool *ok_focused);
    void (*ui_sfx)(int sfx);
    bool (*in_play)(void);
} GameHooks;

typedef struct GameDescriptor {
    GameKind kind;
    const char *id;
    const char *title;
    const char *display_version;
    const char *extracted_dir;
    const char *save_dir;
    const char *gamelib_name;
    const char *gamelib_id;
    const char *patches_rel;
    const char *hle_rel;
    uint64_t title_id;
    const GameHooks *hooks;
} GameDescriptor;

const GameDescriptor *rt_game_desc(GameKind kind);
const GameDescriptor *rt_active_game(void);
bool rt_is_smm2(void);
bool rt_is_sm35(void);
void rt_register_game_hooks(GameKind kind, const GameHooks *hooks);
void rt_set_active_game(GameKind kind);
bool rt_game_ready(GameKind kind);
bool rt_request_game_switch(GameKind target);
GameKind rt_take_pending_game(void);

// Optional test/runtime bindings so game_registry.c links cleanly in standalone unit tests.
extern bool (*rt_game_ready_fn)(GameKind kind);
extern void (*rt_game_reboot_fn)(int reboot_kind);
extern bool (*rt_gamelib_present_fn)(GameKind kind, const char *game_dir);

// Declared here (rather than runtime/gamelib.h, which is hashed into SMM2's GAMELIB_ID)
// so existing generated SMM2 game code libraries stay valid without regeneration.
bool gamelib_present_for(GameKind kind, const char *game_dir);
bool gamelib_load_for(GameKind kind, const char *game_dir, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
