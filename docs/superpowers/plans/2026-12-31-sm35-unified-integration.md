# Unified Super Mario Maker 2 + Super Mario Bros. 35 Integration Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Merge `sm35recomp` (Super Mario Bros. 35 v1.0.2) and an extensible, Nextendo-free server layer (embedded MIT `bros35-server` + remote `bros35` + community NEX/TLS servers) into `smm2recomp` as a single unified native app with in-place game switching and unified In-Game UI controls.

**Architecture:** One `smm2recomp` binary links both `games/smm2/` and `games/sm35/` behind a runtime `GameDescriptor` / `GameHooks` dispatch layer (`runtime/game_registry.{h,c}`) and swaps between `smm2game.dylib` and `sm35game.dylib` inside `main.c`'s existing `teardown()` -> `boot()` loop. SM35 networking routes exclusively through a pluggable `Sm35ServerProvider` interface (`games/sm35/sm35_backend.{h,c}`) with built-in offline 34-bot play (`games/sm35/server/`), live `bros35-server`, and `sm35_servers.ini` community presets, all surfaced via a new `OPT_TAB_SM35` ("Mario 35") tab in `OptionsRegistry` and optional Card 4 in `launcher.mm`.

**Tech Stack:** C11 / C++17 / Objective-C++ (Metal, SDL3, Dear ImGui, mbedTLS, puff), Python 3 (`tools/gen.py`, `setup.py`), GNU Make, macOS arm64 primary verification target (Linux/Windows Vulkan kept compiling).

**Spec:** [docs/superpowers/specs/2026-12-30-sm35-unified-integration-design.md](../specs/2026-12-30-sm35-unified-integration-design.md)

## Global Constraints

- Single native binary (`smm2recomp` / `Super Mario Maker 2.app`) on desktop; `GAMELIB_STATIC` builds remain single-game compile-time targets without breaking.
- Zero proprietary game files, ROMs, keys, or `sm35-ghosts/` committed to the repository or bundled into `.app` packages (`scripts/check_no_proprietary.py` and `scripts/check_package.py` must pass).
- Preserve MIT license attribution for `gminustwo/bros35` and GPL-3.0 provenance for `sm35recomp` in `recomp/UPSTREAM.md` and imported file headers.
- Independent `SMM2_GAMELIB_ID` and `SM35_GAMELIB_ID` hashes; changing SM35 patches/HLE must never invalidate `smm2game.dylib` (and vice versa).
- Strictly isolated data: `extracted/` vs `extracted-sm35/`, `save/` vs `save-sm35/`, `sm35-ghosts/` outside `save/`; shared `fonts/` and `sysdata/` reused without duplication.
- SMM2 remains the primary required host game (Setup Card 1); SM35 is optional Card 4, with `--game sm35` / `RECOMP_GAME=sm35` supported when `extracted-sm35/` + `sm35game.*` exist.
- Never restore Nextendo OAuth/PKCE/keychain code; never hardcode a single community server into core socket/SSL files; never regress SMM2 widescreen, mods, OCW/local-nex, rumble, or `smm2.ini` compatibility.

## Review Focus

1. **Repeated round-trip hot-swaps (`SMM2 -> SM35 -> SMM2 -> SM35`):** `mods_overlay()` (currently `pthread_once`), `g_romfs_dir`, `g_save_dir`, NVN state, and embedded `bros35-server` sockets/threads must reset cleanly on every `teardown()` with zero leaked fds (`EADDRINUSE`) or stale RomFS index. (Pinned in Tasks 1, 3, and 6.)
2. **Missing or stale `sm35game.dylib` when switching from SMM2:** Requesting SM35 when `extracted-sm35/` or `sm35game.dylib` is missing/outdated must never `FATAL()` crash the process—it must fail safely or route to the Start Screen SM35 setup card. (Pinned in Tasks 1 and 4.)
3. **Malformed/duplicate `sm35_servers.ini` and unreachable `bros35` server (`Auto` mode):** Invalid INI lines or duplicate IDs must be ignored cleanly without crashing; an unreachable remote `bros35` server in `Auto` mode must fall back to `local_bots` within the short probe timeout without blocking the UI thread. (Pinned in Task 3.)
4. **Zero SMM2 regression when SM35 is linked in:** SMM2's `native_view` widescreen, `smm2mods.ini` backends (`ours`/`local-nex`/`ocw`), `save/save_0/`, `smm2.ini` legacy keys, and non-bindless Metal/Vulkan draws must behave identically when `GAME_KIND_SMM2` is active. (Pinned in Tasks 1, 2, 4, and 6.)
5. **Packaging & proprietary-content hygiene:** `tools/bundle_macos.sh` / `tools/package.sh` must include SM35 setup scripts (`games/sm35/{setup.py,versions.py,sysdata.py,patches.py,hle_symbols.txt}`) while excluding all extracted dumps, saves, and ghosts; `check_package.py`, `check_no_proprietary.py`, and `codesign --verify --strict` must pass. (Pinned in Tasks 5 and 6.)

---

### Task 1: Runtime Game Registry, In-Place Hot-Swap Lifecycle & Dual `GAMELIB_ID` Build

**Files:**
- Create: `recomp/runtime/game_registry.h`
- Create: `recomp/runtime/game_registry.c`
- Create: `recomp/games/smm2/smm2_game.c`
- Create: `recomp/tools/test_game_registry.c`
- Modify: `recomp/runtime/game_hooks.c`
- Modify: `recomp/runtime/gamelib.h`, `recomp/runtime/gamelib.c`
- Modify: `recomp/runtime/gamebuild.h`, `recomp/runtime/gamebuild.c`
- Modify: `recomp/runtime/main.c`
- Modify: `recomp/runtime/mods.c`
- Modify: `recomp/runtime/kernel.c`, `recomp/runtime/services/am.c`, `recomp/runtime/services/misc.c`, `recomp/runtime/services/fs.c`, `recomp/runtime/net/token.c`
- Modify: `recomp/games/smm2/native_view.c`, `recomp/games/smm2/mods/hooks.c`, `recomp/games/smm2/mods/pc_editor.c`, `recomp/games/smm2/mods/costume.c`, `recomp/games/smm2/mods/boot.c`, `recomp/games/smm2/mods/online.c`, `recomp/games/smm2/mods/romfs_overlay.c`, `recomp/games/smm2/mods/backend.c`, `recomp/games/smm2/mods/ingame_options.c`, `recomp/games/smm2/mods/smm1/flow.c`, `recomp/games/smm2/mods/smm1/smm1_audio.c`
- Modify: `recomp/Makefile`

**Interfaces:**
- Consumes: Existing `rt_request_reboot()`, `RT_ON_RESET`, `GameLibTables`, `Makefile` `GAMELIB_ID` computation.
- Produces:
  - `typedef enum { GAME_KIND_SMM2 = 0, GAME_KIND_SM35 = 1, GAME_KIND_COUNT } GameKind;`
  - `typedef struct GameHooks { void (*modules_loaded)(void); const char *(*romfs_overlay)(void); bool (*stick_as_dpad)(void); bool (*net_config)(const char *key, char *out, size_t cap); void (*net_config_set)(const char *key, const char *val); int (*net_default_backend)(void); const char *(*net_backend_label)(int b); const char *(*net_backend_desc)(int b); void (*ingame_option_btn_state)(bool *vis, float *alpha, bool *ok_focused); void (*ui_sfx)(int sfx); bool (*in_play)(void); } GameHooks;`
  - `typedef struct GameDescriptor { GameKind kind; const char *id, *title, *display_version, *extracted_dir, *save_dir, *gamelib_name, *gamelib_id, *patches_rel, *hle_rel; uint64_t title_id; const GameHooks *hooks; } GameDescriptor;`
  - `const GameDescriptor *rt_game_desc(GameKind kind);`
  - `const GameDescriptor *rt_active_game(void);`
  - `bool rt_is_smm2(void);` / `bool rt_is_sm35(void);`
  - `void rt_register_game_hooks(GameKind kind, const GameHooks *hooks);`
  - `void rt_set_active_game(GameKind kind);`
  - `bool rt_game_ready(GameKind kind);` (checks `extracted_dir/exefs/main` + `gamelib_present_for(kind, extracted_dir)`)
  - `bool rt_request_game_switch(GameKind target);` (returns `false` without rebooting if target is not ready when `require_ready` check fails, or queues `RT_REBOOT_GAME` / `RT_REBOOT_TITLE` cleanly)
  - `GameKind rt_take_pending_game(void);`
  - `bool gamelib_present_for(GameKind kind, const char *game_dir);`
  - `bool gamelib_load_for(GameKind kind, const char *game_dir, char *why, size_t why_size);`
  - `bool gamebuild_run_for(GameKind kind, const char *game_dir, const GameBuildOpts *opts, char *why, size_t why_size);`

- [ ] **Step 1: Write failing headless unit test `recomp/tools/test_game_registry.c`**

Tests to include:
- `test_descriptors_and_isolation`: `rt_game_desc(GAME_KIND_SMM2)` has `id="smm2"`, `title_id=0x01009B90006DC000ull`, `display_version="3.0.3"`, `extracted_dir="extracted"`, `save_dir="save"`; `rt_game_desc(GAME_KIND_SM35)` has `id="sm35"`, `title_id=0x0100277011F1A000ull`, `display_version="1.0.2"`, `extracted_dir="extracted-sm35"`, `save_dir="save-sm35"`; `gamelib_name` and `gamelib_id` differ between the two.
- `test_hook_dispatch_and_roundtrip_switch`: register mock `GameHooks` for `SMM2` and `SM35`; verify `rt_active_game()` defaults to `SMM2`, `rt_set_active_game(GAME_KIND_SM35)` switches active hooks (`stick_as_dpad` flips `false -> true`, `romfs_overlay` changes), and repeated `SMM2 -> SM35 -> SMM2 -> SM35` round-trips stay consistent with zero stale state.
- `test_switch_rejects_unready_target`: mock `rt_game_ready_fn` returning `false` for `GAME_KIND_SM35`; assert `rt_request_game_switch(GAME_KIND_SM35)` returns `false` and does NOT trigger reboot.

- [ ] **Step 2: Run test build to verify failure**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-game-registry`
Expected: FAIL (missing target / `game_registry.h`).

- [ ] **Step 3: Implement `recomp/runtime/game_registry.h` and `recomp/runtime/game_registry.c`**

Define `GameKind`, `GameHooks`, `GameDescriptor`, static descriptors for `GAME_KIND_SMM2` (using `SMM2_GAMELIB_ID` fallback `GAMELIB_ID`) and `GAME_KIND_SM35` (using `SM35_GAMELIB_ID` fallback `"sm35-dev"`), atomic `g_active_game` and `g_pending_game`, hook registration, and `rt_request_game_switch()`. Add `test-game-registry` target to `recomp/Makefile`.

- [ ] **Step 4: Run `test-game-registry` to verify pass**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-game-registry`
Expected: `game registry: all pass` (exit 0).

- [ ] **Step 5: Wire runtime identity, `gamelib`, `gamebuild`, `mods`, `fs`, `game_hooks`, `main.c`, and dual `GAMELIB_ID` in `Makefile`**

Exact changes:
- `recomp/Makefile`: compute `SMM2_GAMELIB_ID` (from existing `GAMELIB_SRCS` for `smm2`) and `SM35_GAMELIB_ID` (from `tools/{gen,lifter,analyze,nso,passes,simd_c}.py`, `tools/gamelib_entry.c`, `games/sm35/hle_symbols.txt`, `games/sm35/patches.py`, runtime headers); pass `-DSMM2_GAMELIB_ID='"$(SMM2_GAMELIB_ID)"' -DSM35_GAMELIB_ID='"$(SM35_GAMELIB_ID)"'` to `game_registry.o`, `gamelib.o`, `gamebuild.o`.
- `recomp/runtime/gamelib.c`: store `static const GameLibTables *g_tables[GAME_KIND_COUNT]`, implement `gamelib_present_for(kind, dir)` and `gamelib_load_for(kind, dir, why, cap)` (never `dlclose` on switch; `gamelib_tables()` returns `g_tables[rt_active_game()->kind]`; keep `gamelib_present`/`gamelib_load` forwarding to `rt_active_game()->kind`).
- `recomp/runtime/gamebuild.c`: implement `gamebuild_run_for(kind, dir, opts, why, cap)` using `desc->patches_rel`, `desc->hle_rel`, `desc->gamelib_name`, `desc->gamelib_id`; keep `gamebuild_run()` forwarding to `GAME_KIND_SMM2`.
- `recomp/runtime/kernel.c`, `services/am.c`, `services/misc.c`, `net/token.c`: replace `GAME_TITLE_ID` / `GAME_DISPLAY_VERSION` reads with `rt_active_game()->title_id` and `rt_active_game()->display_version`.
- `recomp/runtime/services/fs.c`: reset `g_save_dir = rt_active_game()->save_dir` in `fs_reset()` and before save-mount; update `main.c` `boot()` to free/reassign `g_romfs_dir` on every boot (not only `if (!g_romfs_dir)`).
- `recomp/runtime/mods.c`: replace `pthread_once_t` in `mods_overlay()` with a mutex-guarded `bool g_overlay_ready` cleared in `RT_ON_RESET(mods_overlay_reset)` so switching games rebuilds the RomFS overlay list cleanly.
- `recomp/runtime/game_hooks.c` & `recomp/games/smm2/smm2_game.c`: dispatch the 11 shared hooks in `GameHooks` to `rt_active_game()->hooks`; register `g_smm2_hooks` from `smm2_game.c` (`__attribute__((constructor))` or called from `rt_game_registry_init()`). Add `if (!rt_is_smm2()) return ...;` entry guards on SMM2-only weak overrides (`native_view.c`, `pc_editor.c`, `costume.c`, `boot.c`, `online.c`, `smm1/flow.c`, `smm1/smm1_audio.c`) and skip `embed_server_boot()` in `main.c` when `!rt_is_smm2()`.
- `recomp/runtime/main.c`: parse `--game smm2|sm35` and `RECOMP_GAME=sm35`; after `teardown()`, apply `rt_take_pending_game()`, pick `rt_active_game()->extracted_dir` (when no explicit CLI path override for primary game), update window title (`SDL_SetWindowTitle`), and fall back safely to `RT_REBOOT_TITLE` if target game files are missing.

- [ ] **Step 6: Verify build and all existing + new unit tests**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-game-registry test-options-registry test-ingame-options-logic test-settings-ini test-bind-ini test-online-setup test-pad-order test-rumble-mix && make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all`
Expected: All 8 test binaries pass, `smm2recomp` links cleanly with zero errors.

- [ ] **Step 7: Commit Task 1**

```bash
git add recomp/runtime/game_registry.h recomp/runtime/game_registry.c recomp/games/smm2/smm2_game.c recomp/tools/test_game_registry.c recomp/runtime/game_hooks.c recomp/runtime/gamelib.h recomp/runtime/gamelib.c recomp/runtime/gamebuild.h recomp/runtime/gamebuild.c recomp/runtime/main.c recomp/runtime/mods.c recomp/runtime/kernel.c recomp/runtime/services/am.c recomp/runtime/services/misc.c recomp/runtime/services/fs.c recomp/runtime/net/token.c recomp/games/smm2/ recomp/Makefile
git commit -m "feat(runtime): add multi-game registry, in-place hot-swap, and dual GAMELIB_ID"
```

---

### Task 2: SM35 Recompiler (`setjmp`), Core Runtime Bring-Up, NVN Bindless Textures & SM35 Base Module

**Files:**
- Create: `recomp/runtime/hle/setjmp.c`
- Create: `recomp/runtime/services/bcat.c`
- Create: `recomp/runtime/nvn/bindless.h`
- Create: `recomp/runtime/nvn/bindless.c`
- Create: `recomp/tools/test_bindless.c`
- Create: `recomp/games/sm35/versions.py`, `recomp/games/sm35/setup.py`, `recomp/games/sm35/sysdata.py`, `recomp/games/sm35/hle_symbols.txt`, `recomp/games/sm35/patches.py`, `recomp/games/sm35/events.c`, `recomp/games/sm35/puff_impl.c`, `recomp/games/sm35/practice.c`, `recomp/games/sm35/sm35_game.c`
- Create: `recomp/third_party/puff/` (copied from `/Users/fabzter/src/smm/sm35recomp/recomp/third_party/puff/` — zlib license)
- Modify: `recomp/tools/gen.py`, `recomp/runtime/cpu.h`
- Modify: `recomp/runtime/hle/touch.c`, `recomp/runtime/hle/input.c`
- Modify: `recomp/runtime/services/hid_set.c`, `recomp/runtime/services/acc.c`
- Modify: `recomp/runtime/platform/windows_exports.def`, `recomp/runtime/platform/windows_exports.c`
- Modify: `recomp/runtime/nvn/maxwell/shader.h`, `recomp/runtime/nvn/maxwell/translate.c`, `recomp/runtime/nvn/renderer.m`, `recomp/runtime/nvn/vulkan/exec.c`, `recomp/runtime/nvn/vulkan/shaders.c`
- Modify: `recomp/Makefile`, `recomp/UPSTREAM.md`

**Interfaces:**
- Consumes: `rt_register_game_hooks(GAME_KIND_SM35, ...)`, `rt_is_sm35()`, `GameBuildOpts` from Task 1.
- Produces:
  - `jmp_buf *rt_jb_slot(Cpu *c, uint64_t guest_buf);` (used by `gen.py`-generated SM35 C code)
  - `int bindless_gather(const CmdRec *r, bool indexed, const BlStream *s, uint32_t out[BINDLESS_SLOTS]);`
  - `int maxwell_vs_passthrough(const uint8_t *code, size_t max_bytes, uint32_t attr_off);`
  - `uint64_t rt_course_open(uint64_t flags);` & `int rt_practice_offline(uint64_t manager);` (called by SM35 `patches.py` sites; gated by `sm35_practice_offline` setting / default true)
  - `void rt_spectate_frame(Cpu *c);` & `int rt_watch_choose(Cpu *c);` (weak/stubbed until Task 3 wires `bots_client.c`)
  - `const char *sm35_events_overlay(const char *event_url);` (generalized from `sm35recomp/recomp/games/sm35/events.c` to accept any configured event URL instead of hardcoded Nextendo URL)

- [ ] **Step 1: Write failing unit test `recomp/tools/test_bindless.c`**

Tests to include:
- `test_bindless_gather_dedup_and_cap`: feed indexed & non-indexed vertex streams containing repeated 32-bit texture handles, zero handles, and > `BINDLESS_SLOTS` distinct handles; assert deduplication order, zero-skipping, exact slot fill, and overflow count returned.
- `test_bindless_gather_instanced_divisor`: verify `div > 0` reads per-instance handle offset cleanly and respects `size` bounds without out-of-bounds reads.

- [ ] **Step 2: Run test to verify failure**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-bindless`
Expected: FAIL (missing `bindless.h` / target).

- [ ] **Step 3: Port `bindless.h`, `bindless.c`, Maxwell `TEX.B`, Metal & Vulkan bindless support**

Port verbatim from `/Users/fabzter/src/smm/sm35recomp/recomp/runtime/nvn/`:
- `bindless.h`, `bindless.c`
- `maxwell/shader.h` (`BINDLESS_SLOTS`, `BINDLESS_TABLE_INDEX`, `uses_bindless`, `bl_attr`, `maxwell_vs_passthrough`)
- `maxwell/translate.c` (`bindless_source`, `bindless_slots`, `emit_tex` `TEX.B`, MSL/GLSL `bltab` binding, `maxwell_vs_passthrough`)
- `renderer.m` (`bl_in`, `gather_bindless`, `[enc setFragmentBytes:bl_handles ... atIndex:BINDLESS_TABLE_INDEX]` — zero change for non-bindless SMM2 shaders!)
- `vulkan/exec.c` & `vulkan/shaders.c` (same bindless path for Vulkan parity).
Add `test-bindless` to `recomp/Makefile`.

- [ ] **Step 4: Run `test-bindless` and existing shader/lifter tests**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-bindless && cd /Users/fabzter/src/smm/smm2recomp/recomp/tools && ../$(make -s -C .. -f Makefile -p 2>/dev/null | awk -F' = ' '/^PY =/{print $2; exit}' || echo tools/venv/bin/python3) test_lift.py`
Expected: `bindless: all pass` and `test_lift.py` passes.

- [ ] **Step 5: Port `gen.py` `setjmp` wrapping, `hle/setjmp.c`, `services/bcat.c`, `irs`, `acc`, `touch`, `input`, and `games/sm35/` base files**

Exact ports (preserving SMM2 code intact):
- `recomp/tools/gen.py`: port `R_AARCH64_JUMP_SLOT`, `SETJMP_NAMES`, `setjmp_targets()`, and `if (!setjmp(*rt_jb_slot(c, c->x[0])))` wrapper from `sm35recomp/recomp/tools/gen.py`; declare `rt_jb_slot` in `runtime/cpu.h` and export in `windows_exports.{def,c}`.
- `recomp/runtime/hle/setjmp.c` & `recomp/runtime/services/bcat.c`: copy cleanly from `sm35recomp` (reset `jb_slots` safely on thread/reboot if needed).
- `recomp/runtime/services/hid_set.c`: add `irs` service (preserving SMM2's `rumble_submit` in `hid`!).
- `recomp/runtime/services/acc.c`: add `acc:u0` cmds 130 (`LoadOpenContext`) & 131 (`ListOpenContextStoredUsers`) and honor `g_settings.sm35_player_name` when `rt_is_sm35()` (preserving SMM2's OCW/local-nex paths!).
- `recomp/runtime/hle/touch.c`: add `GetTouchScreenStates<16>` HLE (preserving SMM2's widescreen touch mapping!).
- `recomp/runtime/hle/input.c`: add `game_stick_as_dpad()` hook call when mapping left stick to d-pad (only returns `true` when `GAME_KIND_SM35` is active).
- `recomp/games/sm35/`: copy `versions.py`, `setup.py`, `sysdata.py`, `hle_symbols.txt`, `puff_impl.c` from `sm35recomp` + `third_party/puff/`; create `events.c` (parameterized by `event_url`, no hardcoded Nextendo URL), `patches.py` (4 instruction-word-verified v1.0.2 sites from MIT `gminustwo/bros35/tools/patches.py`), `practice.c` (`rt_course_open`, `rt_practice_offline` gated on `g_settings.sm35_practice_offline`, plus safe `ProfanityFilter` / `nn::err` HLE when `rt_is_sm35()`), and `sm35_game.c` registering `g_sm35_hooks`.
- Update `recomp/Makefile` to compile `runtime/hle/setjmp.c`, `runtime/services/bcat.c`, `runtime/nvn/bindless.c`, and `games/sm35/*.c` into `smm2recomp`; update `recomp/UPSTREAM.md` with `sm35recomp` & `gminustwo/bros35` MIT notices.

- [ ] **Step 6: Verify unified compile, unit tests, and local SM35 v1.0.2 extraction + `sm35game.dylib` boot smoke test**

Run:
1. `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-bindless test-game-registry test-options-registry test-ingame-options-logic test-settings-ini test-bind-ini test-online-setup test-pad-order test-rumble-mix && make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all`
2. Extract SM35 v1.0.2 from the verified Google Drive NSPs (paths in `RESOURCES.md`) into `recomp/private/smm2/extracted-sm35/` using `recomp/games/sm35/setup.py` and build `extracted-sm35/sm35game.dylib` (local private directory only—gitignored!).
3. Boot `smm2recomp` with `RECOMP_NO_LAUNCHER=1 RECOMP_GAME=sm35 LARECOMP_WINDOW=1280x720` for ~300 frames, capturing a screenshot to confirm SM35 reaches its main menu at 60 fps with bindless textures rendering cleanly and Course Practice starts offline!

- [ ] **Step 7: Commit Task 2**

```bash
git add recomp/tools/gen.py recomp/runtime/cpu.h recomp/runtime/hle/setjmp.c recomp/runtime/hle/touch.c recomp/runtime/hle/input.c recomp/runtime/services/bcat.c recomp/runtime/services/hid_set.c recomp/runtime/services/acc.c recomp/runtime/platform/windows_exports.def recomp/runtime/platform/windows_exports.c recomp/runtime/nvn/bindless.h recomp/runtime/nvn/bindless.c recomp/runtime/nvn/maxwell/shader.h recomp/runtime/nvn/maxwell/translate.c recomp/runtime/nvn/renderer.m recomp/runtime/nvn/vulkan/exec.c recomp/runtime/nvn/vulkan/shaders.c recomp/games/sm35/ recomp/third_party/puff/ recomp/tools/test_bindless.c recomp/Makefile recomp/UPSTREAM.md
git commit -m "feat(sm35): port setjmp, NVN bindless textures, Switch services, and SM35 v1.0.2 base module"
```

---

### Task 3: Pluggable SM35 Server Layer (`Sm35ServerBackend`), Embedded `bros35-server`, and `sm35_servers.ini`

**Files:**
- Create: `recomp/games/sm35/sm35_backend.h`
- Create: `recomp/games/sm35/sm35_backend.c`
- Create: `recomp/games/sm35/bots_client.c` (adapted from MIT `gminustwo/bros35/runtime/net/bots.c` — spectating + `RPC_TILE_DEATH` relay tap)
- Create: `recomp/games/sm35/server/` (`bots.c`, `conn.c`, `core.c`, `ghosts.c`, `habits.c`, `lobby.c`, `match.c`, `match.h`, `nex.c`, `ranking.c`, `server.h`, `srv.h`, `util.c` — imported from MIT `gminustwo/bros35/server/`, pinned commit SHA recorded in `recomp/UPSTREAM.md`, clean shutdown support `srv_stop()` added so repeated `SMM2 <-> SM35` switches release listening sockets cleanly!)
- Create: `recomp/docs/sm35-servers.md`
- Create: `recomp/tools/test_sm35_backend.c`
- Modify: `recomp/runtime/net/netcfg.h`, `recomp/runtime/net/netcfg.c`
- Modify: `recomp/runtime/net/online.c` (or wherever `net_online()` / `net_real_sockets()` lives)
- Modify: `recomp/runtime/services/names.c`, `recomp/runtime/services/bsd_host.c`, `recomp/runtime/services/ssl.c`, `recomp/runtime/services/acc.c`
- Modify: `recomp/games/sm35/sm35_game.c`, `recomp/Makefile`, `recomp/UPSTREAM.md`

**Interfaces:**
- Consumes: `rt_is_sm35()`, `sm35_events_overlay()`, `RT_ON_RESET`, `g_settings.sm35_*` (fallback defaults until Task 4 adds INI persistence).
- Produces:
  - `Sm35ProtoKind`, `Sm35ServerSpec`, `Sm35ServerProvider` (exact fields from Design Spec Section 5.3)
  - `void sm35_backend_init(void);`
  - `void sm35_backend_register_provider(const Sm35ServerProvider *prov);`
  - `int sm35_backend_load_presets(const char *ini_path);` (returns number of INI presets loaded; clears/reloads INI entries while preserving built-ins)
  - `int sm35_backend_count(void);`
  - `const Sm35ServerSpec *sm35_backend_get(int index);`
  - `const Sm35ServerSpec *sm35_backend_find(const char *id);`
  - `const Sm35ServerSpec *sm35_backend_active(void);`
  - `bool sm35_backend_select(const char *id);`
  - `bool sm35_backend_boot(void);` & `void sm35_backend_shutdown(void);` (invoked on SM35 boot & `RT_ON_RESET`)
  - Runtime net bridge hooks (only consulted when `rt_is_sm35()`):
    - `bool sm35_net_online(void);`
    - `bool sm35_net_resolve(const char *host, uint32_t *ip_out);`
    - `bool sm35_net_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls);`
    - `int sm35_net_tls_trust(const uint8_t **pin_out, const char **ca_out);`
    - `size_t sm35_net_relay_extra_tx(const uint8_t *tx, size_t n, uint8_t *out, size_t cap);`
    - `bool sm35_net_id_token(char *out, size_t cap, uint64_t *pid_out);`

- [ ] **Step 1: Write failing unit test `recomp/tools/test_sm35_backend.c`**

Tests to include:
- `test_builtin_presets`: asserts 4 built-ins exist in order (`local_bots`, `bros35_public`, `bros35_custom`, `community_nex`) with exact defaults (`bros35_public` -> `34.66.199.179:42400`, `supports_bots=true`, `offline_practice_default=true`; `community_nex` -> `SM35_PROTO_NEX_TLS`, `offline_practice_default=false`).
- `test_ini_presets_parsing_and_edge_cases`: write temp `sm35_servers.ini` with a valid `[server.revamped]` (`proto=nex_tls`, `host=127.0.0.1`, `port=20000`, `relay_port=20001`, `eagle_host=127.0.0.1`, `tls_trust=any`, `event_url=https://example/ev.zip`), a valid `[server.lan35]` (`proto=bros35`, `host=192.168.1.50:42400`), a duplicate `[server.local_bots]` (must NOT overwrite built-in or duplicate), and malformed lines (missing `=`, unknown proto, empty host) -> assert valid entries load cleanly, invalid/duplicate ones are skipped safely without crash.
- `test_auto_fallback_and_policy`: with `bros35_public` pointing at an unreachable closed localhost port (`127.0.0.1:1`), `BOTS_AUTO` falls back to `local_bots` (`sm35_local_match_active() == true`); `BOTS_ALWAYS` uses `local_bots` without probing; `BOTS_PLAYERS` stays on remote.
- `test_community_nex_routing_allowlist`: with `community_nex` configured to `127.0.0.1:20000` (`relay_port=20001`), Nintendo domains (`g21f12900-lp1.s.n.srv.nintendo.net`) resolve to `127.0.0.1`, `:443` remaps to `:20000` with `use_tls=true`, `:20001` on `127.0.0.1` is allowed, and arbitrary public IPs (e.g. `8.8.8.8:443`) are refused (`false`).
- `test_embedded_server_start_stop_restart`: start embedded `local_bots` server on an ephemeral localhost port, verify `srv_selftest()` crypto passes, stop it via `sm35_backend_shutdown()`, and start it a second time immediately (verifying zero `EADDRINUSE` leak across repeated SM35 reboots!).

- [ ] **Step 2: Run test to verify failure**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-sm35-backend`
Expected: FAIL (missing `sm35_backend.h` / target).

- [ ] **Step 3: Import MIT `bros35-server` core into `recomp/games/sm35/server/` and implement `sm35_backend.{h,c}` + `bots_client.c`**

Key implementation rules:
- Fetch pinned `gminustwo/bros35` commit SHA and record exact SHA + MIT copyright in `recomp/UPSTREAM.md` and `recomp/games/sm35/server/LICENSE-bros35`.
- Add clean `srv_stop()` shutdown hook (closing listen sockets + waking `poll()`/`select()` + joining server threads) to `server/core.c` so repeated `SMM2 <-> SM35` hot-swaps never leak threads or ports.
- Configure embedded server ghost directories to `<data_root>/sm35-ghosts` and `<data_root>/sm35-ghosts-shared` (never inside repo or `save/`).
- Prefix any internal server symbols that could collide with `smm2recomp` runtime helpers.
- Implement `SM35_PROTO_BROS35_LOCAL`, `SM35_PROTO_BROS35_REMOTE`, and `SM35_PROTO_NEX_TLS` providers cleanly via `sm35_backend_register_provider()`.
- Wire `sm35_net_*` hooks into `runtime/net/online.c`, `services/names.c`, `services/bsd_host.c`, `services/ssl.c` (supporting plain WebSocket when `use_tls == false` for `bros35-server`, and TLS with `spec->tls_trust` / `spec->tls_pin_or_ca` for `SM35_PROTO_NEX_TLS`, plus `relay_extra_tx` hook for `RPC_TILE_DEATH`), and `services/acc.c` (player ID / `bros35-player.id` for `bros35`, local `token.c` JWT or `spec->id_token_file` for `SM35_PROTO_NEX_TLS`) — strictly gated on `if (rt_is_sm35())`!

- [ ] **Step 4: Write developer & user documentation `recomp/docs/sm35-servers.md`**

Cover:
1. Built-in presets (`local_bots`, `bros35_public`, `bros35_custom`, `community_nex`) and Bot Matches modes (`Auto`, `Always`, `Players only`).
2. Copy-paste `sm35_servers.ini` reference (all keys: `label`, `proto`, `host`, `port`, `relay_port`, `eagle_host`, `tls_trust`, `tls_pin`, `id_token_file`, `event_url`, `offline_practice`) with examples for a self-hosted `bros35-server` and a custom community NEX/TLS server.
3. Implementing & registering a new C `Sm35ServerProvider` (`sm35_backend.h` contract, socket/TLS routing lifecycle, `RT_ON_RESET` cleanup).

- [ ] **Step 5: Run `test-sm35-backend` and full unified build**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-sm35-backend test-game-registry test-bindless && make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all`
Expected: `sm35 backend: all pass`, all unit tests pass, `smm2recomp` compiles cleanly.

- [ ] **Step 6: Commit Task 3**

```bash
git add recomp/games/sm35/ recomp/docs/sm35-servers.md recomp/tools/test_sm35_backend.c recomp/runtime/net/ recomp/runtime/services/ recomp/Makefile recomp/UPSTREAM.md
git commit -m "feat(sm35): add pluggable SM35 server registry, embedded bros35-server, and sm35_servers.ini"
```

---

### Task 4: SM35 Settings Persistence, Unified `OptionsRegistry` (`OPT_TAB_SM35`) & In-Game UI Integration

**Files:**
- Modify: `recomp/runtime/settings.h`, `recomp/runtime/settings.c`
- Modify: `recomp/runtime/ui/options_registry.h`, `recomp/runtime/ui/options_registry_core.c`
- Modify: `recomp/runtime/ui/ingame_options.h`, `recomp/runtime/ui/ingame_options.mm`, `recomp/runtime/ui/ingame_options_logic.c`
- Modify: `recomp/runtime/ui/menu.mm`
- Modify: `recomp/tools/test_settings_ini.c`, `recomp/tools/test_options_registry.c`, `recomp/tools/test_ingame_options_logic.c`

**Interfaces:**
- Consumes: `rt_active_game()`, `rt_is_smm2()`, `rt_is_sm35()`, `rt_game_ready(GAME_KIND_SM35)`, `rt_request_game_switch()`, `sm35_backend_*()` from Tasks 1 & 3.
- Produces:
  - `Settings` fields: `char sm35_server[32]; char sm35_custom_host[128]; int sm35_bot_matches; int sm35_match_wait; bool sm35_practice_offline; char sm35_player_name[40];`
  - `OPT_TAB_SM35 = 9` in `OptTabId` ("Mario 35")
  - `OptContext` callbacks: `bool (*sm35_installed)(void); bool (*in_sm35)(void); void (*request_game_switch)(int kind); void (*request_sm35_setup)(void);`
  - Unified in-game trigger in `ingame_options_logic.c` so `L+R+Minus` (or F1 overlay button) opens the Recomp Options modal while inside SM35.

- [ ] **Step 1: Write failing tests in `test_settings_ini.c` and `test_options_registry.c`**

Tests to add:
- `test_settings_ini.c`: verify defaults (`sm35_server="bros35_public"`, `sm35_bot_matches=0`, `sm35_match_wait=30`, `sm35_practice_offline=true`, `sm35_player_name="Player"`), round-trip save/load of all 6 `sm35_*` keys, and backwards compatibility loading a legacy `smm2.ini` without any `sm35_*` lines.
- `test_options_registry.c`:
  - `test_sm35_tab_in_smm2_installed_vs_missing`: when `in_sm35=false, sm35_installed=true`, `OPT_TAB_SM35` exposes `"Play Super Mario Bros. 35"` action calling `request_game_switch(GAME_KIND_SM35)`; when `sm35_installed=false`, exposes `"Set up Super Mario Bros. 35..."` calling `request_sm35_setup()`.
  - `test_sm35_tab_in_sm35_and_conditional_rows`: when `in_sm35=true`, top action is `"Return to Super Mario Maker 2"` calling `request_game_switch(GAME_KIND_SMM2)`; selecting `bros35_custom` reveals `Server Address`; selecting `community_nex` hides `Bot Matches` & `Wait for Players`; changing `Server` while `in_sm35=true` flags `options_restart_needed()`.

- [ ] **Step 2: Run tests to verify failure**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-settings-ini test-options-registry`
Expected: FAIL (missing `sm35_*` fields / `OPT_TAB_SM35`).

- [ ] **Step 3: Implement `settings.{h,c}` persistence and `OPT_TAB_SM35` in `options_registry.{h,c}`**

Exact details:
- Serialize `sm35_server`, `sm35_custom_host`, `sm35_bot_matches` (`auto`/`always`/`players`), `sm35_match_wait` (clamped `5..60`), `sm35_practice_offline`, `sm35_player_name` (truncated cleanly to 10 UTF-8 chars for SM35) in `settings.c`.
- Add `OPT_TAB_SM35` to `k_tabs` in `options_registry_core.c` (`Game | Screen & Sound | Controls | Online | Mods | Mario 35 | Advanced`), wired to `sm35_backend_*()` so every built-in and `sm35_servers.ini` preset appears dynamically in the `Server` choice row!
- When `in_sm35 == true`, hide SMM2-only tabs/widgets cleanly or keep shared tabs (`Screen & Sound`, `Controls`, `Mario 35`, `Advanced`) functional without crashing on SMM2-only callbacks.

- [ ] **Step 4: Wire `OPT_TAB_SM35` into `ingame_options.mm`, `ingame_options_logic.c`, and `menu.mm`**

- Populate the new `OptContext` callbacks in both `ingame_options.mm` and `menu.mm`.
- In `ingame_options.mm` + `ingame_options_logic.c`: when `rt_is_sm35()`, allow opening the Recomp Options modal via `L+R+Minus` (controller chord) or an `"Open Recomp Options"` button in the F1 overlay (`menu.mm`), defaulting the opened tab to `OPT_TAB_SM35` when inside SM35 so switching servers or returning to SMM2 is immediate!
- Ensure narrow tab-bar padding in `ingame_options.mm` fits 7 tabs cleanly at `1280x720` without clipping.

- [ ] **Step 5: Run all UI & settings tests + unified build**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-settings-ini test-options-registry test-ingame-options-logic test-game-registry test-sm35-backend && make -C /Users/fabzter/src/smm/smm2recomp/recomp GAME=smm2 all`
Expected: All tests pass, unified binary compiles cleanly.

- [ ] **Step 6: Commit Task 4**

```bash
git add recomp/runtime/settings.h recomp/runtime/settings.c recomp/runtime/ui/options_registry.h recomp/runtime/ui/options_registry_core.c recomp/runtime/ui/ingame_options.h recomp/runtime/ui/ingame_options.mm recomp/runtime/ui/ingame_options_logic.c recomp/runtime/ui/menu.mm recomp/tools/test_settings_ini.c recomp/tools/test_options_registry.c recomp/tools/test_ingame_options_logic.c
git commit -m "feat(ui): add Mario 35 tab to OptionsRegistry, in-game options, and F1 overlay"
```

---

### Task 5: Setup Screen Card 4 (`launcher.mm`) for Optional Super Mario Bros. 35 & Packaging Hygiene

**Files:**
- Modify: `recomp/runtime/ui/launcher.mm`
- Modify: `recomp/tools/bundle_macos.sh`, `recomp/tools/package.sh` (ensure `games/sm35/{setup.py,versions.py,sysdata.py,patches.py,hle_symbols.txt}` are packaged inside the `.app` Resources without any proprietary files!)

**Interfaces:**
- Consumes: `gamebuild_run_for(GAME_KIND_SM35, ...)`, `gamelib_present_for(GAME_KIND_SM35, ...)`, `rt_set_active_game()`, `games/sm35/setup.py`, `games/sm35/versions.py`.
- Produces:
  - `launcher.ini` key `sm35=<path1|path2>` (paths to SM35 base + v1.0.2 update NSP/XCI or extracted folders)
  - `RECOMP_LAUNCHER_SHOW=sm35` scroll target (used by `"Set up Super Mario Bros. 35..."` from `OPT_TAB_SM35`)
  - Start Screen secondary button **"Play Super Mario Bros. 35"** when `rt_game_ready(GAME_KIND_SM35)` is true.

- [ ] **Step 1: Implement Card 4 (`Super Mario Bros. 35 (Switch)`) in `recomp/runtime/ui/launcher.mm`**

Mirror Card 3 (Wii U SMM1) cleanly:
- Add `std::vector<std::string> sm35;` to `Config`, load/save `sm35=...` in `launcher.ini`, add `PICK_SM35` file/folder picker (allowing selecting base + 1.0.2 update NSPs/XCIs or an extracted folder).
- Validate selected SM35 paths asynchronously by invoking `games/sm35/setup.py --check` (using `gamebuild_python()` and bundled `hactool` + Card 2's `keys` if NSP/XCI).
- During `job_thread()`: after SMM2 setup/build (or independently when SMM2 is already built and only SM35 was newly added/changed), extract SM35 into `extracted-sm35/` using `games/sm35/setup.py`, verify shared `fonts/` and `sysdata/0100000000000823` are already present (zero duplication!), and compile `extracted-sm35/sm35game.dylib` via `gamebuild_run_for(GAME_KIND_SM35, "extracted-sm35", ...)`.
- On Start Screen when ready: keep primary **Play** button launching `GAME_KIND_SMM2`, and show **Play Super Mario Bros. 35** button next to it when `rt_game_ready(GAME_KIND_SM35)` (sets `rt_set_active_game(GAME_KIND_SM35)` and exits launcher into boot!).
- Support `RECOMP_LAUNCHER_SHOW=sm35` scrolling to Card 4.

- [ ] **Step 2: Update macOS & cross-platform packaging scripts to include SM35 setup/patch scripts**

Inspect `recomp/tools/bundle_macos.sh` and `recomp/tools/package.sh` and copy `games/sm35/{setup.py,versions.py,sysdata.py,patches.py,hle_symbols.txt}` alongside `games/smm2/` scripts so packaged `.app` builds can extract and compile `sm35game.dylib` on any user's machine.

- [ ] **Step 3: Build `Super Mario Maker 2.app` and run packaging + proprietary guards**

Run:
```bash
cd /Users/fabzter/src/smm/smm2recomp/recomp && \
make GAME=smm2 app-macos && \
python3 ../scripts/check_package.py "build/Super Mario Maker 2.app" && \
python3 ../scripts/check_no_proprietary.py --all && \
codesign --verify --strict --verbose=2 "build/Super Mario Maker 2.app"
```
Expected: exit 0 on all 4 commands; `check_package` confirms nothing from a game dump; `check_no_proprietary` confirms clean repo; `codesign` verifies valid on disk.

- [ ] **Step 4: Commit Task 5**

```bash
git add recomp/runtime/ui/launcher.mm recomp/tools/bundle_macos.sh recomp/tools/package.sh
git commit -m "feat(launcher): add optional Super Mario Bros. 35 setup card and packaging rules"
```

---

### Task 6: Full Unified Verification & End-to-End Live Testing (SMM2 <-> SM35)

**Files:**
- Verify only (fix any live visual/behavioral bugs discovered, with regression tests, before final commit).

- [ ] **Step 1: Run complete unit test suite**

Run: `make -C /Users/fabzter/src/smm/smm2recomp/recomp test-game-registry test-bindless test-sm35-backend test-options-registry test-ingame-options-logic test-settings-ini test-bind-ini test-online-setup test-pad-order test-rumble-mix`
Expected: All 10 test binaries exit 0 with zero failures.

- [ ] **Step 2: Live End-to-End Test 1 — SMM2 -> In-Game UI `Mario 35` Tab -> In-Place Switch to SM35 -> Return to SMM2**

Using isolated `/tmp/live_unified.ini` (`LARECOMP_SETTINGS`) and isolated `/tmp/live_save` (`LARECOMP_SAVE_DIR`) so the user's real `smm2.ini` and `save/` are untouched:
- Boot `Super Mario Maker 2.app` into SMM2 (`1280x720`, `SMM2_SEED=1`).
- Open native Settings -> Recomp Options -> `Mario 35` tab -> capture screenshot confirming all 7 tabs fit unclipped and `"Play Super Mario Bros. 35"` + server selector render cleanly.
- Activate `"Play Super Mario Bros. 35"` -> verify in-place `teardown()` + `boot(extracted-sm35)` completes without closing window -> capture screenshot confirming SM35 main menu renders cleanly at 60 fps (bindless textures working!).
- Open Recomp Options inside SM35 -> activate `"Return to Super Mario Maker 2"` -> capture screenshot confirming clean in-place reboot back into SMM2!

- [ ] **Step 3: Live End-to-End Test 2 — SM35 Offline Course Practice (All 32 Courses) & Offline 35-Player Battle vs 34 Bots**

Boot `Super Mario Maker 2.app` with `RECOMP_GAME=sm35` + `sm35_server=local_bots` (`LARECOMP_SETTINGS=/tmp/live_sm35_bots.ini`, `LARECOMP_SAVE_DIR=/tmp/live_save_sm35`):
- Enter **Course Practice** -> capture screenshot confirming all courses unlocked -> start 1-1 -> capture screenshot confirming Mario & level sprites render at 60 fps and respond to stick-as-dpad input + audren audio mixes.
- Return to SM35 main menu -> enter **35-Player Battle** -> capture screenshots of Matching lobby filling with 34 local bots and active 35-player battle screen (player's course + 34 mini-screens around it!).

- [ ] **Step 4: Live End-to-End Test 3 — `bros35 Public Server` (`Auto`) Probe & Clean Shutdown**

Verify with `sm35_server=bros35_public`, `sm35_bot_matches=auto`:
- Log confirms `GET /status` reaches `34.66.199.179:42400` (or cleanly falls back to `local_bots` when blocked/offline with zero hang).
- Clean up all `/tmp/live_*` scratch files and temp screenshots; verify `recomp/private/smm2/smm2.ini` and `save/` are untouched and `git status --short` is clean.

- [ ] **Step 5: Re-run packaging/proprietary guards if any live fixes were committed**

Run:
```bash
cd /Users/fabzter/src/smm/smm2recomp/recomp && \
make GAME=smm2 app-macos && \
python3 ../scripts/check_package.py "build/Super Mario Maker 2.app" && \
python3 ../scripts/check_no_proprietary.py --all && \
codesign --verify --strict --verbose=2 "build/Super Mario Maker 2.app"
```
Expected: All pass with exit 0.
