# Super Mario Bros. 35 Servers

Super Mario Bros. 35 connects through a pluggable server layer (`recomp/games/sm35/sm35_backend.h`) so it stays playable offline and can target any compatible server without modifying core socket or TLS code.

## Built-In Presets

| ID | Label | Protocol | Default Target | Offline Practice | Notes |
|---|---|---|---|---|---|
| `local_bots` | Local Bots (Offline) | Embedded `bros35-server` (plain WS NEX + Eagle) | `127.0.0.1` (ephemeral ports) | ON | Runs in-process with 34 bots and ghost run replay. Zero internet required. |
| `bros35_public` | bros35 Public Server | Remote `bros35-server` (plain WS NEX + Eagle) | `34.66.199.179:42400` | ON | Default preset. `Auto` falls back to `local_bots` if unreachable. |
| `bros35_custom` | Custom bros35 Server | Remote `bros35-server` (plain WS NEX + Eagle) | *(user-supplied `host[:port]`)* | ON | For self-hosted LAN or cloud `bros35-server` instances. |
| `community_nex` | Custom Community Server (NEX/TLS) | NEX + Eagle over TLS | *(user-supplied `host[:port]`)* | OFF | For community private servers over TLS with roots, CA, SPKI pin, or `any`. |

### Bot Matches Policies (`bros35` presets)

- **Auto** *(default)*: Probes the remote server's `GET /status` endpoint on matchmaking (1.5 s connect timeout, 1.5 s receive timeout). Joins the live server when reachable; falls back seamlessly to the embedded `local_bots` server if unreachable.
- **Always**: Always plays against 34 bots locally without probing the remote server.
- **Players only**: Always connects to the remote server even when empty or unreachable (no local fallback).

### Ghost Storage

The embedded server never reads or writes inside the app bundle or repository. It stores data under the active data root:

- `<data_root>/sm35-ghosts/` — player runs recorded locally (`*.ghost`, `habits.txt`, `ranking.txt`)
- `<data_root>/sm35-ghosts-shared/` — optional shared bot runs/habits cached from a remote `bros35` server

## Custom Presets via `sm35_servers.ini`

Place an optional `sm35_servers.ini` file in the data root (`rt_data_root()`). Every valid `[server.<id>]` section is loaded at SM35 boot and appears in the server selector without rebuilding. Duplicate IDs (including built-in IDs) and malformed sections are safely skipped.

### Supported Keys

| Key | Required | Description |
|---|---|---|
| `proto` | Yes | `bros35_local`, `bros35` (remote plain WS), or `nex_tls` (NEX + Eagle over TLS) |
| `host` | For remote/`nex_tls` | Hostname or IPv4 address (may include `:port`) |
| `port` | No | Game server TCP port (defaults: `42400` for `bros35`, `443` for `nex_tls`) |
| `relay_port` | No | Eagle relay TCP port (`0` = `port + 1` for `bros35`, or server-advertised for `nex_tls`) |
| `eagle_host` | No | Optional separate Eagle relay hostname or IPv4 address |
| `label` | No | Display label in UI (defaults to `<id>`) |
| `desc` | No | Help description shown in UI |
| `tls_trust` | No | `none` / `plain` *(rejected for `proto=nex_tls`)*, `roots` *(default for `nex_tls`)*, `pin`, `local-ca`, or `any` |
| `tls_pin` | For `tls_trust=pin` | 64-character hex SHA-256 digest of the server leaf certificate's SPKI (DER) |
| `tls_ca` | For `tls_trust=local-ca` | Path to PEM CA certificate bundle |
| `id_token_file` | No | Optional ID token file overriding the local HS256 JWT (`nex_tls` only) |
| `event_url` | No | Optional Special Battle ZIP URL (`Dat/sp_battle.dat`, unpacked into `events-sm35/romfs/`) |
| `offline_practice` | No | `1`/`true` or `0`/`false` default for offline Course Practice |

### Examples

```ini
# Self-hosted LAN bros35-server
[server.lan35]
label=Living Room bros35
proto=bros35
host=192.168.1.50:42400
offline_practice=1

# Community NEX + Eagle server with custom TLS CA or SPKI pin
[server.my_nex]
label=Community NEX Server
proto=nex_tls
host=nex.example.org
port=20000
relay_port=20001
eagle_host=eagle.example.org
tls_trust=roots
event_url=https://nex.example.org/events/sp_battle.zip
offline_practice=0

# Local NEX development server accepting a self-signed certificate
[server.local_nex_dev]
label=Local NEX Dev
proto=nex_tls
host=127.0.0.1
port=20000
relay_port=20001
tls_trust=any
```

### Environment Overrides

Until unified UI settings are loaded, these environment variables override defaults at `sm35_backend_init()`:

- `RECOMP_SM35_SERVER=<preset_id>`
- `RECOMP_SM35_BOT_MATCHES=auto|always|players`
- `RECOMP_SM35_MATCH_WAIT=<seconds>`
- `RECOMP_SM35_CUSTOM_HOST=<host[:port]>`
- `RECOMP_SM35_EVENT_URL=<url>`

## Implementing a Custom C `Sm35ServerProvider`

To support a new protocol, populate a `Sm35ServerProvider` (`recomp/games/sm35/sm35_backend.h`) and register it via `sm35_backend_register_provider()`:

```c
static bool my_start(const Sm35ServerSpec *spec) { /* start threads / resolve hosts */ return true; }
static void my_stop(void) { /* stop threads, close sockets, clear state */ }
static bool my_resolve(const char *host, uint32_t *ip_out) { /* host-order IPv4; allowlist Nintendo domains only */ return false; }
static bool my_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls) { /* remap destination; set *use_tls */ return false; }
static size_t my_relay_extra_tx(const uint8_t *tx, size_t n, uint8_t *out, size_t cap) { return 0; }
static int my_probe(const Sm35ServerSpec *spec) { return -1; }

static const Sm35ServerProvider kMyProvider = {
    .proto = SM35_PROTO_NEX_TLS,
    .name = "my-provider",
    .start = my_start,
    .stop = my_stop,
    .resolve_host = my_resolve,
    .map_connect = my_map_connect,
    .relay_extra_tx = my_relay_extra_tx,
    .probe_waiting = my_probe,
};
```

### Lifecycle & Routing Rules

- All `uint32_t` IPv4 addresses in `resolve_host` and `map_connect` are **host byte order** (e.g. `0x7F000001u` for `127.0.0.1`).
- `resolve_host` must only redirect Nintendo domains (`sm35_backend_is_game_domain(host)`).
- `map_connect` must deny arbitrary internet IP addresses and set `*use_tls = false` only for plain WebSocket protocols (`ssl.c` then passes frames through directly and calls `relay_extra_tx` on relay sockets).
- `stop` is invoked on `sm35_backend_shutdown()` and `RT_ON_RESET` during `SM35 <-> SMM2` in-place hot-swaps. Join all spawned threads and close listening sockets so restarting on the same port never hits `EADDRINUSE`.
