// In-Game SMM2 Options screen and native Cmn_OptionWindow_00 entry button overlay.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef union SDL_Event SDL_Event;
struct ImFont;

typedef enum {
    UI_SFX_NONE = 0,
    UI_SFX_OPEN = 1,
    UI_SFX_CLOSE = 2,
    UI_SFX_MOVE = 3,
    UI_SFX_CONFIRM = 4,
    UI_SFX_TOGGLE = 5,
    UI_SFX_TAB = 6,
    UI_SFX_BACK = 7,
    UI_SFX_DENY = 8,
} GameUiSfx;

typedef struct {
    float x, y, w, h;
} IngameBtnRect;

typedef struct {
    bool open;
    bool btn_visible;
    bool ok_focused;
    bool btn_focused;
    bool zl_down;
    bool post_close_debounce;
    uint64_t debounce_deadline_ms;
    bool cancel_held;
    bool chord_l_down;
    bool chord_r_down;
    bool chord_minus_down;
    bool chord_fired;
} IngameInputState;

typedef enum {
    INGAME_EV_LEFT = 1,
    INGAME_EV_RIGHT = 2,
    INGAME_EV_UP = 3,
    INGAME_EV_DOWN = 4,
    INGAME_EV_CONFIRM = 5,
    INGAME_EV_CANCEL_DOWN = 6,
    INGAME_EV_CANCEL_UP = 7,
    INGAME_EV_ZL_DOWN = 8,
    INGAME_EV_ZL_UP = 9,
    INGAME_EV_F1_OR_GUIDE = 10,
} IngameLogicEventKind;

typedef enum {
    INGAME_ACT_PASS = 0,
    INGAME_ACT_CONSUME = 1,
    INGAME_ACT_OPENED = 2,
    INGAME_ACT_CLOSED = 3,
} IngameLogicAction;

// Pure layout & input-isolation logic (unit-tested in tools/test_ingame_options_logic.c)
IngameBtnRect ingame_btn_project_rect(float vis_x0, float vis_y0, float vis_x1, float vis_y1, float disp_w,
                                      float disp_h, float layout_cx, float layout_cy, float layout_w, float layout_h);
void ingame_logic_step_btn(IngameInputState *st, bool guest_visible, bool ok_focused, bool f1_open);
bool ingame_logic_btn_shown(const IngameInputState *st, bool f1_open);
bool ingame_logic_capturing(IngameInputState *st, uint64_t now_ms);
bool ingame_logic_btn_nav_active(const IngameInputState *st);
IngameLogicAction ingame_logic_event(IngameInputState *st, IngameLogicEventKind kind, uint64_t now_ms, bool f1_open,
                                     bool has_subpage_back);
IngameLogicAction ingame_logic_ptr_click(IngameInputState *st, const IngameBtnRect *rect, float px, float py,
                                         uint64_t now_ms, bool f1_open);
IngameLogicAction ingame_logic_touch_down(IngameInputState *st, const IngameBtnRect *rect, float norm_x, float norm_y,
                                          float disp_w, float disp_h, uint64_t now_ms, bool f1_open);
bool ingame_logic_pre_cancel_event(IngameInputState *st, bool is_down, bool is_up, uint64_t now_ms, bool f1_open);
IngameLogicAction ingame_logic_sm35_chord(IngameInputState *st, bool l_down, bool r_down, bool minus_down,
                                          bool in_sm35, uint64_t now_ms, bool f1_open);
void ingame_logic_close(IngameInputState *st, uint64_t now_ms, bool cancel_still_down);
const char *ingame_glyph_confirm(int fam, bool ab_swap);
const char *ingame_glyph_back(int fam, bool ab_swap);

// Runtime UI entry points (runtime/ui/ingame_options.mm & menu.mm)
bool ingame_options_is_open(void);
void ingame_options_open(void);
void ingame_options_close(void);
bool ingame_options_capturing(void);
bool ingame_options_btn_nav_active(void);
bool ingame_options_should_render(void);
bool ingame_options_handle_event(const SDL_Event *e, bool f1_open);
bool ingame_options_draw(float disp_w, float disp_h, float scale, int safe_x, int safe_y, int safe_w, int safe_h,
                         struct ImFont *font, struct ImFont *font_big, bool f1_open, bool ab_swapped, int pad_family);
void ingame_options_reset(void);

#ifdef __cplusplus
}
#endif
