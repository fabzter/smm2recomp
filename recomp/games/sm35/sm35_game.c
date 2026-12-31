// Super Mario Bros. 35 game hook registration for the unified runtime.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../runtime/game_registry.h"
#include "../../runtime/paths.h"
#include "../../runtime/settings.h"
#include "sm35_backend.h"

extern const char *sm35_events_overlay(const char *event_url);
extern void sm35_bots_hooks_init(void);

static bool env_nonempty(const char *name) {
    const char *v = getenv(name);
    return v && *v;
}

static void sm35_modules_loaded(void) {
    settings_load();
    sm35_backend_init();
    const char *root = rt_data_root();
    if (root && *root) {
        char ini[700];
        snprintf(ini, sizeof ini, "%s/sm35_servers.ini", root);
        sm35_backend_load_presets(ini);
    }
    if (!env_nonempty("RECOMP_SM35_SERVER") && g_settings.sm35_server[0]) {
        if (!sm35_backend_select(g_settings.sm35_server)) sm35_backend_select("bros35_public");
    }
    if (!env_nonempty("RECOMP_SM35_CUSTOM_HOST")) sm35_backend_set_custom_host(g_settings.sm35_custom_host);
    if (!env_nonempty("RECOMP_SM35_BOT_MATCHES")) sm35_backend_set_bot_policy(g_settings.sm35_bot_matches);
    if (!env_nonempty("RECOMP_SM35_MATCH_WAIT")) sm35_backend_set_match_wait(g_settings.sm35_match_wait);
    sm35_backend_boot();
}

static const char *sm35_romfs_overlay(void) {
    const char *env_url = getenv("RECOMP_SM35_EVENT_URL");
    if (env_url && *env_url) return sm35_events_overlay(env_url);
    const Sm35ServerSpec *active = sm35_backend_active();
    return sm35_events_overlay(active ? active->event_url : NULL);
}

// Super Mario Bros. 35 moves Mario by the d-pad only; mirror the left stick onto d-pad bits.
static bool sm35_stick_as_dpad(void) { return true; }

static const GameHooks g_sm35_hooks = {
    .modules_loaded = sm35_modules_loaded,
    .post_dispatch_init = sm35_bots_hooks_init,
    .romfs_overlay = sm35_romfs_overlay,
    .stick_as_dpad = sm35_stick_as_dpad,
};

__attribute__((constructor)) static void sm35_register_hooks(void) {
    rt_register_game_hooks(GAME_KIND_SM35, &g_sm35_hooks);
}
