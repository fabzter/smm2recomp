# In-Game Options Screen & Unified Option Registry Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a single declarative Option Registry powering both the existing F1 overlay (plus Start Screen Settings) and a new GPU-rendered, SMM2-styled In-Game Options screen entered from a new "Recomp Options" button inside SMM2's native `Cmn_OptionWindow_00` settings window.

**Architecture:** A GUI-free C registry core (`options_registry_core.c`) defines all 6 tabs, visibility/enable predicates, value mappers, `"Restart"`-tag tracking, and dynamic `options_register_item()` registration; `option_rows.mm` routes row rendering, `"Restart"` tracking, and `UI_SFX_*` emission according to the active surface (`OPT_SURFACE_OVERLAY` vs. `OPT_SURFACE_INGAME`); `ingame_options.mm` draws the SMM2 cream/yellow/red modal and the `N_Btn_00` left-slot entry button inside the shared Metal/Vulkan Dear ImGui pass; and `games/smm2/mods/ingame_options.c` hooks SMM2 v3.0.3 `UIOptionMenuSeq` states and decodes real SMM2 UI BWAV sounds from RomFS at runtime.

**Tech Stack:** C11, C++/Objective-C++ (`.mm` compiled with `-fobjc-arc` on Apple, `-x c++` elsewhere), Dear ImGui (Metal & Vulkan backends), SDL3, SMM2 v3.0.3 guest hooks (`hle_override`), `rov_read_game` + `smm1_bars_sound` + `smm1_play_vol`, GNU Make.

**Spec:** [docs/superpowers/specs/2026-12-30-ingame-options-design.md](file:///Users/fabzter/src/smm/smm2recomp/docs/superpowers/specs/2026-12-30-ingame-options-design.md)

## Global Constraints

- Zero Nintendo/SMM2 RomFS assets may be committed to the repository (`python3 scripts/check_package.py` must pass); all SMM2 UI SFX are decoded at runtime from the player's own RomFS with silent fallback.
- Cross-platform rendering must use the existing Dear ImGui Metal (`recomp/runtime/nvn/metal.m`) and Vulkan (`recomp/runtime/nvn/vulkan/device.c`) passes, including frame-generation `menu_redraw()`, and keep `HEADLESS=1` builds compiling cleanly.
- `recomp/runtime/` stays game-agnostic: all SMM2-specific hooks sit behind `WEAK` symbols in `recomp/runtime/game_hooks.c`.
- Existing `g_settings` (`larecomp.ini` / `smm2.ini`) and `smm2mods.ini` persistence schemas, `LARECOMP_*` env test hooks, `Default`/`NES` F1 themes, touch scroll bounce (`scroll_bounce.h`), and Start Screen `Prelaunch` tab remain unbroken.
- Cross-thread communication between the game thread (`UIOptionMenuSeq`), main thread (`menu_handle_event`), and render thread (`menu_render`) uses lock-free atomics (or `q_lock`) with zero thread blocking.

## Review Focus

1. **Post-close `B`/`Esc` release leak (Task 3):** Closing In-Game Options while `B` or `Esc` is held for 2–4 frames must keep `ingame_options_capturing() == true` until button release (capped at 150 ms) so `Cmn_OptionWindow_00` underneath is not dismissed. *(Test: `test_post_close_debounce_holds_until_release` in `tools/test_ingame_options_logic.c`.)*
2. **Mutual exclusion with F1 overlay (Task 3):** Pressing `F1`/`Guide`/`Back+Start` while In-Game Options is open closes In-Game Options cleanly without stacking F1; opening F1 while `Cmn_OptionWindow_00` is visible suppresses the `"Recomp Options"` entry button until F1 closes. *(Test: `test_f1_mutual_exclusion` in `tools/test_ingame_options_logic.c`.)*
3. **Cross-UI sync & `"Restart"`-tag tracking across static and dynamic rows (Task 1 & Task 2):** Modifying any `"Restart"`-tagged option (static `game.language` or dynamic `Mods`/`Online` row) sets `options_restart_needed() == true` immediately for both UIs, and `RT_ON_RESET` clears it. *(Test: `test_restart_tag_and_reset` in `tools/test_options_registry.c`.)*
4. **Ultrawide (3440×1440, 21:9) & Wide view projection of the `N_Btn_00` entry button (Task 3):** Layout coordinates `(-335, -290)` in 1280×720 centered space must project into the centered 16:9 UI box inside `input_game_visible()` even when Wide view spans 21:9, keeping the button clear of pillarboxes and `L_OKBtn_00`. *(Test: `test_ultrawide_button_projection` in `tools/test_ingame_options_logic.c`.)*
5. **Focused entry button (`btn_focused`) isolation & watchdog safety (Task 3 & Task 4):** While `btn_focused == true`, `menu_input_captured()` stays `false` (touchpad remains visible, clicks outside clear `btn_focused` and pass through), `Up`/`Down` clear `btn_focused` and pass through to `Cmn_OptionWindow_00`, and `visible` clears on `cUploadAttention`/`cDisappear` or after 5 missed `cDisp` frames. *(Test: `test_focused_button_isolation_and_nav` in `tools/test_ingame_options_logic.c` and live `RECOMP_INGAME_OPT_TRACE=1` check in Task 4.)*

---

### Task 1: Headless Unified Option Registry Core & Unit Tests

**Files:**
- Create: `recomp/runtime/ui/options_registry.h`
- Create: `recomp/runtime/ui/options_registry_core.c`
- Create: `recomp/tools/test_options_registry.c`
- Modify: `recomp/Makefile:149-151`, `recomp/Makefile:400-405`, `recomp/Makefile:680-690`

**Interfaces:**
- Produces in `recomp/runtime/ui/options_registry.h`:
  - `OptTabId`: `OPT_TAB_PRELAUNCH = -1`, `OPT_TAB_SCREEN = 0`, `OPT_TAB_MODS = 2`, `OPT_TAB_ONLINE = 3`, `OPT_TAB_GAME = 5`, `OPT_TAB_ADVANCED = 6`, `OPT_TAB_CONTROLS = 8`.
  - `OptSurface`: `OPT_SURFACE_OVERLAY = 0`, `OPT_SURFACE_LAUNCHER = 1`, `OPT_SURFACE_INGAME = 2`.
  - `OptKind`: `OPT_SECTION`, `OPT_TOGGLE`, `OPT_CHOICE`, `OPT_SLIDER`, `OPT_INT`, `OPT_BUTTON`, `OPT_ACTION`, `OPT_TEXT`, `OPT_HINT_NOTE`, `OPT_CUSTOM_WIDGET`, `OPT_DYNAMIC_GROUP`.
  - `OptWidgetId`: `OPT_WIDGET_NONE`, `OPT_WIDGET_CONTROLS_BINDINGS`, `OPT_WIDGET_STICK_PREVIEW`, `OPT_WIDGET_CONTROLS_ORDER`, `OPT_WIDGET_ONLINE_SERVICE`, `OPT_WIDGET_COURSE_SOURCE`, `OPT_WIDGET_COURSE_PACK`, `OPT_WIDGET_MODS_BROWSER`, `OPT_WIDGET_LAUNCHER_UPDATES`, `OPT_WIDGET_LAUNCHER_FILES`, `OPT_WIDGET_MODS_ADVANCED`.
  - `OptContext`: `{ bool in_game, desktop, touch; OptSurface surface; float scale; void (*request_tab)(int tab_id); void (*request_close)(void); void (*request_reboot)(int kind); void (*request_fullscreen_apply)(void); void (*notify_pads_reassign)(void); void (*render_scale)(float *sx, float *sy); double (*dynamic_scale_factor)(void); int (*pad_family)(void); bool (*native_view_supported)(void); const char *(*app_version)(void); void (*shader_ahead_status)(int *state, int *items); bool (*launcher_has_settings)(void); bool (*pad_order_active)(void); }`.
  - `OptResolvedMeta`: resolved strings/ranges/choices + small scratch buffers (`label`, `hint`, `tag`, `desc`, `value`, `lo_name`, `fmt`, `choices`, `nchoices`, `def_int`, `disabled`, `wrap`, `upper`, `lo_f`, `hi_f`, `step_f`, `def_f`, `lo_i`, `hi_i`, `step_i`).
  - `OptDesc` & `OptPresenter` function-pointer vtable (`section`, `hint`, `tag`, `indent`, `disable_next`, `toggle`, `choice`, `slider`, `int_row`, `button`, `action`, `text`, `hint_note`, `custom_widget`, `dynamic_group`).
  - Functions:
    - `bool options_register_item(const OptDesc *desc);`
    - `void options_clear_dynamic_items(void);`
    - `bool options_tab_visible(OptTabId tab, const OptContext *ctx);`
    - `void options_enumerate_tab(OptTabId tab, const OptContext *ctx, void (*cb)(const OptDesc *desc, const OptResolvedMeta *meta, void *user), void *user);`
    - `void options_render_tab(OptTabId tab, const OptContext *ctx, const OptPresenter *p, void *user);`
    - `void options_mark_restart_needed(const char *reason);`
    - `bool options_restart_needed(const char **reason_out);`
    - `void options_clear_restart_needed(void);`
    - `void options_close_active(void);`

- [ ] **Step 1: Write the failing unit test `recomp/tools/test_options_registry.c`**

Create `recomp/tools/test_options_registry.c` with stub `settings_save()` / `online_rows_available()` / `game_mod_*` symbols (following `tools/test_settings_ini.c` conventions, linking only `runtime/settings.c` and `runtime/ui/options_registry_core.c`) and assertions covering:
- `test_unique_ids_and_tabs`: enumerate all 6 tabs; verify every static item has a non-empty unique `id` and valid `label`.
- `test_visibility_and_enable_predicates`: `screen.bg_fill` and `screen.low_area` are absent when `g_settings.native_view == false` and present when `true`; `advanced.upscaler` has `disabled == true` at `RES_MATCH` and `false` at `RES_Q75`; `controls.rumble_strength` has `disabled == true` when `g_settings.rumble == false`.
- `test_value_mapping_and_callbacks`: mock `OptPresenter` flips `screen.volume` (`125.0f -> g_settings.volume == 1.25f`), steps `advanced.res_mode` (`"75%" -> RES_Q75`), flips `controls.pads_from_p2` (`notify_pads_reassign` invoked and `settings_save` called).
- `test_restart_tag_and_reset`: mutating `"Restart"`-tagged `game.language` via `options_render_tab` sets `options_restart_needed(&reason) == true` (`strcmp(reason, "Language") == 0`); calling `options_clear_restart_needed()` resets it to `false` (simulating `RT_ON_RESET`).
- `test_extensibility_registration`: calling `options_register_item()` adds a synthetic option (`"test.custom_opt"`, `OPT_TAB_GAME`) visible to both `OPT_SURFACE_OVERLAY` and `OPT_SURFACE_INGAME` enumerations; `options_clear_dynamic_items()` removes it.

- [ ] **Step 2: Wire `test-options-registry` and `UI_C_SRC` into `recomp/Makefile` and verify test fails**

In `recomp/Makefile`:
- Update `UI_SRC` / `UI_OBJ` so `.c` files in `runtime/ui/` compile into `UI_OBJ` (preserving `UI_OBJ :=` when `HEADLESS=1`).
- Add `test-options-registry` build and run target alongside `test-settings-ini`.
- Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-options-registry`
- Expected: FAIL with missing `runtime/ui/options_registry.h` / `options_registry_core.c`.

- [ ] **Step 3: Implement `recomp/runtime/ui/options_registry.h` and `recomp/runtime/ui/options_registry_core.c`**

Encode every tab, section, row, platform `#ifdef` (`GAME_LA_SETTINGS`, `__APPLE__`, `MENU_MOBILE`), visibility predicate, disabled predicate, dynamic metadata formatter, `g_settings` mapper (`res_mode`, `upscaler`, `volume` <-> `%`), side effect (`settings_save`, `g_want_fullscreen_apply` via `ctx->request_fullscreen_apply`, `input_pads_reassign`), and custom widget slot matching `recomp/runtime/ui/menu.mm`'s `tab_game`, `tab_screen`, `tab_about`, `tab_online`, `tab_mods`, `tab_advanced`, `mods_advanced_rows`, and `tabs_body` visibility 1:1. Support up to 64 dynamically registered items sorted cleanly with static items by `(tab, order, seq)`. Provide a weak default `options_close_active(void) {}` so headless test binaries link without UI code.

- [ ] **Step 4: Run tests to verify pass**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-options-registry`
Expected: PASS (`options registry: all pass`).

- [ ] **Step 5: Commit**

```bash
git -C /Users/fabzter/src/smm/smm2recomp add recomp/Makefile recomp/runtime/ui/options_registry.h recomp/runtime/ui/options_registry_core.c recomp/tools/test_options_registry.c
git -C /Users/fabzter/src/smm/smm2recomp commit -m "feat(ui): add headless unified option registry and unit tests"
```

---

### Task 2: Presenter Routing in `option_rows.mm` & Refactor F1 Overlay / Start Screen onto Registry

**Files:**
- Modify: `recomp/runtime/ui/option_rows.h:1-60`
- Modify: `recomp/runtime/ui/option_rows.mm:1-512`
- Modify: `recomp/runtime/ui/menu.mm:85-130`, `recomp/runtime/ui/menu.mm:760-1495`, `recomp/runtime/ui/menu.mm:1530-1565`
- Modify: `recomp/runtime/ui/mods_page.mm:100-150`, `recomp/runtime/ui/mods_page.mm:250-260`, `recomp/runtime/ui/mods_page.mm:600-641`
- Modify: `recomp/runtime/ui/online_rows.mm:60-77`
- Modify: `recomp/runtime/ui/controls_ui.mm:50-60`
- Modify: `recomp/runtime/ui/launcher.mm:735-750`

**Interfaces:**
- Consumes: `options_registry.h` (`OptTabId`, `OptContext`, `OptPresenter`, `OptWidgetId`, `options_render_tab`, `options_mark_restart_needed`, `options_clear_restart_needed`, `options_restart_needed`, `options_tab_visible`).
- Produces:
  - In `option_rows.h`: `void opt_set_ingame_style(bool on);` (switches row cards, switches, segments, arrows, text fields, section headers, and hints between F1 Default/NES style and SMM2 cream/yellow/orange/red style; automatically emits `game_ui_sfx` on interaction and calls `options_mark_restart_needed(label)` whenever a changed row carries `tag == "Restart"`).
  - In `menu.mm`:
    - `extern "C" void options_close_active(void);` (closes F1 overlay and/or In-Game Options)
    - `const OptPresenter *menu_overlay_presenter(void);`
    - `void menu_build_opt_context(OptContext *ctx, OptSurface surface, bool in_game, float scale, void (*request_tab)(int));`
    - `void menu_draw_custom_widget(OptWidgetId widget, const OptContext *ctx);`
    - `bool menu_any_restart_pending(const char **reason_out);` (combines `options_restart_needed()` with `net_backend_restart_needed()` and `usermods_changed_since_start()`)

- [ ] **Step 1: Add `opt_set_ingame_style(bool on)`, automatic `"Restart"` tracking, and `UI_SFX_*` hooks to `option_rows.h` / `option_rows.mm`**

Update `option_rows.h` and `option_rows.mm` so:
- `opt_set_ingame_style(bool on)` switches row rendering between existing F1 (`Default`/`NES`) visuals and SMM2 card visuals (warm ivory fill `#FFFDF2`/`#FFFFFF`, soft gold border `#E2CF8E`, animated SMM2 orange `#FF9900` focus ring + left stripe, SMM2 green `#26B846` switch track, `#E60012` red active choice pill, dark espresso `#4A2C0A` text, red/orange tag pill, light warm help block `#FFF6D6`).
- Whenever a row returns a mutation and `tag == "Restart"`, `options_mark_restart_needed(in.label)` is called automatically (covering both static items and dynamic `mods_page.mm` / `online_rows.mm` rows).
- When `ingame_style` is active, focus movement emits `UI_SFX_MOVE`, toggle emits `UI_SFX_TOGGLE`, choice/slider/int step emits `UI_SFX_CONFIRM` (or `UI_SFX_DENY` when trying to alter a disabled row), and button/action activation emits `UI_SFX_CONFIRM`.

- [ ] **Step 2: Refactor `menu.mm` tabs onto `options_registry.h` and export shared presenter/widget helpers**

Replace the imperative bodies of `tab_game`, `tab_screen`, `tab_about`, `tab_online`, `tab_mods`, `tab_advanced` in `menu.mm` with `menu_build_opt_context` + `options_render_tab(tab_id, &ctx, menu_overlay_presenter(), NULL)`. Implement `menu_draw_custom_widget()` dispatching `OPT_WIDGET_*` to `controls_bindings_draw`, `stick_preview`, `controls_order_draw`, `online_page`, `mods_page`, `mods_advanced_rows`, `launcher_update_rows`, and `launcher_files_rows`. Update `tabs_body` to query `options_tab_visible()`. Preserve `Default`/`NES` palettes, F1 bottom bar, `menu_tabs_draw()` for Start Screen, touch bounce, and all `LARECOMP_*` env hooks. Call `options_clear_restart_needed()` in `RT_ON_RESET(menu_reset)`.

- [ ] **Step 3: Update shared reboot/close actions and Controller Order availability**

Update `mods_page.mm`, `online_rows.mm`, and `launcher.mm` where rebooting calls `menu_toggle()` / `menu_close()` to call `options_close_active()` instead. Update `controls_ui.mm:54` so `"Controller order"` appears whenever `menu_is_open() || ingame_options_is_open()`. (Guard or remove unused legacy `game_mod_rows` dead code only if needed cleanly.)

- [ ] **Step 4: Build and run regression tests**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-options-registry test-settings-ini test-bind-ini test-online-setup test-pad-order test-rumble-mix && make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all`
Expected: All test targets PASS and `smm2recomp` + `smm2game.dylib` compile with zero errors.

- [ ] **Step 5: Commit**

```bash
git -C /Users/fabzter/src/smm/smm2recomp add recomp/runtime/ui/option_rows.h recomp/runtime/ui/option_rows.mm recomp/runtime/ui/menu.mm recomp/runtime/ui/mods_page.mm recomp/runtime/ui/online_rows.mm recomp/runtime/ui/controls_ui.mm recomp/runtime/ui/launcher.mm
git -C /Users/fabzter/src/smm/smm2recomp commit -m "refactor(ui): drive F1 overlay and Start Screen tabs from unified option registry"
```

---

### Task 3: In-Game SMM2 Options Screen, Native Entry Button Overlay, Input Isolation & Logic Tests

**Files:**
- Modify: `recomp/runtime/game_hooks.c:125-140`
- Modify: `recomp/runtime/nvn/null/null.c:135-145`
- Create: `recomp/runtime/ui/ingame_options.h`
- Create: `recomp/runtime/ui/ingame_options_logic.c`
- Create: `recomp/runtime/ui/ingame_options.mm`
- Create: `recomp/tools/test_ingame_options_logic.c`
- Modify: `recomp/runtime/ui/menu.mm:85-130`, `recomp/runtime/ui/menu.mm:210-320`, `recomp/runtime/ui/menu.mm:1765-1790`, `recomp/runtime/ui/menu.mm:1995-2010`
- Modify: `recomp/runtime/hle/input.c:1015-1035`
- Modify: `recomp/Makefile:680-690`

**Interfaces:**
- Produces in `recomp/runtime/game_hooks.c` (weak defaults):
  - `WEAK void game_ui_sfx(int sfx);`
  - `WEAK void game_ingame_option_btn_state(bool *visible, float *alpha, bool *ok_focused);`
- Produces in `recomp/runtime/ui/ingame_options.h`:
  - `typedef enum { UI_SFX_NONE = 0, UI_SFX_OPEN, UI_SFX_CLOSE, UI_SFX_MOVE, UI_SFX_CONFIRM, UI_SFX_TOGGLE, UI_SFX_TAB, UI_SFX_BACK, UI_SFX_DENY } GameUiSfx;`
  - `typedef struct { float x, y, w, h; } IngameBtnRect;`
  - `IngameBtnRect ingame_btn_project_rect(float vis_x0, float vis_y0, float vis_x1, float vis_y1, float disp_w, float disp_h, float layout_cx, float layout_cy, float layout_w, float layout_h);`
  - Pure testable state machine `IngameInputState` (`step_btn_state`, `handle_event_logic`, `post_close_tick`) used by both `ingame_options.mm` and `test_ingame_options_logic.c`.
  - Public UI API:
    - `bool ingame_options_is_open(void);`
    - `void ingame_options_open(void);`
    - `void ingame_options_close(void);`
    - `bool ingame_options_capturing(void);`
    - `bool ingame_options_btn_nav_active(void);`
    - `bool ingame_options_handle_event(const SDL_Event *e);`
    - `bool ingame_options_draw(float disp_w, float disp_h, float scale, int safe_x, int safe_y, int safe_w, int safe_h, ImFont *font, ImFont *font_big, float dt, bool f1_open, bool ab_swapped, int pad_family);`
    - `void ingame_options_reset(void);`
    - `bool ingame_options_should_render(void);` (true when open OR `game_ingame_option_btn_state` says visible OR debounce active)

- [ ] **Step 1: Write failing logic tests in `recomp/tools/test_ingame_options_logic.c` and add Makefile target**

Pin all 4 logic/layout Review Focus cases cleanly in pure C:
- `test_post_close_debounce_holds_until_release`: opening then closing while `B`/`Esc` is still held keeps `capturing == true` for subsequent frames until key/button release (and expires safely if held past 150 ms).
- `test_f1_mutual_exclusion`: `F1` pressed while `open == true` closes In-Game Options without opening F1; while `f1_open == true`, entry button visibility and activation are suppressed.
- `test_ultrawide_button_projection`: project layout center `(-335, -290)`, size `(280, 68)` for both Wide view 3440×1440 (`visible = [0, 0, 1, 1]`) and 16:9 pillarboxed 3440×1440 (`visible = [0.128, 0, 0.872, 1]`); verify computed screen rect lies inside the centered 16:9 box (`x >= 440`, `x + w < 1720`, well clear of `L_OKBtn_00` at `x = 0, w = 430` centered at `x = 1720`).
- `test_focused_button_isolation_and_nav`: with `visible == true && ok_focused == true`, `D-pad Left` sets `btn_focused = true`, `capturing == false`, `btn_nav_active == true`; click outside button clears `btn_focused` and returns `pass_through`; `D-pad Up`/`Down` clears `btn_focused` and returns `pass_through`; `D-pad Right` or `B`/`Esc` clears `btn_focused` and consumes; `A`/`Enter`/`ZL` opens In-Game Options (`capturing == true`); losing `ok_focused` or `visible` clears `btn_focused` automatically.

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-ingame-options-logic`
Expected: FAIL before `ingame_options.h` / `ingame_options_logic.c` exist.

- [ ] **Step 2: Implement `ingame_options.h`, `ingame_options_logic.c`, weak hooks in `game_hooks.c`, and `null.c` stub**

Add `game_ui_sfx` and `game_ingame_option_btn_state` weak defaults in `runtime/game_hooks.c`, add `bool ingame_options_btn_nav_active(void) { return false; }` in `runtime/nvn/null/null.c`, and implement the pure projection + state machine in `ingame_options.h` / `ingame_options_logic.c`. Run `make -C recomp test-ingame-options-logic` to verify it passes.

- [ ] **Step 3: Implement `recomp/runtime/ui/ingame_options.mm`**

Implement the GPU-rendered SMM2-styled modal card and the `Cmn_OptionWindow_00` left-slot entry button:
- **Entry button (`N_Btn_00` at `(-335, -290)`):** Uses `input_game_visible` + `ingame_btn_project_rect`, draws cream pill with warm brown border, label `"Recomp Options"`, controller-family badge (`ZL`/`LT`/`L2`), fades with guest `alpha`, and pulses orange focus ring when `btn_focused == true` or hovered. Hidden when `f1_open` or `ingame_options_is_open()`.
- **Modal card:** Warm dim backdrop; centered card (`min(w * 0.92, 1180 * scale)` × `h * 0.86`) in cream `#FFFCE8` with `#FACD00` yellow frame + header `"Recomp Options"` + `[B] Back` pill; horizontal pill tab bar with `#E60012` red active tab and `[L]`/`[R]` badges; `options_render_tab` inside scrolling `BeginChild` with `opt_set_ingame_style(true)` and pushed SMM2 light ImGui colors for custom widgets (`controls_bindings_draw`, `stick_preview`, `controls_order_draw`, etc.) + `osk_draw()` support when editing text fields via controller; sticky inline Restart banner above the footer when `menu_any_restart_pending()` is true (`[Restart Game]` with 2-step confirmation); dark warm `#3A2610` footer showing family/AB-swap-aware prompts (`[A] Select`, `[◀▶] Change`, `[L]/[R] Tab`, `[B] Back`).

- [ ] **Step 4: Wire `ingame_options` into `menu.mm` and `input.c`**

- `menu.mm`:
  - `capturing()` includes `ingame_options_capturing()`.
  - `options_close_active()` closes both `set_open(false)` and `ingame_options_close()`.
  - `menu_handle_event()` delegates to `ingame_options_handle_event()` when not captured by F1/OSK, and on `F1`/`Guide`/`Back+Start` while `ingame_options_is_open()` closes In-Game Options cleanly without opening F1. Also respect `bind_capture_event` and `input_pad_order_event` while `ingame_options_is_open()`.
  - `menu_render()` updates its early-return guard to include `|| ingame_options_should_render()` and draws `ingame_options_draw(...)` inside the shared ImGui frame (so `menu_redraw()` also redraws it for frame generation).
  - `RT_ON_RESET(menu_reset)` calls `ingame_options_reset()`.
- `input.c`:
  - In `fill_state()`, gate digital/stick gameplay inputs with `bool menu = menu_input_captured() || game_overlay_captured();` and when `ingame_options_btn_nav_active()` is true, mask controller/keyboard button & stick movement (`b = script_buttons; lx = clamp_axis(script_lx);`) while keeping `touch_handle_event()` and `touchpad_visible()` unaffected.

- [ ] **Step 5: Run tests & build**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-ingame-options-logic test-options-registry && make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all`
Expected: PASS (`test_ingame_options_logic`, `test_options_registry`) and clean compile.

- [ ] **Step 6: Commit**

```bash
git -C /Users/fabzter/src/smm/smm2recomp add recomp/Makefile recomp/runtime/game_hooks.c recomp/runtime/nvn/null/null.c recomp/runtime/hle/input.c recomp/runtime/ui/menu.mm recomp/runtime/ui/ingame_options.h recomp/runtime/ui/ingame_options_logic.c recomp/runtime/ui/ingame_options.mm recomp/tools/test_ingame_options_logic.c
git -C /Users/fabzter/src/smm/smm2recomp commit -m "feat(ui): add SMM2-styled in-game options screen and entry button overlay"
```

---

### Task 4: SMM2 `UIOptionMenuSeq` Guest Hook, Runtime RomFS UI SFX & Live Verification

**Files:**
- Create: `recomp/games/smm2/mods/ingame_options.c`

**Interfaces:**
- Consumes: `mod.h`, `romfs_overlay.h` (`rov_read_game`, `rov_free`), `smm1/smm1_audio.h` (`SPcm`, `smm1_bars_sound`, `smm1_play_vol`), `runtime/ui/ingame_options.h` (`GameUiSfx`).
- Produces: overrides weak hooks `game_ingame_option_btn_state(bool *visible, float *alpha, bool *ok_focused)` and `game_ui_sfx(int sfx)`.

- [ ] **Step 1: Implement `recomp/games/smm2/mods/ingame_options.c`**

- Hook SMM2 v3.0.3 `UIOptionMenuSeq` state functions identified in `main_643.c`:
  - `MAIN_ADDR(0x1848720)` (`State::cAppear`): ramp atomic `alpha` up cleanly, `visible = false`, `ok_focused = false`.
  - `MAIN_ADDR(0x1849180)` (`State::cDisp`): while in interactive substate (`g32(self + 0x280) == 3`) and not leaving (`g32(self + 0x294) == 0`), publish atomic `visible = true`, `alpha = 1.0f`, stamp frame counter for 5-frame staleness watchdog, and read `ok_focused` from `UIOptionMenuPage`'s cursor manager / `L_OKBtn_00` state (emitting structured offset diagnostics under `RECOMP_INGAME_OPT_TRACE=1` so live verification can confirm or refine the `ok_focused` / modal-open check on Main Menu & Pause Menu Settings).
  - `MAIN_ADDR(0x1849700)` (`State::cUploadAttention`) and `MAIN_ADDR(0x1849880)` (`State::cDisappear`): immediately set `visible = false`, `ok_focused = false`.
- Reset atomics in `RT_ON_RESET`.
- Implement `game_ui_sfx(int sfx)`: lazily decode real SMM2 BWAVs at runtime from `Sound/Resource/UICmn_OptionWindow.bars` (`se_ui_common_decideoption`) and `Sound/Resource/CommonUI.bars` (`se_ui_common_cursor04_b`, `se_ui_common_decide00`, `se_ui_common_smalldecide00`, `se_ui_common_select_tabmove`, `se_ui_common_cancel00`, `se_ui_common_closebtn00`, `se_ui_common_decide_invalid`) via `rov_read_game` + `smm1_bars_sound`, play via `smm1_play_vol`, enforce a 45 ms cooldown on `UI_SFX_MOVE`, and fall back silently if RomFS archives are absent.

- [ ] **Step 2: Build binary, macOS `.app`, and run full test + packaging checks**

Run:
```bash
make -C /Users/fabzter/src/smm/smm2recomp/recomp test-options-registry test-ingame-options-logic test-settings-ini test-bind-ini test-online-setup test-pad-order test-rumble-mix && \
python3 /Users/fabzter/src/smm/smm2recomp/scripts/check_package.py && \
make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all && \
make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 app-macos && \
codesign --verify --strict "/Users/fabzter/src/smm/smm2recomp/recomp/build/Super Mario Maker 2.app"
```
Expected: Every test passes, `check_package.py` passes, and `Super Mario Maker 2.app` builds and passes strict codesign.

- [ ] **Step 3: Live guest offset verification & interactive UX walkthrough (`RECOMP_INGAME_OPT_TRACE=1`)**

Verify against the live running game at both 16:9 and 3440×1440 Wide view:
- Open Main Menu → Settings and Pause Menu → Settings: confirm `N_Btn_00` left-slot button `"Recomp Options"` aligns at `(-335, -290)`, fades cleanly, and `ok_focused` tracks SMM2's cursor on `OK` accurately (adjust any `ok_focused` or sub-modal offset discovered by `RECOMP_INGAME_OPT_TRACE=1` and re-run Step 2).
- Open via click, `ZL`, and `D-pad Left` → `A`; walk all 6 tabs, bindings table, stick preview, Controller Order, Online + OSK, Mods + GameBanana, Restart banner, SMM2 SFX, F1 bidirectional sync, and `B` return without dismissing `Cmn_OptionWindow_00`.

- [ ] **Step 4: Commit**

```bash
git -C /Users/fabzter/src/smm/smm2recomp add recomp/games/smm2/mods/ingame_options.c
git -C /Users/fabzter/src/smm/smm2recomp commit -m "feat(smm2): hook UIOptionMenuSeq and wire runtime SMM2 UI sound effects"
```
