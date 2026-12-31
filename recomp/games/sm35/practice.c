// Course Practice, the offline mode of Super Mario Bros. 35: the other modes (35-Player Battle, Special Battle,
// Coin Ranking) connect to a server (Nintendo's closed on 2021-03-31).
//
// Course Practice unlock/offline entry hooks and SM35 ProfanityFilter / nn::err HLEs ported from
// gminustwo/bros35 (MIT; see recomp/UPSTREAM.md).
// Spectating stubs remain weak here until Task 3 wires bots_client.c.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../runtime/hle.h"

static bool practice_offline_enabled(void) {
    // Task 4 adds g_settings.sm35_practice_offline; default true with env override until then.
    const char *v = getenv("RECOMP_SM35_PRACTICE_OFFLINE");
    if (!v || !*v) return true;
    return atoi(v) != 0;
}

// CourseData::IsUnlocked (games/sm35/patches.py): whether the course select shows a course as open. The game opens a
// course once it was reached in a 35-Player Battle (bit 1 of its save flag byte, `flags`); when offline practice is
// enabled, every course is open. The save's own flags stay as they are.
uint64_t rt_course_open(uint64_t flags) {
    if (!practice_offline_enabled()) return (flags >> 1) & 1;
    static int logged;
    if (!logged++)
        LOG("[sm35/practice] every course is open in Course Practice\n");
    return 1;
}

// The practice play manager's network state (games/sm35/patches.py): before each course the game waits for the
// network and logs in to its server, and without them it ends the game with a communication error. A practice game
// (mode 3, the only mode this manager runs) goes straight to playing the course: state 4, step 0, its timer reset.
int rt_practice_offline(uint64_t manager) {
    if (!practice_offline_enabled()) return 0;
    if (LD32(manager + 0x80) != 3) return 0;
    ST32(manager + 0x84, 4);
    ST32(manager + 0x88, 0);
    ST32(manager + 0xb0, 0);
    LOG("[sm35/practice] course start: playing offline (network check and server login skipped)\n");
    return 1;
}

// Weak spectating hooks invoked by games/sm35/patches.py; Task 3 overrides these in bots_client.c.
__attribute__((weak)) void rt_spectate_frame(Cpu *c) { (void)c; }
__attribute__((weak)) int rt_watch_choose(Cpu *c) { (void)c; return -1; }

// Forward to the guest SDK symbol when running another game (e.g. SMM2), avoiding guest_sym's stale cache across
// hot-swaps by querying loader_find_symbol directly.
static void forward_sdk(Cpu *c, const char *sym) {
    uint64_t a = loader_find_symbol(sym);
    if (a) guest_call(c, a);
    else c->x[0] = 0;
}

// nn::ngc::ProfanityFilter (SM35 only): with no word list mounted, Initialize succeeds and the filter stays empty.
// Note: SM35 imports the 3-arg Initialize(void*, size_t, bool) while SMM2 imports the 2-arg overload.
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter10InitializeEPvmb", sm35_ngc_initialize) {
    if (!rt_is_sm35()) { forward_sdk(c, "_ZN2nn3ngc15ProfanityFilter10InitializeEPvmb"); return; }
    LOG("[sm35/offline] ProfanityFilter::Initialize: empty filter\n");
    c->x[0] = 0;
}
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", sm35_ngc_set_mask_mode) {
    if (!rt_is_sm35()) { forward_sdk(c, "_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE"); return; }
    c->x[0] = 0;
}
HLE_FUNC("_ZN2nn3ngc15ProfanityFilter8FinalizeEv", sm35_ngc_finalize) {
    if (!rt_is_sm35()) { forward_sdk(c, "_ZN2nn3ngc15ProfanityFilter8FinalizeEv"); return; }
    c->x[0] = 0;
}

// nn::err (SM35 only): log the error code and show an in-game notice instead of blocking on a system error applet.
static void sm35_show_error_code(const char *what, unsigned module, unsigned desc, const char *msg) {
    char t[400];
    snprintf(t, sizeof t, "Online error %04u-%04u%s%s", 2000 + module, desc, msg && *msg ? ": " : "", msg ? msg : "");
    LOG("[sm35/err] %s: %s\n", what, t);
    extern void menu_notice(const char *text, double seconds);
    menu_notice(t, 10);
}
HLE_FUNC("_ZN2nn3err9ShowErrorENS_6ResultE", sm35_err_show_result) {
    if (!rt_is_sm35()) { forward_sdk(c, "_ZN2nn3err9ShowErrorENS_6ResultE"); return; }
    uint32_t r = (uint32_t)c->x[0];
    sm35_show_error_code("result", r & 0x1FF, (r >> 9) & 0x1FFF, NULL);
}
HLE_FUNC("_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", sm35_err_show_code) {
    if (!rt_is_sm35()) { forward_sdk(c, "_ZN2nn3err9ShowErrorENS0_9ErrorCodeE"); return; }
    sm35_show_error_code("code", (unsigned)(c->x[0] & 0xFFFFFFFF) % 1000, (unsigned)(c->x[0] >> 32), NULL);
}
HLE_FUNC("_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE", sm35_err_show_app) {
    if (!rt_is_sm35()) { forward_sdk(c, "_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE"); return; }
    char msg[200] = "";
    uint32_t num = 0;
    if (c->x[0]) {
        num = LD32(c->x[0] + 8);
        const char *m = (const char *)(uintptr_t)(c->x[0] + 0x14);
        size_t k = 0;
        while (k + 1 < sizeof msg && m[k] && m[k] != '\n') msg[k] = m[k], k++;
        msg[k] = 0;
    }
    char t[300];
    snprintf(t, sizeof t, "Online error 2-%04u%s%s", num, msg[0] ? ": " : "", msg);
    LOG("[sm35/err] app error: %s\n", t);
    extern void menu_notice(const char *text, double seconds);
    menu_notice(t, 10);
}
