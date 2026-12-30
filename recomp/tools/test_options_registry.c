// Headless unit tests for runtime/ui/options_registry.h (single source of truth for F1 overlay and In-Game Options).
// `make -C recomp test-options-registry`.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../runtime/settings.h"
#include "../runtime/ui/options_registry.h"

// Stubs required by settings.c (matching test_settings_ini.c)
void rt_log(const char *fmt, ...) { (void)fmt; }
void bind_settings_load(const char *key, const char *val) { (void)key; (void)val; }
void bind_settings_save(FILE *f) { (void)f; }
const char *const g_tunic_colours[N_TUNIC_COLOURS] = {"Default"};
const char *const g_heart_colours[N_HEART_COLOURS] = {"Default"};

static int failures;
#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        if (!(cond)) { printf("  %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; }     \
    } while (0)

static int g_reassign_calls;
static int g_last_tab_req = -99;
static int g_fs_calls;

static void stub_request_tab(int tab_id) { g_last_tab_req = tab_id; }
static void stub_request_fs(void) { g_fs_calls++; }
static void stub_pads_reassign(void) { g_reassign_calls++; }
static void stub_render_scale(float *sx, float *sy) { *sx = 1.0f; *sy = 1.0f; }
static double stub_dyn_factor(void) { return 0.85; }
static int stub_pad_family(void) { return 0; }
static bool stub_native_view(void) { return true; }
static const char *stub_app_version(void) { return "v0.9.9-test"; }
static void stub_shader_status(int *state, int *items) { *state = 2; *items = 42; }
static bool stub_launcher_has(void) { return true; }
static bool stub_online_avail(void) { return true; }
static bool stub_has_mods(void) { return true; }
static bool stub_pad_order(void) { return false; }

static OptContext make_ctx(OptSurface surface) {
    OptContext ctx = {0};
    ctx.in_game = true;
    ctx.desktop = true;
    ctx.touch = false;
    ctx.surface = surface;
    ctx.scale = 1.0f;
    ctx.request_tab = stub_request_tab;
    ctx.request_fullscreen_apply = stub_request_fs;
    ctx.notify_pads_reassign = stub_pads_reassign;
    ctx.render_scale = stub_render_scale;
    ctx.dynamic_scale_factor = stub_dyn_factor;
    ctx.pad_family = stub_pad_family;
    ctx.native_view_supported = stub_native_view;
    ctx.app_version = stub_app_version;
    ctx.shader_ahead_status = stub_shader_status;
    ctx.launcher_has_settings = stub_launcher_has;
    ctx.online_rows_available = stub_online_avail;
    ctx.has_mods = stub_has_mods;
    ctx.pad_order_active = stub_pad_order;
    return ctx;
}

typedef struct {
    const char *ids[256];
    const char *labels[256];
    const char *hints[256];
    bool disabled[256];
    int count;
} EnumList;

static void enum_cb(const OptDesc *desc, const OptResolvedMeta *meta, void *user) {
    EnumList *list = (EnumList *)user;
    if (list->count < 256) {
        list->ids[list->count] = desc->id;
        list->labels[list->count] = meta->label;
        list->hints[list->count] = meta->hint;
        list->disabled[list->count] = meta->disabled;
        list->count++;
    }
}

static int find_idx(const EnumList *list, const char *id) {
    for (int i = 0; i < list->count; i++)
        if (list->ids[i] && !strcmp(list->ids[i], id)) return i;
    return -1;
}

static void test_unique_ids_and_tabs(void) {
    OptContext ctx = make_ctx(OPT_SURFACE_OVERLAY);
    g_settings.native_view = true;
    static const OptTabId tabs[] = {OPT_TAB_GAME, OPT_TAB_SCREEN, OPT_TAB_CONTROLS,
                                    OPT_TAB_ONLINE, OPT_TAB_MODS, OPT_TAB_ADVANCED};
    const char *seen[512];
    int nseen = 0;
    for (size_t t = 0; t < sizeof tabs / sizeof tabs[0]; t++) {
        CHECK(options_tab_visible(tabs[t], &ctx), "tab %d should be visible", tabs[t]);
        EnumList l = {0};
        options_enumerate_tab(tabs[t], &ctx, enum_cb, &l);
        CHECK(l.count > 0, "tab %d should have items", tabs[t]);
        for (int i = 0; i < l.count; i++) {
            CHECK(l.ids[i] && l.ids[i][0], "empty id in tab %d item %d", tabs[t], i);
            CHECK(l.labels[i], "null label for %s", l.ids[i]);
            for (int k = 0; k < nseen; k++)
                CHECK(strcmp(seen[k], l.ids[i]) != 0, "duplicate option id %s", l.ids[i]);
            if (nseen < 512) seen[nseen++] = l.ids[i];
        }
    }
    ctx.has_mods = NULL;
    CHECK(!options_tab_visible(OPT_TAB_MODS, &ctx), "mods tab hidden without mods");
}

static void test_visibility_and_enable_predicates(void) {
    OptContext ctx = make_ctx(OPT_SURFACE_INGAME);
    EnumList screen = {0};
    g_settings.native_view = false;
    options_enumerate_tab(OPT_TAB_SCREEN, &ctx, enum_cb, &screen);
    CHECK(find_idx(&screen, "screen.bg_fill") < 0, "bg_fill hidden when native_view=0");
    CHECK(find_idx(&screen, "screen.low_area") < 0, "low_area hidden when native_view=0");

    memset(&screen, 0, sizeof screen);
    g_settings.native_view = true;
    options_enumerate_tab(OPT_TAB_SCREEN, &ctx, enum_cb, &screen);
    CHECK(find_idx(&screen, "screen.bg_fill") >= 0, "bg_fill visible when native_view=1");
    CHECK(find_idx(&screen, "screen.low_area") >= 0, "low_area visible when native_view=1");

    EnumList adv = {0};
    g_settings.res_mode = RES_MATCH;
    options_enumerate_tab(OPT_TAB_ADVANCED, &ctx, enum_cb, &adv);
    int ui = find_idx(&adv, "advanced.upscaler");
    CHECK(ui >= 0 && adv.disabled[ui], "upscaler disabled at RES_MATCH");

    memset(&adv, 0, sizeof adv);
    g_settings.res_mode = RES_Q75;
    options_enumerate_tab(OPT_TAB_ADVANCED, &ctx, enum_cb, &adv);
    ui = find_idx(&adv, "advanced.upscaler");
    CHECK(ui >= 0 && !adv.disabled[ui], "upscaler enabled at RES_Q75");

    EnumList ctl = {0};
    g_settings.rumble = false;
    options_enumerate_tab(OPT_TAB_CONTROLS, &ctx, enum_cb, &ctl);
    int ri = find_idx(&ctl, "controls.rumble_strength");
    CHECK(ri >= 0 && ctl.disabled[ri], "rumble_strength disabled when rumble=0");
}

// Mock presenter driving specific option mutations by label
typedef struct {
    const char *target_label;
    float next_float;
    int next_int;
    bool next_bool;
    bool mutated;
    int custom_widgets[8];
    int ncustom;
} MockState;

static void mock_noop_str(const char *s, void *u) { (void)s; (void)u; }
static void mock_noop_i(int v, void *u) { (void)v; (void)u; }
static void mock_noop(void *u) { (void)u; }
static void mock_noop_widget(OptWidgetId w, const OptContext *c, void *u) {
    (void)c;
    MockState *m = (MockState *)u;
    if (m && m->ncustom < 8) m->custom_widgets[m->ncustom++] = (int)w;
}

static bool mock_toggle(const char *label, bool *v, bool def, const char *desc, void *user) {
    (void)def; (void)desc;
    MockState *m = (MockState *)user;
    if (m->target_label && !strcmp(label, m->target_label)) {
        *v = m->next_bool;
        m->mutated = true;
        return true;
    }
    return false;
}
static bool mock_choice(const char *label, int *v, const char *const *names, int n, int def, const char *desc, bool wrap,
                        void *user) {
    (void)names; (void)n; (void)def; (void)desc; (void)wrap;
    MockState *m = (MockState *)user;
    if (m->target_label && !strcmp(label, m->target_label)) {
        *v = m->next_int;
        m->mutated = true;
        return true;
    }
    return false;
}
static bool mock_slider(const char *label, float *v, float lo, float hi, float step, float def, const char *fmt,
                        const char *desc, void *user) {
    (void)lo; (void)hi; (void)step; (void)def; (void)fmt; (void)desc;
    MockState *m = (MockState *)user;
    if (m->target_label && !strcmp(label, m->target_label)) {
        *v = m->next_float;
        m->mutated = true;
        return true;
    }
    return false;
}
static bool mock_int(const char *label, int *v, int lo, int hi, int step, int def, const char *fmt, const char *desc,
                     const char *lo_name, void *user) {
    (void)v; (void)lo; (void)hi; (void)step; (void)def; (void)fmt; (void)desc; (void)lo_name; (void)label; (void)user;
    return false;
}
static bool mock_btn(const char *l, const char *d, void *u) {
    (void)d;
    MockState *m = (MockState *)u;
    if (m && m->target_label && !strcmp(l, m->target_label)) {
        m->mutated = true;
        return true;
    }
    return false;
}
static bool mock_act(const char *l, const char *v, const char *d, bool up, void *u) {
    (void)l; (void)v; (void)d; (void)up; (void)u; return false;
}
static bool mock_text(const char *l, char *b, size_t c, const char *p, const char *d, void *u) {
    (void)l; (void)b; (void)c; (void)p; (void)d; (void)u; return false;
}

static const OptPresenter kMockPresenter = {
    .section = mock_noop_str, .hint = mock_noop_str, .tag = mock_noop_str, .indent = mock_noop_i,
    .disable_next = mock_noop, .toggle = mock_toggle, .choice = mock_choice, .slider = mock_slider,
    .int_row = mock_int, .button = mock_btn, .action = mock_act, .text = mock_text,
    .hint_note = mock_noop_str, .custom_widget = mock_noop_widget,
};

static void test_value_mapping_and_callbacks(void) {
    OptContext ctx = make_ctx(OPT_SURFACE_INGAME);
    g_settings.volume = 1.0f;
    MockState vol = {.target_label = "Volume", .next_float = 125.0f};
    options_render_tab(OPT_TAB_SCREEN, &ctx, &kMockPresenter, &vol);
    CHECK(vol.mutated && fabsf(g_settings.volume - 1.25f) < 0.001f, "volume mapped 125 -> 1.25 (got %.3f)", g_settings.volume);

    g_settings.res_mode = RES_MATCH;
    MockState res = {.target_label = "Internal resolution", .next_int = 2};  // "75%"
    options_render_tab(OPT_TAB_ADVANCED, &ctx, &kMockPresenter, &res);
    CHECK(res.mutated && g_settings.res_mode == RES_Q75, "res_mode index 2 mapped to RES_Q75 (got %d)", g_settings.res_mode);

    g_reassign_calls = 0;
    g_settings.pads_from_p2 = false;
    MockState pads = {.target_label = "Controllers start at player 2", .next_bool = true};
    options_render_tab(OPT_TAB_CONTROLS, &ctx, &kMockPresenter, &pads);
    CHECK(pads.mutated && g_settings.pads_from_p2 && g_reassign_calls == 1, "pads_from_p2 notified reassign");
}

static void test_restart_tag_and_reset(void) {
    options_clear_restart_needed();
    const char *reason = NULL;
    CHECK(!options_restart_needed(&reason), "restart initially false");

    OptContext ctx = make_ctx(OPT_SURFACE_OVERLAY);
    MockState lang = {.target_label = "Language", .next_int = 2};
    options_render_tab(OPT_TAB_GAME, &ctx, &kMockPresenter, &lang);
    CHECK(lang.mutated && options_restart_needed(&reason), "Language triggered restart needed");
    CHECK(reason && !strcmp(reason, "Language"), "restart reason should be Language, got %s", reason ? reason : "NULL");

    options_clear_restart_needed();
    CHECK(!options_restart_needed(NULL), "options_clear_restart_needed resets flag");
}

static bool dyn_val;
static void test_extensibility_registration(void) {
    options_clear_dynamic_items();
    OptDesc custom = {0};
    custom.id = "test.custom_opt";
    custom.tab = OPT_TAB_GAME;
    custom.kind = OPT_TOGGLE;
    custom.order = 999;
    custom.label = "Experimental Option";
    custom.desc = "Added via options_register_item.";
    custom.bind.t.value = &dyn_val;
    custom.bind.t.def = false;
    CHECK(options_register_item(&custom), "register custom option");

    OptContext ov = make_ctx(OPT_SURFACE_OVERLAY);
    OptContext ig = make_ctx(OPT_SURFACE_INGAME);
    EnumList l1 = {0}, l2 = {0};
    options_enumerate_tab(OPT_TAB_GAME, &ov, enum_cb, &l1);
    options_enumerate_tab(OPT_TAB_GAME, &ig, enum_cb, &l2);
    CHECK(find_idx(&l1, "test.custom_opt") >= 0, "overlay sees registered item");
    CHECK(find_idx(&l2, "test.custom_opt") >= 0, "ingame sees registered item");
    CHECK(l1.count == l2.count, "both surfaces enumerate same count (%d vs %d)", l1.count, l2.count);

    options_clear_dynamic_items();
    memset(&l1, 0, sizeof l1);
    options_enumerate_tab(OPT_TAB_GAME, &ov, enum_cb, &l1);
    CHECK(find_idx(&l1, "test.custom_opt") < 0, "cleared dynamic items");
}

static bool stub_pad_order_on(void) { return true; }

static void test_settings_save_and_fullscreen_cb(void) {
    g_settings.skip_intro = true;
    OptContext ctx = make_ctx(OPT_SURFACE_INGAME);
    MockState sk = {.target_label = "Skip logos at start", .next_bool = false};
    options_render_tab(OPT_TAB_GAME, &ctx, &kMockPresenter, &sk);
    CHECK(sk.mutated && !g_settings.skip_intro, "skip_intro mutated false");
    g_settings.skip_intro = true;
    settings_load();
    CHECK(!g_settings.skip_intro, "save_on_change persisted skip_intro=0 to temp ini");

    g_fs_calls = 0;
    g_settings.fullscreen = false;
    MockState fs = {.target_label = "Full screen", .next_bool = true};
    options_render_tab(OPT_TAB_SCREEN, &ctx, &kMockPresenter, &fs);
    CHECK(fs.mutated && g_settings.fullscreen && g_fs_calls == 1, "screen.fullscreen invoked request_fullscreen_apply");
}

static void test_upscaler_hint_and_pad_order(void) {
    OptContext ctx = make_ctx(OPT_SURFACE_OVERLAY);
    EnumList adv = {0};
    g_settings.res_mode = RES_MATCH;
    options_enumerate_tab(OPT_TAB_ADVANCED, &ctx, enum_cb, &adv);
    int ui = find_idx(&adv, "advanced.upscaler");
    CHECK(ui >= 0 && adv.disabled[ui] && adv.hints[ui] && strstr(adv.hints[ui], "Not used at Match display.") != NULL,
          "advanced.upscaler shows disabled hint at RES_MATCH (got %s)", ui >= 0 && adv.hints[ui] ? adv.hints[ui] : "NULL");

    ctx.pad_order_active = stub_pad_order_on;
    EnumList ctl = {0};
    options_enumerate_tab(OPT_TAB_CONTROLS, &ctx, enum_cb, &ctl);
    CHECK(find_idx(&ctl, "controls.prompts") < 0, "pad_order_active hides normal Controls rows");
    MockState ord = {0};
    options_render_tab(OPT_TAB_CONTROLS, &ctx, &kMockPresenter, &ord);
    CHECK(ord.ncustom == 1 && ord.custom_widgets[0] == OPT_WIDGET_CONTROLS_ORDER,
          "pad_order_active renders OPT_WIDGET_CONTROLS_ORDER");
}

static void test_jump_to_screen_and_duplicate_id(void) {
    options_clear_dynamic_items();
    OptDesc static_dup = {.id = "game.language", .tab = OPT_TAB_GAME, .kind = OPT_BUTTON, .order = 1, .label = "Dup"};
    CHECK(!options_register_item(&static_dup), "reject duplicate static id");

    OptDesc jump_scr = {0};
    jump_scr.id = "test.jump_screen";
    jump_scr.tab = OPT_TAB_GAME;
    jump_scr.kind = OPT_BUTTON;
    jump_scr.order = 950;
    jump_scr.label = "JumpScreen0";
    jump_scr.desc = "Test jump to tab 0.";
    jump_scr.bind.jump.target_tab = OPT_TAB_SCREEN;
    jump_scr.bind.jump.has_target = true;
    CHECK(options_register_item(&jump_scr), "register jump to OPT_TAB_SCREEN (0)");
    CHECK(!options_register_item(&jump_scr), "reject duplicate dynamic id");

    g_last_tab_req = -99;
    OptContext ctx = make_ctx(OPT_SURFACE_INGAME);
    MockState js = {.target_label = "JumpScreen0"};
    options_render_tab(OPT_TAB_GAME, &ctx, &kMockPresenter, &js);
    CHECK(js.mutated && g_last_tab_req == OPT_TAB_SCREEN, "jump button dispatched tab 0 (got %d)", g_last_tab_req);
    options_clear_dynamic_items();

    // Thread-local copy check for options_restart_needed
    options_clear_restart_needed();
    options_mark_restart_needed("Language");
    const char *reason = NULL;
    CHECK(options_restart_needed(&reason) && reason && !strcmp(reason, "Language"), "got TLS restart reason");
    options_clear_restart_needed();
    CHECK(reason && !strcmp(reason, "Language"), "TLS reason pointer survives clear without use-after-clear");
}

int main(void) {
    char path[] = "/tmp/test_opt_reg_XXXXXX";
    int fd = mkstemp(path);
    if (fd >= 0) close(fd);
    setenv("LARECOMP_SETTINGS", path, 1);

    test_unique_ids_and_tabs();
    test_visibility_and_enable_predicates();
    test_value_mapping_and_callbacks();
    test_restart_tag_and_reset();
    test_extensibility_registration();
    test_settings_save_and_fullscreen_cb();
    test_upscaler_hint_and_pad_order();
    test_jump_to_screen_and_duplicate_id();

    unlink(path);
    if (failures) {
        printf("%d FAILURE(S)\n", failures);
        return 1;
    }
    printf("options registry: all pass\n");
    return 0;
}
