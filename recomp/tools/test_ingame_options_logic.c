// Headless logic tests for runtime/ui/ingame_options_logic.c (projection, focus isolation, debounce, mutual exclusion).
// `make -C recomp test-ingame-options-logic`.
#include <math.h>
#include <stdio.h>

#include "../runtime/ui/ingame_options.h"

static int failures;
#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        if (!(cond)) { printf("  %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; }     \
    } while (0)

static void test_post_close_debounce_holds_until_release(void) {
    IngameInputState st = {0};
    st.btn_visible = true;
    st.open = true;

    // Closing while cancel (B / Esc) is pressed down starts debounce
    IngameLogicAction a = ingame_logic_event(&st, INGAME_EV_CANCEL_DOWN, 1000, false, false);
    CHECK(a == INGAME_ACT_CLOSED, "cancel down closes screen");
    CHECK(!st.open, "screen closed");
    CHECK(st.post_close_debounce, "debounce active after close");
    CHECK(ingame_logic_capturing(&st, 1016), "still capturing 16 ms after close");
    CHECK(ingame_logic_capturing(&st, 1100), "still capturing 100 ms while B held");

    // Releasing cancel ends debounce immediately
    a = ingame_logic_event(&st, INGAME_EV_CANCEL_UP, 1110, false, false);
    CHECK(a == INGAME_ACT_CONSUME, "cancel release consumed during debounce");
    CHECK(!st.post_close_debounce, "debounce cleared on release");
    CHECK(!ingame_logic_capturing(&st, 1111), "capturing off after release");

    // If release event was missed, 150 ms timeout clears debounce cleanly
    st.open = true;
    ingame_logic_event(&st, INGAME_EV_CANCEL_DOWN, 2000, false, false);
    CHECK(ingame_logic_capturing(&st, 2140), "still capturing at 140 ms");
    CHECK(!ingame_logic_capturing(&st, 2160), "debounce expires after 150 ms timeout");
}

static void test_f1_mutual_exclusion(void) {
    IngameInputState st = {0};
    st.btn_visible = true;
    st.open = true;

    // F1 while In-Game Options open closes it without opening F1
    IngameLogicAction a = ingame_logic_event(&st, INGAME_EV_F1_OR_GUIDE, 100, false, false);
    CHECK(a == INGAME_ACT_CLOSED, "F1 closes open In-Game Options");
    CHECK(!st.open, "In-Game Options is closed");

    // While F1 is open, native entry button is suppressed and ZL / Left cannot open it
    st.btn_visible = true;
    st.ok_focused = true;
    CHECK(!ingame_logic_btn_shown(&st, true), "entry button hidden while F1 is open");
    a = ingame_logic_event(&st, INGAME_EV_ZL_DOWN, 200, true, false);
    CHECK(a == INGAME_ACT_PASS && !st.open, "ZL does not open while F1 open");
}

static void test_ultrawide_button_projection(void) {
    // 3440x1440 Wide view: vis = [0, 0, 1, 1], 2D UI lives in centered 2560x1440 box [440..3000]
    IngameBtnRect r_wide = ingame_btn_project_rect(0.0f, 0.0f, 1.0f, 1.0f, 3440.0f, 1440.0f,
                                                   -370.0f, -290.0f, 260.0f, 68.0f);
    CHECK(r_wide.x >= 440.0f && (r_wide.x + r_wide.w) < 1290.0f,
          "Wide view button inside 16:9 left half and clear of OKBtn (x=%.1f..%.1f)", r_wide.x, r_wide.x + r_wide.w);
    CHECK(fabsf(r_wide.w - 520.0f) < 1.5f && fabsf(r_wide.h - 136.0f) < 1.5f,
          "2x scaled at 1440p (w=%.1f, h=%.1f)", r_wide.w, r_wide.h);

    // 3440x1440 16:9 Fit pillarboxed: vis = [440/3440, 0, 3000/3440, 1]
    IngameBtnRect r_fit = ingame_btn_project_rect(440.0f / 3440.0f, 0.0f, 3000.0f / 3440.0f, 1.0f, 3440.0f, 1440.0f,
                                                  -370.0f, -290.0f, 260.0f, 68.0f);
    CHECK(fabsf(r_wide.x - r_fit.x) < 1.0f && fabsf(r_wide.y - r_fit.y) < 1.0f,
          "Wide view and 16:9 Fit project identically (%.1f,%.1f vs %.1f,%.1f)",
          r_wide.x, r_wide.y, r_fit.x, r_fit.y);
}

static void test_focused_button_isolation_and_nav(void) {
    IngameInputState st = {0};
    ingame_logic_step_btn(&st, true, true, false);
    CHECK(ingame_logic_btn_shown(&st, false), "button visible when guest shows Settings");

    // Left from OK focuses Recomp Options button without suppressing pointer/touchpad capture
    IngameLogicAction a = ingame_logic_event(&st, INGAME_EV_LEFT, 100, false, false);
    CHECK(a == INGAME_ACT_CONSUME && st.btn_focused, "Left focuses Recomp button");
    CHECK(!ingame_logic_capturing(&st, 100), "btn_focused does NOT trigger full menu_input_captured");
    CHECK(ingame_logic_btn_nav_active(&st), "gamepad nav is masked while btn_focused");

    // Up / Down clears btn_focused and passes through to Cmn_OptionWindow_00 rows above
    a = ingame_logic_event(&st, INGAME_EV_UP, 150, false, false);
    CHECK(a == INGAME_ACT_PASS && !st.btn_focused, "Up clears btn_focused and passes through");

    // Focus again, click outside clears btn_focused and passes through
    ingame_logic_event(&st, INGAME_EV_LEFT, 200, false, false);
    CHECK(st.btn_focused, "re-focused");
    IngameBtnRect r = {100.0f, 500.0f, 200.0f, 60.0f};
    a = ingame_logic_ptr_click(&st, &r, 900.0f, 300.0f, 220, false);
    CHECK(a == INGAME_ACT_PASS && !st.btn_focused, "click outside clears btn_focused and passes through");

    // Right / B clears btn_focused and consumes so SMM2 stays on OK
    ingame_logic_event(&st, INGAME_EV_LEFT, 250, false, false);
    a = ingame_logic_event(&st, INGAME_EV_CANCEL_DOWN, 260, false, false);
    CHECK(a == INGAME_ACT_CONSUME && !st.btn_focused && !st.open, "B returns to OK without closing window");

    // Confirm while btn_focused opens In-Game Options
    ingame_logic_event(&st, INGAME_EV_LEFT, 300, false, false);
    a = ingame_logic_event(&st, INGAME_EV_CONFIRM, 320, false, false);
    CHECK(a == INGAME_ACT_OPENED && st.open && !st.btn_focused && ingame_logic_capturing(&st, 320),
          "A opens In-Game Options and raises capturing");

    // Losing ok_focused or visible clears btn_focused automatically
    st.open = false;
    st.btn_focused = true;
    ingame_logic_step_btn(&st, true, false, false);
    CHECK(!st.btn_focused, "losing ok_focused clears btn_focused");
    st.btn_focused = true;
    ingame_logic_step_btn(&st, false, true, false);
    CHECK(!st.btn_focused, "losing btn_visible clears btn_focused");
}

int main(void) {
    test_post_close_debounce_holds_until_release();
    test_f1_mutual_exclusion();
    test_ultrawide_button_projection();
    test_focused_button_isolation_and_nav();
    if (failures) {
        printf("%d FAILURE(S)\n", failures);
        return 1;
    }
    printf("ingame options logic: all pass\n");
    return 0;
}
