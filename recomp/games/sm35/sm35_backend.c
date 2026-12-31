// Pluggable SM35 server registry, built-in providers (embedded bros35-server, remote bros35-server,
// community NEX/TLS), sm35_servers.ini loader, and runtime net bridge hooks.
#include "sm35_backend.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sm35_sock_t;
#define SM35_BAD_SOCK INVALID_SOCKET
#define sm35_sock_close closesocket
#define sm35_mkdir(p) _mkdir(p)
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int sm35_sock_t;
#define SM35_BAD_SOCK (-1)
#define sm35_sock_close close
#define sm35_mkdir(p) mkdir(p, 0755)
#endif

#include "../../runtime/net/netcfg.h"
#include "server/server.h"

#ifndef SM35_BACKEND_TEST
#include "../../runtime/hle.h"
#include "../../runtime/net/token.h"
#include "../../runtime/paths.h"
extern void menu_notice(const char *text, double seconds);
#else
extern const char *rt_data_root(void);
extern void rt_log(const char *fmt, ...);
extern void menu_notice(const char *text, double seconds);
extern void net_remember_name(uint32_t ip, const char *name);
extern uint64_t net_nsa_id(void);
extern size_t net_id_token(char *out, size_t cap);
#define LOG(...) rt_log(__VA_ARGS__)
#endif

extern void rand_bytes(void *out, size_t n);  // server/util.c
extern void bots_relay_connecting(void);      // bots_client.c (or stub in unit test)
extern size_t bots_relay_sent_extra(const uint8_t *tx, size_t n, uint8_t *out, size_t cap);

// Host byte order virtual addresses advertised by bros35-server.
#define SM35_LOCAL_NEX_IP    0x0A353501u  // 10.53.53.1
#define SM35_LOCAL_RELAY_IP  0x0A353502u  // 10.53.53.2
#define SM35_LOOPBACK_IP     0x7F000001u  // 127.0.0.1
#define SM35_DEFAULT_BROS35_HOST "34.66.199.179"
#define SM35_DEFAULT_BROS35_PORT 42400
#define SM35_MAX_PRESETS     32
#define SM35_MAX_PROVIDERS   8

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_inited;
static bool g_booted;
static bool g_local_server_running;
static uint64_t g_session_gen;

static Sm35ServerSpec g_presets[SM35_MAX_PRESETS];
static int g_npresets;
static char g_selected_id[32] = "bros35_public";

static const Sm35ServerProvider *g_providers[SM35_MAX_PROVIDERS];
static int g_nproviders;

// Runtime policy & overrides (env-initialized until Task 4 binds g_settings.sm35_*).
static int g_bot_policy = SM35_BOTS_AUTO;
static int g_match_wait_s = 30;
static char g_custom_host[128];
static uint16_t g_local_port_cfg;
static uint16_t g_local_relay_port_cfg;

// Remote session state.
static int g_decision = -1;  // -1 undecided, 0 remote, 1 fallback to local_bots
static char g_fallback_why[160];
static uint32_t g_remote_ip;
static uint16_t g_remote_port;
static uint16_t g_remote_relay_port;

// Community NEX/TLS session state.
static uint32_t g_nex_ip;
static uint16_t g_nex_port;
static uint16_t g_nex_relay_port;
static uint32_t g_eagle_ip;

// Decoded SPKI pin cache for sm35_net_tls_trust().
static uint8_t g_pin_bytes[32];
static bool g_pin_valid;

// Persistent player secret id for bros35 servers (<data_root>/bros35-player.id).
static pthread_mutex_t g_id_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_player_id[33];
static bool g_player_id_loaded;

static void net_startup_once(void) {
#ifdef _WIN32
    static bool started;
    if (!started) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) == 0) started = true;
    }
#endif
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

static bool parse_ipv4_host(const char *s, uint32_t *out) {
    unsigned a, b, c, d;
    char tail;
    if (!s || sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    *out = (a << 24) | (b << 16) | (c << 8) | d;
    return true;
}

static void split_host_port(const char *in, char *host, size_t hcap, uint16_t *port_out, uint16_t default_port) {
    snprintf(host, hcap, "%s", in ? in : "");
    uint16_t p = default_port;
    char *colon = strrchr(host, ':');
    if (colon && colon != host) {
        char *end = NULL;
        long v = strtol(colon + 1, &end, 10);
        if (end && *end == 0 && v > 0 && v < 65536) {
            *colon = 0;
            p = (uint16_t)v;
        }
    }
    if (port_out) *port_out = p;
}

static uint32_t resolve_ipv4_host_order(const char *host) {
    if (!host || !*host) return 0;
    uint32_t lit = 0;
    if (parse_ipv4_host(host, &lit)) return lit;
    if (strcmp(host, "localhost") == 0) return SM35_LOOPBACK_IP;
    net_startup_once();
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return 0;
    uint32_t ip = 0;
    if (res->ai_family == AF_INET && res->ai_addr) {
        struct sockaddr_in *sa = (struct sockaddr_in *)(void *)res->ai_addr;
        ip = ntohl(sa->sin_addr.s_addr);
    }
    freeaddrinfo(res);
    return ip;
}

static bool ends_with_ci(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    if (a < b) return false;
    for (size_t i = 0; i < b; i++) {
        if (tolower((unsigned char)s[a - b + i]) != tolower((unsigned char)suffix[i])) return false;
    }
    return true;
}

bool sm35_backend_is_game_domain(const char *host) {
    if (!host || !*host) return false;
    char norm[256];
    size_t n = 0;
    for (const char *p = host; *p && n + 1 < sizeof norm; p++) {
        if (*p == '%') {
            if (n + 3 < sizeof norm) norm[n++] = 'l', norm[n++] = 'p', norm[n++] = '1';
        } else {
            norm[n++] = (char)tolower((unsigned char)*p);
        }
    }
    norm[n] = 0;
    while (n && norm[n - 1] == '.') norm[--n] = 0;
    static const char *const kDomains[] = {
        ".nintendo.net",
        ".nintendo.com",
        ".nintendowifi.net",
        ".nintendo.co.jp",
        ".nintendoswitch.cn",
    };
    for (size_t i = 0; i < sizeof kDomains / sizeof *kDomains; i++) {
        const char *dom = kDomains[i];
        if (ends_with_ci(norm, dom) || strcmp(norm, dom + 1) == 0) return true;
    }
    return false;
}

static void mkdir_p(const char *path) {
    if (!path || !*path) return;
    char buf[700];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char c = *p;
            *p = 0;
            sm35_mkdir(buf);
            *p = c;
        }
    }
    sm35_mkdir(buf);
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex32(const char *hex, uint8_t out[32]) {
    if (!hex || strlen(hex) != 64) return false;
    for (int i = 0; i < 32; i++) {
        int hi = hex_nibble(hex[2 * i]);
        int lo = hex_nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static void effective_host_port_locked(const Sm35ServerSpec *spec, char *host, size_t hcap, uint16_t *port, uint16_t *relay_port) {
    const char *src = spec->host;
    if (spec->supports_custom_host && g_custom_host[0]) src = g_custom_host;
    uint16_t dflt_port = spec->port ? spec->port : (spec->proto == SM35_PROTO_NEX_TLS ? 443 : SM35_DEFAULT_BROS35_PORT);
    split_host_port(src, host, hcap, port, dflt_port);
    if (spec->relay_port) *relay_port = spec->relay_port;
    else if (spec->proto == SM35_PROTO_BROS35_REMOTE && *port) *relay_port = (uint16_t)(*port + 1);
    else *relay_port = 0;
}

static const Sm35ServerProvider *find_provider_locked(Sm35ProtoKind proto) {
    for (int i = 0; i < g_nproviders; i++) {
        if (g_providers[i] && g_providers[i]->proto == proto) return g_providers[i];
    }
    return NULL;
}

static const Sm35ServerSpec *find_preset_locked(const char *id) {
    if (!id || !*id) return NULL;
    for (int i = 0; i < g_npresets; i++) {
        if (strcmp(g_presets[i].id, id) == 0) return &g_presets[i];
    }
    return NULL;
}

static const Sm35ServerSpec *active_preset_locked(void) {
    const Sm35ServerSpec *s = find_preset_locked(g_selected_id);
    if (s) return s;
    s = find_preset_locked("bros35_public");
    if (s) return s;
    return g_npresets > 0 ? &g_presets[0] : NULL;
}

// ---------------------------------------------------------------- player ID (bros35 servers)
static void player_id_load_locked(void) {
    if (g_player_id_loaded) return;
    g_player_id_loaded = true;
    const char *root = rt_data_root();
    char path[700];
    if (root && *root) snprintf(path, sizeof path, "%s/bros35-player.id", root);
    else snprintf(path, sizeof path, "bros35-player.id");

    FILE *f = fopen(path, "r");
    if (f) {
        char line[64] = "";
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (pid_of_id(line) != 0) snprintf(g_player_id, sizeof g_player_id, "%s", line);
        }
        fclose(f);
    }
    if (!g_player_id[0]) {
        uint8_t r[16];
        rand_bytes(r, sizeof r);
        for (int i = 0; i < 16; i++) snprintf(g_player_id + 2 * i, 3, "%02x", r[i]);
        if (root && *root) mkdir_p(root);
        f = fopen(path, "w");
        if (f) {
            fprintf(f, "%s\n", g_player_id);
            fclose(f);
        }
    }
}

const char *sm35_player_id(void) {
    pthread_mutex_lock(&g_id_mu);
    player_id_load_locked();
    const char *id = g_player_id[0] ? g_player_id : NULL;
    pthread_mutex_unlock(&g_id_mu);
    return id;
}

uint64_t sm35_player_pid(void) {
    const char *id = sm35_player_id();
    return id ? pid_of_id(id) : 0;
}

// ---------------------------------------------------------------- embedded bros35-server provider
static void sm35_srv_log(const char *line) { LOG("%s", line); }

static void sm35_srv_lobby_notice(void) {
    char msg[220];
    snprintf(msg, sizeof msg, "A match against 34 bots on this computer (%s).",
             g_fallback_why[0] ? g_fallback_why : "Local Bots");
    menu_notice(msg, 6);
}

static bool start_embedded_server_locked(void) {
    if (g_local_server_running) return true;
    const char *root = rt_data_root();
    char ghost_dir[600] = "";
    char shared_dir[600] = "";
    if (root && *root) {
        snprintf(ghost_dir, sizeof ghost_dir, "%s/sm35-ghosts", root);
        snprintf(shared_dir, sizeof shared_dir, "%s/sm35-ghosts-shared", root);
        mkdir_p(ghost_dir);
        mkdir_p(shared_dir);
    }

    SrvConfig *c = &g_cfg;
    memset(c, 0, sizeof *c);
    c->port = g_local_port_cfg;
    c->relay_port = g_local_relay_port_cfg;
    snprintf(c->bind, sizeof c->bind, "127.0.0.1");
    c->lobby_wait_s = 0;
    c->max_players = 1;
    c->ghost_percent = -1;
    c->enemies = 100;
    c->own_course = 80;
    c->course0 = -1;
    c->login_pid = sm35_player_pid();
    if (!c->login_pid) c->login_pid = 0x00B0535001ull;
    c->log_line = sm35_srv_log;
    c->on_lobby = sm35_srv_lobby_notice;
    snprintf(c->ghost_dir, sizeof c->ghost_dir, "%s", ghost_dir);
    snprintf(c->shared_dir, sizeof c->shared_dir, "%s", shared_dir);
    const char *ev_fast = getenv("RECOMP_SM35_BOTS_FAST");
    const char *ev_idle = getenv("RECOMP_SM35_BOTS_IDLE");
    const char *ev_enemies = getenv("RECOMP_SM35_BOTS_ENEMIES");
    const char *ev_seed = getenv("RECOMP_SM35_BOTS_SEED");
    if (ev_fast && atoi(ev_fast) != 0) c->bots_fast = true;
    if (ev_idle && atoi(ev_idle) != 0) c->bots_idle = true;
    if (ev_enemies && *ev_enemies) c->enemies = atoi(ev_enemies);
    if (ev_seed && *ev_seed) c->seed = strtoull(ev_seed, NULL, 0);

    bool ok = srv_start();
    if (ok) g_local_server_running = true;
    return ok;
}

static void stop_embedded_server_locked(void) {
    if (!g_local_server_running) return;
    srv_stop();
    g_local_server_running = false;
}

static bool prov_local_start(const Sm35ServerSpec *spec) {
    (void)spec;
    pthread_mutex_lock(&g_mu);
    g_fallback_why[0] = 0;
    bool ok = start_embedded_server_locked();
    pthread_mutex_unlock(&g_mu);
    return ok;
}

static void prov_local_stop(void) {
    pthread_mutex_lock(&g_mu);
    stop_embedded_server_locked();
    pthread_mutex_unlock(&g_mu);
}

static bool prov_local_resolve(const char *host, uint32_t *ip_out) {
    if (!sm35_backend_is_game_domain(host)) return false;
    *ip_out = SM35_LOCAL_NEX_IP;
    return true;
}

static bool prov_local_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls) {
    if (!ip || !port || !use_tls) return false;
    pthread_mutex_lock(&g_mu);
    if (!g_local_server_running && !start_embedded_server_locked()) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    uint16_t sp = (uint16_t)g_cfg.port;
    uint16_t rp = (uint16_t)g_cfg.relay_port;
    pthread_mutex_unlock(&g_mu);

    if (*ip == SM35_LOCAL_NEX_IP) {
        *ip = SM35_LOOPBACK_IP;
        *port = sp;
        *use_tls = false;
        return true;
    }
    if (*ip == SM35_LOCAL_RELAY_IP) {
        *ip = SM35_LOOPBACK_IP;
        *port = rp;
        *use_tls = false;
        bots_relay_connecting();
        return true;
    }
    if (*ip == SM35_LOOPBACK_IP && (*port == sp || *port == rp)) {
        *use_tls = false;
        if (*port == rp) bots_relay_connecting();
        return true;
    }
    return false;
}

static size_t prov_bros35_relay_extra_tx(const uint8_t *tx, size_t n, uint8_t *out, size_t cap) {
    return bots_relay_sent_extra(tx, n, out, cap);
}

static int prov_local_probe(const Sm35ServerSpec *spec) {
    (void)spec;
    return -1;
}

static const Sm35ServerProvider kLocalProvider = {
    .proto = SM35_PROTO_BROS35_LOCAL,
    .name = "bros35-local",
    .start = prov_local_start,
    .stop = prov_local_stop,
    .resolve_host = prov_local_resolve,
    .map_connect = prov_local_map_connect,
    .relay_extra_tx = prov_bros35_relay_extra_tx,
    .probe_waiting = prov_local_probe,
};

// ---------------------------------------------------------------- remote bros35-server provider
static int tcp_probe_status(const char *host, uint16_t port) {
    uint32_t ip = resolve_ipv4_host_order(host);
    if (!ip || !port) return -2;
    net_startup_once();
    sm35_sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == SM35_BAD_SOCK) return -2;
#ifdef _WIN32
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
#else
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
#endif
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(ip);
    connect(s, (struct sockaddr *)&a, sizeof a);
    fd_set w;
    FD_ZERO(&w);
    FD_SET(s, &w);
    struct timeval tv = {1, 500000};
    int err = 1;
    socklen_t el = sizeof err;
    if (select((int)s + 1, NULL, &w, NULL, &tv) != 1 || getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &el) != 0 || err != 0) {
        sm35_sock_close(s);
        return -2;
    }
#ifdef _WIN32
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    DWORD to = 1500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
#else
    fcntl(s, F_SETFL, fl);
    struct timeval rt = {1, 500000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof rt);
#endif
    static const char req[] = "GET /status HTTP/1.1\r\nHost: bros35-server\r\nConnection: close\r\n\r\n";
    send(s, req, (int)(sizeof req - 1), 0);
    char buf[1024];
    size_t got = 0;
    while (got < sizeof buf - 1) {
        int k = (int)recv(s, buf + got, (int)(sizeof buf - 1 - got), 0);
        if (k <= 0) break;
        got += (size_t)k;
    }
    sm35_sock_close(s);
    buf[got] = 0;
    char *body = strstr(buf, "\r\n\r\n");
    if (!body || strncmp(buf, "HTTP/1.", 7) != 0) return -1;
    if (atoi(buf + 9) != 200) return -1;
    const char *at = strstr(body + 4, "\"waiting\":");
    return at ? atoi(at + 10) : -1;
}

static int prov_remote_probe(const Sm35ServerSpec *spec) {
    char host[128];
    uint16_t port = 0, rport = 0;
    pthread_mutex_lock(&g_mu);
    effective_host_port_locked(spec, host, sizeof host, &port, &rport);
    pthread_mutex_unlock(&g_mu);
    return tcp_probe_status(host, port);
}

static void clear_target_cache_locked(void) {
    g_session_gen++;
    g_decision = -1;
    g_fallback_why[0] = 0;
    g_remote_ip = g_nex_ip = g_eagle_ip = 0;
    g_remote_port = g_remote_relay_port = g_nex_port = g_nex_relay_port = 0;
    g_pin_valid = false;
}

static bool decide_remote_session_locked(const Sm35ServerSpec *spec) {
    if (g_decision >= 0) return true;
    char host[128];
    uint16_t port = 0, rport = 0;
    effective_host_port_locked(spec, host, sizeof host, &port, &rport);
    if (!host[0]) {
        g_decision = 1;
        snprintf(g_fallback_why, sizeof g_fallback_why, "no server address set");
        return true;
    }
    if (g_bot_policy == SM35_BOTS_ALWAYS) {
        g_decision = 1;
        snprintf(g_fallback_why, sizeof g_fallback_why, "Bot matches: Always");
        return true;
    }
    if (g_bot_policy == SM35_BOTS_PLAYERS) {
        g_decision = 0;
        g_fallback_why[0] = 0;
        return true;
    }
    // SM35_BOTS_AUTO: probe server outside g_mu so network I/O never stalls other readers.
    uint64_t gen = g_session_gen;
    pthread_mutex_unlock(&g_mu);
    int waiting = tcp_probe_status(host, port);
    pthread_mutex_lock(&g_mu);
    if (g_session_gen != gen) return false;
    if (g_decision >= 0) return true;
    if (waiting == -2) {
        g_decision = 1;
        snprintf(g_fallback_why, sizeof g_fallback_why, "Bot matches: Auto, server unreachable");
    } else {
        g_decision = 0;
        g_fallback_why[0] = 0;
        if (waiting >= 0)
            LOG("[sm35/net] bros35 server %s:%u reachable (%d waiting)\n", host, port, waiting);
    }
    return true;
}

static bool prov_remote_start(const Sm35ServerSpec *spec) {
    pthread_mutex_lock(&g_mu);
    g_decision = -1;
    g_fallback_why[0] = 0;
    char host[128];
    effective_host_port_locked(spec, host, sizeof host, &g_remote_port, &g_remote_relay_port);
    g_remote_ip = resolve_ipv4_host_order(host);
    if (g_bot_policy == SM35_BOTS_ALWAYS) {
        g_decision = 1;
        snprintf(g_fallback_why, sizeof g_fallback_why, "Bot matches: Always");
        bool ok = start_embedded_server_locked();
        pthread_mutex_unlock(&g_mu);
        return ok;
    }
    pthread_mutex_unlock(&g_mu);
    return true;
}

static void prov_remote_stop(void) {
    pthread_mutex_lock(&g_mu);
    g_session_gen++;
    stop_embedded_server_locked();
    g_decision = -1;
    g_fallback_why[0] = 0;
    g_remote_ip = 0;
    g_remote_port = 0;
    g_remote_relay_port = 0;
    pthread_mutex_unlock(&g_mu);
}

static bool prov_remote_resolve(const char *host, uint32_t *ip_out) {
    if (!sm35_backend_is_game_domain(host)) return false;
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    if (!spec) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    if (strncmp(host, "g21f12900-", 10) == 0 || g_decision < 0) {
        if (!decide_remote_session_locked(spec)) {
            pthread_mutex_unlock(&g_mu);
            return false;
        }
    }
    if (g_decision == 1) {
        start_embedded_server_locked();
        pthread_mutex_unlock(&g_mu);
        *ip_out = SM35_LOCAL_NEX_IP;
        return true;
    }
    spec = active_preset_locked();
    if (!spec) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    char thost[128];
    effective_host_port_locked(spec, thost, sizeof thost, &g_remote_port, &g_remote_relay_port);
    if (!g_remote_ip) g_remote_ip = resolve_ipv4_host_order(thost);
    uint32_t ip = g_remote_ip;
    pthread_mutex_unlock(&g_mu);
    if (!ip) return false;
    *ip_out = ip;
    return true;
}

static bool prov_remote_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls) {
    if (!ip || !port || !use_tls) return false;
    pthread_mutex_lock(&g_mu);
    int dec = g_decision;
    uint32_t rip = g_remote_ip;
    uint16_t rp = g_remote_port;
    uint16_t rrp = g_remote_relay_port;
    pthread_mutex_unlock(&g_mu);

    if (dec == 1) return prov_local_map_connect(ip, port, use_tls);
    if (!rip) return false;
    if (*ip == SM35_LOCAL_NEX_IP) {
        *ip = rip;
        *port = rp;
        *use_tls = false;
        return true;
    }
    if (*ip == SM35_LOCAL_RELAY_IP) {
        *ip = rip;
        *port = rrp ? rrp : (uint16_t)(rp + 1);
        *use_tls = false;
        bots_relay_connecting();
        return true;
    }
    if (*ip == rip) {
        if (*port == 443) *port = rp;
        *use_tls = false;
        if (rrp && *port == rrp) bots_relay_connecting();
        return true;
    }
    return false;
}

static const Sm35ServerProvider kRemoteProvider = {
    .proto = SM35_PROTO_BROS35_REMOTE,
    .name = "bros35-remote",
    .start = prov_remote_start,
    .stop = prov_remote_stop,
    .resolve_host = prov_remote_resolve,
    .map_connect = prov_remote_map_connect,
    .relay_extra_tx = prov_bros35_relay_extra_tx,
    .probe_waiting = prov_remote_probe,
};

// ---------------------------------------------------------------- community NEX/TLS provider
static bool prov_nex_start(const Sm35ServerSpec *spec) {
    pthread_mutex_lock(&g_mu);
    char host[128];
    effective_host_port_locked(spec, host, sizeof host, &g_nex_port, &g_nex_relay_port);
    g_nex_ip = resolve_ipv4_host_order(host);
    g_eagle_ip = spec->eagle_host[0] ? resolve_ipv4_host_order(spec->eagle_host) : 0;
    g_pin_valid = (spec->tls_trust == NET_TRUST_PIN) && parse_hex32(spec->tls_pin_or_ca, g_pin_bytes);
    if (spec->tls_trust == NET_TRUST_PIN && !g_pin_valid) {
        LOG("[sm35/net] %s: invalid 64-hex SPKI pin; TLS handshake will fail closed\n", spec->id);
    }
    pthread_mutex_unlock(&g_mu);
    return true;
}

static void prov_nex_stop(void) {
    pthread_mutex_lock(&g_mu);
    g_nex_ip = 0;
    g_eagle_ip = 0;
    g_nex_port = 0;
    g_nex_relay_port = 0;
    g_pin_valid = false;
    pthread_mutex_unlock(&g_mu);
}

static bool prov_nex_resolve(const char *host, uint32_t *ip_out) {
    if (!sm35_backend_is_game_domain(host)) return false;
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    if (!spec) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    if (!g_nex_ip) {
        char thost[128];
        effective_host_port_locked(spec, thost, sizeof thost, &g_nex_port, &g_nex_relay_port);
        g_nex_ip = resolve_ipv4_host_order(thost);
    }
    if (spec->eagle_host[0] && !g_eagle_ip) {
        g_eagle_ip = resolve_ipv4_host_order(spec->eagle_host);
    }
    uint32_t ip = g_nex_ip;
    pthread_mutex_unlock(&g_mu);
    if (!ip) return false;
    *ip_out = ip;
    return true;
}

static bool prov_nex_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls) {
    if (!ip || !port || !use_tls) return false;
    pthread_mutex_lock(&g_mu);
    uint32_t nip = g_nex_ip, eip = g_eagle_ip;
    uint16_t np = g_nex_port, rp = g_nex_relay_port;
    pthread_mutex_unlock(&g_mu);
    if (eip && *ip == eip && (!nip || nip != eip || (rp && *port == rp))) {
        if (*port == 443 && rp) *port = rp;
        *use_tls = true;
        return true;
    }
    if (nip && *ip == nip) {
        if (*port == 443 && np) *port = np;
        *use_tls = true;
        return true;
    }
    return false;
}

static const Sm35ServerProvider kNexTlsProvider = {
    .proto = SM35_PROTO_NEX_TLS,
    .name = "nex-tls",
    .start = prov_nex_start,
    .stop = prov_nex_stop,
    .resolve_host = prov_nex_resolve,
    .map_connect = prov_nex_map_connect,
    .relay_extra_tx = NULL,
    .probe_waiting = prov_local_probe,
};

// ---------------------------------------------------------------- init, registry & INI loader
static void register_builtin_presets_locked(void) {
    g_npresets = 0;

    Sm35ServerSpec *lb = &g_presets[g_npresets++];
    memset(lb, 0, sizeof *lb);
    snprintf(lb->id, sizeof lb->id, "local_bots");
    snprintf(lb->label, sizeof lb->label, "Local Bots (Offline)");
    snprintf(lb->desc, sizeof lb->desc,
             "In-process bros35-server on 127.0.0.1 with 34 bots and ghost run replay. Zero internet required.");
    lb->proto = SM35_PROTO_BROS35_LOCAL;
    snprintf(lb->host, sizeof lb->host, "127.0.0.1");
    lb->port = 0;
    lb->relay_port = 0;
    lb->supports_bots = false;
    lb->supports_custom_host = false;
    lb->offline_practice_default = true;
    lb->tls_trust = NET_TRUST_NONE;
    lb->from_ini = false;

    Sm35ServerSpec *pub = &g_presets[g_npresets++];
    memset(pub, 0, sizeof *pub);
    snprintf(pub->id, sizeof pub->id, "bros35_public");
    snprintf(pub->label, sizeof pub->label, "bros35 Public Server");
    snprintf(pub->desc, sizeof pub->desc,
             "Live 35-Player Battle on the public bros35 server (plain WebSocket). Auto falls back to Local Bots.");
    pub->proto = SM35_PROTO_BROS35_REMOTE;
    snprintf(pub->host, sizeof pub->host, "%s", SM35_DEFAULT_BROS35_HOST);
    pub->port = SM35_DEFAULT_BROS35_PORT;
    pub->relay_port = 0;
    pub->supports_bots = true;
    pub->supports_custom_host = false;
    pub->offline_practice_default = true;
    pub->tls_trust = NET_TRUST_NONE;
    pub->from_ini = false;

    Sm35ServerSpec *cust = &g_presets[g_npresets++];
    memset(cust, 0, sizeof *cust);
    snprintf(cust->id, sizeof cust->id, "bros35_custom");
    snprintf(cust->label, sizeof cust->label, "Custom bros35 Server");
    snprintf(cust->desc, sizeof cust->desc,
             "Self-hosted bros35-server on your LAN or cloud (host[:port], plain WebSocket).");
    cust->proto = SM35_PROTO_BROS35_REMOTE;
    cust->host[0] = 0;
    cust->port = SM35_DEFAULT_BROS35_PORT;
    cust->relay_port = 0;
    cust->supports_bots = true;
    cust->supports_custom_host = true;
    cust->offline_practice_default = true;
    cust->tls_trust = NET_TRUST_NONE;
    cust->from_ini = false;

    Sm35ServerSpec *nex = &g_presets[g_npresets++];
    memset(nex, 0, sizeof *nex);
    snprintf(nex->id, sizeof nex->id, "community_nex");
    snprintf(nex->label, sizeof nex->label, "Custom Community Server (NEX/TLS)");
    snprintf(nex->desc, sizeof nex->desc,
             "Third-party NEX + Eagle private server over TLS (configure host in Server Address or sm35_servers.ini).");
    nex->proto = SM35_PROTO_NEX_TLS;
    nex->host[0] = 0;
    nex->port = 443;
    nex->relay_port = 0;
    nex->supports_bots = false;
    nex->supports_custom_host = true;
    nex->offline_practice_default = false;
    nex->tls_trust = NET_TRUST_ROOTS;
    nex->from_ini = false;
}

static void register_provider_locked(const Sm35ServerProvider *prov) {
    if (!prov) return;
    for (int i = 0; i < g_nproviders; i++) {
        if (g_providers[i] && g_providers[i]->proto == prov->proto) {
            g_providers[i] = prov;
            return;
        }
    }
    if (g_nproviders < SM35_MAX_PROVIDERS) g_providers[g_nproviders++] = prov;
}

void sm35_backend_init(void) {
    pthread_mutex_lock(&g_mu);
    if (!g_inited) {
        g_inited = true;
        register_builtin_presets_locked();
        register_provider_locked(&kLocalProvider);
        register_provider_locked(&kRemoteProvider);
        register_provider_locked(&kNexTlsProvider);

        const char *env_srv = getenv("RECOMP_SM35_SERVER");
        if (env_srv && *env_srv) snprintf(g_selected_id, sizeof g_selected_id, "%s", env_srv);
        const char *env_bots = getenv("RECOMP_SM35_BOT_MATCHES");
        if (env_bots && *env_bots) {
            if (!strcmp(env_bots, "always") || !strcmp(env_bots, "1")) g_bot_policy = SM35_BOTS_ALWAYS;
            else if (!strcmp(env_bots, "players") || !strcmp(env_bots, "2")) g_bot_policy = SM35_BOTS_PLAYERS;
            else g_bot_policy = SM35_BOTS_AUTO;
        }
        const char *env_wait = getenv("RECOMP_SM35_MATCH_WAIT");
        if (env_wait && *env_wait) {
            int w = atoi(env_wait);
            if (w >= 5 && w <= 300) g_match_wait_s = w;
        }
        const char *env_host = getenv("RECOMP_SM35_CUSTOM_HOST");
        if (env_host && *env_host) snprintf(g_custom_host, sizeof g_custom_host, "%s", env_host);
    }
    pthread_mutex_unlock(&g_mu);
}

void sm35_backend_register_provider(const Sm35ServerProvider *prov) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    register_provider_locked(prov);
    pthread_mutex_unlock(&g_mu);
}

static bool valid_id(const char *id) {
    if (!id || !*id || strlen(id) >= 32) return false;
    for (const char *p = id; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return false;
    }
    return true;
}

static bool parse_proto(const char *v, Sm35ProtoKind *out) {
    if (!v || !*v) return false;
    if (!strcmp(v, "bros35_local") || !strcmp(v, "local")) { *out = SM35_PROTO_BROS35_LOCAL; return true; }
    if (!strcmp(v, "bros35") || !strcmp(v, "bros35_remote")) { *out = SM35_PROTO_BROS35_REMOTE; return true; }
    if (!strcmp(v, "nex_tls") || !strcmp(v, "nex")) { *out = SM35_PROTO_NEX_TLS; return true; }
    return false;
}

static int parse_trust(const char *v, int fallback) {
    if (!v || !*v) return fallback;
    if (!strcmp(v, "none") || !strcmp(v, "plain")) return NET_TRUST_NONE;
    if (!strcmp(v, "roots")) return NET_TRUST_ROOTS;
    if (!strcmp(v, "pin")) return NET_TRUST_PIN;
    if (!strcmp(v, "local-ca") || !strcmp(v, "local_ca") || !strcmp(v, "ca")) return NET_TRUST_LOCAL_CA;
    if (!strcmp(v, "any")) return NET_TRUST_ANY;
    return fallback;
}

static int flush_ini_section_locked(bool have_sec, bool proto_ok, bool has_offline, bool has_trust,
                                    bool has_port, Sm35ServerSpec *cur) {
    if (!have_sec || !proto_ok) return 0;
    if (!valid_id(cur->id)) return 0;
    if (find_preset_locked(cur->id) != NULL) {
        LOG("[sm35/servers] skipping duplicate preset [%s]\n", cur->id);
        return 0;
    }
    if (cur->proto != SM35_PROTO_BROS35_LOCAL && !cur->host[0]) {
        LOG("[sm35/servers] skipping preset [%s]: missing host\n", cur->id);
        return 0;
    }
    if (g_npresets >= SM35_MAX_PRESETS) return 0;
    if (!has_port && !cur->port) {
        cur->port = cur->proto == SM35_PROTO_NEX_TLS ? 443 :
                    cur->proto == SM35_PROTO_BROS35_REMOTE ? SM35_DEFAULT_BROS35_PORT : 0;
    }
    if (!has_trust) {
        cur->tls_trust = (cur->proto == SM35_PROTO_NEX_TLS) ? NET_TRUST_ROOTS : NET_TRUST_NONE;
    }
    if (cur->proto == SM35_PROTO_NEX_TLS && cur->tls_trust == NET_TRUST_NONE) {
        LOG("[sm35/servers] skipping preset [%s]: tls_trust=none is not allowed for proto=nex_tls\n", cur->id);
        return 0;
    }
    if (!has_offline) {
        cur->offline_practice_default = (cur->proto != SM35_PROTO_NEX_TLS);
    }
    cur->supports_bots = (cur->proto == SM35_PROTO_BROS35_REMOTE);
    cur->supports_custom_host = false;
    cur->from_ini = true;
    if (!cur->label[0]) snprintf(cur->label, sizeof cur->label, "%s", cur->id);
    if (!cur->desc[0]) snprintf(cur->desc, sizeof cur->desc, "Custom preset from sm35_servers.ini (%s).", cur->host);
    g_presets[g_npresets++] = *cur;
    return 1;
}

int sm35_backend_load_presets(const char *ini_path) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    // Drop previously loaded INI entries while keeping all built-in entries in order.
    int keep = 0;
    for (int i = 0; i < g_npresets; i++) {
        if (!g_presets[i].from_ini) g_presets[keep++] = g_presets[i];
    }
    g_npresets = keep;

    int loaded = 0;
    FILE *f = (ini_path && *ini_path) ? fopen(ini_path, "r") : NULL;
    if (f) {
        char line[1024];
        bool have_sec = false, proto_ok = false, has_offline = false, has_trust = false, has_port = false;
        Sm35ServerSpec cur;
        memset(&cur, 0, sizeof cur);

        while (fgets(line, sizeof line, f)) {
            char *s = trim_ws(line);
            if (!*s || *s == '#' || *s == ';') continue;
            if (*s == '[') {
                loaded += flush_ini_section_locked(have_sec, proto_ok, has_offline, has_trust, has_port, &cur);
                have_sec = proto_ok = has_offline = has_trust = has_port = false;
                memset(&cur, 0, sizeof cur);
                char *rb = strchr(s, ']');
                if (!rb) continue;
                *rb = 0;
                char *sec = trim_ws(s + 1);
                if (strncmp(sec, "server.", 7) == 0 && valid_id(sec + 7)) {
                    snprintf(cur.id, sizeof cur.id, "%s", sec + 7);
                    have_sec = true;
                }
                continue;
            }
            if (!have_sec) continue;
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *k = trim_ws(s);
            char *v = trim_ws(eq + 1);
            if (!*k) continue;

            if (!strcmp(k, "label")) snprintf(cur.label, sizeof cur.label, "%s", v);
            else if (!strcmp(k, "desc")) snprintf(cur.desc, sizeof cur.desc, "%s", v);
            else if (!strcmp(k, "proto")) proto_ok = parse_proto(v, &cur.proto);
            else if (!strcmp(k, "host")) {
                char host_part[128];
                uint16_t parsed_port = 0;
                split_host_port(v, host_part, sizeof host_part, &parsed_port, 0);
                snprintf(cur.host, sizeof cur.host, "%s", host_part);
                if (parsed_port && !has_port) cur.port = parsed_port, has_port = true;
            } else if (!strcmp(k, "port")) {
                long p = strtol(v, NULL, 10);
                if (p > 0 && p < 65536) cur.port = (uint16_t)p, has_port = true;
            } else if (!strcmp(k, "relay_port")) {
                long p = strtol(v, NULL, 10);
                if (p >= 0 && p < 65536) cur.relay_port = (uint16_t)p;
            } else if (!strcmp(k, "eagle_host")) snprintf(cur.eagle_host, sizeof cur.eagle_host, "%s", v);
            else if (!strcmp(k, "tls_trust")) {
                cur.tls_trust = parse_trust(v, NET_TRUST_ROOTS);
                has_trust = true;
            } else if (!strcmp(k, "tls_pin") || !strcmp(k, "tls_ca") || !strcmp(k, "tls_pin_or_ca")) {
                snprintf(cur.tls_pin_or_ca, sizeof cur.tls_pin_or_ca, "%s", v);
            } else if (!strcmp(k, "id_token_file")) snprintf(cur.id_token_file, sizeof cur.id_token_file, "%s", v);
            else if (!strcmp(k, "event_url")) snprintf(cur.event_url, sizeof cur.event_url, "%s", v);
            else if (!strcmp(k, "offline_practice")) {
                cur.offline_practice_default = (!strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes"));
                has_offline = true;
            }
        }
        loaded += flush_ini_section_locked(have_sec, proto_ok, has_offline, has_trust, has_port, &cur);
        fclose(f);
    }

    if (!find_preset_locked(g_selected_id)) snprintf(g_selected_id, sizeof g_selected_id, "bros35_public");
    pthread_mutex_unlock(&g_mu);
    return loaded;
}

int sm35_backend_count(void) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    int n = g_npresets;
    pthread_mutex_unlock(&g_mu);
    return n;
}

const Sm35ServerSpec *sm35_backend_get(int index) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *s = (index >= 0 && index < g_npresets) ? &g_presets[index] : NULL;
    pthread_mutex_unlock(&g_mu);
    return s;
}

const Sm35ServerSpec *sm35_backend_find(const char *id) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *s = find_preset_locked(id);
    pthread_mutex_unlock(&g_mu);
    return s;
}

const Sm35ServerSpec *sm35_backend_active(void) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *s = active_preset_locked();
    pthread_mutex_unlock(&g_mu);
    return s;
}

bool sm35_backend_select(const char *id) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *s = find_preset_locked(id);
    if (!s) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    snprintf(g_selected_id, sizeof g_selected_id, "%s", s->id);
    clear_target_cache_locked();
    pthread_mutex_unlock(&g_mu);
    return true;
}

void sm35_backend_set_bot_policy(int policy) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    g_session_gen++;
    g_bot_policy = (policy >= SM35_BOTS_AUTO && policy <= SM35_BOTS_PLAYERS) ? policy : SM35_BOTS_AUTO;
    g_decision = -1;
    g_fallback_why[0] = 0;
    pthread_mutex_unlock(&g_mu);
}

int sm35_backend_bot_policy(void) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    int p = g_bot_policy;
    pthread_mutex_unlock(&g_mu);
    return p;
}

void sm35_backend_set_match_wait(int wait_s) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    if (wait_s < 5) wait_s = 5;
    if (wait_s > 300) wait_s = 300;
    g_match_wait_s = wait_s;
    pthread_mutex_unlock(&g_mu);
}

int sm35_backend_match_wait(void) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    int w = g_match_wait_s;
    pthread_mutex_unlock(&g_mu);
    return w;
}

void sm35_backend_set_custom_host(const char *host) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    snprintf(g_custom_host, sizeof g_custom_host, "%s", host ? host : "");
    clear_target_cache_locked();
    pthread_mutex_unlock(&g_mu);
}

bool sm35_backend_get_custom_host(char *out, size_t cap) {
    sm35_backend_init();
    if (!out || !cap) return false;
    pthread_mutex_lock(&g_mu);
    snprintf(out, cap, "%s", g_custom_host);
    bool non_empty = g_custom_host[0] != 0;
    pthread_mutex_unlock(&g_mu);
    return non_empty;
}

void sm35_backend_set_local_ports(uint16_t port, uint16_t relay_port) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    g_local_port_cfg = port;
    g_local_relay_port_cfg = relay_port;
    pthread_mutex_unlock(&g_mu);
}

bool sm35_backend_set_preset_target(const char *id, const char *host, uint16_t port, uint16_t relay_port) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    Sm35ServerSpec *s = NULL;
    for (int i = 0; i < g_npresets; i++) {
        if (strcmp(g_presets[i].id, id) == 0) { s = &g_presets[i]; break; }
    }
    if (!s) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    snprintf(s->host, sizeof s->host, "%s", host ? host : "");
    s->port = port;
    s->relay_port = relay_port;
    clear_target_cache_locked();
    pthread_mutex_unlock(&g_mu);
    return true;
}

bool sm35_backend_boot(void) {
    sm35_backend_init();
    sm35_backend_shutdown();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    if (!spec) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    Sm35ServerSpec copy = *spec;
    const Sm35ServerProvider *prov = find_provider_locked(copy.proto);
    g_decision = -1;
    g_fallback_why[0] = 0;
    pthread_mutex_unlock(&g_mu);
    if (!prov) return false;
    bool ok = prov->start ? prov->start(&copy) : true;
    pthread_mutex_lock(&g_mu);
    g_booted = ok;
    pthread_mutex_unlock(&g_mu);
    return ok;
}

void sm35_backend_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    g_session_gen++;
    for (int i = 0; i < g_nproviders; i++) {
        void (*stop_fn)(void) = g_providers[i] ? g_providers[i]->stop : NULL;
        if (stop_fn) {
            pthread_mutex_unlock(&g_mu);
            stop_fn();
            pthread_mutex_lock(&g_mu);
        }
    }
    stop_embedded_server_locked();
    g_booted = false;
    clear_target_cache_locked();
    pthread_mutex_unlock(&g_mu);
}

#ifndef SM35_BACKEND_TEST
RT_ON_RESET(sm35_backend_reset) {
    sm35_backend_shutdown();
}
#endif

bool sm35_local_match_active(void) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    bool local = false;
    if (!spec || spec->proto == SM35_PROTO_BROS35_LOCAL) local = true;
    else if (spec->proto == SM35_PROTO_BROS35_REMOTE) {
        if (g_decision >= 0) local = (g_decision == 1);
        else local = (g_bot_policy == SM35_BOTS_ALWAYS);
    }
    pthread_mutex_unlock(&g_mu);
    return local;
}

// ---------------------------------------------------------------- runtime net bridge hooks
bool sm35_net_online(void) {
    sm35_backend_init();
    return sm35_backend_active() != NULL;
}

bool sm35_net_resolve(const char *host, uint32_t *ip_out) {
    if (!host || !*host || !ip_out) return false;
    sm35_backend_init();
    uint32_t lit = 0;
    if (parse_ipv4_host(host, &lit)) { *ip_out = lit; return true; }
    if (strcmp(host, "localhost") == 0) { *ip_out = SM35_LOOPBACK_IP; return true; }

    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    const Sm35ServerProvider *prov = spec ? find_provider_locked(spec->proto) : NULL;
    pthread_mutex_unlock(&g_mu);
    if (!prov || !prov->resolve_host) return false;
    bool ok = prov->resolve_host(host, ip_out);
    if (ok) net_remember_name(*ip_out, host);
    return ok;
}

bool sm35_net_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    const Sm35ServerProvider *prov = spec ? find_provider_locked(spec->proto) : NULL;
    pthread_mutex_unlock(&g_mu);
    if (!prov || !prov->map_connect) return false;
    return prov->map_connect(ip, port, use_tls);
}

bool sm35_net_dest_allowed(uint32_t ip) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    bool ok = false;
    if (spec) {
        if (spec->proto == SM35_PROTO_BROS35_LOCAL ||
            (spec->proto == SM35_PROTO_BROS35_REMOTE && g_decision == 1)) {
            ok = (ip == SM35_LOOPBACK_IP || ip == SM35_LOCAL_NEX_IP || ip == SM35_LOCAL_RELAY_IP);
        } else if (spec->proto == SM35_PROTO_BROS35_REMOTE) {
            ok = (ip == SM35_LOCAL_NEX_IP || ip == SM35_LOCAL_RELAY_IP || (g_remote_ip && ip == g_remote_ip));
        } else if (spec->proto == SM35_PROTO_NEX_TLS) {
            ok = ((g_nex_ip && ip == g_nex_ip) || (g_eagle_ip && ip == g_eagle_ip));
        }
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

bool sm35_net_is_relay_target(uint32_t orig_ip, uint16_t mapped_port) {
    sm35_backend_init();
    if (orig_ip == SM35_LOCAL_RELAY_IP) return true;
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    bool relay = false;
    if (spec && spec->proto == SM35_PROTO_BROS35_LOCAL && g_local_server_running && mapped_port == (uint16_t)g_cfg.relay_port)
        relay = true;
    else if (spec && spec->proto == SM35_PROTO_BROS35_REMOTE && g_remote_relay_port && mapped_port == g_remote_relay_port)
        relay = true;
    pthread_mutex_unlock(&g_mu);
    return relay;
}

int sm35_net_tls_trust(uint8_t pin_out[32], bool *has_pin_out, char *ca_out, size_t ca_cap) {
    sm35_backend_init();
    if (has_pin_out) *has_pin_out = false;
    if (ca_out && ca_cap) ca_out[0] = 0;
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    int trust = spec ? spec->tls_trust : NET_TRUST_ROOTS;
    if (spec && trust == NET_TRUST_PIN && g_pin_valid) {
        if (pin_out) memcpy(pin_out, g_pin_bytes, 32);
        if (has_pin_out) *has_pin_out = true;
    } else if (spec && trust == NET_TRUST_LOCAL_CA && spec->tls_pin_or_ca[0]) {
        if (ca_out && ca_cap) snprintf(ca_out, ca_cap, "%s", spec->tls_pin_or_ca);
    }
    pthread_mutex_unlock(&g_mu);
    return trust;
}

size_t sm35_net_relay_extra_tx(const uint8_t *tx, size_t n, uint8_t *out, size_t cap) {
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    const Sm35ServerProvider *prov = spec ? find_provider_locked(spec->proto) : NULL;
    pthread_mutex_unlock(&g_mu);
    if (!prov || !prov->relay_extra_tx) return 0;
    return prov->relay_extra_tx(tx, n, out, cap);
}

static size_t read_token_file(const char *path, char *out, size_t cap) {
    if (!path || !*path || !cap) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) n--;
    out[n] = 0;
    return n;
}

bool sm35_net_id_token(char *out, size_t cap, uint64_t *pid_out) {
    if (!out || cap < 8) return false;
    sm35_backend_init();
    pthread_mutex_lock(&g_mu);
    const Sm35ServerSpec *spec = active_preset_locked();
    Sm35ServerSpec copy;
    if (!spec) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    copy = *spec;
    pthread_mutex_unlock(&g_mu);

    if (copy.proto == SM35_PROTO_BROS35_LOCAL || copy.proto == SM35_PROTO_BROS35_REMOTE) {
        const char *id = sm35_player_id();
        if (!id) return false;
        int wait_s = 0;
        const char *players = "";
        if (copy.proto == SM35_PROTO_BROS35_REMOTE) {
            pthread_mutex_lock(&g_mu);
            wait_s = g_match_wait_s;
            if (wait_s < 0) wait_s = 0;
            if (wait_s > 300) wait_s = 300;  // matches server/srv.h MAX_WAIT_S
            if (g_bot_policy == SM35_BOTS_PLAYERS) players = ";players=1";
            pthread_mutex_unlock(&g_mu);
        }
        int n = snprintf(out, cap, "bros35-match;wait=%d;id=%s%s", wait_s, id, players);
        if (n < 0 || (size_t)n >= cap) return false;
        if (pid_out) *pid_out = pid_of_id(id);
        return true;
    }

    // SM35_PROTO_NEX_TLS: optional override id_token_file, else local HS256 JWT from token.c.
    if (copy.id_token_file[0]) {
        size_t n = read_token_file(copy.id_token_file, out, cap);
        if (n) {
            if (pid_out) *pid_out = net_nsa_id();
            return true;
        }
        LOG("[sm35/net] id_token_file %s unavailable; falling back to local token\n", copy.id_token_file);
    }
    size_t n = net_id_token(out, cap);
    if (pid_out) *pid_out = net_nsa_id();
    return n > 0;
}
