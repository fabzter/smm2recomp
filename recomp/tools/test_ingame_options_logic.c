// Headless logic tests for runtime/ui/ingame_options_logic.c (projection, focus isolation, debounce, mutual exclusion).
// `make -C recomp test-ingame-options-logic`.
#include <math.h>
#include <stdio.h>
#include <string.h>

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
                                                   -342.0f, -290.0f, 244.0f, 68.0f);
    CHECK(r_wide.x >= 790.0f && (r_wide.x + r_wide.w) <= 1290.0f,
          "Wide view button inside Settings frame and clear of OKBtn (x=%.1f..%.1f)", r_wide.x, r_wide.x + r_wide.w);
    CHECK(fabsf(r_wide.w - 488.0f) < 1.5f && fabsf(r_wide.h - 136.0f) < 1.5f,
          "2x scaled at 1440p (w=%.1f, h=%.1f)", r_wide.w, r_wide.h);

    // 3440x1440 16:9 Fit pillarboxed: vis = [440/3440, 0, 3000/3440, 1]
    IngameBtnRect r_fit = ingame_btn_project_rect(440.0f / 3440.0f, 0.0f, 3000.0f / 3440.0f, 1.0f, 3440.0f, 1440.0f,
                                                  -342.0f, -290.0f, 244.0f, 68.0f);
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

static void test_pre_cancel_while_open_and_touch(void) {
    // Reproduces Critical #1: pressing B/Esc while open must record cancel_held so ImGui close arms debounce
    IngameInputState st = {0};
    st.btn_visible = true;
    st.open = true;
    bool consumed = ingame_logic_pre_cancel_event(&st, true, false, 1000, false);
    CHECK(!consumed, "cancel down while open passes through to ImGui");
    CHECK(st.cancel_held, "cancel_held recorded while open");
    ingame_logic_close(&st, 1016, st.cancel_held);
    CHECK(ingame_logic_capturing(&st, 1032), "capturing holds after ImGui close until cancel release");
    consumed = ingame_logic_pre_cancel_event(&st, false, true, 1050, false);
    CHECK(consumed && !ingame_logic_capturing(&st, 1051), "cancel release ends debounce and consumes");

    // Reproduces Critical #3: touchscreen FINGER_DOWN hitting entry button opens & consumes
    IngameInputState tst = {0};
    tst.btn_visible = true;
    IngameBtnRect r = ingame_btn_project_rect(0.0f, 0.0f, 1.0f, 1.0f, 3440.0f, 1440.0f,
                                              -342.0f, -290.0f, 244.0f, 68.0f);
    float nx = (r.x + r.w * 0.5f) / 3440.0f;
    float ny = (r.y + r.h * 0.5f) / 1440.0f;
    CHECK(ingame_logic_touch_down(&tst, &r, nx, ny, 3440.0f, 1440.0f, 2000, false) == INGAME_ACT_OPENED && tst.open,
          "touch tap on entry button opens In-Game Options");
    CHECK(ingame_logic_touch_down(&tst, &r, nx, ny, 3440.0f, 1440.0f, 2010, false) == INGAME_ACT_CONSUME,
          "touch while open consumes event");
}

static void test_controller_prompt_glyphs(void) {
    // Reproduces Critical #2: EAST is confirm when !ab_swap, SOUTH is confirm when ab_swap
    CHECK(strcmp(ingame_glyph_confirm(0, false), "A") == 0 && strcmp(ingame_glyph_back(0, false), "B") == 0,
          "Nintendo default glyphs");
    CHECK(strcmp(ingame_glyph_confirm(0, true), "B") == 0 && strcmp(ingame_glyph_back(0, true), "A") == 0,
          "Nintendo swapped glyphs");
    CHECK(strcmp(ingame_glyph_confirm(1, false), "B") == 0 && strcmp(ingame_glyph_back(1, false), "A") == 0,
          "Xbox default glyphs (EAST=B confirms, SOUTH=A backs)");
    CHECK(strcmp(ingame_glyph_confirm(1, true), "A") == 0 && strcmp(ingame_glyph_back(1, true), "B") == 0,
          "Xbox swapped glyphs (SOUTH=A confirms, EAST=B backs)");
    CHECK(strcmp(ingame_glyph_confirm(2, false), "O") == 0 && strcmp(ingame_glyph_back(2, false), "X") == 0,
          "PlayStation default glyphs (EAST=O confirms, SOUTH=X backs)");
    CHECK(strcmp(ingame_glyph_confirm(2, true), "X") == 0 && strcmp(ingame_glyph_back(2, true), "O") == 0,
          "PlayStation swapped glyphs (SOUTH=X confirms, EAST=O backs)");
}

static void test_zl_held_before_visible_does_not_open(void) {
    IngameInputState st = {0};
    // Player holds ZL before opening Cmn_OptionWindow_00
    IngameLogicAction a = ingame_logic_event(&st, INGAME_EV_ZL_DOWN, 100, false, false);
    CHECK(a == INGAME_ACT_PASS && !st.open, "ZL while Settings hidden does not open");

    // Settings appears while ZL is still held, and trigger sends a tiny axis jitter (ZL_DOWN again)
    ingame_logic_step_btn(&st, true, true, false);
    a = ingame_logic_event(&st, INGAME_EV_ZL_DOWN, 120, false, false);
    CHECK(!st.open, "already-held ZL jitter upon Settings entry must not open In-Game Options");

    // Release ZL then press ZL cleanly -> opens
    ingame_logic_event(&st, INGAME_EV_ZL_UP, 150, false, false);
    a = ingame_logic_event(&st, INGAME_EV_ZL_DOWN, 170, false, false);
    CHECK(a == INGAME_ACT_OPENED && st.open, "fresh ZL press opens In-Game Options");
}

static void test_sm35_chord_toggle_and_guards(void) {
    IngameInputState st = {0};

    // Ignored outside SM35
    IngameLogicAction a = ingame_logic_sm35_chord(&st, true, true, true, false, 100, false);
    CHECK(a == INGAME_ACT_PASS && !st.open, "L+R+Minus ignored in SMM2");

    // Release chord, then ignored while F1 overlay is open
    ingame_logic_sm35_chord(&st, false, false, false, true, 120, false);
    a = ingame_logic_sm35_chord(&st, true, true, true, true, 140, true);
    CHECK(a == INGAME_ACT_PASS && !st.open, "L+R+Minus ignored while F1 overlay open");

    // Partial chord does not open
    ingame_logic_sm35_chord(&st, false, false, false, true, 150, false);
    CHECK(ingame_logic_sm35_chord(&st, true, true, false, true, 160, false) == INGAME_ACT_PASS && !st.open,
          "L+R without Minus does not open");

    // Full L+R+Minus opens inside SM35
    a = ingame_logic_sm35_chord(&st, true, true, true, true, 180, false);
    CHECK(a == INGAME_ACT_OPENED && st.open, "L+R+Minus opens Recomp Options in SM35");

    // Holding chord does not immediately re-close
    a = ingame_logic_sm35_chord(&st, true, true, true, true, 200, false);
    CHECK(a == INGAME_ACT_PASS && st.open, "held L+R+Minus does not re-toggle");

    // Releasing one button and pressing chord again closes it
    ingame_logic_sm35_chord(&st, true, true, false, true, 220, false);
    a = ingame_logic_sm35_chord(&st, true, true, true, true, 240, false);
    CHECK(a == INGAME_ACT_CLOSED && !st.open, "fresh L+R+Minus closes Recomp Options in SM35");
}

int main(void) {
    test_post_close_debounce_holds_until_release();
    test_f1_mutual_exclusion();
    test_ultrawide_button_projection();
    test_focused_button_isolation_and_nav();
    test_pre_cancel_while_open_and_touch();
    test_controller_prompt_glyphs();
    test_zl_held_before_visible_does_not_open();
    test_sm35_chord_toggle_and_guards();
    if (failures) {
        printf("%d FAILURE(S)\n", failures);
        return 1;
    }
    printf("ingame options logic: all pass\n");
    return 0;
}
