// Unified declarative Option Registry (shared single source of truth for the F1 overlay, Start Screen Settings,
// and the GPU-rendered In-Game Options screen). Keep this header GUI-free so C unit tests compile cleanly.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OPT_TAB_PRELAUNCH = -1,
    OPT_TAB_SCREEN = 0,
    OPT_TAB_MODS = 2,
    OPT_TAB_ONLINE = 3,
    OPT_TAB_GAME = 5,
    OPT_TAB_ADVANCED = 6,
    OPT_TAB_CONTROLS = 8,
    OPT_TAB_SM35 = 9,
} OptTabId;

typedef enum {
    OPT_SURFACE_OVERLAY = 0,
    OPT_SURFACE_LAUNCHER = 1,
    OPT_SURFACE_INGAME = 2,
} OptSurface;

typedef enum {
    OPT_SECTION = 0,
    OPT_TOGGLE,
    OPT_CHOICE,
    OPT_SLIDER,
    OPT_INT,
    OPT_BUTTON,
    OPT_ACTION,
    OPT_TEXT,
    OPT_HINT_NOTE,
    OPT_CUSTOM_WIDGET,
    OPT_DYNAMIC_GROUP,
} OptKind;

typedef enum {
    OPT_WIDGET_NONE = 0,
    OPT_WIDGET_CONTROLS_BINDINGS,
    OPT_WIDGET_STICK_PREVIEW,
    OPT_WIDGET_CONTROLS_ORDER,
    OPT_WIDGET_ONLINE_SERVICE,
    OPT_WIDGET_COURSE_SOURCE,
    OPT_WIDGET_COURSE_PACK,
    OPT_WIDGET_MODS_BROWSER,
    OPT_WIDGET_LAUNCHER_UPDATES,
    OPT_WIDGET_LAUNCHER_FILES,
    OPT_WIDGET_MODS_ADVANCED,
} OptWidgetId;

typedef struct OptContext {
    bool in_game;
    bool desktop;
    bool touch;
    OptSurface surface;
    float scale;
    void (*request_tab)(int tab_id);
    void (*request_close)(void);
    void (*request_reboot)(int kind);
    void (*request_fullscreen_apply)(void);
    void (*notify_pads_reassign)(void);
    void (*render_scale)(float *sx, float *sy);
    double (*dynamic_scale_factor)(void);
    int (*pad_family)(void);
    bool (*native_view_supported)(void);
    const char *(*app_version)(void);
    void (*shader_ahead_status)(int *state, int *items);
    bool (*launcher_has_settings)(void);
    bool (*online_rows_available)(void);
    bool (*has_mods)(void);
    bool (*pad_order_active)(void);
    bool (*sm35_installed)(void);
    bool (*in_sm35)(void);
    void (*request_game_switch)(int kind);
    void (*request_sm35_setup)(void);
    int (*sm35_server_count)(void);
    bool (*sm35_server_info)(int index, const char **id_out, const char **label_out, const char **desc_out,
                             bool *supports_bots_out, bool *supports_custom_host_out,
                             bool *offline_practice_default_out);
    void (*sm35_server_changed)(const char *id);
    void (*sm35_config_changed)(void);
} OptContext;

typedef struct OptResolvedMeta {
    const char *label;
    const char *hint;
    const char *tag;
    const char *desc;
    const char *value;
    const char *lo_name;
    const char *fmt;
    const char *const *choices;
    int nchoices;
    int def_int;
    bool disabled;
    bool wrap;
    bool upper;
    float lo_f;
    float hi_f;
    float step_f;
    float def_f;
    int lo_i;
    int hi_i;
    int step_i;
    char buf_label[128];
    char buf_value[128];
    char buf_desc[1024];
    char buf_choice0[64];
    const char *choice_ptrs[32];
} OptResolvedMeta;

typedef struct OptDesc {
    const char *id;
    OptTabId tab;
    OptKind kind;
    int order;
    int indent;
    const char *label;
    const char *hint;
    const char *tag;
    const char *desc;
    bool (*visible)(const OptContext *ctx);
    bool (*enabled)(const OptContext *ctx);
    void (*format_meta)(const OptContext *ctx, OptResolvedMeta *out);
    union {
        struct {
            bool *value;
            bool def;
        } t;
        struct {
            int *value;
            int (*get)(const OptContext *ctx);
            void (*set)(const OptContext *ctx, int v);
            const char *const *names;
            int n;
            int def;
            bool wrap;
        } c;
        struct {
            float *value;
            float (*get)(const OptContext *ctx);
            void (*set)(const OptContext *ctx, float v);
            float lo, hi, step, def;
            const char *fmt;
        } sl;
        struct {
            int *value;
            int lo, hi, step, def;
            const char *fmt;
            const char *lo_name;
        } iv;
        struct {
            const char *value;
            bool upper;
        } act;
        struct {
            char *buf;
            size_t cap;
            const char *placeholder;
        } txt;
        struct {
            OptWidgetId widget;
        } w;
        struct {
            int target_tab;
            bool has_target;
        } jump;
    } bind;
    bool save_on_change;
    void (*on_change)(const OptContext *ctx);
    void (*on_activate)(const OptContext *ctx);
} OptDesc;

typedef struct OptPresenter {
    void (*section)(const char *title, void *user);
    void (*hint)(const char *hint, void *user);
    void (*tag)(const char *tag, void *user);
    void (*indent)(int step, void *user);
    void (*disable_next)(void *user);
    bool (*toggle)(const char *label, bool *v, bool def, const char *desc, void *user);
    bool (*choice)(const char *label, int *v, const char *const *names, int n, int def, const char *desc, bool wrap,
                   void *user);
    bool (*slider)(const char *label, float *v, float lo, float hi, float step, float def, const char *fmt,
                   const char *desc, void *user);
    bool (*int_row)(const char *label, int *v, int lo, int hi, int step, int def, const char *fmt, const char *desc,
                    const char *lo_name, void *user);
    bool (*button)(const char *label, const char *desc, void *user);
    bool (*action)(const char *label, const char *value, const char *desc, bool upper, void *user);
    bool (*text)(const char *label, char *buf, size_t cap, const char *placeholder, const char *desc, void *user);
    void (*hint_note)(const char *text, void *user);
    void (*custom_widget)(OptWidgetId widget, const OptContext *ctx, void *user);
} OptPresenter;

bool options_register_item(const OptDesc *desc);
void options_clear_dynamic_items(void);
bool options_tab_visible(OptTabId tab, const OptContext *ctx);
void options_enumerate_tab(OptTabId tab, const OptContext *ctx,
                           void (*cb)(const OptDesc *desc, const OptResolvedMeta *meta, void *user), void *user);
void options_render_tab(OptTabId tab, const OptContext *ctx, const OptPresenter *p, void *user);

void options_mark_restart_needed(const char *reason);
bool options_restart_needed(const char **reason_out);
void options_clear_restart_needed(void);
void options_close_active(void);

#ifdef __cplusplus
}
#endif
