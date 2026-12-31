// Headless unit test for runtime/game_registry.{h,c}.
// usage: make test-game-registry
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_registry.h"

static bool smm2_stick_as_dpad(void) { return false; }
static const char *smm2_romfs_overlay(void) { return "smm2-overlay\n"; }
static bool smm2_in_play(void) { return true; }

static bool sm35_stick_as_dpad(void) { return true; }
static const char *sm35_romfs_overlay(void) { return "sm35-overlay\n"; }
static bool sm35_in_play(void) { return false; }

static int g_reboot_calls;
static int g_last_reboot_kind;
static bool g_mock_ready[GAME_KIND_COUNT];

static void mock_reboot(int kind) {
    g_reboot_calls++;
    g_last_reboot_kind = kind;
}

static bool mock_ready(GameKind kind) {
    if (kind < 0 || kind >= GAME_KIND_COUNT) return false;
    return g_mock_ready[kind];
}

static void test_descriptors_and_isolation(void) {
    const GameDescriptor *smm2 = rt_game_desc(GAME_KIND_SMM2);
    const GameDescriptor *sm35 = rt_game_desc(GAME_KIND_SM35);
    assert(smm2 != NULL && sm35 != NULL);
    assert(rt_game_desc(GAME_KIND_COUNT) == NULL);
    assert(rt_game_desc((GameKind)-1) == NULL);

    assert(smm2->kind == GAME_KIND_SMM2);
    assert(strcmp(smm2->id, "smm2") == 0);
    assert(smm2->title_id == 0x01009B90006DC000ull);
    assert(strcmp(smm2->display_version, "3.0.3") == 0);
    assert(strcmp(smm2->extracted_dir, "extracted") == 0);
    assert(strcmp(smm2->save_dir, "save") == 0);

    assert(sm35->kind == GAME_KIND_SM35);
    assert(strcmp(sm35->id, "sm35") == 0);
    assert(sm35->title_id == 0x0100277011F1A000ull);
    assert(strcmp(sm35->display_version, "1.0.2") == 0);
    assert(strcmp(sm35->extracted_dir, "extracted-sm35") == 0);
    assert(strcmp(sm35->save_dir, "save-sm35") == 0);

    assert(smm2->gamelib_name && sm35->gamelib_name);
    assert(strcmp(smm2->gamelib_name, sm35->gamelib_name) != 0);
    assert(smm2->gamelib_id && sm35->gamelib_id);
    assert(strcmp(smm2->gamelib_id, sm35->gamelib_id) != 0);
    assert(strcmp(smm2->patches_rel, "games/smm2/patches.py") == 0);
    assert(strcmp(smm2->hle_rel, "games/smm2/hle_symbols.txt") == 0);
    assert(strcmp(sm35->patches_rel, "games/sm35/patches.py") == 0);
    assert(strcmp(sm35->hle_rel, "games/sm35/hle_symbols.txt") == 0);
}

static void test_hook_dispatch_and_roundtrip_switch(void) {
    static const GameHooks k_smm2_hooks = {
        .romfs_overlay = smm2_romfs_overlay,
        .stick_as_dpad = smm2_stick_as_dpad,
        .in_play = smm2_in_play,
    };
    static const GameHooks k_sm35_hooks = {
        .romfs_overlay = sm35_romfs_overlay,
        .stick_as_dpad = sm35_stick_as_dpad,
        .in_play = sm35_in_play,
    };

    assert(rt_active_game()->kind == GAME_KIND_SMM2);
    assert(rt_is_smm2() && !rt_is_sm35());

    rt_register_game_hooks(GAME_KIND_SMM2, &k_smm2_hooks);
    rt_register_game_hooks(GAME_KIND_SM35, &k_sm35_hooks);

    const GameKind seq[] = {GAME_KIND_SMM2, GAME_KIND_SM35, GAME_KIND_SMM2, GAME_KIND_SM35};
    for (size_t i = 0; i < sizeof seq / sizeof seq[0]; i++) {
        rt_set_active_game(seq[i]);
        const GameDescriptor *d = rt_active_game();
        assert(d->kind == seq[i]);
        assert(d->hooks != NULL);
        if (seq[i] == GAME_KIND_SMM2) {
            assert(rt_is_smm2() && !rt_is_sm35());
            assert(d->hooks->stick_as_dpad() == false);
            assert(strcmp(d->hooks->romfs_overlay(), "smm2-overlay\n") == 0);
            assert(d->hooks->in_play() == true);
        } else {
            assert(rt_is_sm35() && !rt_is_smm2());
            assert(d->hooks->stick_as_dpad() == true);
            assert(strcmp(d->hooks->romfs_overlay(), "sm35-overlay\n") == 0);
            assert(d->hooks->in_play() == false);
        }
    }
    rt_set_active_game(GAME_KIND_SMM2);
}

static void test_switch_rejects_unready_target(void) {
    rt_game_ready_fn = mock_ready;
    rt_game_reboot_fn = mock_reboot;

    g_reboot_calls = 0;
    g_last_reboot_kind = 0;
    g_mock_ready[GAME_KIND_SMM2] = true;
    g_mock_ready[GAME_KIND_SM35] = false;

    rt_set_active_game(GAME_KIND_SMM2);
    assert(rt_request_game_switch(GAME_KIND_SM35) == false);
    assert(g_reboot_calls == 0);
    assert(rt_take_pending_game() == GAME_KIND_SMM2);

    assert(rt_request_game_switch(GAME_KIND_COUNT) == false);
    assert(g_reboot_calls == 0);

    g_mock_ready[GAME_KIND_SM35] = true;
    assert(rt_request_game_switch(GAME_KIND_SM35) == true);
    assert(g_reboot_calls == 1);
    assert(g_last_reboot_kind == 1 /* RT_REBOOT_GAME */);
    assert(rt_take_pending_game() == GAME_KIND_SM35);
    assert(rt_take_pending_game() == GAME_KIND_SMM2);

    rt_game_ready_fn = NULL;
    rt_game_reboot_fn = NULL;
}

int main(void) {
    test_descriptors_and_isolation();
    test_hook_dispatch_and_roundtrip_switch();
    test_switch_rejects_unready_target();
    printf("game registry: all pass\n");
    return 0;
}
