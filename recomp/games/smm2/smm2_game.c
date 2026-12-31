// SMM2 GameHooks registration into runtime/game_registry.c.
#include <stdbool.h>
#include <stddef.h>

#include "game_registry.h"

void smm2_modules_loaded(void);
const char *smm2_romfs_overlay(void);
bool smm2_net_config(const char *key, char *out, size_t cap);
void smm2_net_config_set(const char *key, const char *val);
void smm2_ingame_option_btn_state(bool *vis, float *alpha, bool *ok_focused);
void smm2_ui_sfx(int sfx);
bool smm2_in_play(void);

static const GameHooks g_smm2_hooks = {
    .modules_loaded = smm2_modules_loaded,
    .romfs_overlay = smm2_romfs_overlay,
    .stick_as_dpad = NULL,
    .net_config = smm2_net_config,
    .net_config_set = smm2_net_config_set,
    .net_default_backend = NULL,
    .net_backend_label = NULL,
    .net_backend_desc = NULL,
    .ingame_option_btn_state = smm2_ingame_option_btn_state,
    .ui_sfx = smm2_ui_sfx,
    .in_play = smm2_in_play,
};

__attribute__((constructor)) static void smm2_game_register(void) {
    rt_register_game_hooks(GAME_KIND_SMM2, &g_smm2_hooks);
}
