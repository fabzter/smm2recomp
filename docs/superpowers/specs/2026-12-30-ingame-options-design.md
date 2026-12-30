# In-Game Options Screen & Unified Option Registry — Design Spec

- **Date:** 2026-12-30
- **Status:** Draft — Pending Approval
- **Scope:** Project (full design)

---

## 1. Intent & Why

Today, recomp runtime and mod settings are exposed only through the F1 Dear ImGui overlay (`recomp/runtime/ui/menu.mm`, also embedded as the Start Screen's Settings view). While that overlay remains useful as an always-available quick menu, players should also be able to adjust every recomp and mod setting naturally from inside Super Mario Maker 2 itself—specifically through a new **"Recomp Options"** button inside SMM2's native Settings window (`Cmn_OptionWindow_00`), reachable from both Main Menu → Settings and Pause Menu → Settings.

Equally important is the structural foundation: rather than building a second hardcoded list of options for the in-game screen, both interfaces must be driven by a **single declarative Option Registry**. Adding, removing, renaming, or changing any option in that registry updates both the F1 overlay (plus Start Screen Settings) and the new In-Game Options screen automatically, establishing a clean, extensible foundation for future in-game options and features.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **Single source of truth (`recomp/runtime/ui/options_registry.h` + implementation):** One declarative Option Registry owns all option tabs, sections, standard rows, dynamic game-contributed rows (`recomp/runtime/game_rows.h`), and custom widget slots. Both frontends render directly from this registry.
- **100% option parity:** All 6 in-game tabs (`Game`, `Screen & Sound`, `Controls`, `Online`, `Mods`, `Advanced`) and all custom widgets—Controls bindings table, live stick dead-zone visualizer, Controller Order screen, Online service selector + token fields + on-screen keyboard (`osk.mm`), Built-in / Installed / GameBanana mod pages, Shader preparation status, and in-screen Restart prompt—work identically in both UIs.
- **Native entry point inside SMM2's Settings window (`Cmn_OptionWindow_00`):** A new **"Recomp Options"** button placed in the open left space of `Cmn_OptionWindow_00`'s bottom bar (`N_Btn_00`), preserving all native SMM2 settings (Character, Dash/Jump, Comments, etc.).
- **Authentic SMM2 visual & audio feel:** Warm cream/yellow/red/blue `Cmn_OptionWindow_00` styling, controller button badges honoring `g_settings.prompts` and `g_settings.menu_ab_swap`, and live SMM2 UI sound effects decoded at runtime from the player's own RomFS (`CommonUI.bars`, `UICmn_OptionWindow.bars`).
- **Crisp GPU rendering across aspect ratios & backends:** Runs cleanly at 16:9, 16:10, 21:9 (e.g., 3440×1440 Wide view), 4K Retina, and mobile/touch on both Metal and Vulkan, including frame-generation redraw (`menu_redraw()`).
- **Runtime & game extensibility:** Future runtime options or game-specific options register declaratively once and immediately appear in both UIs, guarded by headless unit tests.

### Non-Goals
- Removing, deprecating, or redesigning the existing F1 overlay or Start Screen Settings (`launcher.mm`).
- Modifying or replacing SMM2's native settings inside `Cmn_OptionWindow_00`.
- Localizing the Recomp UI into non-English languages (the runtime UI remains English-only; the game `Language` option remains unchanged).
- Shipping any Nintendo/SMM2 RomFS assets (audio, textures, fonts, layouts) in the repository.

### Anti-Goals
- Duplicated option lists where two UIs must be updated separately and drift out of sync.
- Regressions to F1 overlay themes (`Default` / `NES`), bottom bar (`Resume` / `Restart game` / `Quit`), touch scroll bounce (`scroll_bounce.h`), Start Screen `Prelaunch` tab, or existing environment test hooks (`LARECOMP_MENU_TAB`, `LARECOMP_MODS_PAGE`, `LARECOMP_OPT_HELP`, `LARECOMP_MENU_SCROLL`, etc.).
- Input bleed: button presses inside Recomp Options leaking to `Cmn_OptionWindow_00` underneath, closing Recomp Options with `B` accidentally dismissing `Cmn_OptionWindow_00`, or stacking the F1 overlay and In-Game Options simultaneously.
- Fragile synthesis of fake Nintendo C++ `UIButton` heap objects or vtables inside guest memory.
- Blurry 720p software-rasterized text on high-DPI or ultrawide screens.

---

## 3. Constraints

- **Cross-platform rendering:** Must render inside the existing Dear ImGui Metal (`recomp/runtime/nvn/metal.m`) and Vulkan (`recomp/runtime/nvn/vulkan/device.c`) passes, including frame-generation `menu_redraw()` which re-submits the previous frame's draw data without starting a new UI frame.
- **Zero ROM assets in repo:** Enforced by `scripts/check_package.py`. Any SMM2 UI SFX are decoded at runtime from the player's own RomFS via `rov_read_game` + `smm1_bars_sound` + `smm1_play`, falling back silently when RomFS is absent or a sound cannot be decoded.
- **Game-agnostic runtime:** `recomp/runtime/` is shared across recomp targets (for instance `#ifdef GAME_LA_SETTINGS`). SMM2-specific hooks (option window state observation, UI SFX playback) must sit behind `WEAK` runtime hooks in `recomp/runtime/game_hooks.c` and be implemented in `recomp/games/smm2/mods/ingame_options.c`.
- **Persistence & existing test compatibility:** `g_settings` (`larecomp.ini` / `smm2.ini`) and `smm2mods.ini` schemas must stay unchanged; existing unit tests (`test-settings-ini`, `test-bind-ini`, `test-online-setup`, `test-pad-order`, `test-rumble-mix`) must continue to pass cleanly.
- **Thread boundaries:**
  - Guest `UIOptionMenuPage` hooks run on the game CPU thread.
  - SDL input handling runs on the main/UI thread (`menu_handle_event`).
  - Rendering (`menu_render` / `menu_redraw`) runs on the render thread.
  - Cross-thread state uses atomics (or the existing event queue lock `q_lock`) with zero blocking of either the game thread or render thread.

---

## 4. Approaches Considered

| Approach | Summary | Trade-offs | Verdict |
|---|---|---|---|
| **A. Unified Declarative Option Registry + GPU-Rendered SMM2-Styled In-Game Screen** | Refactor F1 overlay options into a single declarative registry (`OptDesc` + `OptPresenter`). Render the new In-Game Options screen on GPU in SMM2's `Cmn_OptionWindow_00` style from the exact same registry, launched via a native button inside `Cmn_OptionWindow_00`. | Crisp text & widgets at any DPI/ultrawide resolution; portable across Metal & Vulkan; supports full interactive widgets (bindings table, stick preview, OSK, GameBanana); genuine single source of truth; moderate initial refactor of `menu.mm` rows. | **Selected** |
| **B. Native BFLYT Layout Injection + Software Rasterizer (`mods/smm1/lyt.c`)** | Draw options into a 1280×720 CPU software RGBA buffer composited via `game_overlay_image`. | 720p software output looks soft at 1440p/4K; poor fit for complex widgets (live stick preview, rebinding, GameBanana browser, OSK); forces a second imperative UI list separate from `runtime/ui/`. | Rejected |
| **C. SMM2 Look as a 3rd Theme on F1 Overlay Window** | Add a theme palette to `kThemes[]` in `menu.mm` and open F1 from `Cmn_OptionWindow_00`. | Leaves imperative row code in `menu.mm` intact rather than establishing a data-driven foundation; retains F1 desktop chrome (`Resume`/`Restart`/`Quit` bottom bar) instead of a focused in-game screen. | Rejected |

---

## 5. Detailed Architecture

```
                         +------------------------------------+
                         |      Unified Option Registry       |
                         |  (options_registry.h / pure core)  |
                         |                                    |
                         |  • Static OptDesc table (6 tabs)   |
                         |  • options_register_item() API     |
                         |  • game_rows.h / GameModItem bridge|
                         |  • predicates, restart tracking    |
                         +-----------------+------------------+
                                           |
                          options_render_tab(tab, ctx, &presenter)
                                 /                    \
                                v                      v
        +-------------------------------+    +-------------------------------+
        |   Frontend 1: F1 Overlay &    |    |  Frontend 2: In-Game Options  |
        |   Start Screen Settings       |    |  (ingame_options.mm)          |
        |   (menu.mm + option_rows.mm)  |    |                               |
        |                               |    |  • SMM2 cream/yellow/red card |
        |  • kOverlayPresenter          |    |  • kIngamePresenter           |
        |  • Default & NES themes       |    |  • Prompt badges & UI SFX     |
        |  • Resume/Restart/Quit bar    |    |  • Inline Restart banner      |
        +-------------------------------+    +---------------+---------------+
                                                             ^
                                                             | opens / closes
                                                             | (debounced capture)
                                             +---------------+---------------+
                                             | Cmn_OptionWindow_00 Entry     |
                                             | (mods/ingame_options.c +      |
                                             |  runtime/game_hooks.c)        |
                                             |                               |
                                             | • Left slot (-335, -290)      |
                                             | • Click/Touch, ZL, Left->OK   |
                                             +-------------------------------+
```

### Component 1: Unified Declarative Option Registry
Split cleanly into a **GUI-free C/C++ core** (for unit testing without ImGui/ObjC++) and **frontend presenter bindings**:

1. **Tabs (`OptTabId`):**
   - `OPT_TAB_PRELAUNCH = -1` (Start Screen only, passed through `ctx->prelaunch`)
   - `OPT_TAB_GAME = 5`
   - `OPT_TAB_SCREEN = 0`
   - `OPT_TAB_CONTROLS = 8`
   - `OPT_TAB_ONLINE = 3` (shown when `online_rows_available() || launcher_has_settings()`)
   - `OPT_TAB_MODS = 2` (shown when any `game_mod_toggles`, `game_mod_rows`, or `game_mod_triggers` exist)
   - `OPT_TAB_ADVANCED = 6`
   - IDs preserve existing numeric IDs so `LARECOMP_MENU_TAB`, `menu_tab_request()`, and existing persistence/test expectations stay intact.

2. **Item Kinds (`OptKind`) & Descriptor (`OptDesc`):**
   - Kinds: `OPT_SECTION`, `OPT_TOGGLE`, `OPT_CHOICE`, `OPT_SLIDER`, `OPT_INT`, `OPT_BUTTON`, `OPT_ACTION`, `OPT_TEXT`, `OPT_HINT_NOTE`, `OPT_CUSTOM_WIDGET`, `OPT_DYNAMIC_GROUP`.
   - `OptDesc` fields:
     - `const char *id`: stable unique dotted identifier (e.g., `"game.language"`, `"screen.native_view"`, `"controls.rumble"`).
     - `OptTabId tab`: owning tab.
     - `OptKind kind`: control kind.
     - `const char *label`, `const char *hint`, `const char *tag`, `const char *desc`: static metadata (e.g., `tag = "Restart"`, `"Next start"`, `"Next movie"`).
     - `int indent`: indentation level (`0` default, `1` for dependent sub-options such as `Background fill` and `Top of low areas`).
     - `bool (*visible)(const OptContext *ctx)`: runtime visibility predicate (e.g., `desktop()` for Fullscreen/Mute-in-background, `game_native_view_supported()`, `g_settings.native_view` children).
     - `bool (*enabled)(const OptContext *ctx)`: interactive/disabled predicate (e.g., `upscaler` disabled when `res_mode == RES_MATCH`, `rumble_strength` disabled when `!g_settings.rumble`).
     - `void (*format_meta)(const OptContext *ctx, OptResolvedMeta *meta)`: optional dynamic formatting for dynamic labels/values/choices/descriptions (e.g., `"Auto (<locale>)"` for Language, `"Auto (<family>)"` for Button icons, `"Rendering at W x H"` + dynamic factor for Internal resolution, MetalFX vs AMD FSR 1 upscaler labels, `"Prepared"` / `"Preparing: N"` for Shaders, `app_version()`, Volume `0..200%` <-> `0.0..2.0f` mapping, non-contiguous `res_mode` mapping, `upscaler` bool/enum mapping).
     - Value binding / callbacks: typed union covering bool, int, float, choice, string, plus `void (*on_change)(const OptContext *ctx)` and `void (*on_activate)(const OptContext *ctx)`.
   - When an item changes and `tag` equals `"Restart"` (case-exact), the registry automatically calls `options_mark_restart_needed(label)`. Whenever any `g_settings`-backed item changes (with appropriate immediate side effects like `g_want_fullscreen_apply`, `input_pads_reassign()`, `settings_save()`), persistence stays consistent across both frontends.

3. **Game-Contributed Rows & Future Extensibility:**
   - **Existing game row & subpage bridge (`option_rows.h` Presenter Routing + `OPT_DYNAMIC_GROUP`):**
     - `GMI_ADVANCED` on the `Advanced` tab uses `OPT_DYNAMIC_GROUP` (`mod_items(GMI_ADVANCED)`), emitting directly through `OptPresenter`.
     - Existing dynamic UI builders (`mods_page.mm` for `Built-in` / `My mods` / `Get mods` / `Online service` / `Course source` / `Course pack`, `online_rows.mm`, and `launcher.mm`'s `launcher_update_rows` / `launcher_files_rows`) already render exclusively via `option_rows.h` (`opt_section`, `opt_hint`, `opt_tag`, `opt_disable_next`, `opt_indent`, `opt_toggle`, `opt_choice`, `opt_slider`, `opt_int`, `opt_button`, `opt_action`, `opt_text`) without calling `opt_begin`/`opt_end` themselves. Rather than rewriting all 4 files or duplicating row UIs, `option_rows.mm` accepts a scoped presenter/surface mode (defaulting to F1's Default/NES renderer, and switching to the SMM2 `kIngamePresenter` row renderer inside `BeginChild` when drawn by In-Game Options).
     - Centralizing `"Restart"`-tag tracking (`options_mark_restart_needed()` whenever an `opt_tag("Restart")`-annotated row changes) and semantic `UI_SFX_*` triggers inside `option_rows.mm` / `OptPresenter` guarantees that `Built-in` mods (`Mystery Mushroom costumes`, `Lanky Mario`, etc.), `Online` rows (`Service`, `Courses from`), and `Advanced` dynamic rows all automatically update the Restart banner and play SMM2 SFX in In-Game Options without touching individual mod callers. (Similarly, shared `"Restart"` / `"To the start screen"` actions call `options_close_active()` so they close either F1 or In-Game Options.)
   - **Dynamic registration API (`options_register_item(const OptDesc *desc)`):** Allows runtime subsystems or game mods to register additional `OptDesc` items at startup (`__attribute__((constructor))` or boot hook) into any tab and section order, sorted deterministically (`order` priority + registration sequence). Any registered item automatically renders in both UIs and participates in headless registry tests.

4. **Custom Widgets (`OptWidgetId`):**
   Used inside `OPT_CUSTOM_WIDGET` items so complex interactive sections share one placement rule across both UIs while letting each frontend wrap the widget in its own container & style:
   - `OPT_WIDGET_CONTROLS_BINDINGS`: Switch input table + per-player selector + Reset buttons (`controls_bindings_draw`).
   - `OPT_WIDGET_STICK_PREVIEW`: Side-by-side live left/right stick raw cross, processed dot, and dead-zone circle (`stick_preview`).
   - `OPT_WIDGET_CONTROLS_ORDER`: Full-tab takeover when `input_pad_order_active()` (`controls_order_draw`).
   - `OPT_WIDGET_ONLINE_SERVICE`: Online service selector (`GameOnlineSetup`), indented service `GameModRow` fields (`game_online_service_rows()`), Restart prompt (`mods_page.mm`, rendered via `option_rows.h`).
   - `OPT_WIDGET_COURSE_SOURCE`: 100 Mario course source selector (`GameCourseSource`, rendered via `option_rows.h`).
   - `OPT_WIDGET_COURSE_PACK`: Offline course pack size, download/cancel, usage policy, and delete confirmation (`GameCoursePack`, rendered via `option_rows.h`).
   - `OPT_WIDGET_MODS_BROWSER`: `Show: Built-in | My mods (N) | Get mods` page selector (`Built-in` = `GMI_MODS` + `game_mod_triggers()`), Installed mod list & detail subpage, GameBanana browse/search/install subpage (`mods_page.mm`, rendered via `option_rows.h`).
   - `OPT_WIDGET_LAUNCHER_UPDATES` & `OPT_WIDGET_LAUNCHER_FILES`: Desktop launcher rows (hidden when `!launcher_has_settings()`, rendered via `option_rows.h`).

5. **Presenter & Enumeration APIs:**
   - `options_render_tab(OptTabId tab, OptContext *ctx, const OptPresenter *p)`: Walks all items matching `tab` whose `visible(ctx)` returns true, resolves dynamic metadata, and dispatches to `p`'s typed row/section/widget callbacks.
   - `options_enumerate_tab(OptTabId tab, const OptContext *ctx, OptEnumCb cb, void *user)`: Headless, ImGui-free traversal emitting resolved `OptDesc` metadata and IDs for unit testing.
   - `options_restart_needed(const char **reason_out)`: True if a `"Restart"`-tagged option changed during this session OR `net_backend_restart_needed()` OR `usermods_changed_since_start()`. Cleared on game reboot (`RT_ON_RESET`).

---

### Component 2: Frontend 1 — Refactored F1 Overlay & Start Screen
Files: `recomp/runtime/ui/menu.mm`, `recomp/runtime/ui/option_rows.mm`, `recomp/runtime/ui/mods_page.mm`, `recomp/runtime/ui/controls_ui.mm`.

- Replace the imperative option construction inside `tab_game`, `tab_screen`, `tab_about`, `tab_online`, `tab_mods`, `tab_advanced` with `options_render_tab(..., &ctx, &kOverlayPresenter)`.
- `kOverlayPresenter` delegates directly to `option_rows.h` (`opt_section`, `opt_hint`, `opt_tag`, `opt_disable_next`, `opt_indent`, `opt_toggle`, `opt_choice`, `opt_slider`, `opt_int`, `opt_button`, `opt_action`, `opt_text`) and existing custom widget drawers.
- Jump buttons on the `Game` tab call `ctx->request_tab(target_tab)` so navigation works identically in both F1 and In-Game Options.
- Preserve 100% of existing F1 behavior:
  - `Default` and `NES` theme palettes and `theme_draw.h` pixel art.
  - Bottom bar (`Resume` / `Restart game` / `Quit...`) and Start Screen `Prelaunch` tab.
  - Touch scroll bounce (`scroll_bounce.h`), `g_min_touch_px`, and existing `LARECOMP_*` env test hooks.
  - Update `controls_ui.mm` so the `"Controller order"` button appears whenever `in_game` (`menu_is_open() || ingame_options_is_open()`), rather than checking `menu_is_open()` alone.
- Input capture separation: `menu_input_captured()` returns `true` when F1 overlay OR OSK dialog OR In-Game Options (including its brief post-close release debounce) is active; `menu_is_open()` continues to reflect the F1 overlay specifically. Merely focusing the native `"Recomp Options"` entry button on `Cmn_OptionWindow_00` (`btn_focused == true`) does **not** set `menu_input_captured()`—so pointer/touch input outside the button and mobile touchpad visibility continue working normally while `Cmn_OptionWindow_00` is active.

---

### Component 3: Frontend 2 — In-Game SMM2 Options Screen
Files: `recomp/runtime/ui/ingame_options.h`, `recomp/runtime/ui/ingame_options.mm`.

1. **Render Lifecycle & Frame Generation:**
   - Invoked from `menu_render()` (both Metal and Vulkan renderers) whenever In-Game Options is open or the native entry button is visible.
   - Completely isolated from F1's style state: pushes/pops its own ImGui style vars, colors, and rounding per frame so F1's `Default`/`NES` themes never leak or get overwritten.
   - Automatically participates in `menu_redraw()` for 120 fps frame generation / replay.

2. **SMM2 `Cmn_OptionWindow_00` Visual Language & Ultrawide Layout:**
   - **Backdrop:** Dimmed warm vignette (`rgba(20, 16, 8, 0.58)`) over the live game frame (`Cmn_OptionWindow_00`).
   - **Card Geometry:** Centered modal card sized to ~86% of screen height and `min(disp.x * 0.92f, 1180.0f * scale)` width (with `scale = th / 1080.0f` and readable mobile floor), so on a 3440×1440 ultrawide display it sits crisp and centered without stretching awkwardly edge-to-edge, while filling 16:9 / 16:10 / mobile viewports cleanly.
   - **Card Styling:** Warm cream surface (`#FFFCE8`), generous corner rounding, thick SMM2 golden-yellow border (`#FACD00`), and subtle outer drop shadow.
   - **Header Bar:** SMM2 yellow header band (`#FACD00`), dark espresso bold title (`#4A2C0A`, `"Recomp Options"`), and a right-aligned `[B] Back` pill button (click/tap closes screen, or returns from a drill-down subpage like Installed Mod details / GameBanana mod details / Controller Order).
   - **Tab Bar:** Horizontal row of rounded pill tabs (`Game`, `Screen & Sound`, `Controls`, `Online`, `Mods`, `Advanced`—filtering `Online`/`Mods` via the exact same visibility logic as F1) flanked by controller-aware `[L]` and `[R]` badge pills. Active tab uses SMM2 signature red (`#E60012`) with white label; inactive tabs use soft ivory (`#FFF3C4`) with brown text. `L`/`R` (or `Q`/`E`, when not typing in a text box or Controller Order) steps tabs with `UI_SFX_TAB`.
   - **Scrolling Option List (`kIngamePresenter`):**
     - **Section headers:** Warm brown uppercase divider labels with subtle golden rule.
     - **Row cards:** Rounded ivory cards (`#FFFFFF` / `#FFF7D6`) with warm beige border (`#E6D6A2`). Focused or hovered rows animate a warm orange-yellow glow border (`#FF9900`) and left pill cursor indicator, echoing SMM2's option rows.
     - **Controls:**
       - *Switch (`OPT_TOGGLE`):* Pill track in SMM2 green (`#26B846`) when ON, muted warm stone (`#BEB69E`) when OFF, circular white thumb.
       - *Choice (`OPT_CHOICE`):* Compact rounded pill segments when `n <= 4` and they fit alongside the label (selected segment in `#E60012` red with white text); otherwise `◀ Value ▶` stepper arrows.
       - *Slider / Int (`OPT_SLIDER`, `OPT_INT`):* `◀ Value ▶` stepper with optional visual fill bar and repeat-acceleration on hold.
       - *Button / Action (`OPT_BUTTON`, `OPT_ACTION`):* Action chevron `›` or right-aligned value pill.
       - *Text (`OPT_TEXT`):* Click/press `A` opens inline text input on keyboard or `osk.mm` on-screen keyboard on controller; secret fields use `"set"` / `"not set"` masking before reveal.
     - **Tags & Inline Help:** Tags (`Restart`, `Next start`, `Next movie`) render as crisp colored mini-pills; one-line hints sit beneath the option title; focusing (via controller/keyboard) or tapping the label expands the full description cleanly inside the row card.
   - **Custom Widget Integration:** Pushes an SMM2 light-theme ImGui color scope (`Text`, `Button`, `FrameBg`, `TableRowBg`, `TableRowBgAlt`) around direct ImGui widgets (`OPT_WIDGET_CONTROLS_BINDINGS`, `OPT_WIDGET_STICK_PREVIEW`, `OPT_WIDGET_CONTROLS_ORDER`) and activates the SMM2 `kIngamePresenter` row mode inside `option_rows.mm` for `option_rows.h`-based widgets (`OPT_WIDGET_MODS_BROWSER`, `OPT_WIDGET_ONLINE_SERVICE`, `OPT_WIDGET_COURSE_SOURCE`, `OPT_WIDGET_COURSE_PACK`, `OPT_WIDGET_LAUNCHER_*`) so every tab and subpage shares the cream/yellow card aesthetic, SMM2 UI SFX, and Restart-tag tracking.
   - **Inline Restart Banner:** When `options_restart_needed()` is true, a sticky warm amber notice strip renders directly above the footer: `"Restart needed to apply some changes"` with a `[Restart Game]` button and two-step confirmation (`"Yes, restart"` / `"Cancel"`), saving settings and triggering `rt_request_reboot(1 /* RT_REBOOT_GAME */)` cleanly.
   - **Footer Prompt Bar:** Compact warm dark strip (`#3A2610`) along the bottom of the card showing controller-family-aware glyph badges (`A` Select, `◀▶` Change, `L`/`R` Tab, `B` Back / Close), updating automatically when `g_settings.prompts` or `g_settings.menu_ab_swap` changes.

3. **UI Sound Effects (`game_ui_sfx` Hook):**
   - Runtime defines semantic enum `GameUiSfx` (`UI_SFX_OPEN`, `UI_SFX_CLOSE`, `UI_SFX_MOVE`, `UI_SFX_CONFIRM`, `UI_SFX_TOGGLE`, `UI_SFX_TAB`, `UI_SFX_BACK`, `UI_SFX_DENY`) and weak hook `WEAK void game_ui_sfx(int sfx)`.
   - `recomp/games/smm2/mods/ingame_options.c` lazily decodes real SMM2 BWAV sounds at runtime from the player's own RomFS via `rov_read_game` + `smm1_bars_sound` + `smm1_play_vol`:
     - `Sound/Resource/UICmn_OptionWindow.bars`: `se_ui_common_decideoption` (`OPEN`)
     - `Sound/Resource/CommonUI.bars`: `se_ui_common_cursor04_b` (`MOVE`), `se_ui_common_decide00` (`CONFIRM`), `se_ui_common_smalldecide00` (`TOGGLE`), `se_ui_common_select_tabmove` (`TAB`), `se_ui_common_cancel00` (`BACK`), `se_ui_common_closebtn00` (`CLOSE`), `se_ui_common_decide_invalid` (`DENY`)
   - Cooldown-gated (e.g., cursor repeat >= 45 ms) and silently no-ops if RomFS files are missing.

---

### Component 4: Native `Cmn_OptionWindow_00` Entry Button & Guest Hook
Files: `recomp/games/smm2/mods/ingame_options.c`, `recomp/runtime/game_hooks.c` (weak bridge).

1. **Guest State Observation (SMM2 v3.0.3):**
   - Static NSO analysis already identified `UIOptionMenuSeq` (`0x1c5bcb8`), `UIOptionMenuPage` (`0x1840d68` / `0x1848610` / `0x184a548`), `Cmn_OptionWindow_00` (`0x18415a8` / `0x1841614`), and pane bindings (`/L_OKBtn_00`, `/L_RuleBtn_00`, `/L_HelpBtn_00` at `0xbb6690`..`0xbb66f4`).
   - During implementation, verify exact `UIOptionMenuPage` `Disp` state vtable/exec function and button controller focus offsets from `recomp/generated/smm2/main/` + runtime trace.
   - Hook `UIOptionMenuPage` `Disp` exec (plus `RT_ON_RESET`) to publish an atomic `IngameOptionBtnState` struct via `game_ingame_option_btn_state()`:
     - `visible`: `true` when `UIOptionMenuPage` is actively displaying `Cmn_OptionWindow_00` (covers both Main Menu → Settings and Pause Menu → Settings) and no blocking child modal (such as "Important Information" / "About These Settings") is open on top.
     - `alpha`: live `Cmn_OptionWindow_00` pane visibility/alpha (`0.0f..1.0f`) so the button fades in and out seamlessly with the native dialog.
     - `ok_focused`: `true` when SMM2's native cursor is on `L_OKBtn_00`.
     - Includes a short staleness watchdog (~5 missed frames) in case `UIOptionMenuPage` transitions away unexpectedly without firing a leave callback.

2. **Button Layout & Rendering:**
   - Placed in the completely empty left half of `Cmn_OptionWindow_00`'s bottom bar `N_Btn_00` (`pos = (0, -290)`), at layout coordinates `(-335, -290)` in SMM2's 1280×720 centered layout coordinate system—mirroring `L_RuleBtn_00` at `(+335, -290)`.
   - Projected into the game's live 16:9 viewport rectangle (since SMM2 menus remain 16:9 even when Wide view is active) so alignment holds at 16:9, 16:10, and 3440×1440 ultrawide alike.
   - Styled identically to `Cmn_OptionWindow_00` sub-buttons (cream pill, warm border, dark brown label `"Recomp Options"`, plus controller-family-aware `[ZL]` / `[LT]` / `[L2]` shortcut micro-badge) and hidden whenever either the F1 overlay or the In-Game Options screen itself is open.

3. **Three-Way Activation & Input Isolation:**
   - **Mouse / Touch:** Clicking or tapping inside the `"Recomp Options"` button rect consumes the pointer event in `menu_handle_event` and opens In-Game Options (`UI_SFX_OPEN`). Clicking or tapping *outside* the button clears `btn_focused = false` and passes the event straight through to `Cmn_OptionWindow_00` / `touch_handle_event` untouched.
   - **Controller Shortcut (`ZL`):** While `visible == true`, pressing `ZL` (`SDL_GAMEPAD_AXIS_LEFT_TRIGGER` crossing threshold, debounced per press) immediately opens In-Game Options.
   - **D-pad / Left-Stick Navigation from `OK`:**
     - While `ok_focused == true` and Recomp button is not yet focused, pressing Left (`D-pad Left` / `Left Stick Left` / `Left Arrow`) sets `btn_focused = true`, plays `UI_SFX_MOVE`, and draws an animated SMM2 orange-yellow focus ring + gentle pulse.
     - While `btn_focused == true`, `menu_input_captured()` stays `false` (pointer input and mobile touchpad remain active), while `input.c` checks a narrow `ingame_btn_nav_active()` helper to suppress *only* gamepad/keyboard directional/confirm/cancel leak to SMM2 for the focused controls:
       - Pressing Right (`D-pad Right` / `Left Stick Right` / `Right Arrow`) or `B` / `Esc` clears `btn_focused = false` (returning focus cleanly back to `OK`, playing `UI_SFX_MOVE` / `UI_SFX_BACK`) without closing `Cmn_OptionWindow_00`.
       - Pressing Up / Down (`D-pad Up/Down`, `Left Stick Up/Down`, `Up/Down Arrow`) clears `btn_focused = false` AND lets the event pass through cleanly to SMM2 so the cursor returns immediately to `Cmn_OptionWindow_00`'s native option rows above.
       - Pressing `A` / `Enter` / `Space` opens In-Game Options (`UI_SFX_OPEN`, raising `menu_input_captured() = true`).
       - (If `ok_focused` ever becomes `false` externally, `btn_focused` clears automatically.)
   - **Closing & Anti-Bleed Debounce:**
     - While In-Game Options is open, `menu_input_captured()` blocks 100% of gamepad, keyboard, and touch input from reaching SMM2 (`runtime/hle/input.c` and `touch.c`).
     - Closing In-Game Options saves `g_settings` (`settings_save()`), plays `UI_SFX_CLOSE`, returns focus cleanly to `Cmn_OptionWindow_00` (maintaining `Cmn_OptionWindow_00` open!), and holds input capture until all face/escape buttons are released (capped by a ~150 ms timeout) so the closing `B` or `Esc` press cannot dismiss `Cmn_OptionWindow_00` underneath.
   - **Mutual Exclusion:** F1 overlay (`F1` / `Guide` / `Back+Start`) and In-Game Options never stack. Pressing `F1` while In-Game Options is open closes In-Game Options cleanly (without opening F1 on top). Clicking/hotkeying In-Game Options while F1 is open is prevented (entry button hidden while F1 is open).

---

## 6. Design Calls Made

1. **Shortcut Key (`ZL`):** Chose `ZL` (`LT` / `L2` depending on `Button icons`) as the instant open shortcut when `Cmn_OptionWindow_00` is visible, avoiding conflict with SMM2's `OK`/`Back`/`Help`/`Rule` bindings (with fallback to `L` noted if testing reveals any subpane conflict).
2. **Inline Restart Banner inside In-Game Options:** Placed a conditional sticky restart banner directly above the footer whenever `options_restart_needed()` is true, avoiding F1-style bottom bar buttons (`Resume`/`Restart game`/`Quit`) while letting players apply Language or Online Service changes immediately.
3. **Full 6-Tab Parity Including `Game` Jump Buttons:** Included the `Game` tab jump buttons (`Mods`, `Online`, `Advanced`) in the shared registry using `ctx->request_tab`, keeping both UIs 1:1 identical with zero special-case omission.
4. **Font Choice:** Reuses the existing crisp GPU-scaled runtime font atlas (including CJK fallback support) across all resolutions; optional loading of SMM2's RomFS `.bfotf` font is deferred as a non-blocking future visual polish item.
5. **`F1` While In-Game Options Is Open:** Closes In-Game Options cleanly rather than stacking two option windows or hard-swapping overlays.
6. **`option_rows.h` Presenter Routing for Subpages & Dynamic Rows:** Route `option_rows.mm` calls through the active presenter (`kOverlayPresenter` vs. `kIngamePresenter`) so `mods_page.mm`, `online_rows.mm`, and `launcher.mm` gain native SMM2 styling, SFX, and `"Restart"`-tag tracking without duplicating row definitions or rewriting those callers away from `option_rows.h`.
7. **Focused Entry Button Input Isolation (`btn_focused`):** Keep `menu_input_captured()` `false` while only the `"Recomp Options"` button is highlighted inside `Cmn_OptionWindow_00`, masking only gamepad/key nav/confirm/cancel while allowing outside clicks/touches and mobile touchpad visibility, and clearing `btn_focused` on `Up`/`Down` pass-through back to `Cmn_OptionWindow_00`.

---

## 7. What's Left to the Builder

- Verify exact SMM2 v3.0.3 guest addresses and struct offsets for `UIOptionMenuPage` (`Disp` state function, fade/alpha field, child sub-modal active check, and `L_OKBtn_00` focus flag) by inspecting `recomp/generated/smm2/main/` and runtime logs around `0x1840d68` / `0xbb6690`.
- Tune ImDrawList visual metrics (padding, corner radii, shadow alpha layers, focus ring pulse speed, mobile/ultrawide scaling curves) by visually comparing screenshots alongside `Cmn_OptionWindow_00`.
- Structure the pure headless registry file (`options_registry.c` / `.cpp`) cleanly away from ImGui/ObjC++ headers so `test_options_registry.c` compiles and links cleanly under `recomp/Makefile`.
- Wire new source files and `test-options-registry` target into `recomp/Makefile` (including iOS/Vulkan/Metal builds if shared across targets).

---

## 8. Verification Plan

1. **Headless Unit Tests (`recomp/tools/test_options_registry.c`, `make -C recomp test-options-registry`):**
   - Every static item has a unique non-empty `id`, valid `tab`, and non-null `label`.
   - Visibility & disabled predicates work deterministically (`native_view` toggles child visibility; `res_mode == RES_MATCH` disables `upscaler`; `!rumble` disables `rumble_strength`).
   - Mutating boolean, choice, int, and float options through the registry updates `g_settings` and triggers `on_change` hooks; changing a `"Restart"`-tagged option flips `options_restart_needed()` to `true`.
   - Calling `options_register_item()` with a new descriptor causes `options_enumerate_tab()` (used by both presenter paths) to emit the new option automatically.
2. **Existing Regression & Packaging Checks:**
   - `make -C recomp test-settings-ini test-bind-ini test-online-setup test-pad-order test-rumble-mix`
   - `python3 scripts/check_package.py`
   - `make -C recomp GAME=smm2 all` and `make -C recomp GAME=smm2 app-macos` + `codesign --verify --strict`
3. **Interactive & Visual Verification (16:9 and 3440×1440 Wide view):**
   - **Entry point:** Verify Main Menu → Settings and Pause Menu → Settings show the "Recomp Options" button cleanly at `(-335, -290)` without overlapping `OK`, `Important Information`, or `About These Settings`.
   - **Activation & isolation:** Test click/tap, `ZL` shortcut, and `D-pad Left` from `OK` → `A`; verify `B` closes In-Game Options without dismissing `Cmn_OptionWindow_00` underneath; verify `F1` + In-Game Options mutual exclusion.
   - **Full parity & custom widgets:** Walk every tab in In-Game Options (including Controls key rebinding, stick visualizer, Controller Order, Online backend + OSK text entry, Installed/GameBanana mods, Restart banner, and SMM2 UI SFX).
   - **Bidirectional sync:** Toggle settings in In-Game Options and confirm immediate reflection in the F1 overlay (and vice versa), plus persistence across restart in `smm2.ini` / `smm2mods.ini`.
