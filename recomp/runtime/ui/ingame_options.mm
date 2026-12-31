// GPU-rendered In-Game SMM2 Options screen and Cmn_OptionWindow_00 left-slot entry button overlay.
// Reads options exclusively from the unified Option Registry (options_registry.h) so every setting and mod row stays
// synchronized with the F1 overlay. Pure C++17 (no Objective-C syntax) for Metal + Vulkan cross-platform builds.
#include <SDL3/SDL.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>

#include "imgui.h"
#include "imgui_internal.h"
#include "ingame_options.h"
#include "option_rows.h"
#include "options_registry.h"
#include "osk.h"

extern "C" {
#include "../game_registry.h"
#include "../input_bind.h"
#include "../settings.h"
void input_reset(void);
void input_game_visible(float out[4]);  // runtime/hle/touch.c
void game_mod_rows_hide(void);          // runtime/ui/mods_page.mm
void game_ui_sfx(int sfx);              // runtime/game_hooks.c
void game_ingame_option_btn_state(bool *visible, float *alpha, bool *ok_focused);  // runtime/game_hooks.c
bool menu_ab_swapped(void);             // runtime/ui/menu.mm
const OptPresenter *menu_overlay_presenter(void);
void menu_build_opt_context(OptContext *ctx, OptSurface surface, bool in_game, float scale, void (*request_tab)(int));
bool menu_any_restart_pending(const char **reason_out);
void rt_request_reboot(int kind);
}
bool mods_page_used_back(void);         // runtime/ui/mods_page.mm (C++ linkage)
bool mods_page_back(void);              // runtime/ui/mods_page.mm (C++ linkage)

static pthread_mutex_t g_ig_lock = PTHREAD_MUTEX_INITIALIZER;
static IngameInputState g_st;
static std::atomic<bool> g_open_atomic{false};
static std::atomic<bool> g_nav_atomic{false};
static std::atomic<bool> g_shown_atomic{false};
static std::atomic<bool> g_debounce_atomic{false};
static std::atomic<bool> g_chord_any{false};
static std::atomic<float> g_density{1.0f};
static IngameBtnRect g_last_btn_rect;
static std::atomic<float> g_last_disp_w{0.0f};
static std::atomic<float> g_last_disp_h{0.0f};
static std::atomic<bool> g_ptr_valid{false};
static std::atomic<float> g_ptr_x{-1.0f};
static std::atomic<float> g_ptr_y{-1.0f};

static std::atomic<int> g_ig_tab{OPT_TAB_GAME};
static std::atomic<int> g_ig_tab_req{-2};
static std::atomic<int> g_ig_focus_tab{-99};
static std::atomic<int> g_ig_focus_frames{0};
static std::atomic<bool> g_ig_scroll_reset{false};
static std::atomic<int> g_ig_restart_ask{0};

static void sync_atomics_locked(void) {
    g_open_atomic.store(g_st.open);
    g_nav_atomic.store(ingame_logic_btn_nav_active(&g_st));
    g_shown_atomic.store(g_st.btn_visible);
    g_debounce_atomic.store(g_st.post_close_debounce);
    g_chord_any.store(g_st.chord_l_down || g_st.chord_r_down || g_st.chord_minus_down || g_st.chord_fired);
}

extern "C" void ingame_options_set_density(float pixel_density) {
    g_density.store(pixel_density > 0.0f ? pixel_density : 1.0f);
}

bool ingame_options_is_open(void) { return g_open_atomic.load(); }
bool ingame_options_btn_nav_active(void) { return g_nav_atomic.load(); }

bool ingame_options_capturing(void) {
    if (g_open_atomic.load()) return true;
    if (!g_debounce_atomic.load()) return false;
    pthread_mutex_lock(&g_ig_lock);
    bool c = ingame_logic_capturing(&g_st, SDL_GetTicks());
    sync_atomics_locked();
    pthread_mutex_unlock(&g_ig_lock);
    return c;
}

bool ingame_options_should_render(void) {
    if (g_open_atomic.load() || g_shown_atomic.load() || g_debounce_atomic.load()) return true;
    bool vis = false, ok = false;
    float alpha = 0.0f;
    game_ingame_option_btn_state(&vis, &alpha, &ok);
    return vis;
}

static void on_opened_locked(void) {
    input_reset();
    bind_capture_cancel();
    g_ig_focus_tab.store(-100);
    g_ig_focus_frames.store(0);
    g_ig_restart_ask.store(0);
}

static void on_closed_locked(void) {
    input_reset();
    bind_capture_cancel();
    settings_save();
    osk_cancel();
    game_mod_rows_hide();
    g_ig_restart_ask.store(0);
}

void ingame_options_open(void) {
    pthread_mutex_lock(&g_ig_lock);
    if (!g_st.open) {
        g_st.open = true;
        g_st.btn_focused = false;
        g_st.post_close_debounce = false;
        if (rt_is_sm35()) g_ig_tab.store(OPT_TAB_SM35);
        on_opened_locked();
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
        game_ui_sfx(UI_SFX_OPEN);
        return;
    }
    pthread_mutex_unlock(&g_ig_lock);
}

static void ingame_options_close_internal(bool play_sfx) {
    pthread_mutex_lock(&g_ig_lock);
    if (g_st.open) {
        ingame_logic_close(&g_st, SDL_GetTicks(), g_st.cancel_held);
        on_closed_locked();
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
        if (play_sfx) game_ui_sfx(UI_SFX_CLOSE);
        return;
    }
    pthread_mutex_unlock(&g_ig_lock);
}

void ingame_options_close(void) { ingame_options_close_internal(true); }

void ingame_options_reset(void) {
    pthread_mutex_lock(&g_ig_lock);
    memset(&g_st, 0, sizeof g_st);
    g_ig_tab.store(OPT_TAB_GAME);
    g_ig_tab_req.store(-2);
    g_ig_focus_tab.store(-99);
    g_ig_focus_frames.store(0);
    g_ig_scroll_reset.store(false);
    g_ig_restart_ask.store(0);
    g_ptr_valid.store(false);
    sync_atomics_locked();
    pthread_mutex_unlock(&g_ig_lock);
}

static void ig_request_tab(int tab_id) { g_ig_tab_req.store(tab_id); }

bool ingame_options_handle_event(const SDL_Event *e, bool f1_open) {
    if (!e) return false;
    uint64_t now = SDL_GetTicks();

    // Update cancel press/release tracking even while open so debounce activates on held B / Esc close
    bool is_cancel_key = (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) &&
                         (e->key.scancode == SDL_SCANCODE_ESCAPE || e->key.scancode == SDL_SCANCODE_AC_BACK);
    bool is_pad_btn = (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP);
    bool sw = menu_ab_swapped();
    bool is_confirm_pad = is_pad_btn && e->gbutton.button == (sw ? SDL_GAMEPAD_BUTTON_SOUTH : SDL_GAMEPAD_BUTTON_EAST);
    bool is_cancel_pad = is_pad_btn && e->gbutton.button == (sw ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_SOUTH);

    bool cancel_up = (e->type == SDL_EVENT_KEY_UP && is_cancel_key) ||
                     (e->type == SDL_EVENT_GAMEPAD_BUTTON_UP && is_cancel_pad);
    bool cancel_down = (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && is_cancel_key) ||
                       (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && is_cancel_pad);
    if (f1_open && g_chord_any.load()) {
        pthread_mutex_lock(&g_ig_lock);
        g_st.chord_l_down = g_st.chord_r_down = g_st.chord_minus_down = false;
        g_st.chord_fired = false;
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
    }
    if (e->type == SDL_EVENT_GAMEPAD_REMOVED) {
        pthread_mutex_lock(&g_ig_lock);
        g_st.chord_l_down = g_st.chord_r_down = g_st.chord_minus_down = false;
        g_st.chord_fired = false;
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
        return false;
    }
    if (!f1_open && is_pad_btn &&
        (e->gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ||
         e->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER ||
         e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK)) {
        bool down = (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        pthread_mutex_lock(&g_ig_lock);
        bool l = (e->gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) ? down : g_st.chord_l_down;
        bool r = (e->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) ? down : g_st.chord_r_down;
        bool m = (e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK) ? down : g_st.chord_minus_down;
        IngameLogicAction cact = ingame_logic_sm35_chord(&g_st, l, r, m, rt_is_sm35(), now, f1_open);
        if (cact == INGAME_ACT_OPENED) {
            g_ig_tab.store(OPT_TAB_SM35);
            on_opened_locked();
        } else if (cact == INGAME_ACT_CLOSED) {
            on_closed_locked();
        }
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
        if (cact == INGAME_ACT_OPENED) {
            game_ui_sfx(UI_SFX_OPEN);
            return true;
        }
        if (cact == INGAME_ACT_CLOSED) {
            game_ui_sfx(UI_SFX_CLOSE);
            return true;
        }
    }

    if (cancel_up || (cancel_down && g_open_atomic.load())) {
        pthread_mutex_lock(&g_ig_lock);
        bool consumed = ingame_logic_pre_cancel_event(&g_st, cancel_down, cancel_up, now, f1_open);
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
        if (consumed) return true;
    }
    if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
        float v = e->gaxis.value / 32767.0f;
        if (v < 0.2f) {
            pthread_mutex_lock(&g_ig_lock);
            ingame_logic_event(&g_st, INGAME_EV_ZL_UP, now, f1_open, false);
            sync_atomics_locked();
            pthread_mutex_unlock(&g_ig_lock);
            return false;
        }
        if (v > 0.55f) {
            pthread_mutex_lock(&g_ig_lock);
            IngameLogicAction act = ingame_logic_event(&g_st, INGAME_EV_ZL_DOWN, now, f1_open, false);
            if (act == INGAME_ACT_OPENED) on_opened_locked();
            sync_atomics_locked();
            pthread_mutex_unlock(&g_ig_lock);
            if (act == INGAME_ACT_OPENED) {
                game_ui_sfx(UI_SFX_OPEN);
                return true;
            }
            return act == INGAME_ACT_CONSUME;
        }
        return false;
    }

    // While In-Game Options is open, menu.mm forwards all ImGui events via push().
    // Note: F1/Guide/Back+Start mutual exclusion is handled in menu.mm before this call.
    if (g_open_atomic.load()) return false;

    // Track left-stick horizontal/vertical deflections when Recomp button is in focus / OK is focused
    static int8_t stick_x_dir = 0, stick_y_dir = 0;
    if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
        (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)) {
        float v = e->gaxis.value / 32767.0f;
        IngameLogicEventKind k = (IngameLogicEventKind)0;
        if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            int8_t d = v < -0.55f ? -1 : v > 0.55f ? 1 : 0;
            if (d != stick_x_dir) {
                stick_x_dir = d;
                if (d < 0) k = INGAME_EV_LEFT;
                else if (d > 0) k = INGAME_EV_RIGHT;
            }
        } else {
            int8_t d = v < -0.55f ? -1 : v > 0.55f ? 1 : 0;
            if (d != stick_y_dir) {
                stick_y_dir = d;
                if (d < 0) k = INGAME_EV_UP;
                else if (d > 0) k = INGAME_EV_DOWN;
            }
        }
        if (k) {
            pthread_mutex_lock(&g_ig_lock);
            bool was_foc = g_st.btn_focused;
            IngameLogicAction act = ingame_logic_event(&g_st, k, now, f1_open, false);
            bool now_foc = g_st.btn_focused;
            sync_atomics_locked();
            pthread_mutex_unlock(&g_ig_lock);
            if (!was_foc && now_foc) game_ui_sfx(UI_SFX_MOVE);
            else if (was_foc && !now_foc) game_ui_sfx(UI_SFX_MOVE);
            return act != INGAME_ACT_PASS;
        }
        return false;
    }

    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (g_shown_atomic.load()) {
            float ds = g_density.load();
            g_ptr_x.store(e->motion.x * ds);
            g_ptr_y.store(e->motion.y * ds);
            g_ptr_valid.store(true);
        }
        return false;
    }
    if (e->type == SDL_EVENT_FINGER_MOTION) {
        if (g_shown_atomic.load()) {
            float dw = g_last_disp_w.load(), dh = g_last_disp_h.load();
            if (dw > 0.0f && dh > 0.0f) {
                g_ptr_x.store(e->tfinger.x * dw);
                g_ptr_y.store(e->tfinger.y * dh);
                g_ptr_valid.store(true);
            }
        }
        return false;
    }
    if (e->type == SDL_EVENT_FINGER_DOWN) {
        float dw = g_last_disp_w.load(), dh = g_last_disp_h.load();
        if (dw > 0.0f && dh > 0.0f) {
            g_ptr_x.store(e->tfinger.x * dw);
            g_ptr_y.store(e->tfinger.y * dh);
            g_ptr_valid.store(true);
            pthread_mutex_lock(&g_ig_lock);
            IngameLogicAction act =
                ingame_logic_touch_down(&g_st, &g_last_btn_rect, e->tfinger.x, e->tfinger.y, dw, dh, now, f1_open);
            if (act == INGAME_ACT_OPENED) on_opened_locked();
            sync_atomics_locked();
            pthread_mutex_unlock(&g_ig_lock);
            if (act == INGAME_ACT_OPENED) {
                game_ui_sfx(UI_SFX_OPEN);
                return true;
            }
            return act != INGAME_ACT_PASS;
        }
        return false;
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
        float ds = g_density.load();
        float px = e->button.x * ds;
        float py = e->button.y * ds;
        g_ptr_x.store(px);
        g_ptr_y.store(py);
        g_ptr_valid.store(true);
        pthread_mutex_lock(&g_ig_lock);
        IngameLogicAction act = ingame_logic_ptr_click(&g_st, &g_last_btn_rect, px, py, now, f1_open);
        if (act == INGAME_ACT_OPENED) on_opened_locked();
        sync_atomics_locked();
        pthread_mutex_unlock(&g_ig_lock);
        if (act == INGAME_ACT_OPENED) {
            game_ui_sfx(UI_SFX_OPEN);
            return true;
        }
        return act != INGAME_ACT_PASS;
    }

    IngameLogicEventKind kind = (IngameLogicEventKind)0;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_LEFT) kind = INGAME_EV_LEFT;
        else if (e->gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) kind = INGAME_EV_RIGHT;
        else if (e->gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_UP) kind = INGAME_EV_UP;
        else if (e->gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_DOWN) kind = INGAME_EV_DOWN;
        else if (is_confirm_pad) kind = INGAME_EV_CONFIRM;
        else if (is_cancel_pad) kind = INGAME_EV_CANCEL_DOWN;
    } else if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
        if (e->key.scancode == SDL_SCANCODE_LEFT) kind = INGAME_EV_LEFT;
        else if (e->key.scancode == SDL_SCANCODE_RIGHT) kind = INGAME_EV_RIGHT;
        else if (e->key.scancode == SDL_SCANCODE_UP) kind = INGAME_EV_UP;
        else if (e->key.scancode == SDL_SCANCODE_DOWN) kind = INGAME_EV_DOWN;
        else if (e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER ||
                 e->key.scancode == SDL_SCANCODE_SPACE)
            kind = INGAME_EV_CONFIRM;
        else if (is_cancel_key) kind = INGAME_EV_CANCEL_DOWN;
    }
    if (!kind) return false;

    pthread_mutex_lock(&g_ig_lock);
    bool was_foc = g_st.btn_focused;
    IngameLogicAction act = ingame_logic_event(&g_st, kind, now, f1_open, false);
    bool now_foc = g_st.btn_focused;
    if (act == INGAME_ACT_OPENED) on_opened_locked();
    sync_atomics_locked();
    pthread_mutex_unlock(&g_ig_lock);

    if (act == INGAME_ACT_OPENED) {
        game_ui_sfx(UI_SFX_OPEN);
        return true;
    }
    if (!was_foc && now_foc) game_ui_sfx(UI_SFX_MOVE);
    else if (was_foc && !now_foc) game_ui_sfx(kind == INGAME_EV_CANCEL_DOWN ? UI_SFX_BACK : UI_SFX_MOVE);
    return act != INGAME_ACT_PASS;
}

// ---- helpers for controller glyphs and light SMM2 ImGui scope
static int resolved_pad_family(int pad_family) {
    if (g_settings.prompts == PROMPTS_NINTENDO) return 0;
    if (g_settings.prompts == PROMPTS_XBOX) return 1;
    if (g_settings.prompts == PROMPTS_PLAYSTATION) return 2;
    return pad_family % 3;
}

static const char *glyph_l(int fam) { return fam == 1 ? "LB" : fam == 2 ? "L1" : "L"; }
static const char *glyph_r(int fam) { return fam == 1 ? "RB" : fam == 2 ? "R1" : "R"; }
static const char *glyph_zl(int fam) { return fam == 1 ? "LT" : fam == 2 ? "L2" : "ZL"; }
static const char *glyph_a(int fam, bool ab_swap) { return ingame_glyph_confirm(fam, ab_swap); }
static const char *glyph_b(int fam, bool ab_swap) { return ingame_glyph_back(fam, ab_swap); }

static float draw_badge_pill(ImDrawList *dl, ImFont *font, float size, ImVec2 pos, const char *txt, ImU32 bg,
                             ImU32 fg, float pad_x, float pad_y, float rounding) {
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, txt);
    float w = ts.x + 2 * pad_x, h = ts.y + 2 * pad_y;
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, rounding);
    dl->AddText(font, size, ImVec2(pos.x + pad_x, pos.y + pad_y), fg, txt);
    return w;
}

static void draw_native_entry_button(float disp_w, float disp_h, ImFont *font, float alpha, bool focused, int fam) {
    float vis[4] = {0, 0, 1, 1};
    input_game_visible(vis);
    IngameBtnRect r = ingame_btn_project_rect(vis[0], vis[1], vis[2], vis[3], disp_w, disp_h,
                                              -342.0f, -290.0f, 244.0f, 68.0f);
    pthread_mutex_lock(&g_ig_lock);
    g_last_btn_rect = r;
    pthread_mutex_unlock(&g_ig_lock);
    g_last_disp_w.store(disp_w);
    g_last_disp_h.store(disp_h);

    float mx = g_ptr_valid.load() ? g_ptr_x.load() : ImGui::GetIO().MousePos.x;
    float my = g_ptr_valid.load() ? g_ptr_y.load() : ImGui::GetIO().MousePos.y;
    bool hov = mx >= r.x && mx <= r.x + r.w && my >= r.y && my <= r.y + r.h;
    bool lit = focused || hov;

    int a = (int)(alpha * 255.0f);
    if (a < 0) a = 0;
    if (a > 255) a = 255;

    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float rad = r.h * 0.28f;
    float s = r.h / 68.0f;

    // Subtle drop shadow
    dl->AddRectFilled(ImVec2(r.x + 2 * s, r.y + 4 * s), ImVec2(r.x + r.w + 2 * s, r.y + r.h + 4 * s),
                      IM_COL32(45, 28, 8, (int)(75 * alpha)), rad);
    // Warm cream pill fill
    dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.x + r.w, r.y + r.h),
                      lit ? IM_COL32(255, 255, 240, a) : IM_COL32(255, 250, 224, a), rad);
    // Border / animated orange focus halo
    float pulse = lit ? (0.5f + 0.5f * sinf((float)ImGui::GetTime() * 7.5f)) : 0.0f;
    ImU32 edge = lit ? IM_COL32(255, (int)(135 + 45 * pulse), 0, a) : IM_COL32(214, 182, 82, a);
    dl->AddRect(ImVec2(r.x, r.y), ImVec2(r.x + r.w, r.y + r.h), edge, rad, 0, (lit ? 3.5f : 2.0f) * s);

    // [ZL] micro-badge + "Recomp Options" label centered horizontally
    const char *zl = glyph_zl(fam);
    const char *lbl = "Recomp Options";
    float fs_badge = 19.0f * s;
    float fs_lbl = 22.5f * s;
    ImVec2 bts = font->CalcTextSizeA(fs_badge, FLT_MAX, 0, zl);
    ImVec2 lts = font->CalcTextSizeA(fs_lbl, FLT_MAX, 0, lbl);
    float bpx = 8.0f * s, bpy = 3.0f * s;
    float bw = bts.x + 2 * bpx, bh = bts.y + 2 * bpy;
    float gap = 9.0f * s;
    float tot_w = bw + gap + lts.x;
    float sx = r.x + (r.w - tot_w) * 0.5f;
    draw_badge_pill(dl, font, fs_badge, ImVec2(sx, r.y + (r.h - bh) * 0.5f), zl,
                    IM_COL32(74, 44, 10, a), IM_COL32(255, 248, 210, a), bpx, bpy, 6.0f * s);
    dl->AddText(font, fs_lbl, ImVec2(sx + bw + gap, r.y + (r.h - lts.y) * 0.5f),
                IM_COL32(74, 44, 10, a), lbl);
}

static void push_smm2_widget_colors(void) {
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(74, 44, 10, 255));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, IM_COL32(138, 108, 62, 255));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, IM_COL32(230, 0, 18, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(255, 255, 255, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(255, 247, 214, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(255, 232, 165, 255));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(246, 232, 182, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(250, 205, 0, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(230, 0, 18, 255));
    ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(250, 205, 0, 160));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(255, 180, 0, 200));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(230, 0, 18, 180));
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, IM_COL32(250, 205, 0, 255));
    ImGui::PushStyleColor(ImGuiCol_TableRowBg, IM_COL32(255, 252, 238, 255));
    ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, IM_COL32(250, 243, 216, 255));
    ImGui::PushStyleColor(ImGuiCol_TableBorderLight, IM_COL32(226, 208, 150, 255));
    ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, IM_COL32(204, 178, 102, 255));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(255, 252, 236, 255));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(242, 230, 188, 180));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, IM_COL32(210, 172, 68, 255));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, IM_COL32(235, 148, 0, 255));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, IM_COL32(230, 0, 18, 255));
}

bool ingame_options_draw(float disp_w, float disp_h, float scale, int safe_x, int safe_y, int safe_w, int safe_h,
                         ImFont *font, ImFont *font_big, bool f1_open, bool ab_swapped, int pad_family) {
    bool guest_vis = false, ok_foc = false;
    float guest_alpha = 0.0f;
    game_ingame_option_btn_state(&guest_vis, &guest_alpha, &ok_foc);

    pthread_mutex_lock(&g_ig_lock);
    ingame_logic_step_btn(&g_st, guest_vis, ok_foc, f1_open);
    bool open = g_st.open && !f1_open;
    bool btn_shown = ingame_logic_btn_shown(&g_st, f1_open);
    bool btn_focused = g_st.btn_focused;
    sync_atomics_locked();
    pthread_mutex_unlock(&g_ig_lock);

    int fam = resolved_pad_family(pad_family);

    if (btn_shown && guest_alpha > 0.01f)
        draw_native_entry_button(disp_w, disp_h, font, guest_alpha, btn_focused, fam);

    if (!open) return btn_shown && guest_alpha > 0.01f;

    // ---- Modal SMM2 Card
    ImDrawList *bg_dl = ImGui::GetBackgroundDrawList();
    bg_dl->AddRectFilled(ImVec2(0, 0), ImVec2(disp_w, disp_h), IM_COL32(20, 16, 8, 148));

    float sx = 0, sy = 0, sw = disp_w, sh = disp_h;
    if (safe_w > 0 && safe_h > 0 && safe_w <= sw && safe_h <= sh) {
        sx = (float)safe_x;
        sy = (float)safe_y;
        sw = (float)safe_w;
        sh = (float)safe_h;
    }

    float card_scale = sh / 1080.0f;
    if (card_scale < scale) card_scale = scale;
    if (card_scale < 0.45f) card_scale = 0.45f;
    float w = fminf(sw * 0.94f, 1280.0f * card_scale);
    float h = fminf(sh * 0.88f, 940.0f * card_scale);
    if (sw / 1.0f < 800.0f) {
        w = sw * 0.96f;
        h = sh * 0.92f;
    }
    ImVec2 card_pos(sx + (sw - w) * 0.5f, sy + (sh - h) * 0.5f);

    ImGui::SetNextWindowPos(card_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);

    push_smm2_widget_colors();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(255, 252, 232, 255));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(250, 205, 0, 255));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(255, 249, 222, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 20.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f * scale);

    // Outer card shadow
    float c_rad = 20.0f * scale;
    bg_dl->AddRectFilled(ImVec2(card_pos.x + 6 * scale, card_pos.y + 10 * scale),
                         ImVec2(card_pos.x + w + 6 * scale, card_pos.y + h + 10 * scale),
                         IM_COL32(25, 16, 4, 110), c_rad);

    ImGui::Begin("##ingame_options", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushFont(font);
    ImDrawList *dl = ImGui::GetWindowDrawList();

    // ---- 1. Header Strip (#FACD00 SMM2 yellow)
    float hdr_h = fmaxf(58.0f * scale, ImGui::GetFontSize() * 1.85f);
    ImVec2 wp = ImGui::GetWindowPos();
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + hdr_h), IM_COL32(250, 205, 0, 255), c_rad, ImDrawFlags_RoundCornersTop);
    dl->AddLine(ImVec2(wp.x, wp.y + hdr_h), ImVec2(wp.x + w, wp.y + hdr_h), IM_COL32(218, 168, 0, 255),
                fmaxf(2.0f, 2.5f * scale));

    float side_pad = 24.0f * scale;
    const char *title = "Recomp Options";
    float title_sz = ImGui::GetFontSize() * 1.25f;
    ImVec2 tts = font_big->CalcTextSizeA(title_sz, FLT_MAX, 0, title);
    dl->AddText(font_big, title_sz, ImVec2(wp.x + side_pad, wp.y + (hdr_h - tts.y) * 0.5f),
                IM_COL32(74, 44, 10, 255), title);

    // [B] Back pill button on top-right
    bool back_clicked = false;
    {
        const char *bkey = glyph_b(fam, ab_swapped);
        const char *blbl = "Back";
        float bfs = ImGui::GetFontSize() * 0.85f;
        ImVec2 kts = font->CalcTextSizeA(bfs, FLT_MAX, 0, bkey);
        ImVec2 lts = font->CalcTextSizeA(bfs, FLT_MAX, 0, blbl);
        float px = 12.0f * scale, bh_btn = hdr_h * 0.62f;
        float bw_btn = kts.x + lts.x + 3.6f * px;
        ImVec2 bp(wp.x + w - side_pad - bw_btn, wp.y + (hdr_h - bh_btn) * 0.5f);
        ImGui::SetCursorScreenPos(bp);
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
        back_clicked = ImGui::InvisibleButton("##ig_back", ImVec2(bw_btn, bh_btn));
        ImGui::PopStyleColor();
        bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        dl->AddRectFilled(bp, ImVec2(bp.x + bw_btn, bp.y + bh_btn),
                          hot ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 248, 212, 235), bh_btn * 0.5f);
        dl->AddRect(bp, ImVec2(bp.x + bw_btn, bp.y + bh_btn),
                    hot ? IM_COL32(230, 0, 18, 255) : IM_COL32(180, 134, 16, 255), bh_btn * 0.5f, 0, 2.0f * scale);
        float kx = bp.x + px * 1.15f, ky = bp.y + (bh_btn - kts.y) * 0.5f;
        dl->AddRectFilled(ImVec2(kx - 4 * scale, ky - 2 * scale),
                          ImVec2(kx + kts.x + 4 * scale, ky + kts.y + 2 * scale),
                          IM_COL32(74, 44, 10, 255), 5.0f * scale);
        dl->AddText(font, bfs, ImVec2(kx, ky), IM_COL32(255, 250, 224, 255), bkey);
        dl->AddText(font, bfs, ImVec2(kx + kts.x + px * 0.75f, ky), IM_COL32(74, 44, 10, 255), blbl);
    }

    // ---- 2. Tab Strip (with [L] / [R] badges)
    OptContext tab_ctx;
    menu_build_opt_context(&tab_ctx, OPT_SURFACE_INGAME, true, scale, ig_request_tab);
    struct TabEntry { const char *name, *shrt; OptTabId id; };
    TabEntry all_tabs[8];
    int ntabs = 0;
    if (options_tab_visible(OPT_TAB_GAME, &tab_ctx)) all_tabs[ntabs++] = {"Game", "Game", OPT_TAB_GAME};
    if (options_tab_visible(OPT_TAB_SCREEN, &tab_ctx)) all_tabs[ntabs++] = {"Screen & Sound", "Screen", OPT_TAB_SCREEN};
    if (options_tab_visible(OPT_TAB_CONTROLS, &tab_ctx)) all_tabs[ntabs++] = {"Controls", "Controls", OPT_TAB_CONTROLS};
    if (options_tab_visible(OPT_TAB_ONLINE, &tab_ctx)) all_tabs[ntabs++] = {"Online", "Online", OPT_TAB_ONLINE};
    if (options_tab_visible(OPT_TAB_MODS, &tab_ctx)) all_tabs[ntabs++] = {"Mods", "Mods", OPT_TAB_MODS};
    if (options_tab_visible(OPT_TAB_SM35, &tab_ctx)) all_tabs[ntabs++] = {"Mario 35", "Mario 35", OPT_TAB_SM35};
    if (options_tab_visible(OPT_TAB_ADVANCED, &tab_ctx)) all_tabs[ntabs++] = {"Advanced", "More", OPT_TAB_ADVANCED};

    int cur_idx = 0;
    int active_tab = g_ig_tab.load();
    for (int i = 0; i < ntabs; i++)
        if (all_tabs[i].id == active_tab) cur_idx = i;
    if (all_tabs[cur_idx].id != active_tab) {
        active_tab = all_tabs[0].id;
        g_ig_tab.store(active_tab);
    }

    bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId), typing = ui_text_busy();
    bool pad_order = input_pad_order_active();

    int req_tab = g_ig_tab_req.exchange(-2);
    if (req_tab != -2) {
        for (int i = 0; i < ntabs; i++)
            if (all_tabs[i].id == req_tab) {
                active_tab = req_tab;
                g_ig_tab.store(active_tab);
                cur_idx = i;
                g_ig_scroll_reset.store(true);
                break;
            }
    }

    if (!any_popup && !typing && !pad_order) {
        int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1
                 : ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        if (step) {
            cur_idx = (cur_idx + step + ntabs) % ntabs;
            active_tab = all_tabs[cur_idx].id;
            g_ig_tab.store(active_tab);
            g_ig_focus_tab.store(active_tab);
            g_ig_focus_frames.store(0);
            g_ig_scroll_reset.store(true);
            game_ui_sfx(UI_SFX_TAB);
        }
    }

    float tab_bar_h = fmaxf(52.0f * scale, ImGui::GetFontSize() * 1.75f);
    float tab_y0 = wp.y + hdr_h;
    dl->AddRectFilled(ImVec2(wp.x, tab_y0), ImVec2(wp.x + w, tab_y0 + tab_bar_h), IM_COL32(252, 244, 206, 255));
    dl->AddLine(ImVec2(wp.x, tab_y0 + tab_bar_h), ImVec2(wp.x + w, tab_y0 + tab_bar_h),
                IM_COL32(228, 208, 148, 255), fmaxf(1.5f, 1.5f * scale));

    float bsz = ImGui::GetFontSize() * 0.78f;
    const char *lk = glyph_l(fam), *rk = glyph_r(fam);
    float l_w = font->CalcTextSizeA(bsz, FLT_MAX, 0, lk).x + 14.0f * scale;
    float r_w = font->CalcTextSizeA(bsz, FLT_MAX, 0, rk).x + 14.0f * scale;
    float bh_lr = bsz + 6.0f * scale;
    draw_badge_pill(dl, font, bsz, ImVec2(wp.x + side_pad, tab_y0 + (tab_bar_h - bh_lr) * 0.5f), lk,
                    IM_COL32(74, 44, 10, 220), IM_COL32(255, 250, 224, 255), 7.0f * scale, 3.0f * scale, 6.0f * scale);
    draw_badge_pill(dl, font, bsz, ImVec2(wp.x + w - side_pad - r_w, tab_y0 + (tab_bar_h - bh_lr) * 0.5f), rk,
                    IM_COL32(74, 44, 10, 220), IM_COL32(255, 250, 224, 255), 7.0f * scale, 3.0f * scale, 6.0f * scale);

    float avail_tabs = w - 2 * side_pad - l_w - r_w - 20.0f * scale;
    float tab_fs = ImGui::GetFontSize() * 0.84f;
    float tab_pad = 11.0f * scale, tab_gap = 6.0f * scale;
    float full_tot = 0.0f, shrt_text_tot = 0.0f;
    for (int i = 0; i < ntabs; i++) {
        full_tot += font->CalcTextSizeA(tab_fs, FLT_MAX, 0, all_tabs[i].name).x + 2 * tab_pad + (i ? tab_gap : 0);
        shrt_text_tot += font->CalcTextSizeA(tab_fs, FLT_MAX, 0, all_tabs[i].shrt).x;
    }
    bool shrt = full_tot > avail_tabs;
    float short_pad = 7.0f * scale;
    if (shrt && (shrt_text_tot + 2 * short_pad * ntabs + (ntabs - 1) * tab_gap) > avail_tabs)
        short_pad = fmaxf(4.0f * scale, (avail_tabs - shrt_text_tot - (ntabs - 1) * tab_gap) / (2.0f * ntabs));

    float pill_h = tab_bar_h * 0.72f;
    float tx = wp.x + side_pad + l_w + 10.0f * scale;
    float ty = tab_y0 + (tab_bar_h - pill_h) * 0.5f;
    static int focused_tab = -99;
    bool down_from_tab = false;
    if (focused_tab != -99 && ImGui::GetCurrentContext()->NavCursorVisible && !any_popup &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
         ImGui::IsKeyPressed(ImGuiKey_DownArrow)))
        down_from_tab = true;

    for (int i = 0; i < ntabs; i++) {
        const char *tn = shrt ? all_tabs[i].shrt : all_tabs[i].name;
        ImVec2 nts = font->CalcTextSizeA(tab_fs, FLT_MAX, 0, tn);
        float pw = nts.x + 2 * (shrt ? short_pad : tab_pad);
        char tid[32];
        snprintf(tid, sizeof tid, "##igtab_%d", all_tabs[i].id);
        ImGui::SetCursorScreenPos(ImVec2(tx, ty));
        ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
        bool clicked = ImGui::InvisibleButton(tid, ImVec2(pw, pill_h), ImGuiButtonFlags_EnableNav);
        ImGui::PopStyleColor();
        bool foc_item = ImGui::IsItemFocused();
        int ftab = g_ig_focus_tab.load();
        if (ftab == all_tabs[i].id || (ftab == -100 && i == cur_idx)) {
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            ImGui::SetNavCursorVisible(true);
            int ff = g_ig_focus_frames.fetch_add(1) + 1;
            if (ff >= 3) {
                g_ig_focus_tab.store(-99);
                g_ig_focus_frames.store(0);
            }
        }
        if (foc_item) focused_tab = all_tabs[i].id;
        else if (focused_tab == all_tabs[i].id) focused_tab = -99;

        bool active = all_tabs[i].id == active_tab;
        bool hov = ImGui::IsItemHovered();
        bool lit = (foc_item && ImGui::GetCurrentContext()->NavCursorVisible) || hov;
        if (clicked && !active) {
            active_tab = all_tabs[i].id;
            g_ig_tab.store(active_tab);
            g_ig_scroll_reset.store(true);
            if (active_tab != OPT_TAB_CONTROLS && input_pad_order_active()) input_pad_order_request(PAD_ORDER_CANCEL);
            game_ui_sfx(UI_SFX_TAB);
        }
        ImU32 pbg = active ? IM_COL32(230, 0, 18, 255) : lit ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 245, 205, 255);
        ImU32 pedge = active ? IM_COL32(190, 0, 12, 255) : lit ? IM_COL32(255, 153, 0, 255) : IM_COL32(224, 200, 134, 255);
        dl->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + pw, ty + pill_h), pbg, pill_h * 0.5f);
        dl->AddRect(ImVec2(tx, ty), ImVec2(tx + pw, ty + pill_h), pedge, pill_h * 0.5f, 0,
                    (lit ? 2.5f : 1.5f) * scale);
        dl->AddText(font, tab_fs, ImVec2(tx + (pw - nts.x) * 0.5f, ty + (pill_h - nts.y) * 0.5f),
                    active ? IM_COL32(255, 255, 255, 255) : IM_COL32(74, 44, 10, 255), tn);
        tx += pw + tab_gap;
    }

    // ---- 3. Footer Bar & Inline Restart Banner sizes
    const char *restart_reason = NULL;
    bool restart_pending = menu_any_restart_pending(&restart_reason);
    if (!restart_pending) g_ig_restart_ask.store(0);
    float footer_h = fmaxf(44.0f * scale, ImGui::GetFontSize() * 1.45f);
    float restart_h = restart_pending ? fmaxf(52.0f * scale, ImGui::GetFontSize() * 1.7f) : 0.0f;

    // ---- 4. Scrolling Tab Content Area
    float content_y = tab_y0 + tab_bar_h + 10.0f * scale;
    float content_h = (wp.y + h - footer_h - restart_h) - content_y - 6.0f * scale;
    if (content_h < 80.0f * scale) content_h = 80.0f * scale;

    ImGui::SetCursorScreenPos(ImVec2(wp.x + side_pad, content_y));
    ImGui::BeginChild("##ig_page", ImVec2(w - 2 * side_pad, content_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NavFlattened);

    bool wrap_rows = (active_tab != OPT_TAB_CONTROLS);
    bool do_scroll_reset = g_ig_scroll_reset.exchange(false);
    if (do_scroll_reset) {
        if (wrap_rows) opt_reset_next_scroll();
        else ImGui::SetScrollY(0);
    }

    opt_set_ingame_style(true);
    opt_focus_first(down_from_tab && wrap_rows);
    if (down_from_tab && !wrap_rows) {
        opt_focus_first(false);
        ImGui::SetKeyboardFocusHere();
        ImGui::SetNavCursorVisible(true);
    }

    char child_id[32];
    snprintf(child_id, sizeof child_id, "##ig_rows_%d", active_tab);
    if (wrap_rows) opt_begin(child_id, scale);
    else opt_set_scale(scale);
    options_render_tab((OptTabId)active_tab, &tab_ctx, menu_overlay_presenter(), NULL);
    if (wrap_rows) opt_end();

    opt_set_ingame_style(false);
    opt_focus_first(false);
    ImGui::EndChild();

    bool sub_back = mods_page_used_back();

    // ---- 5. Sticky Inline Restart Banner (above footer when any "Restart"-tagged setting changed)
    bool banner_back = false;
    if (restart_pending) {
        int ask_state = g_ig_restart_ask.load();
        float ry = wp.y + h - footer_h - restart_h;
        dl->AddRectFilled(ImVec2(wp.x, ry), ImVec2(wp.x + w, ry + restart_h), IM_COL32(255, 236, 172, 255));
        dl->AddLine(ImVec2(wp.x, ry), ImVec2(wp.x + w, ry), IM_COL32(232, 168, 0, 255), fmaxf(1.5f, 1.5f * scale));
        char msg[160];
        if (ask_state)
            snprintf(msg, sizeof msg, "Restart now? Unsaved course progress will be lost.");
        else if (restart_reason && restart_reason[0])
            snprintf(msg, sizeof msg, "%s changed - restart the game to apply.", restart_reason);
        else
            snprintf(msg, sizeof msg, "Some changes apply after restarting the game.");

        float nfs = ImGui::GetFontSize() * 0.85f;
        float by = ry + restart_h * 0.16f, bh_r = restart_h * 0.68f;
        const char *bl = "Restart Game";
        float bw_r = ImGui::CalcTextSize(bl).x + 28 * scale;
        float bw_yes = ImGui::CalcTextSize("Yes, restart").x + 26 * scale;
        float bw_no = ImGui::CalcTextSize("Cancel").x + 26 * scale;
        float btns_x = ask_state == 0 ? (wp.x + w - side_pad - bw_r)
                                      : (wp.x + w - side_pad - bw_yes - bw_no - 10 * scale);
        float msg_wrap = fmaxf(80.0f * scale, btns_x - (wp.x + side_pad) - 14 * scale);
        ImVec2 mts = font->CalcTextSizeA(nfs, msg_wrap, msg_wrap, msg);
        dl->AddText(font, nfs, ImVec2(wp.x + side_pad, ry + (restart_h - mts.y) * 0.5f),
                    IM_COL32(100, 48, 0, 255), msg, NULL, msg_wrap);

        if (ask_state == 0) {
            ImGui::SetCursorScreenPos(ImVec2(btns_x, by));
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(230, 0, 18, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
            if (ImGui::Button(bl, ImVec2(bw_r, bh_r))) {
                g_ig_restart_ask.store(1);
                game_ui_sfx(UI_SFX_CONFIRM);
            }
            ImGui::PopStyleColor(2);
        } else {
            if (!any_popup && !typing && !ui_text_busy() && !sub_back && !pad_order &&
                (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
                g_ig_restart_ask.store(0);
                banner_back = true;
                game_ui_sfx(UI_SFX_BACK);
            }
            ImGui::SetCursorScreenPos(ImVec2(btns_x, by));
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(230, 0, 18, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
            if (ImGui::Button("Yes, restart", ImVec2(bw_yes, bh_r))) {
                game_ui_sfx(UI_SFX_CONFIRM);
                settings_save();
                rt_request_reboot(1 /* RT_REBOOT_GAME */);
                ingame_options_close_internal(false);
            }
            ImGui::PopStyleColor(2);
            ImGui::SameLine(0, 10 * scale);
            if (ImGui::Button("Cancel", ImVec2(bw_no, bh_r))) {
                g_ig_restart_ask.store(0);
                game_ui_sfx(UI_SFX_BACK);
            }
        }
    }

    // ---- 6. Footer Prompt Bar (#3A2610)
    float fy = wp.y + h - footer_h;
    dl->AddRectFilled(ImVec2(wp.x, fy), ImVec2(wp.x + w, wp.y + h), IM_COL32(58, 38, 16, 255),
                      c_rad, ImDrawFlags_RoundCornersBottom);
    {
        float pfs = ImGui::GetFontSize() * 0.80f;
        struct { const char *k, *v; } prompts[] = {
            {glyph_a(fam, ab_swapped), "Select"},
            {"< >", "Change"},
            {glyph_l(fam), NULL},
            {glyph_r(fam), "Tab"},
            {glyph_b(fam, ab_swapped), "Back"},
        };
        float px = wp.x + side_pad;
        float py_text = fy + (footer_h - pfs) * 0.5f;
        for (int i = 0; i < 5; i++) {
            float kw = draw_badge_pill(dl, font, pfs * 0.92f, ImVec2(px, py_text - 2 * scale), prompts[i].k,
                                       IM_COL32(250, 205, 0, 240), IM_COL32(58, 38, 16, 255),
                                       7 * scale, 2 * scale, 5 * scale);
            px += kw + 6 * scale;
            if (prompts[i].v) {
                ImVec2 vts = font->CalcTextSizeA(pfs, FLT_MAX, 0, prompts[i].v);
                dl->AddText(font, pfs, ImVec2(px, fy + (footer_h - vts.y) * 0.5f),
                            IM_COL32(255, 248, 220, 245), prompts[i].v);
                px += vts.x + 22 * scale;
            }
        }
    }

    // ---- 7. Handle Back / Close cleanly
    bool back_key = !any_popup && !typing && !ui_text_busy() &&
                    ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                    (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (back_clicked) {
        if (input_pad_order_active()) {
            input_pad_order_request(PAD_ORDER_CANCEL);
            game_ui_sfx(UI_SFX_BACK);
        } else if (mods_page_back()) {
            game_ui_sfx(UI_SFX_BACK);
        } else if (g_ig_restart_ask.load()) {
            g_ig_restart_ask.store(0);
            game_ui_sfx(UI_SFX_BACK);
        } else {
            ingame_options_close();
        }
    } else if (back_key && !sub_back && !banner_back) {
        if (input_pad_order_active()) {
            input_pad_order_request(PAD_ORDER_CANCEL);
            game_ui_sfx(UI_SFX_BACK);
        } else {
            ingame_options_close();
        }
    }

    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(25);

    osk_draw(font_big, scale);
    return true;
}
