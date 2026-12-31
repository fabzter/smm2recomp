// Headless Option Registry core: owns the static schema across all 6 tabs, dynamic registration API,
// visibility/enable predicates, value mapping, and restart-needed state. Compiles cleanly without ImGui.
#include "options_registry.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE) || defined(__ANDROID__)
#define OPT_MOBILE 1
#endif

#include "../game_registry.h"
#include "../settings.h"

#define WEAK __attribute__((weak))
WEAK void options_close_active(void) {}
WEAK bool ingame_options_is_open(void) { return false; }
WEAK void ingame_options_close(void) {}

// ---- session restart tracking
static pthread_mutex_t g_restart_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_restart_needed;
static char g_restart_reason[64];

void options_mark_restart_needed(const char *reason) {
    pthread_mutex_lock(&g_restart_lock);
    g_restart_needed = true;
    if (reason && *reason) snprintf(g_restart_reason, sizeof g_restart_reason, "%s", reason);
    pthread_mutex_unlock(&g_restart_lock);
}

bool options_restart_needed(const char **reason_out) {
    _Thread_local static char tls_reason[64];
    pthread_mutex_lock(&g_restart_lock);
    bool r = g_restart_needed;
    if (reason_out) {
        if (g_restart_reason[0]) {
            snprintf(tls_reason, sizeof tls_reason, "%s", g_restart_reason);
            *reason_out = tls_reason;
        } else {
            tls_reason[0] = 0;
            *reason_out = NULL;
        }
    }
    pthread_mutex_unlock(&g_restart_lock);
    return r;
}

void options_clear_restart_needed(void) {
    pthread_mutex_lock(&g_restart_lock);
    g_restart_needed = false;
    g_restart_reason[0] = 0;
    pthread_mutex_unlock(&g_restart_lock);
}

// ---- shared predicates & formatters
static bool pred_desktop(const OptContext *ctx) { return ctx && ctx->desktop; }
static bool pred_native_view_supported(const OptContext *ctx) {
    return ctx && ctx->native_view_supported && ctx->native_view_supported();
}
static bool pred_native_view_on(const OptContext *ctx) {
    return pred_native_view_supported(ctx) && g_settings.native_view;
}
static bool pred_not_pad_order(const OptContext *ctx) {
    return !(ctx && ctx->pad_order_active && ctx->pad_order_active());
}
static bool pred_pad_order(const OptContext *ctx) {
    return ctx && ctx->pad_order_active && ctx->pad_order_active();
}
static bool en_upscaler(const OptContext *ctx) { (void)ctx; return g_settings.res_mode != RES_MATCH; }
static bool en_rumble_strength(const OptContext *ctx) { (void)ctx; return g_settings.rumble; }

static void fmt_language(const OptContext *ctx, OptResolvedMeta *out) {
    (void)ctx;
    snprintf(out->buf_choice0, sizeof out->buf_choice0, "Auto (%s)", settings_language_name());
    out->choice_ptrs[0] = out->buf_choice0;
    for (int i = 1; i < N_LANGUAGES; i++) out->choice_ptrs[i] = g_language_names[i];
    out->choices = out->choice_ptrs;
    out->nchoices = N_LANGUAGES;
}

static void on_fullscreen_change(const OptContext *ctx) {
    if (ctx && ctx->request_fullscreen_apply) ctx->request_fullscreen_apply();
}

static void on_pads_from_p2_change(const OptContext *ctx) {
    if (ctx && ctx->notify_pads_reassign) ctx->notify_pads_reassign();
}

static float get_volume_pct(const OptContext *ctx) {
    (void)ctx;
    return roundf(g_settings.volume * 100.0f);
}
static void set_volume_pct(const OptContext *ctx, float v) {
    (void)ctx;
    g_settings.volume = v / 100.0f;
}

static const char *const k_res_names[] = {"25%", "50%", "75%", "Match display", "Dynamic", "1x", "2x", "3x", "4x"};
static const int k_res_modes[] = {RES_Q25, RES_Q50, RES_Q75, RES_MATCH, RES_DYNAMIC, 1, 2, 3, 4};
enum { k_res_match_idx = 3, k_nres = (int)(sizeof k_res_modes / sizeof k_res_modes[0]) };

static int get_res_idx(const OptContext *ctx) {
    (void)ctx;
    for (int i = 0; i < k_nres; i++)
        if (k_res_modes[i] == g_settings.res_mode) return i;
    return k_res_match_idx;
}
static void set_res_idx(const OptContext *ctx, int idx) {
    (void)ctx;
    if (idx >= 0 && idx < k_nres) g_settings.res_mode = k_res_modes[idx];
}
static void fmt_res(const OptContext *ctx, OptResolvedMeta *out) {
    float sx = 1.0f, sy = 1.0f;
    if (ctx && ctx->render_scale) ctx->render_scale(&sx, &sy);
    int n = snprintf(out->buf_desc, sizeof out->buf_desc,
                     "How sharp the 3D image is. Match display: your screen's own resolution. Dynamic: "
                     "as sharp as your GPU keeps at full speed. 1x-4x: the Switch's 1080p times that. "
                     "75%% / 50%% / 25%%: a share of the display, for slower machines.\n\nRendering at "
                     "%.0f x %.0f.", 1920.0 * sx, 1080.0 * sy);
    if (g_settings.res_mode == RES_DYNAMIC && n > 0 && n < (int)sizeof out->buf_desc) {
        double f = ctx && ctx->dynamic_scale_factor ? ctx->dynamic_scale_factor() : 1.0;
        snprintf(out->buf_desc + n, sizeof out->buf_desc - n, " Dynamic: %.0f%% of the display right now.", f * 100.0);
    }
    out->desc = out->buf_desc;
}

static int get_upscaler_idx(const OptContext *ctx) {
    (void)ctx;
    return g_settings.upscaler == UPSCALE_BILINEAR ? 0 : 1;
}
static void set_upscaler_idx(const OptContext *ctx, int ui) {
    (void)ctx;
    g_settings.upscaler = ui ? UPSCALE_SHARP : UPSCALE_BILINEAR;
}
static void fmt_upscaler(const OptContext *ctx, OptResolvedMeta *out) {
    (void)ctx;
#ifdef __APPLE__
    static const char *const k_ups[] = {"Bilinear", "MetalFX"};
    const char *ud = "How the image is scaled up to the window when it renders at a lower resolution. MetalFX: Apple's "
                     "upscaler, sharper. Bilinear: plain and soft.";
#else
    static const char *const k_ups[] = {"Bilinear", "AMD FSR 1"};
    const char *ud = "How the image is scaled up to the window when it renders at a lower resolution. AMD FSR 1: "
                     "edge-aware upscaling and sharpening, sharper. Bilinear: plain and soft.";
#endif
    out->choices = k_ups;
    out->nchoices = 2;
    if (g_settings.res_mode == RES_MATCH) {
        snprintf(out->buf_desc, sizeof out->buf_desc,
                 "%s\n\nNot used at Match display: the game already renders at your display's resolution.", ud);
        out->desc = out->buf_desc;
        out->hint = "Not used at Match display.";
        out->disabled = true;
    } else {
        out->desc = ud;
    }
}

static void fmt_shader_prep(const OptContext *ctx, OptResolvedMeta *out) {
    int state = 0, items = 0;
    if (ctx && ctx->shader_ahead_status) ctx->shader_ahead_status(&state, &items);
    if (state == 2) snprintf(out->buf_value, sizeof out->buf_value, "Prepared");
    else if (state == 1) snprintf(out->buf_value, sizeof out->buf_value, "Preparing: %d so far", items);
    else snprintf(out->buf_value, sizeof out->buf_value, "Starts with the game");
    out->value = out->buf_value;
}

static void fmt_version(const OptContext *ctx, OptResolvedMeta *out) {
    out->value = ctx && ctx->app_version ? ctx->app_version() : "dev";
}

static void fmt_prompts(const OptContext *ctx, OptResolvedMeta *out) {
    static const char *const k_fam[] = {"Nintendo", "Xbox", "PlayStation"};
    int fam = ctx && ctx->pad_family ? ctx->pad_family() : 0;
    snprintf(out->buf_choice0, sizeof out->buf_choice0, "Auto (%s)", k_fam[(fam < 0 ? 0 : fam) % 3]);
    out->choice_ptrs[0] = out->buf_choice0;
    out->choice_ptrs[1] = "Nintendo";
    out->choice_ptrs[2] = "Xbox";
    out->choice_ptrs[3] = "PlayStation";
    out->choices = out->choice_ptrs;
    out->nchoices = 4;
}

static void fmt_controls_footer(const OptContext *ctx, OptResolvedMeta *out) {
    (void)ctx;
#ifdef OPT_MOBILE
    out->label = "Open or close it: the menu button at the top right, a controller's Home button, or Minus + Plus together. "
                 "Switch tabs: L / R.";
#else
    out->label = "Open or close it: F1 or Esc, a controller's Home / Xbox / PlayStation button, or Back + Start. Switch tabs: "
                 "L / R (Q / E). Back: B (Esc). Full screen: F11 or Alt+Enter.";
#endif
}

static bool pred_in_sm35(const OptContext *ctx) { return ctx && ctx->in_sm35 && ctx->in_sm35(); }
static bool pred_not_in_sm35(const OptContext *ctx) { return !pred_in_sm35(ctx); }
static bool pred_sm35_play(const OptContext *ctx) {
    return !pred_in_sm35(ctx) && ctx && ctx->sm35_installed && ctx->sm35_installed();
}
static bool pred_sm35_setup(const OptContext *ctx) {
    return !pred_in_sm35(ctx) && !(ctx && ctx->sm35_installed && ctx->sm35_installed());
}

// Fallback built-in preset list when a standalone caller omits sm35_server_count/sm35_server_info.
// Mirrors the 4 built-in presets in recomp/games/sm35/sm35_backend.c for headless unit tests.
typedef struct {
    const char *id, *label, *desc;
    bool supports_bots, supports_custom_host, offline_practice_default;
} Sm35FallbackSpec;

static const Sm35FallbackSpec k_sm35_fallback[] = {
    {"local_bots", "Local Bots (Offline)",
     "In-process bros35-server on 127.0.0.1 with 34 bots and ghost run replay. Zero internet required.",
     false, false, true},
    {"bros35_public", "bros35 Public Server",
     "Live 35-Player Battle on the public bros35 server (plain WebSocket). Auto falls back to Local Bots.",
     true, false, true},
    {"bros35_custom", "Custom bros35 Server",
     "Self-hosted bros35-server on your LAN or cloud (host[:port], plain WebSocket).",
     true, true, true},
    {"community_nex", "Custom Community Server (NEX/TLS)",
     "Third-party NEX + Eagle private server over TLS (configure host in Server Address or sm35_servers.ini).",
     false, true, false},
};

static int sm35_srv_count(const OptContext *ctx) {
    if (ctx && ctx->sm35_server_count && ctx->sm35_server_info) return ctx->sm35_server_count();
    return (int)(sizeof k_sm35_fallback / sizeof k_sm35_fallback[0]);
}

static bool sm35_srv_info(const OptContext *ctx, int idx, const char **id_out, const char **label_out,
                          const char **desc_out, bool *supports_bots_out, bool *supports_custom_host_out,
                          bool *offline_practice_default_out) {
    if (ctx && ctx->sm35_server_count && ctx->sm35_server_info) {
        return ctx->sm35_server_info(idx, id_out, label_out, desc_out, supports_bots_out, supports_custom_host_out,
                                     offline_practice_default_out);
    }
    int n = (int)(sizeof k_sm35_fallback / sizeof k_sm35_fallback[0]);
    if (idx < 0 || idx >= n) return false;
    const Sm35FallbackSpec *s = &k_sm35_fallback[idx];
    if (id_out) *id_out = s->id;
    if (label_out) *label_out = s->label;
    if (desc_out) *desc_out = s->desc;
    if (supports_bots_out) *supports_bots_out = s->supports_bots;
    if (supports_custom_host_out) *supports_custom_host_out = s->supports_custom_host;
    if (offline_practice_default_out) *offline_practice_default_out = s->offline_practice_default;
    return true;
}

static int sm35_active_srv_idx(const OptContext *ctx) {
    int n = sm35_srv_count(ctx);
    if (n > 32) n = 32;  // matches SM35_MAX_PRESETS
    int dflt = 0;
    for (int i = 0; i < n; i++) {
        const char *id = NULL;
        if (!sm35_srv_info(ctx, i, &id, NULL, NULL, NULL, NULL, NULL) || !id) continue;
        if (!strcmp(id, g_settings.sm35_server)) return i;
        if (!strcmp(id, "bros35_public")) dflt = i;
    }
    return dflt;
}

static bool pred_sm35_supports_bots(const OptContext *ctx) {
    bool bots = false;
    return sm35_srv_info(ctx, sm35_active_srv_idx(ctx), NULL, NULL, NULL, &bots, NULL, NULL) && bots;
}

static bool pred_sm35_supports_custom_host(const OptContext *ctx) {
    bool custom = false;
    return sm35_srv_info(ctx, sm35_active_srv_idx(ctx), NULL, NULL, NULL, NULL, &custom, NULL) && custom;
}

static bool en_sm35_match_wait(const OptContext *ctx) {
    (void)ctx;
    return g_settings.sm35_bot_matches != 1;
}

static int get_sm35_server_idx(const OptContext *ctx) {
    return sm35_active_srv_idx(ctx);
}

static void set_sm35_server_idx(const OptContext *ctx, int idx) {
    const char *id = NULL;
    if (sm35_srv_info(ctx, idx, &id, NULL, NULL, NULL, NULL, NULL) && id && id[0]) {
        snprintf(g_settings.sm35_server, sizeof g_settings.sm35_server, "%s", id);
    }
}

static void fmt_sm35_server(const OptContext *ctx, OptResolvedMeta *out) {
    int n = sm35_srv_count(ctx);
    int cap = (int)(sizeof out->choice_ptrs / sizeof out->choice_ptrs[0]);
    if (n > cap) n = cap;
    if (n < 0) n = 0;
    int active = sm35_active_srv_idx(ctx);
    const char *active_desc = NULL;
    int dflt = 0;
    for (int i = 0; i < n; i++) {
        const char *id = NULL, *lbl = NULL, *desc = NULL;
        sm35_srv_info(ctx, i, &id, &lbl, &desc, NULL, NULL, NULL);
        out->choice_ptrs[i] = lbl ? lbl : (id ? id : "");
        if (id && !strcmp(id, "bros35_public")) dflt = i;
        if (i == active) active_desc = desc;
    }
    out->choices = out->choice_ptrs;
    out->nchoices = n;
    out->def_int = dflt;
    if (pred_in_sm35(ctx)) out->tag = "Restart";
    if (active_desc && active_desc[0]) {
        if (pred_in_sm35(ctx))
            snprintf(out->buf_desc, sizeof out->buf_desc, "%s\n\nApplies after restarting Super Mario Bros. 35.",
                     active_desc);
        else
            snprintf(out->buf_desc, sizeof out->buf_desc, "%s", active_desc);
        out->desc = out->buf_desc;
    }
}

static void fmt_sm35_restart_tag(const OptContext *ctx, OptResolvedMeta *out) {
    if (pred_in_sm35(ctx)) out->tag = "Restart";
}

static void on_sm35_play(const OptContext *ctx) {
    if (ctx && ctx->request_game_switch) ctx->request_game_switch(GAME_KIND_SM35);
}

static void on_sm35_return(const OptContext *ctx) {
    if (ctx && ctx->request_game_switch) ctx->request_game_switch(GAME_KIND_SMM2);
}

static void on_sm35_setup(const OptContext *ctx) {
    if (ctx && ctx->request_sm35_setup) ctx->request_sm35_setup();
}

static void on_sm35_server_change(const OptContext *ctx) {
    if (ctx && ctx->sm35_server_changed) ctx->sm35_server_changed(g_settings.sm35_server);
}

static void on_sm35_config_change(const OptContext *ctx) {
    if (ctx && ctx->sm35_config_changed) ctx->sm35_config_changed();
}

static void on_sm35_player_name_change(const OptContext *ctx) {
    (void)ctx;
    char tmp[sizeof g_settings.sm35_player_name];
    settings_utf8_truncate(tmp, sizeof tmp, g_settings.sm35_player_name, 10);
    snprintf(g_settings.sm35_player_name, sizeof g_settings.sm35_player_name, "%s", tmp[0] ? tmp : "Player");
}

static bool pred_has_mods(const OptContext *ctx) {
    return !pred_in_sm35(ctx) && ctx && ctx->has_mods && ctx->has_mods();
}
static bool pred_has_online(const OptContext *ctx) {
    return !pred_in_sm35(ctx) && ctx &&
           ((ctx->online_rows_available && ctx->online_rows_available()) ||
            (ctx->launcher_has_settings && ctx->launcher_has_settings()));
}

// ---- choice tables
static const char *const k_fits[] = {"Whole", "Zoom", "Fill"};
static const char *const k_bg_fills[] = {"Repeat", "Zoomed", "Mirrored"};
static const char *const k_low_areas[] = {"Fade to black", "Show background"};
static const char *const k_aa[] = {"Off", "SMAA"};
#ifdef __APPLE__
static const char *const k_fg[] = {"Off", "120 fps", "120 fps (replay)"};
enum { k_nfg = 3 };
#else
static const char *const k_fg[] = {"Off", "120 fps"};
enum { k_nfg = 2 };
#endif
#ifndef __APPLE__
static const char *const k_pacing[] = {"Low latency", "V-Sync"};
#endif
static const char *const k_rumble_strengths[] = {"Low", "Medium", "High"};
static const char *const k_sm35_bot_modes[] = {"Auto", "Always bots", "Players only"};
#ifdef GAME_LA_SETTINGS
static const char *const k_aspects[] = {"Unlocked", "Original 16:9"};
#endif

// ---- static registry table (all 6 tabs matching menu.mm 1:1)
static const OptDesc kStaticItems[] = {
    // ======================== GAME (5) ========================
    {.id = "game.sec_game", .tab = OPT_TAB_GAME, .kind = OPT_SECTION, .order = 10, .label = "Game"},
    {.id = "game.language", .tab = OPT_TAB_GAME, .kind = OPT_CHOICE, .order = 20, .label = "Language",
     .hint = "The game's text language.", .tag = "Restart",
     .desc = "The game's text language, as its own system setting. Auto: this device's language where the "
             "game has it, else English. Applies when the game restarts (Restart game, below).",
     .format_meta = fmt_language,
     .bind.c = {.value = &g_settings.language, .n = N_LANGUAGES, .def = LANG_AUTO, .wrap = true},
     .save_on_change = true},
    {.id = "game.skip_intro", .tab = OPT_TAB_GAME, .kind = OPT_TOGGLE, .order = 30, .label = "Skip logos at start",
     .hint = "Straight to the title screen when the game starts.",
     .desc = "Skips the opening logos and goes straight to the title screen when the game starts.",
     .bind.t = {.value = &g_settings.skip_intro, .def = false},
     .save_on_change = true},
    {.id = "game.sec_other", .tab = OPT_TAB_GAME, .kind = OPT_SECTION, .order = 40,
     .label = "Where are the other settings?"},
    {.id = "game.jump_mods", .tab = OPT_TAB_GAME, .kind = OPT_BUTTON, .order = 50, .label = "Mods",
     .hint = "100 Mario, quick retry, SMM1 features and co-op: the Mods tab.",
     .desc = "100 Mario Challenge, quick retry, SMM1's features, co-op and the mods you add are on the Mods tab.",
     .visible = pred_has_mods, .bind.jump = {.target_tab = OPT_TAB_MODS, .has_target = true}},
    {.id = "game.jump_online", .tab = OPT_TAB_GAME, .kind = OPT_BUTTON, .order = 60, .label = "Online",
     .hint = "The online service, its domain and token, the offline course pack.",
     .desc = "The online service (OpenCourse World or your own server), its domain and token, and the "
             "offline course pack are on the Online tab.",
     .visible = pred_has_online, .bind.jump = {.target_tab = OPT_TAB_ONLINE, .has_target = true}},
    {.id = "game.jump_advanced", .tab = OPT_TAB_GAME, .kind = OPT_BUTTON, .order = 70, .label = "Advanced",
     .hint = "Graphics, shaders, preload, word filter, version.",
     .desc = "Graphics, shader preparation, the FPS counter, reverb, course preloading, the word "
             "filter, broken courses and the version are on the Advanced tab.",
     .bind.jump = {.target_tab = OPT_TAB_ADVANCED, .has_target = true}},

    // ======================== SCREEN & SOUND (0) ========================
    {.id = "screen.sec_picture", .tab = OPT_TAB_SCREEN, .kind = OPT_SECTION, .order = 10, .label = "Picture"},
#ifdef GAME_LA_SETTINGS
    {.id = "screen.aspect", .tab = OPT_TAB_SCREEN, .kind = OPT_CHOICE, .order = 15, .label = "Aspect ratio",
     .desc = "Unlocked: the view fills the window, so wider (or taller) windows show more of the island - up to "
             "ultrawide; houses and dungeons keep their framing. Original 16:9: the game's own framing, with bars.",
     .bind.c = {.value = &g_settings.aspect, .names = k_aspects, .n = 2, .def = ASPECT_UNLOCKED, .wrap = true}},
#endif
    {.id = "screen.fit", .tab = OPT_TAB_SCREEN, .kind = OPT_CHOICE, .order = 20, .label = "Picture fit",
     .hint = "For screens that aren't 16:9: bars, halfway, or cropped.",
     .desc = "For screens that aren't 16:9 (iPad, the Surface Duo's inner display, 16:10 Macs). Whole: the whole "
             "picture, with black bars. Fill: no bars - the picture is enlarged to cover the screen (never "
             "stretched) and its edges are cut off, so the HUD's corners and the Course Maker's side menus can "
             "be cut. Zoom: halfway between the two.",
     .bind.c = {.value = &g_settings.screen_fit, .names = k_fits, .n = N_FITS, .def = FIT_FIT, .wrap = true}},
    {.id = "screen.native_view", .tab = OPT_TAB_SCREEN, .kind = OPT_TOGGLE, .order = 30,
     .label = "Wide view (experimental)",
     .hint = "Courses in your screen's own shape instead of 16:9 with bars.",
     .desc = "For screens that aren't 16:9: the course is shown in your screen's own shape instead of a 16:9 "
             "picture with bars - more of the course, nothing stretched (the Switch's view is always inside it). "
             "All course play (any course, Endless and 100 Mario, local co-op) and the title screen; menus "
             "and the Course Maker stay 16:9. Areas smaller than the view get bars on that side only. Picture "
             "fit (Zoom / Fill) doesn't apply while it's showing. Always 16:9 in online multiplayer (every "
             "player must see the same course) and in recordings, replays and the benchmark.",
     .visible = pred_native_view_supported,
     .bind.t = {.value = &g_settings.native_view, .def = false}},
    {.id = "screen.bg_fill", .tab = OPT_TAB_SCREEN, .kind = OPT_CHOICE, .order = 40, .label = "Background fill",
     .hint = "Wide view: what fills the rows past a flat background's art.",
     .desc = "Super Mario Bros., Super Mario Bros. 3 and Super Mario World backgrounds are drawn for the "
             "Switch's 16:9 view, so the extra rows Wide view shows above or below them repeat the art. "
             "Zoomed (the default): the background enlarged to the picture's height, its pixels kept even (its "
             "sides cut off a little; it scrolls as fast as on the Switch). Repeat: as the game "
             "draws it. Mirrored: the art mirrored at its edge. Areas that stop low: see Top of low areas. "
             "New Super Mario Bros. U and Super Mario 3D World backgrounds aren't changed.",
     .visible = pred_native_view_on,
     .bind.c = {.value = &g_settings.bg_fill, .names = k_bg_fills, .n = N_BGFILL, .def = BGFILL_ZOOM, .wrap = true}},
    {.id = "screen.low_area", .tab = OPT_TAB_SCREEN, .kind = OPT_CHOICE, .order = 50, .label = "Top of low areas",
     .hint = "Wide view: the rows above an area that stops low.",
     .desc = "Some areas (and title screens) stop low: on the Switch the view never goes above a line 14 "
             "blocks up. Wide view shows the rows above that line. Show background (the default): they show the "
             "background, filled as Background fill says (in New Super Mario Bros. U and Super Mario 3D World: "
             "as the game draws it). Fade to black: they fade to black, as before.",
     .visible = pred_native_view_on,
     .bind.c = {.value = &g_settings.low_area, .names = k_low_areas, .n = N_LOWAREA, .def = LOWAREA_SHOW, .wrap = true}},
    {.id = "screen.touch_in_bars", .tab = OPT_TAB_SCREEN, .kind = OPT_TOGGLE, .order = 60,
     .label = "Touch controls in the bars",
     .hint = "The on-screen controller goes into the bars when they're big enough.",
     .desc = "When the picture has black bars beside it (Picture fit Whole or Zoom on an iPad, the Surface Duo's "
             "inner display, an ultrawide screen) and they're big enough, the on-screen controller goes into them "
             "instead of over the game (while Wide view is on it's always over the game). Off: always over the game.",
     .bind.t = {.value = &g_settings.touch_in_bars, .def = true}},
    {.id = "screen.fullscreen", .tab = OPT_TAB_SCREEN, .kind = OPT_TOGGLE, .order = 70, .label = "Full screen",
     .hint = "Also F11, Alt+Enter or Cmd+Ctrl+F.",
     .desc = "Fills the screen. Also: F11, Alt+Enter or Cmd+Ctrl+F.",
     .visible = pred_desktop,
     .bind.t = {.value = &g_settings.fullscreen, .def = false},
     .on_change = on_fullscreen_change},
    {.id = "screen.sec_sound", .tab = OPT_TAB_SCREEN, .kind = OPT_SECTION, .order = 80, .label = "Sound"},
    {.id = "screen.volume", .tab = OPT_TAB_SCREEN, .kind = OPT_SLIDER, .order = 90, .label = "Volume",
     .hint = "100% is the game's own level.",
     .desc = "The game's volume. 100% is the game's own level; above it, louder.",
     .bind.sl = {.get = get_volume_pct, .set = set_volume_pct, .lo = 0, .hi = 200, .step = 5, .def = 100, .fmt = "%g%%"}},
    {.id = "screen.mute_bg", .tab = OPT_TAB_SCREEN, .kind = OPT_TOGGLE, .order = 100, .label = "Mute in background",
     .hint = "Silent while another window is in front.",
     .desc = "Silences the game while its window is not in front (another app has focus, or it is minimized) or "
             "the app is in the background. The game keeps running; the sound fades back when you return.",
     .visible = pred_desktop,
     .bind.t = {.value = &g_settings.mute_in_background, .def = false}},
    {.id = "screen.sec_menu", .tab = OPT_TAB_SCREEN, .kind = OPT_SECTION, .order = 110, .label = "Menu"},
    {.id = "screen.theme", .tab = OPT_TAB_SCREEN, .kind = OPT_CHOICE, .order = 120, .label = "Menu style",
     .hint = "The look of this menu.",
     .desc = "The colours of this menu. Default: forest green and gold. NES: the 8-bit look of NES.css - dark "
             "panels, thick white borders, square edges and stepped corners.\n\n"
             "Styled after https://nostalgic-css.github.io/NES.css/",
     .bind.c = {.value = &g_settings.theme, .names = g_theme_names, .n = N_THEMES, .def = THEME_DEFAULT, .wrap = true}},

    // ======================== CONTROLS (8) ========================
    {.id = "controls.order_page", .tab = OPT_TAB_CONTROLS, .kind = OPT_CUSTOM_WIDGET, .order = 5,
     .label = "Controller order", .visible = pred_pad_order, .bind.w = {.widget = OPT_WIDGET_CONTROLS_ORDER}},
    {.id = "controls.sec_buttons", .tab = OPT_TAB_CONTROLS, .kind = OPT_SECTION, .order = 10, .label = "Buttons",
     .visible = pred_not_pad_order},
    {.id = "controls.prompts", .tab = OPT_TAB_CONTROLS, .kind = OPT_CHOICE, .order = 20, .label = "Button icons",
     .hint = "Which button pictures the game shows.",
     .desc = "The button pictures in the game's own prompts. Auto: the kind of the controller you use.",
     .visible = pred_not_pad_order, .format_meta = fmt_prompts,
     .bind.c = {.value = &g_settings.prompts, .n = 4, .def = PROMPTS_AUTO, .wrap = true},
     .save_on_change = true},
    {.id = "controls.pads_from_p2", .tab = OPT_TAB_CONTROLS, .kind = OPT_TOGGLE, .order = 30,
     .label = "Controllers start at player 2",
     .hint = "Keyboard and touch are player 1; controllers player 2 on.",
     .desc = "The keyboard and the on-screen controls are player 1, and every controller is the next player "
             "(player 2, 3, 4), for local multiplayer with a keyboard and one controller. Off: the first "
             "controller is player 1's too.",
     .visible = pred_not_pad_order,
     .bind.t = {.value = &g_settings.pads_from_p2, .def = false},
     .save_on_change = true, .on_change = on_pads_from_p2_change},
    {.id = "controls.menu_ab_swap", .tab = OPT_TAB_CONTROLS, .kind = OPT_TOGGLE, .order = 40,
     .label = "A and B swapped in menus",
     .hint = "In menus, the bottom button confirms (the Xbox habit).",
     .desc = "In the game's menus and this one, a controller's A and B trade places from where they are bound: "
             "with the default bindings the bottom button confirms and the right one goes back (the Xbox "
             "habit). While playing a course they stay as set below. The title screen counts as a menu, and so "
             "does the Course Maker while editing.",
     .visible = pred_not_pad_order,
     .bind.t = {.value = &g_settings.menu_ab_swap, .def = false},
     .save_on_change = true},
    {.id = "controls.bindings", .tab = OPT_TAB_CONTROLS, .kind = OPT_CUSTOM_WIDGET, .order = 50, .label = "Bindings",
     .visible = pred_not_pad_order, .bind.w = {.widget = OPT_WIDGET_CONTROLS_BINDINGS}},
    {.id = "controls.sec_sticks", .tab = OPT_TAB_CONTROLS, .kind = OPT_SECTION, .order = 60, .label = "Sticks",
     .visible = pred_not_pad_order},
    {.id = "controls.deadzone_l", .tab = OPT_TAB_CONTROLS, .kind = OPT_INT, .order = 70,
     .label = "Left stick dead zone",
     .hint = "Raise it if the stick drifts.",
     .desc = "Ignores small left stick movement, on every controller. Raise it if the stick drifts.",
     .visible = pred_not_pad_order,
     .bind.iv = {.value = &g_settings.stick_deadzone_l, .lo = 0, .hi = 30, .step = 1, .def = 0, .fmt = "%d%%",
                 .lo_name = "Off"},
     .save_on_change = true},
    {.id = "controls.deadzone_r", .tab = OPT_TAB_CONTROLS, .kind = OPT_INT, .order = 80,
     .label = "Right stick dead zone",
     .hint = "Raise it if the stick drifts.",
     .desc = "Ignores small right stick movement, on every controller. Raise it if the stick drifts.",
     .visible = pred_not_pad_order,
     .bind.iv = {.value = &g_settings.stick_deadzone_r, .lo = 0, .hi = 30, .step = 1, .def = 0, .fmt = "%d%%",
                 .lo_name = "Off"},
     .save_on_change = true},
    {.id = "controls.stick_preview", .tab = OPT_TAB_CONTROLS, .kind = OPT_CUSTOM_WIDGET, .order = 90,
     .label = "Stick preview",
     .visible = pred_not_pad_order, .bind.w = {.widget = OPT_WIDGET_STICK_PREVIEW}},
    {.id = "controls.stick_note", .tab = OPT_TAB_CONTROLS, .kind = OPT_HINT_NOTE, .order = 100,
     .label = "Cross: the stick. Dot: what the game gets. Circle: the dead zone.",
     .visible = pred_not_pad_order},
    {.id = "controls.sec_rumble", .tab = OPT_TAB_CONTROLS, .kind = OPT_SECTION, .order = 110, .label = "Rumble",
     .visible = pred_not_pad_order},
    {.id = "controls.rumble", .tab = OPT_TAB_CONTROLS, .kind = OPT_TOGGLE, .order = 120, .label = "Rumble",
     .hint = "The controller vibrates when the game does.",
     .desc = "The game's vibration (a Switch controller's HD rumble) on your controllers' motors, for every "
             "player. Controllers without rumble, the keyboard and touch don't vibrate.",
     .visible = pred_not_pad_order,
     .bind.t = {.value = &g_settings.rumble, .def = true},
     .save_on_change = true},
    {.id = "controls.rumble_strength", .tab = OPT_TAB_CONTROLS, .kind = OPT_CHOICE, .order = 130,
     .label = "Rumble strength",
     .hint = "How strongly the controllers vibrate.",
     .desc = "How strongly the controllers vibrate. Low suits a controller with strong motors.",
     .visible = pred_not_pad_order, .enabled = en_rumble_strength,
     .bind.c = {.value = &g_settings.rumble_strength, .names = k_rumble_strengths, .n = 3, .def = 1, .wrap = false},
     .save_on_change = true},
    {.id = "controls.sec_menu", .tab = OPT_TAB_CONTROLS, .kind = OPT_SECTION, .order = 140, .label = "This menu",
     .visible = pred_not_pad_order},
    {.id = "controls.menu_note", .tab = OPT_TAB_CONTROLS, .kind = OPT_HINT_NOTE, .order = 150,
     .label = "", .visible = pred_not_pad_order, .format_meta = fmt_controls_footer},

    // ======================== ONLINE (3) ========================
    {.id = "online.service", .tab = OPT_TAB_ONLINE, .kind = OPT_CUSTOM_WIDGET, .order = 10, .label = "Online service",
     .bind.w = {.widget = OPT_WIDGET_ONLINE_SERVICE}},
    {.id = "online.course_source", .tab = OPT_TAB_ONLINE, .kind = OPT_CUSTOM_WIDGET, .order = 20, .label = "100 Mario courses",
     .bind.w = {.widget = OPT_WIDGET_COURSE_SOURCE}},
    {.id = "online.course_pack", .tab = OPT_TAB_ONLINE, .kind = OPT_CUSTOM_WIDGET, .order = 30, .label = "Offline courses",
     .bind.w = {.widget = OPT_WIDGET_COURSE_PACK}},
    {.id = "online.launcher_updates", .tab = OPT_TAB_ONLINE, .kind = OPT_CUSTOM_WIDGET, .order = 40, .label = "App updates",
     .bind.w = {.widget = OPT_WIDGET_LAUNCHER_UPDATES}},

    // ======================== MODS (2) ========================
    {.id = "mods.browser", .tab = OPT_TAB_MODS, .kind = OPT_CUSTOM_WIDGET, .order = 10, .label = "Mods",
     .bind.w = {.widget = OPT_WIDGET_MODS_BROWSER}},

    // ======================== ADVANCED (6) ========================
    {.id = "advanced.sec_gfx", .tab = OPT_TAB_ADVANCED, .kind = OPT_SECTION, .order = 10, .label = "Graphics"},
    {.id = "advanced.res_mode", .tab = OPT_TAB_ADVANCED, .kind = OPT_CHOICE, .order = 20,
     .label = "Internal resolution", .hint = "How sharp the game renders.", .format_meta = fmt_res,
     .bind.c = {.get = get_res_idx, .set = set_res_idx, .names = k_res_names, .n = k_nres, .def = k_res_match_idx,
                .wrap = false}},
    {.id = "advanced.upscaler", .tab = OPT_TAB_ADVANCED, .kind = OPT_CHOICE, .order = 30,
     .label = "Upscaler", .hint = "How a lower resolution is scaled up.",
     .enabled = en_upscaler, .format_meta = fmt_upscaler,
     .bind.c = {.get = get_upscaler_idx, .set = set_upscaler_idx, .n = 2, .def = 1, .wrap = true}},
    {.id = "advanced.antialias", .tab = OPT_TAB_ADVANCED, .kind = OPT_CHOICE, .order = 40,
     .label = "Anti-aliasing", .hint = "Smooths jagged edges.",
     .desc = "Smooths jagged edges of the game image before it is scaled to the window. SMAA: finds the edges and "
             "blends only along them, so textures stay sharp. Most useful at a lower internal resolution.",
     .bind.c = {.value = &g_settings.antialias, .names = k_aa, .n = 2, .def = AA_OFF, .wrap = true}},
    {.id = "advanced.frame_gen", .tab = OPT_TAB_ADVANCED, .kind = OPT_CHOICE, .order = 50,
     .label = "Frame generation", .hint = "A made-up frame between real ones, for 120 Hz screens.",
     .desc = "Adds a generated frame between each pair of real frames for 120 fps on 120 Hz displays (ProMotion, "
             "high-refresh monitors). The game itself still runs at 60. Adds a little input lag; fast motion may show "
             "small artifacts. Replay (experimental): the game draws the in-between frame itself, with everything "
             "where it was half a frame earlier - no artifacts from guessing, but more work for the GPU. Does "
             "nothing on a 60 Hz display.",
     .bind.c = {.value = &g_settings.frame_gen, .names = k_fg, .n = k_nfg, .def = FRAMEGEN_OFF, .wrap = true}},
#ifndef __APPLE__
    {.id = "advanced.present", .tab = OPT_TAB_ADVANCED, .kind = OPT_CHOICE, .order = 60,
     .label = "Frame pacing", .hint = "Try Low latency if a busy desktop slows the game.",
     .desc = "How finished frames reach the display. V-Sync: each frame waits for the display's next refresh, in "
             "order - the smoothest motion, and the default on Windows, where scrolling stuttered without it. Low "
             "latency: the newest frame is shown at each refresh, also without tearing, about a frame sooner; on "
             "some systems V-Sync lets a busy desktop slow the whole game down, so try this if it does.",
     .bind.c = {.value = &g_settings.present, .names = k_pacing, .n = 2, .def = PRESENT_DEFAULT, .wrap = true}},
#endif
    {.id = "advanced.sec_shaders", .tab = OPT_TAB_ADVANCED, .kind = OPT_SECTION, .order = 70, .label = "Shaders"},
    {.id = "advanced.shader_prep", .tab = OPT_TAB_ADVANCED, .kind = OPT_ACTION, .order = 80,
     .label = "Shader preparation", .hint = "Prepared in the background, so effects don't hitch.",
     .desc = "The game's shaders are prepared in the background while you play, so effects don't hitch the first "
             "time they appear. It takes a few minutes the first time, and again after an update; until it's "
             "done, the first time something appears it may hitch briefly. Once prepared, they're kept.",
     .format_meta = fmt_shader_prep, .bind.act = {.upper = true}},
    {.id = "advanced.ahead_fast", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 90,
     .label = "Prepare at full speed", .tag = "Next start",
     .hint = "Every CPU core: sooner, but the game may stutter meanwhile.",
     .desc = "Prepares the shaders with every CPU core and without pausing for the game. It finishes much sooner "
             "but can make the game stutter meanwhile: turn it on, wait at the title screen until Shader "
             "preparation says Prepared, then turn it off if you like. From the next start.",
     .bind.t = {.value = &g_settings.ahead_fast, .def = false}},
    {.id = "advanced.sec_onscreen", .tab = OPT_TAB_ADVANCED, .kind = OPT_SECTION, .order = 100, .label = "On screen"},
    {.id = "advanced.show_fps", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 110,
     .label = "Show FPS", .hint = "The frame rate in the top right corner.",
     .desc = "Shows the frame rate in the top right corner.",
     .bind.t = {.value = &g_settings.show_fps, .def = false}},
    {.id = "advanced.show_memory", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 120,
     .label = "Show memory use", .hint = "The app's memory use in the top right corner.",
     .desc = "Shows how much memory the app uses in the top right corner, once a second (on iPad and iPhone also how "
             "much iOS still allows before it closes the app).",
     .bind.t = {.value = &g_settings.show_memory, .def = false}},
    {.id = "advanced.sec_sound", .tab = OPT_TAB_ADVANCED, .kind = OPT_SECTION, .order = 130, .label = "Sound"},
    {.id = "advanced.reverb", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 140,
     .label = "Reverb", .hint = "The game's reverb effect.", .desc = "The game's reverb effect.",
     .bind.t = {.value = &g_settings.reverb, .def = true}},
    {.id = "advanced.movie_audio", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 150,
     .label = "Movie sound", .tag = "Next movie", .hint = "Sound in the game's movies.",
     .desc = "Sound in the game's movies. Applies the next time a movie starts.",
     .bind.t = {.value = &g_settings.movie_audio, .def = true}},
#ifdef GAME_LA_SETTINGS
    {.id = "advanced.blur_removal", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 155,
     .label = "Remove blur",
     .desc = "Turns off the tilt-shift blur at the top and bottom of the screen.",
     .bind.t = {.value = &g_settings.blur_removal, .def = false}},
    {.id = "advanced.hide_hero_icon", .tab = OPT_TAB_ADVANCED, .kind = OPT_TOGGLE, .order = 156,
     .label = "Hide Hero Mode icon",
     .desc = "Hides the Hero Mode emblem in the corner of the screen while playing a Hero Mode file.",
     .bind.t = {.value = &g_settings.hide_hero_icon, .def = false}},
#endif
    {.id = "advanced.mods_rows", .tab = OPT_TAB_ADVANCED, .kind = OPT_CUSTOM_WIDGET, .order = 160,
     .label = "Game advanced rows", .visible = pred_not_in_sm35, .bind.w = {.widget = OPT_WIDGET_MODS_ADVANCED}},
    {.id = "advanced.sec_about", .tab = OPT_TAB_ADVANCED, .kind = OPT_SECTION, .order = 170, .label = "About"},
    {.id = "advanced.version", .tab = OPT_TAB_ADVANCED, .kind = OPT_ACTION, .order = 180,
     .label = "Version", .hint = "Please include it in bug reports.",
     .desc = "This program's version (and build number, in an app). Please include it in bug reports.",
     .format_meta = fmt_version, .bind.act = {.upper = false}},

    // ======================== MARIO 35 (9) ========================
    {.id = "sm35.sec_launch", .tab = OPT_TAB_SM35, .kind = OPT_SECTION, .order = 10,
     .label = "Super Mario Bros. 35"},
    {.id = "sm35.play", .tab = OPT_TAB_SM35, .kind = OPT_BUTTON, .order = 20,
     .label = "Play Super Mario Bros. 35",
     .hint = "Switch straight into Super Mario Bros. 35.",
     .desc = "Restarts the runtime into Super Mario Bros. 35 using your configured server below.",
     .visible = pred_sm35_play, .on_activate = on_sm35_play},
    {.id = "sm35.setup", .tab = OPT_TAB_SM35, .kind = OPT_BUTTON, .order = 21,
     .label = "Set up Super Mario Bros. 35...",
     .hint = "Open the setup screen to add your SM35 v1.0.2 files.",
     .desc = "Returns to the setup screen so you can provide your Super Mario Bros. 35 v1.0.2 game files.",
     .visible = pred_sm35_setup, .on_activate = on_sm35_setup},
    {.id = "sm35.return_smm2", .tab = OPT_TAB_SM35, .kind = OPT_BUTTON, .order = 22,
     .label = "Return to Super Mario Maker 2",
     .hint = "Switch back to Super Mario Maker 2.",
     .desc = "Restarts the runtime back into Super Mario Maker 2.",
     .visible = pred_in_sm35, .on_activate = on_sm35_return},
    {.id = "sm35.sec_server", .tab = OPT_TAB_SM35, .kind = OPT_SECTION, .order = 30, .label = "Server"},
    {.id = "sm35.server", .tab = OPT_TAB_SM35, .kind = OPT_CHOICE, .order = 40, .label = "Server",
     .hint = "Built-in presets and entries from sm35_servers.ini.",
     .desc = "Select which Super Mario Bros. 35 server backend to connect to.",
     .format_meta = fmt_sm35_server,
     .bind.c = {.get = get_sm35_server_idx, .set = set_sm35_server_idx, .n = 4, .def = 1, .wrap = true},
     .save_on_change = true, .on_change = on_sm35_server_change},
    {.id = "sm35.custom_host", .tab = OPT_TAB_SM35, .kind = OPT_TEXT, .order = 50, .indent = 1,
     .label = "Server Address",
     .hint = "Host or host:port for the selected custom server.",
     .desc = "Address of your custom bros35-server or community NEX/TLS server (host or host:port).",
     .visible = pred_sm35_supports_custom_host, .format_meta = fmt_sm35_restart_tag,
     .bind.txt = {.buf = g_settings.sm35_custom_host, .cap = sizeof g_settings.sm35_custom_host,
                  .placeholder = "host:port"},
     .save_on_change = true, .on_change = on_sm35_config_change},
    {.id = "sm35.bot_matches", .tab = OPT_TAB_SM35, .kind = OPT_CHOICE, .order = 60, .indent = 1,
     .label = "Bot Matches",
     .hint = "Auto falls back to 34 local bots when matchmaking is empty or unreachable.",
     .desc = "Auto: wait for players, then fall back to local bots if unreachable. Always bots: skip the remote "
             "server and play 34 local bots immediately. Players only: never fall back to local bots.",
     .visible = pred_sm35_supports_bots, .format_meta = fmt_sm35_restart_tag,
     .bind.c = {.value = &g_settings.sm35_bot_matches, .names = k_sm35_bot_modes, .n = 3, .def = 0, .wrap = true},
     .save_on_change = true, .on_change = on_sm35_config_change},
    {.id = "sm35.match_wait", .tab = OPT_TAB_SM35, .kind = OPT_INT, .order = 70, .indent = 1,
     .label = "Wait for Players",
     .hint = "Seconds to wait for human players before starting with bots.",
     .desc = "How long (5 to 60 seconds) a bros35 matchmaking lobby waits for other players before starting.",
     .visible = pred_sm35_supports_bots, .enabled = en_sm35_match_wait,
     .bind.iv = {.value = &g_settings.sm35_match_wait, .lo = 5, .hi = 60, .step = 5, .def = 30, .fmt = "%d s"},
     .save_on_change = true, .on_change = on_sm35_config_change},
    {.id = "sm35.sec_profile", .tab = OPT_TAB_SM35, .kind = OPT_SECTION, .order = 80,
     .label = "Offline & Profile"},
    {.id = "sm35.practice_offline", .tab = OPT_TAB_SM35, .kind = OPT_TOGGLE, .order = 90,
     .label = "Practice Offline",
     .hint = "Unlock every course and skip server login in Course Practice.",
     .desc = "When enabled, Course Practice unlocks all 32 courses locally and skips the network check and server "
             "login. Turn off if your selected community server hosts online Course Practice.",
     .bind.t = {.value = &g_settings.sm35_practice_offline, .def = true},
     .save_on_change = true},
    {.id = "sm35.player_name", .tab = OPT_TAB_SM35, .kind = OPT_TEXT, .order = 100,
     .label = "Player Name",
     .hint = "Shown in Super Mario Bros. 35 (up to 10 characters).",
     .desc = "Nickname served to Super Mario Bros. 35 (truncated cleanly to 10 UTF-8 characters). Overridden by "
             "RECOMP_USER_NAME when set.",
     .bind.txt = {.buf = g_settings.sm35_player_name, .cap = sizeof g_settings.sm35_player_name,
                  .placeholder = "Player"},
     .save_on_change = true, .on_change = on_sm35_player_name_change},
};

// ---- dynamic registration table (future runtime / game options)
#define MAX_DYN_ITEMS 64
static pthread_mutex_t g_dyn_lock = PTHREAD_MUTEX_INITIALIZER;
static OptDesc g_dyn[MAX_DYN_ITEMS];
static int g_ndyn;

bool options_register_item(const OptDesc *desc) {
    if (!desc || !desc->id || !desc->id[0] || !desc->label) return false;
    pthread_mutex_lock(&g_dyn_lock);
    if (g_ndyn >= MAX_DYN_ITEMS) {
        pthread_mutex_unlock(&g_dyn_lock);
        return false;
    }
    const int nstat = (int)(sizeof kStaticItems / sizeof kStaticItems[0]);
    for (int i = 0; i < nstat; i++) {
        if (kStaticItems[i].id && strcmp(kStaticItems[i].id, desc->id) == 0) {
            pthread_mutex_unlock(&g_dyn_lock);
            return false;
        }
    }
    for (int i = 0; i < g_ndyn; i++) {
        if (g_dyn[i].id && strcmp(g_dyn[i].id, desc->id) == 0) {
            pthread_mutex_unlock(&g_dyn_lock);
            return false;
        }
    }
    g_dyn[g_ndyn++] = *desc;
    pthread_mutex_unlock(&g_dyn_lock);
    return true;
}

void options_clear_dynamic_items(void) {
    pthread_mutex_lock(&g_dyn_lock);
    g_ndyn = 0;
    pthread_mutex_unlock(&g_dyn_lock);
}

bool options_tab_visible(OptTabId tab, const OptContext *ctx) {
    if (tab == OPT_TAB_MODS) return pred_has_mods(ctx);
    if (tab == OPT_TAB_ONLINE) return pred_has_online(ctx);
    return true;
}

typedef struct {
    const OptDesc *d;
    int seq;
} SortEntry;

static int cmp_entry(const void *a, const void *b) {
    const SortEntry *ea = (const SortEntry *)a, *eb = (const SortEntry *)b;
    if (ea->d->order != eb->d->order) return ea->d->order < eb->d->order ? -1 : 1;
    return ea->seq < eb->seq ? -1 : (ea->seq > eb->seq ? 1 : 0);
}

static int collect_tab(OptTabId tab, const OptContext *ctx, SortEntry *out, int cap, OptDesc *dyn_snap, int *ndyn_out) {
    int n = 0, seq = 0;
    const int nstat = (int)(sizeof kStaticItems / sizeof kStaticItems[0]);
    for (int i = 0; i < nstat && n < cap; i++) {
        if (kStaticItems[i].tab != tab) continue;
        if (kStaticItems[i].visible && !kStaticItems[i].visible(ctx)) continue;
        out[n++] = (SortEntry){&kStaticItems[i], seq++};
    }
    pthread_mutex_lock(&g_dyn_lock);
    int ndyn = g_ndyn < MAX_DYN_ITEMS ? g_ndyn : MAX_DYN_ITEMS;
    if (ndyn > 0) memcpy(dyn_snap, g_dyn, (size_t)ndyn * sizeof(OptDesc));
    pthread_mutex_unlock(&g_dyn_lock);
    *ndyn_out = ndyn;
    for (int i = 0; i < ndyn && n < cap; i++) {
        if (dyn_snap[i].tab != tab) continue;
        if (dyn_snap[i].visible && !dyn_snap[i].visible(ctx)) continue;
        out[n++] = (SortEntry){&dyn_snap[i], seq++};
    }
    qsort(out, (size_t)n, sizeof out[0], cmp_entry);
    return n;
}

static void resolve_meta(const OptDesc *d, const OptContext *ctx, OptResolvedMeta *m) {
    memset(m, 0, sizeof *m);
    m->label = d->label ? d->label : "";
    m->hint = d->hint;
    m->tag = d->tag;
    m->desc = d->desc;
    m->disabled = d->enabled ? !d->enabled(ctx) : false;
    switch (d->kind) {
    case OPT_CHOICE:
        m->choices = d->bind.c.names;
        m->nchoices = d->bind.c.n;
        m->def_int = d->bind.c.def;
        m->wrap = d->bind.c.wrap;
        break;
    case OPT_SLIDER:
        m->lo_f = d->bind.sl.lo;
        m->hi_f = d->bind.sl.hi;
        m->step_f = d->bind.sl.step;
        m->def_f = d->bind.sl.def;
        m->fmt = d->bind.sl.fmt;
        break;
    case OPT_INT:
        m->lo_i = d->bind.iv.lo;
        m->hi_i = d->bind.iv.hi;
        m->step_i = d->bind.iv.step;
        m->def_int = d->bind.iv.def;
        m->fmt = d->bind.iv.fmt;
        m->lo_name = d->bind.iv.lo_name;
        break;
    case OPT_ACTION:
        m->value = d->bind.act.value;
        m->upper = d->bind.act.upper;
        break;
    default: break;
    }
    if (d->format_meta) d->format_meta(ctx, m);
}

void options_enumerate_tab(OptTabId tab, const OptContext *ctx,
                           void (*cb)(const OptDesc *desc, const OptResolvedMeta *meta, void *user), void *user) {
    if (!cb) return;
    SortEntry list[256];
    OptDesc dyn_snap[MAX_DYN_ITEMS];
    int ndyn = 0;
    int n = collect_tab(tab, ctx, list, 256, dyn_snap, &ndyn);
    (void)ndyn;
    for (int i = 0; i < n; i++) {
        OptResolvedMeta m;
        resolve_meta(list[i].d, ctx, &m);
        cb(list[i].d, &m, user);
    }
}

static void apply_common_decorators(const OptDesc *d, const OptResolvedMeta *m, const OptPresenter *p, void *user) {
    if (m->tag && m->tag[0] && p->tag) p->tag(m->tag, user);
    if (m->hint && m->hint[0] && p->hint) p->hint(m->hint, user);
    if (m->disabled && p->disable_next) p->disable_next(user);
    if (d->indent && p->indent) p->indent(d->indent, user);
}

void options_render_tab(OptTabId tab, const OptContext *ctx, const OptPresenter *p, void *user) {
    if (!p) return;
    SortEntry list[256];
    OptDesc dyn_snap[MAX_DYN_ITEMS];
    int ndyn = 0;
    int n = collect_tab(tab, ctx, list, 256, dyn_snap, &ndyn);
    (void)ndyn;
    for (int i = 0; i < n; i++) {
        const OptDesc *d = list[i].d;
        OptResolvedMeta m;
        resolve_meta(d, ctx, &m);
        bool changed = false;
        switch (d->kind) {
        case OPT_SECTION:
            if (p->section) p->section(m.label, user);
            break;
        case OPT_HINT_NOTE:
            if (p->hint_note && m.label) p->hint_note(m.label, user);
            break;
        case OPT_CUSTOM_WIDGET:
            if (p->custom_widget) p->custom_widget(d->bind.w.widget, ctx, user);
            break;
        case OPT_TOGGLE: {
            if (!d->bind.t.value || !p->toggle) break;
            apply_common_decorators(d, &m, p, user);
            changed = p->toggle(m.label, d->bind.t.value, d->bind.t.def, m.desc, user);
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        }
        case OPT_CHOICE: {
            if (!p->choice || !m.choices || m.nchoices <= 0) break;
            int tmp = d->bind.c.get ? d->bind.c.get(ctx) : (d->bind.c.value ? *d->bind.c.value : 0);
            apply_common_decorators(d, &m, p, user);
            changed = p->choice(m.label, &tmp, m.choices, m.nchoices, m.def_int, m.desc, m.wrap, user);
            if (changed) {
                if (d->bind.c.set) d->bind.c.set(ctx, tmp);
                else if (d->bind.c.value) *d->bind.c.value = tmp;
            }
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        }
        case OPT_SLIDER: {
            if (!p->slider) break;
            float tmp = d->bind.sl.get ? d->bind.sl.get(ctx) : (d->bind.sl.value ? *d->bind.sl.value : 0.0f);
            apply_common_decorators(d, &m, p, user);
            changed = p->slider(m.label, &tmp, m.lo_f, m.hi_f, m.step_f, m.def_f, m.fmt, m.desc, user);
            if (changed) {
                if (d->bind.sl.set) d->bind.sl.set(ctx, tmp);
                else if (d->bind.sl.value) *d->bind.sl.value = tmp;
            }
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        }
        case OPT_INT: {
            if (!d->bind.iv.value || !p->int_row) break;
            apply_common_decorators(d, &m, p, user);
            changed = p->int_row(m.label, d->bind.iv.value, m.lo_i, m.hi_i, m.step_i, d->bind.iv.def, m.fmt, m.desc,
                                 m.lo_name, user);
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        }
        case OPT_BUTTON:
            if (!p->button) break;
            apply_common_decorators(d, &m, p, user);
            if (p->button(m.label, m.desc, user)) {
                if (d->bind.jump.has_target && ctx && ctx->request_tab)
                    ctx->request_tab(d->bind.jump.target_tab);
                if (d->on_activate) d->on_activate(ctx);
            }
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        case OPT_ACTION:
            if (!p->action) break;
            apply_common_decorators(d, &m, p, user);
            if (p->action(m.label, m.value ? m.value : "", m.desc, m.upper, user)) {
                if (d->on_activate) d->on_activate(ctx);
            }
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        case OPT_TEXT:
            if (!d->bind.txt.buf || !p->text) break;
            apply_common_decorators(d, &m, p, user);
            changed = p->text(m.label, d->bind.txt.buf, d->bind.txt.cap, d->bind.txt.placeholder, m.desc, user);
            if (d->indent && p->indent) p->indent(-d->indent, user);
            break;
        case OPT_DYNAMIC_GROUP:
            break;
        }
        if (changed) {
            if (m.tag && !strcmp(m.tag, "Restart")) options_mark_restart_needed(m.label);
            if (d->on_change) d->on_change(ctx);
            if (d->save_on_change) settings_save();
        }
    }
}
