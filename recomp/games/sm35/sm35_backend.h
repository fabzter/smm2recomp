// Pluggable server layer for Super Mario Bros. 35 (Design Spec Section 5.3).
// Provides a provider vtable (bros35 local, bros35 remote, community NEX/TLS), built-in presets,
// zero-recompile sm35_servers.ini preset loading, and runtime net bridge hooks consulted only when rt_is_sm35().
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SM35_PROTO_BROS35_LOCAL = 0,   // Embedded in-process bros35-server (plain WS NEX + Eagle)
    SM35_PROTO_BROS35_REMOTE = 1,  // Remote bros35-server (plain WS NEX + Eagle, optional Auto fallback)
    SM35_PROTO_NEX_TLS = 2,        // Community NEX + Eagle server over TLS (custom CA / SPKI pin / system roots)
} Sm35ProtoKind;

enum {
    SM35_BOTS_AUTO = 0,
    SM35_BOTS_ALWAYS = 1,
    SM35_BOTS_PLAYERS = 2,
};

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

void sm35_backend_init(void);
void sm35_backend_register_provider(const Sm35ServerProvider *prov);
int sm35_backend_load_presets(const char *ini_path);
int sm35_backend_count(void);
const Sm35ServerSpec *sm35_backend_get(int index);
const Sm35ServerSpec *sm35_backend_find(const char *id);
const Sm35ServerSpec *sm35_backend_active(void);
bool sm35_backend_select(const char *id);
bool sm35_backend_boot(void);
void sm35_backend_shutdown(void);

// Policy / configuration overrides (defaults + RECOMP_SM35_* env until Task 4 binds g_settings.sm35_*).
void sm35_backend_set_bot_policy(int policy);
int sm35_backend_bot_policy(void);
void sm35_backend_set_match_wait(int wait_s);
int sm35_backend_match_wait(void);
void sm35_backend_set_custom_host(const char *host);
bool sm35_backend_get_custom_host(char *out, size_t cap);
void sm35_backend_set_local_ports(uint16_t port, uint16_t relay_port);
bool sm35_backend_set_preset_target(const char *id, const char *host, uint16_t port, uint16_t relay_port);
bool sm35_local_match_active(void);
bool sm35_backend_is_game_domain(const char *host);
const char *sm35_player_id(void);
uint64_t sm35_player_pid(void);

// Runtime net bridge hooks (only consulted when rt_is_sm35()).
bool sm35_net_online(void);
bool sm35_net_resolve(const char *host, uint32_t *ip_out);
bool sm35_net_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls);
bool sm35_net_dest_allowed(uint32_t ip);
bool sm35_net_is_relay_target(uint32_t orig_ip, uint16_t mapped_port);
int sm35_net_tls_trust(uint8_t pin_out[32], bool *has_pin_out, char *ca_out, size_t ca_cap);
size_t sm35_net_relay_extra_tx(const uint8_t *tx, size_t n, uint8_t *out, size_t cap);
bool sm35_net_id_token(char *out, size_t cap, uint64_t *pid_out);

#ifdef __cplusplus
}
#endif
