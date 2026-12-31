// Super Mario Bros. 35 game hook registration for the unified runtime.
#include <stdbool.h>
#include <stdlib.h>

#include "../../runtime/game_registry.h"

extern const char *sm35_events_overlay(const char *event_url);

static const char *sm35_romfs_overlay(void) {
    return sm35_events_overlay(getenv("RECOMP_SM35_EVENT_URL"));
}

// Super Mario Bros. 35 moves Mario by the d-pad only; mirror the left stick onto d-pad bits.
static bool sm35_stick_as_dpad(void) { return true; }

static const GameHooks g_sm35_hooks = {
    .romfs_overlay = sm35_romfs_overlay,
    .stick_as_dpad = sm35_stick_as_dpad,
};

__attribute__((constructor)) static void sm35_register_hooks(void) {
    rt_register_game_hooks(GAME_KIND_SM35, &g_sm35_hooks);
}
