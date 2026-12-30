# Unified Super Mario Maker 2 + Super Mario Bros. 35 Integration Design

**Date:** 2026-12-30
**Status:** Draft (pending user approval)
**Target Repo:** `/Users/fabzter/src/smm/smm2recomp` (merging from local fork `/Users/fabzter/src/smm/sm35recomp` + MIT-licensed server/offline components from `gminustwo/bros35`)

---

## 1. Intent & Why

Turn `smm2recomp` and `sm35recomp` into a **single unified native application** (`Super Mario Maker 2.app` / `smm2recomp`) that seamlessly switches between **Super Mario Maker 2 (v3.0.3)** and **Super Mario Bros. 35 (v1.0.2)** in-place within the same window, GPU device, audio stream, and controller session.

Because Nextendo Network shut down in December 2026 (`smm2recomp` issue #152) and the original SM35 Switch binary refuses to start any mode without a NEX/Eagle server, the integration must also replace Nextendo with a **future-proof, pluggable SM35 server architecture**:
- Works **100% offline out of the box** via an embedded plain-C NEX/Eagle + 34-bot server and offline Course Practice (all courses unlocked), adapted from the MIT-licensed `gminustwo/bros35` project.
- Supports **live online play** against `bros35-server` (public or self-hosted) as well as **community private servers** (e.g. Mario 35 Revamped, SMB35 Continued Interest) and custom servers, all selectable from our unified in-game UI.
- Leaves the server layer **extensible and documented** so adding, replacing, or removing SM35 backends is straightforward.

---

## 2. Goals, Non-Goals & Anti-Goals

### Goals
1. **Single native app & binary:** One `smm2recomp` executable links both `games/smm2/` and `games/sm35/` behind a runtime `GameModule` dispatch layer and hot-swaps between `smm2game.dylib` and `sm35game.dylib` via `main.c`'s existing in-place `teardown()` -> `boot()` loop.
2. **Shared system data, isolated saves:** Reuse SMM2's already-extracted Switch `fonts/` and `sysdata/` (`0100000000000802`, `0806`, `080e`, `0823`) without duplication, while keeping game dumps (`extracted/` vs `extracted-sm35/`) and saves (`save/` vs `save-sm35/`) strictly isolated.
3. **Full SM35 runtime parity:** Bring over all SM35-required runtime/recompiler capabilities from `sm35recomp`:
   - `tools/gen.py`: `setjmp` call-site wrapping (`rt_jb_slot`) alongside the already-ported ADR jump-table fix.
   - `runtime/hle/setjmp.c`: `rt_jb_slot`, `longjmp`, `_longjmp` (Lua error handling).
   - `runtime/nvn/`: bindless textures (`bindless.c/.h`, Maxwell `TEX.B` in `translate.c`, Metal `renderer.m` & Vulkan `exec.c`/`shaders.c`).
   - Services & HLE: `bcat` (`runtime/services/bcat.c`), `irs` IR camera stubs, `acc` `LoadOpenContext`/`ListOpenContextStoredUsers`, `GetTouchScreenStates<16>`, `ngc`/`err` safe handling, `game_stick_as_dpad()` for SM35.
4. **Playable SM35 without Nextendo + Pluggable Server Architecture:**
   - Embedded plain-C `bros35-server` (NEX + Eagle + 34-bot match simulation with ghost run replay) running in-process for instant offline 35-Player Battle.
   - Offline Course Practice with all courses unlocked (using the 4 instruction-word-verified SM35 v1.0.2 patches in `games/sm35/patches.py`).
   - Pluggable `Sm35ServerBackend` C provider interface + registry AND user-extensible `sm35_servers.ini` preset loader so players can select between `Local Bots (Offline)`, `bros35 Public Server`, `Custom bros35 Server`, and `Community / Custom NEX+Eagle Server` (with optional TLS/CA/SPKI pin and `Dat/sp_battle.dat` event URL overlay).
   - Clear developer & user documentation in `recomp/docs/sm35-servers.md`.
5. **Unified In-Game UI & Setup integration:**
   - Surface SM35 mode launching, server selection, bot policy (`Auto` / `Always` / `Players only`), lobby wait timer, offline Course Practice toggle, and return-to-SMM2 inside our unified `OptionsRegistry` (automatically appearing in the In-Game Recomp Options modal, F1 overlay, and Start Screen).
   - Add an optional **Super Mario Bros. 35 (Switch)** card to `launcher.mm` (following the existing optional Wii U SMM1 card pattern) to validate, extract, and compile `sm35game.dylib`.
6. **Zero proprietary content & clean licensing:** Keep `check_no_proprietary.py` and `check_package.py` passing with zero game files/keys/assets in repo or `.app` bundle; preserve MIT notices for `gminustwo/bros35` and `sm35recomp` in `recomp/UPSTREAM.md`.

### Non-Goals
- **No SMM2 native menu injection (Course World / Title tile)** in this phase—SM35 is launched from our unified Recomp Options UI, F1 overlay, and Start Screen (native SMM2 menu injection can be a separate follow-up).
- **No SMM2 regressions:** SMM2's widescreen (`native_view`), online backends (`ours` / `local-nex` / `ocw`), SMM1 100 Mario, mods, rumble, and saves must behave identically when `GAME_KIND_SMM2` is active.
- **No Nextendo restoration:** Nextendo Network is retired; do not bring back Nextendo OAuth/PKCE/keychain code.
- **No SM35 widescreen hack in V1:** SM35 renders cleanly at its native 16:9 fitted aspect without applying SMM2's shader/UBO widescreen patches (SM35 widescreen can be explored separately later).
- **No iOS/Android dual-game static-link packaging in V1:** Focus desktop macOS/Linux/Windows dynamic `gamelib` hot-swap first (`GAMELIB_STATIC` builds remain single-game compile-time targets without breaking).

### Anti-Goals
- Never require a live external server just to launch SM35 or play Course Practice / 35-Player Battle.
- Never hardcode a single community server's IP/protocol into core socket/SSL files (`bsd_host.c`, `ssl.c`, `netcfg.c`)—all server-specific routing must go through `Sm35ServerBackend`.
- Never let SM35 and SMM2 overwrite each other's `save/`, `extracted/`, `smm2.ini`, or shader/gamelib caches.

---

## 3. Constraints

- **Two Switch games, one guest virtual address window (`GUEST_LO..GUEST_HI`):** Only one game runs at a time; switching requires full `teardown()` (stop guest threads, reset NVN/renderer, run `RT_ON_RESET` hooks, wipe guest RAM) before `boot()`.
- **Separate `GAMELIB_ID` hashes:** `SMM2_GAMELIB_ID` and `SM35_GAMELIB_ID` must be computed independently so editing SM35 patches or HLE symbols never forces a recompilation of `smm2game.dylib` (and vice versa).
- **Dynamic library lifecycle (`dlopen`):** Keep loaded `GameLibTables*` cached per `GameKind` (`g_tables[GAME_KIND_COUNT]`); never `dlclose` a game library during in-place reboot (avoids macOS dyld/TLS unload hazards).
- **License compatibility:** `smm2recomp` and `sm35recomp` are GPL-3.0-or-later; `gminustwo/bros35` is MIT. MIT code can be cleanly incorporated with its copyright/license notice preserved in `recomp/UPSTREAM.md` and file headers.
- **macOS arm64 primary verification target:** Must build cleanly into `Super Mario Maker 2.app`, pass all unit tests + `check_package.py` + `check_no_proprietary.py` + `codesign --verify --strict`, and run live on macOS Metal (while keeping Linux/Windows Vulkan code compiling cleanly).

---

## 4. Approaches Considered

### Approach A: Single unified binary with runtime `GameModule` dispatch + in-place hot-swap reboot *(Selected)*
One `smm2recomp` binary links both `games/smm2/` and `games/sm35/` behind a runtime `GameDescriptor` / `GameHooks` vtable and uses `main.c`'s existing `teardown()` -> `boot()` in-place reboot to switch between `smm2game.dylib` and `sm35game.dylib` inside the same window, GPU context, audio stream, and controller session.
- *Why selected:* Delivers a true "single native game" experience with zero window flicker or controller drop; all shared runtime improvements (input latency, rumble coalescing, unified Options Registry & In-Game UI) automatically cover both games; avoids maintaining two parallel executables.

### Approach B: Single `.app` bundle with two binaries switching via `execv()` *(Rejected)*
Keep `smm2recomp` and `sm35recomp` as separate binaries inside `Super Mario Maker 2.app/Contents/MacOS/` and `execv()` between them.
- *Why rejected:* Tears down and recreates the macOS window, Metal pipeline, and SDL Bluetooth controller link on every switch; roughly doubles linked binary size; duplicates build/packaging rules.

### Approach C: Approach A + native SMM2 Course World / Title menu injection *(Deferred)*
Same unified runtime as Approach A, plus patching SMM2's own Course World / Title UI to insert a native SM35 tile.
- *Why deferred:* Adds fragile SMM2 guest-UI reverse-engineering scope onto an already large multi-game + networking merge; clean to layer on later once Approach A is solid.

---

## 5. System Architecture

### 5.1 Runtime Game Registry & Hot-Swap Lifecycle

Introduce `recomp/runtime/game_registry.h` and `recomp/runtime/game_registry.c`:

```c
typedef enum {
    GAME_KIND_SMM2 = 0,
    GAME_KIND_SM35 = 1,
    GAME_KIND_COUNT
} GameKind;

typedef struct {
    GameKind kind;
    const char *id;               // "smm2" | "sm35"
    const char *title;            // "Super Mario Maker 2" | "Super Mario Bros. 35"
    uint64_t title_id;            // 0x01009B90006DC000 | 0x0100277011F1A000
    const char *display_version;  // "3.0.3" | "1.0.2"
    const char *extracted_dir;    // "extracted" | "extracted-sm35"
    const char *save_dir;         // "save" | "save-sm35"
    const char *gamelib_name;     // "smm2game.dylib" | "sm35game.dylib" (platform suffix)
    const char *gamelib_id;       // SMM2_GAMELIB_ID | SM35_GAMELIB_ID
    const char *patches_rel;      // "games/smm2/patches.py" | "games/sm35/patches.py"
    const char *hle_rel;          // "games/smm2/hle_symbols.txt" | "games/sm35/hle_symbols.txt"
    const GameHooks *hooks;       // per-game hook table (NULL members fall back to neutral defaults)
} GameDescriptor;
```

**Runtime identity replacement (~6 sites):**
- `runtime/kernel.c`: `svcGetInfo(18)` returns `rt_active_game()->title_id`.
- `runtime/services/am.c`: `GetDisplayVersion` returns `rt_active_game()->display_version`.
- `runtime/services/misc.c`: `GetAddOnContentBaseId` returns `rt_active_game()->title_id + 0x1000`.
- `runtime/net/token.c`: JWT payload uses `rt_active_game()->title_id` and `display_version`.
- `runtime/services/fs.c`: Save directory defaults to `rt_active_game()->save_dir` (still overridden by `LARECOMP_SAVE_DIR` for tests). `g_romfs_dir` is updated on every `boot()` (not only `if (!g_romfs_dir)`!) and RomFS index resets in `RT_ON_RESET`!
- `runtime/gamelib.c`: Caches `GameLibTables *g_tables[GAME_KIND_COUNT]`, loads `rt_active_game()->gamelib_name` from `<game_dir>` and verifies `rt_active_game()->gamelib_id`.
- `runtime/game_hooks.c`: Keeps all existing global hook function signatures (`game_romfs_overlay`, `game_stick_as_dpad`, `game_ui_sfx`, `widescreen_*`, `game_mod_*`, `game_net_*`, etc.) and dispatches to `rt_active_game()->hooks->...` (falling back to neutral defaults when `NULL`). SMM2 registers `g_smm2_hooks` (all existing SMM2 mods/widescreen/OCW/SMM1 hooks) and SM35 registers `g_sm35_hooks` (`stick_as_dpad`, `romfs_overlay`, `net_config`, `sm35_boot`, etc.).

**Hot-swap switching flow (`runtime/main.c`):**
1. Add `rt_request_game_switch(GameKind target)` (sets atomic `g_pending_game = target` and calls `rt_request_reboot(RT_REBOOT_GAME)`).
2. In `main.c`'s `for (;;)` loop:
   - After `teardown()` completes (guest threads stopped, GPU idle & caches cleared, all `RT_ON_RESET` hooks executed including stopping any embedded SM35 local server, guest RAM wiped), apply `g_pending_game` to `rt_set_active_game(...)`.
   - Select `boot_root = rt_active_game()->extracted_dir` (or CLI override when booting primary game).
   - Call `boot(boot_root)` -> loads active game's `GameLibTables`, `exefs/`, `romfs/`, runs active game's `mods_boot()` / SM35 backend init, updates window title, and runs `nn::init::Start`.
3. CLI / env support for testing: `--game smm2|sm35` and `RECOMP_GAME=sm35` boot directly into SM35 without needing UI interaction.

### 5.2 SM35 Recompiler, Runtime & NVN Bring-Up (from `sm35recomp`)

1. **Recompiler (`recomp/tools/gen.py`):**
   - Port `SETJMP_NAMES` + `setjmp_targets()` + `if (!setjmp(*rt_jb_slot(c, c->x[0])))` call-site wrapping from `sm35recomp`. (ADR jump-table heuristic is already present in `smm2recomp/recomp/tools/gen.py`.)
2. **Guest patches (`recomp/games/sm35/patches.py`):**
   - Port the 4 instruction-word-verified SM35 v1.0.2 patches from `gminustwo/bros35/tools/patches.py`:
     - `CourseData::IsUnlocked` -> `rt_course_open()` (gated by setting `sm35_practice_unlock_all`, default ON).
     - `0x700000f2a0` -> `rt_practice_offline()` (gated by `sm35_practice_offline`, default ON when using Local Bots or bros35 backend; bypassed when a community server wants online Course Practice).
     - `0x7000007760` -> `rt_spectate_frame()` & `0x7000007f60` -> `rt_watch_choose()` (spectating active bot runs).
3. **Runtime HLE & Services:**
   - Add `recomp/runtime/hle/setjmp.c` (`rt_jb_slot`, `longjmp`, `_longjmp`) + Windows export entry.
   - Add `recomp/runtime/services/bcat.c` (`bcat:u/a/m/s` empty delivery cache).
   - Port SM35 deltas to `runtime/hle/touch.c` (`GetTouchScreenStates<16>`), `runtime/services/hid_set.c` (`irs` IR camera unconnected stubs), `runtime/services/acc.c` (`LoadOpenContext` / `ListOpenContextStoredUsers`), and `runtime/services/nifm.c` (consults active game's network policy so SM35 sees network available when a backend is active).
   - Gate SM35-only HLE behaviors (e.g. `ProfanityFilter` fallback if `0100000000000823` absent, `nn::err` non-blocking notice overlay, `game_stick_as_dpad()`) by `rt_active_game()->kind == GAME_KIND_SM35` (or via `GameHooks`).
4. **NVN Bindless Textures (`recomp/runtime/nvn/`):**
   - Port `bindless.c` / `bindless.h` from `sm35recomp`.
   - Port Maxwell `TEX.B` bindless lowering in `maxwell/translate.c` + `maxwell/shader.h`.
   - Port Metal (`renderer.m`) and Vulkan (`vulkan/exec.c`, `vulkan/shaders.c`) bindless texture binding and `objects.c` descriptor table tracking, preserving all SMM2 MetalFX/widescreen/shader-ahead behavior intact.

### 5.3 Extensible SM35 Server Architecture (`Sm35ServerBackend`)

Design a clean, modular backend interface in `recomp/games/sm35/sm35_backend.h` and `recomp/games/sm35/sm35_backend.c`:

```c
typedef enum {
    SM35_PROTO_BROS35_LOCAL = 0,   // Embedded in-process bros35-server (plain WS NEX + Eagle)
    SM35_PROTO_BROS35_REMOTE = 1,  // Remote bros35-server (plain WS NEX + Eagle, optional Auto fallback)
    SM35_PROTO_NEX_TLS = 2,        // Community NEX + Eagle server over TLS (custom CA / SPKI pin / system roots)
} Sm35ProtoKind;

typedef struct {
    char id[32];                   // Stable key stored in smm2.ini (e.g. "local_bots", "bros35_public", "revamped")
    char label[64];                // Shown in UI selector
    char desc[256];                // Shown as row description/help
    Sm35ProtoKind proto;
    char host[128];                // Default or configured host/IP
    uint16_t port;                 // Default game-server port (relay = port+1 for bros35, or custom)
    uint16_t relay_port;           // 0 = port + 1 (bros35) or server-advertised (NEX)
    bool supports_bots;            // Exposes Bot Matches & Wait Timer rows
    bool supports_custom_host;     // Exposes editable Server Address row
    bool offline_practice_default; // True for local_bots/bros35; false for community servers that host practice
    int tls_trust;                 // NET_TRUST_NONE (plain), NET_TRUST_ROOTS, NET_TRUST_PIN, NET_TRUST_LOCAL_CA, NET_TRUST_ANY
    char tls_pin_or_ca[128];       // Optional 64-hex SPKI pin or CA file path
    char eagle_host[128];          // Optional separate Eagle relay host/IP (empty = same host as resolved NEX server)
    char id_token_file[256];       // Optional override ID token file (empty = local token.c JWT / account)
    char event_url[256];           // Optional Special Battle zip URL (Dat/sp_battle.dat via events.c)
    bool from_ini;                 // True if loaded from sm35_servers.ini
} Sm35ServerSpec;

typedef struct Sm35ServerProvider {
    Sm35ProtoKind proto;
    const char *name;
    bool (*start)(const Sm35ServerSpec *spec);     // Called on SM35 boot (e.g. starts embedded server thread)
    void (*stop)(void);                            // Called on teardown() / RT_ON_RESET
    bool (*resolve_host)(const char *host, uint32_t *ip_out);
    bool (*map_connect)(uint32_t *ip, uint16_t *port, bool *use_tls);
    size_t (*relay_extra_tx)(const uint8_t *tx, size_t n, uint8_t *out, size_t cap); // e.g. bot tile-death RPC 100
    int (*probe_waiting)(const Sm35ServerSpec *spec); // >=0 players waiting, -1 unsupported, -2 unreachable
} Sm35ServerProvider;
```

**Built-in Server Presets (registered at init):**
1. **`local_bots` — "Local Bots (Offline)"** (`SM35_PROTO_BROS35_LOCAL`):
   - Runs embedded plain-C `bros35-server` (imported from MIT-licensed `gminustwo/bros35/server/`, pinned to its tested commit SHA in `recomp/UPSTREAM.md`) in-process on `127.0.0.1` / virtual `10.53.53.1`–`10.53.53.2`.
   - **Ghost storage & packaging (design call):** Do **not** commit or bundle `sm35-ghosts/` in the repo or `.app` package (keeps `check_no_proprietary.py` and `check_package.py` clean). At runtime, the local server records player runs to `<data_root>/sm35-ghosts/` and caches shared runs (optionally fetched from a `bros35` server's `GET /runs`) in `<data_root>/sm35-ghosts-shared/`, falling back cleanly to `bros35`'s built-in bot behavior when empty. Reacts to player-sent enemies (`PopEnemy`) and registers KOs (`RPC_TILE_DEATH`).
   - Course Practice runs offline with every course unlocked. Zero internet required.
2. **`bros35_public` — "bros35 Public Server"** (`SM35_PROTO_BROS35_REMOTE`, default `34.66.199.179:42400`):
   - Live online 35-Player Battle against real players, with `Bot Matches` policy (`Auto` = server lobby + bot fill, automatic seamless fallback to `local_bots` if unreachable; `Always` = local bots; `Players only` = real players only) and configurable `Wait for players` (`5–60s`, default `30s`).
   - Default active SM35 server (or `local_bots` if offline—`Auto` gives the best of both worlds automatically!).
3. **`bros35_custom` — "Custom bros35 Server"** (`SM35_PROTO_BROS35_REMOTE`):
   - Editable `host[:port]` for self-hosted `bros35-server` instances (LAN or cloud).
4. **`community_nex` — "Custom Community Server (NEX/TLS)"** (`SM35_PROTO_NEX_TLS`):
   - Extensible preset for third-party community private servers (such as Mario 35 Revamped / SMB35 Continued Interest or any custom NEX+Eagle server):
     - **Auth / Account (`acc.c` + `token.c`, design call):** Sends `smm2recomp`'s local signed HS256 JWT + local NSA account ID (`token.c`) by default—matching IPS-patched Switch/Ryujinx private-server expectations without OAuth—with optional per-preset `id_token_file` override.
     - **Routing & TLS (`netcfg.c` + `bsd_host.c` + `ssl.c`, design call):** Resolves `spec->host` once at session start, redirects Nintendo's Switch domains (`*.nintendo.net`, `*.nintendo.com`, `*.nintendowifi.net`, `*.nintendo.co.jp`, `*.nintendoswitch.cn`) to that IP, rewrites `:443` connects to `spec->port`, and permits outbound connections to that resolved `spec->host` IP (for both NEX and any port-shifted Eagle relay returned in `StationURL`, or explicit `relay_port` / optional `eagle_host` IP). Applies `spec->tls_trust` (`roots` / `pin` / `ca` / `any`) and optional `spec->tls_pin_or_ca` across those NEX/Eagle TLS sockets while still blocking arbitrary internet destinations.
     - Supports optional Special Battle BCAT zip URL (`event_url` via `events.c`).

**Zero-recompile User/Community Extensibility (`sm35_servers.ini`):**
- On boot (and whenever SM35 settings reload), `sm35_backend_load_presets()` reads an optional `sm35_servers.ini` in the data root with `[server.<id>]` sections (`label`, `proto`, `host`, `port`, `relay_port`, `eagle_host`, `tls_trust`, `tls_pin`, `id_token_file`, `event_url`, `offline_practice`).
- Any valid section automatically appears in the **SM35 Server** selector in both the In-Game Options modal and F1 overlay—no rebuild needed to add a new community server or swap an IP!
- Documented in `recomp/docs/sm35-servers.md` with:
  1. Adding/modifying servers via `sm35_servers.ini` (with copy-paste examples for self-hosted `bros35-server` and custom NEX/TLS community servers).
  2. Implementing & registering a new C `Sm35ServerProvider` if a future community server introduces a custom protocol.

### 5.4 Unified In-Game UI, Setup Screen & Persistence

**Options Registry (`recomp/runtime/ui/options_registry.h` & `options_registry_core.c`):**
- Add `OPT_TAB_SM35` (**"Mario 35"**) to the unified `OptionsRegistry` tab list (`Game | Screen & Sound | Controls | Online | Mods | Mario 35 | Advanced`). Because both `ingame_options.mm` (SMM2-styled in-game modal) and `menu.mm` (F1 overlay) render directly from `OptionsRegistry`, both UIs automatically stay 100% in sync!
- **Rows on the `Mario 35` tab:**
  - **Game Switching section:**
    - When in SMM2 and SM35 is installed: **"Play Super Mario Bros. 35"** button (triggers `rt_request_game_switch(GAME_KIND_SM35)` — lands cleanly on SM35's main menu with chosen server & bot preset ready, giving full access to 35-Player Battle, Course Practice, Stats, and Options).
    - When in SMM2 and SM35 is NOT yet installed: descriptive status + **"Set up Super Mario Bros. 35..."** button (reboots to Start Screen scrolled to the SM35 setup card).
    - When in SM35: **"Return to Super Mario Maker 2"** button (triggers `rt_request_game_switch(GAME_KIND_SMM2)`).
  - **Server & Modes section:**
    - **Server** (enum cycling all registered built-in + `sm35_servers.ini` presets; marks Restart Needed if changed while inside SM35).
    - **Server Address** (OSK/text input, shown when selected preset has `supports_custom_host`).
    - **Bot Matches** (`Auto` / `Always` / `Players only`, shown when selected preset has `supports_bots`).
    - **Wait for Players** (`5s` / `10s` / `15s` / `20s` / `30s` / `45s` / `60s`, shown when `supports_bots`).
    - **Course Practice Offline** (toggle: skip server check & unlock all 32 courses offline).
    - **Player Name** (OSK/text input, up to 10 chars, shown in SM35 matches).
- **Accessing In-Game UI while inside SM35:**
  - `F1` / `Esc` / `Minus+Plus` opens the F1 overlay (standard across all games).
  - Add a clean controller/touch shortcut (`L+R+Minus` or `Minus+Plus` option, or from F1 overlay) to open the unified **Recomp Options** modal in SM35 as well, so controller-only players can switch back to SMM2 or tweak SM35 servers effortlessly.
- **Settings persistence (`recomp/runtime/settings.h` & `settings.c`):**
  - Store SM35 settings cleanly in `smm2.ini` with `sm35_` prefixed keys (`sm35_server`, `sm35_custom_host`, `sm35_bot_matches`, `sm35_match_wait`, `sm35_practice_offline`, `sm35_player_name`)—backwards-compatible with existing `smm2.ini` files and round-trip tested in `test_settings_ini`.
- **Setup Screen (`recomp/runtime/ui/launcher.mm`):**
  - **Host-game requirement (design call):** Super Mario Maker 2 (Card 1) remains the required primary game (`launcher_needed()` and default boot target stay unchanged), and **4. Optional: Super Mario Bros. 35 (Switch)** is added as an optional add-on card below Card **3. Optional: Super Mario Maker (Wii U)**. `--game sm35` / `RECOMP_GAME=sm35` still boot directly into SM35 when `extracted-sm35/` + `sm35game.*` exist.
  - Card 4 behavior:
    - Accepts base + v1.0.2 update NSP/XCI files or extracted `exefs`/`romfs` folders.
    - Uses `recomp/games/sm35/setup.py` + `versions.py` (ported from `sm35recomp`) to validate build IDs/hashes and extract into `extracted-sm35/`.
    - Automatically verifies that SMM2's `fonts/` and `sysdata/` (`0100000000000823` etc.) are present—zero duplication of fonts or keys.
    - Compiles `sm35game.dylib` into `extracted-sm35/` using `gamebuild_run_for(GAME_KIND_SM35, ...)`.
    - Adds a **Play Super Mario Bros. 35** secondary launch button on the Start Screen when SM35 is set up (alongside **Play** for SMM2).

---

## 6. Verification Strategy

1. **Unit Tests (headless C, added to `recomp/Makefile` test target):**
   - `test_game_registry`: `GameDescriptor` lookup, active game switching, isolated paths (`save/` vs `save-sm35/`, `extracted/` vs `extracted-sm35/`), hook dispatch fallback.
   - `test_sm35_backend`: built-in preset registration, `sm35_servers.ini` parsing (valid presets, malformed lines, duplicate IDs, custom TLS/event fields), `Auto`/`Always`/`Players only` routing policy, embedded `bros35-server` `--selftest` crypto vectors.
   - `test_options_registry`: `OPT_TAB_SM35` visibility, dynamic server list cycling, conditional visibility of `Server Address` / `Bot Matches`, SMM2 vs SM35 switch action state.
   - `test_settings_ini`: round-trip serialization of all `sm35_*` keys alongside existing SMM2 keys.
   - All existing 7 test suites must stay green.
2. **Build, Packaging & Proprietary Guards:**
   - `make -C recomp GAME=smm2 all` and `make -C recomp GAME=smm2 app-macos` (building unified `Super Mario Maker 2.app` with both game modules & `SMM2_GAMELIB_ID` + `SM35_GAMELIB_ID`).
   - Build `sm35game.dylib` locally from the verified Google Drive SM35 v1.0.2 NSPs into `recomp/private/smm2/extracted-sm35/`.
   - `scripts/check_package.py`, `scripts/check_no_proprietary.py`, `codesign --verify --strict`.
3. **Live End-to-End Verification (`Super Mario Maker 2.app`, isolated temp settings):**
   - Boot SMM2 -> open In-Game Recomp Options -> `Mario 35` tab -> launch SM35 in-place -> verify SM35 main menu renders at 60 fps (bindless textures working, no crash, no black screen).
   - Start **Course Practice** offline -> verify all courses unlocked and 1-1 renders & plays with stick/d-pad + audio.
   - Start **35-Player Battle** with `Local Bots (Offline)` -> verify lobby fills with 34 bots, match starts, other players' mini-screens render, and battle plays cleanly.
   - Test `bros35 Public Server` (`Auto`) status probe & matchmaking handshake (or local standalone `bros35-server` test).
   - Open Recomp Options inside SM35 -> **Return to Super Mario Maker 2** -> verify clean in-place reboot back into SMM2 with SMM2 saves/widescreen/settings intact!

---

## 7. Left to the Builder

- Exact symbol-level refactoring of `games/smm2/` hooks into `g_smm2_hooks` (keeping diffs minimal and clean).
- Exact file layout inside `recomp/games/sm35/server/` when importing MIT-licensed `bros35-server` C files and resolving any symbol collisions with `smm2recomp` runtime helpers (e.g., prefixing internal server symbols `sm35srv_*` where needed).
- Exact implementation of `sm35_servers.ini` parser error handling and UI scroll/layout polish on `OPT_TAB_SM35`.
- Keeping Linux/Windows Vulkan bindless and cross-compile build rules compiling cleanly alongside macOS Metal.
