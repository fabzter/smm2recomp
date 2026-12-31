// Pure headless projection and input-isolation state machine for In-Game Options & N_Btn_00 entry button.
#include "ingame_options.h"

#include <math.h>

#define INGAME_CLOSE_DEBOUNCE_MS 150u

IngameBtnRect ingame_btn_project_rect(float vis_x0, float vis_y0, float vis_x1, float vis_y1, float disp_w,
                                      float disp_h, float layout_cx, float layout_cy, float layout_w, float layout_h) {
    float rx = vis_x0 * disp_w;
    float ry = vis_y0 * disp_h;
    float rw = (vis_x1 - vis_x0) * disp_w;
    float rh = (vis_y1 - vis_y0) * disp_h;
    if (rw <= 0.0f) rw = disp_w;
    if (rh <= 0.0f) rh = disp_h;

    // 2D BFLYT menus always occupy a centered 16:9 box inside the game viewport (even when Wide view is active).
    float bw = rw, bh = rh;
    if (rw / rh > 16.0f / 9.0f + 0.005f) {
        bh = rh;
        bw = rh * (16.0f / 9.0f);
    } else if (rw / rh < 16.0f / 9.0f - 0.005f) {
        bw = rw;
        bh = rw * (9.0f / 16.0f);
    }
    float bx = rx + (rw - bw) * 0.5f;
    float by = ry + (rh - bh) * 0.5f;

    // BFLYT center (0,0), +x right, +y up in 1280x720 coordinates -> top-left screen pixels
    float cx_720 = 640.0f + layout_cx;
    float cy_720 = 360.0f - layout_cy;
    float sx = bw / 1280.0f;
    float sy = bh / 720.0f;

    IngameBtnRect r;
    r.w = layout_w * sx;
    r.h = layout_h * sy;
    r.x = bx + (cx_720 - layout_w * 0.5f) * sx;
    r.y = by + (cy_720 - layout_h * 0.5f) * sy;
    return r;
}

void ingame_logic_step_btn(IngameInputState *st, bool guest_visible, bool ok_focused, bool f1_open) {
    if (!st) return;
    st->btn_visible = guest_visible;
    st->ok_focused = ok_focused;
    if (!guest_visible || !ok_focused || f1_open || st->open) st->btn_focused = false;
}

bool ingame_logic_btn_shown(const IngameInputState *st, bool f1_open) {
    return st && st->btn_visible && !st->open && !f1_open;
}

bool ingame_logic_capturing(IngameInputState *st, uint64_t now_ms) {
    if (!st) return false;
    if (st->open) return true;
    if (st->post_close_debounce) {
        if (!st->cancel_held || now_ms >= st->debounce_deadline_ms) {
            st->post_close_debounce = false;
            st->cancel_held = false;
            return false;
        }
        return true;
    }
    return false;
}

bool ingame_logic_btn_nav_active(const IngameInputState *st) {
    return st && st->btn_visible && !st->open && st->btn_focused;
}

void ingame_logic_close(IngameInputState *st, uint64_t now_ms, bool cancel_still_down) {
    if (!st || !st->open) return;
    st->open = false;
    st->btn_focused = false;
    if (cancel_still_down) {
        st->post_close_debounce = true;
        st->cancel_held = true;
        st->debounce_deadline_ms = now_ms + INGAME_CLOSE_DEBOUNCE_MS;
    } else {
        st->post_close_debounce = false;
        st->cancel_held = false;
    }
}

IngameLogicAction ingame_logic_event(IngameInputState *st, IngameLogicEventKind kind, uint64_t now_ms, bool f1_open,
                                     bool has_subpage_back) {
    if (!st) return INGAME_ACT_PASS;

    if (kind == INGAME_EV_CANCEL_DOWN) st->cancel_held = true;
    else if (kind == INGAME_EV_CANCEL_UP) {
        st->cancel_held = false;
        if (st->post_close_debounce) {
            st->post_close_debounce = false;
            return INGAME_ACT_CONSUME;
        }
    }

    if (kind == INGAME_EV_ZL_UP) st->zl_down = false;

    if (st->open) {
        if (kind == INGAME_EV_F1_OR_GUIDE) {
            ingame_logic_close(st, now_ms, false);
            return INGAME_ACT_CLOSED;
        }
        if (kind == INGAME_EV_CANCEL_DOWN && !has_subpage_back) {
            ingame_logic_close(st, now_ms, true);
            return INGAME_ACT_CLOSED;
        }
        return INGAME_ACT_CONSUME;
    }

    if (ingame_logic_capturing(st, now_ms)) {
        if (kind == INGAME_EV_ZL_DOWN) st->zl_down = true;
        return INGAME_ACT_CONSUME;
    }
    if (!ingame_logic_btn_shown(st, f1_open)) {
        if (kind == INGAME_EV_ZL_DOWN) st->zl_down = true;
        return INGAME_ACT_PASS;
    }

    if (kind == INGAME_EV_ZL_DOWN) {
        if (!st->zl_down) {
            st->zl_down = true;
            st->btn_focused = false;
            st->open = true;
            return INGAME_ACT_OPENED;
        }
        return INGAME_ACT_CONSUME;
    }

    if (!st->btn_focused) {
        if (kind == INGAME_EV_LEFT && st->ok_focused) {
            st->btn_focused = true;
            return INGAME_ACT_CONSUME;
        }
        return INGAME_ACT_PASS;
    }

    // Native Recomp button has focus on Cmn_OptionWindow_00
    switch (kind) {
    case INGAME_EV_CONFIRM:
        st->btn_focused = false;
        st->open = true;
        return INGAME_ACT_OPENED;
    case INGAME_EV_RIGHT:
    case INGAME_EV_CANCEL_DOWN:
        st->btn_focused = false;
        return INGAME_ACT_CONSUME;
    case INGAME_EV_UP:
    case INGAME_EV_DOWN:
        st->btn_focused = false;
        return INGAME_ACT_PASS;
    case INGAME_EV_LEFT:
        return INGAME_ACT_CONSUME;
    default:
        return INGAME_ACT_PASS;
    }
}

IngameLogicAction ingame_logic_ptr_click(IngameInputState *st, const IngameBtnRect *rect, float px, float py,
                                         uint64_t now_ms, bool f1_open) {
    if (!st || st->open || ingame_logic_capturing(st, now_ms)) return st && st->open ? INGAME_ACT_CONSUME : INGAME_ACT_PASS;
    if (!ingame_logic_btn_shown(st, f1_open) || !rect || rect->w <= 0.0f || rect->h <= 0.0f) return INGAME_ACT_PASS;
    bool hit = px >= rect->x && px <= rect->x + rect->w && py >= rect->y && py <= rect->y + rect->h;
    if (hit) {
        st->btn_focused = false;
        st->open = true;
        return INGAME_ACT_OPENED;
    }
    if (st->btn_focused) st->btn_focused = false;
    return INGAME_ACT_PASS;
}

IngameLogicAction ingame_logic_touch_down(IngameInputState *st, const IngameBtnRect *rect, float norm_x, float norm_y,
                                          float disp_w, float disp_h, uint64_t now_ms, bool f1_open) {
    if (!st || disp_w <= 0.0f || disp_h <= 0.0f) return st && st->open ? INGAME_ACT_CONSUME : INGAME_ACT_PASS;
    return ingame_logic_ptr_click(st, rect, norm_x * disp_w, norm_y * disp_h, now_ms, f1_open);
}

bool ingame_logic_pre_cancel_event(IngameInputState *st, bool is_down, bool is_up, uint64_t now_ms, bool f1_open) {
    if (!st) return false;
    if (is_up) {
        return ingame_logic_event(st, INGAME_EV_CANCEL_UP, now_ms, f1_open, false) == INGAME_ACT_CONSUME;
    }
    if (is_down && st->open) {
        st->cancel_held = true;
        return false;  // let ImGui observe the press and close/back cleanly
    }
    return false;
}

IngameLogicAction ingame_logic_sm35_chord(IngameInputState *st, bool l_down, bool r_down, bool minus_down,
                                          bool in_sm35, uint64_t now_ms, bool f1_open) {
    if (!st) return INGAME_ACT_PASS;
    st->chord_l_down = l_down;
    st->chord_r_down = r_down;
    st->chord_minus_down = minus_down;
    if (!l_down || !r_down || !minus_down) {
        st->chord_fired = false;
        return INGAME_ACT_PASS;
    }
    if (st->chord_fired || !in_sm35 || f1_open) return INGAME_ACT_PASS;
    if (!st->open && ingame_logic_capturing(st, now_ms)) return INGAME_ACT_PASS;
    st->chord_fired = true;
    if (st->open) {
        ingame_logic_close(st, now_ms, st->cancel_held);
        return INGAME_ACT_CLOSED;
    }
    st->btn_focused = false;
    st->post_close_debounce = false;
    st->open = true;
    return INGAME_ACT_OPENED;
}

const char *ingame_glyph_confirm(int fam, bool ab_swap) {
    if (fam == 1) return ab_swap ? "A" : "B";
    if (fam == 2) return ab_swap ? "X" : "O";
    return ab_swap ? "B" : "A";
}

const char *ingame_glyph_back(int fam, bool ab_swap) {
    if (fam == 1) return ab_swap ? "B" : "A";
    if (fam == 2) return ab_swap ? "O" : "X";
    return ab_swap ? "A" : "B";
}
