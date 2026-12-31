// bros35-server's core (server.h): the two listeners - the game server and the relay - and the lobby thread. The
// program (main.c) and the game's own bot matches (sm35_backend.c) both start it here.
#include "match.h"
#ifndef _WIN32
#include <poll.h>
#endif

SrvConfig g_cfg = {.port = 42400, .lobby_wait_s = 20, .max_players = MAX_PLAYERS, .ghost_percent = -1, .enemies = 100,
                   .own_course = 80, .course0 = -1};

#define CONN_MAX 1024  // (connections at once: past this, new ones are turned away)
// (from one address: a game keeps three - its login, its matchmaking connection, the relay - so this is a household
// of eight players, or players behind a shared address)
#define CONN_PER_ADDRESS 24
static _Atomic int g_conns;
static pthread_mutex_t g_srv_lk = PTHREAD_MUTEX_INITIALIZER;
static _Atomic bool g_stopping;
static bool g_running;

static pthread_mutex_t g_worker_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_worker_cv = PTHREAD_COND_INITIALIZER;
static int g_workers;

static pthread_mutex_t g_client_lk = PTHREAD_MUTEX_INITIALIZER;
static struct { bool used; hsock s; } g_clients[CONN_MAX];

bool srv_is_stopping(void) { return atomic_load(&g_stopping); }

void srv_worker_enter(void) {
    pthread_mutex_lock(&g_worker_lk);
    g_workers++;
    pthread_mutex_unlock(&g_worker_lk);
}

void srv_worker_leave(void) {
    pthread_mutex_lock(&g_worker_lk);
    g_workers--;
    if (g_workers <= 0) pthread_cond_broadcast(&g_worker_cv);
    pthread_mutex_unlock(&g_worker_lk);
}

static bool srv_client_register(hsock s) {
    pthread_mutex_lock(&g_client_lk);
    for (int i = 0; i < CONN_MAX; i++) {
        if (!g_clients[i].used) {
            g_clients[i].used = true;
            g_clients[i].s = s;
            pthread_mutex_unlock(&g_client_lk);
            return true;
        }
    }
    pthread_mutex_unlock(&g_client_lk);
    return false;
}

void srv_client_unregister(hsock s) {
    pthread_mutex_lock(&g_client_lk);
    for (int i = 0; i < CONN_MAX; i++) {
        if (g_clients[i].used && g_clients[i].s == s) {
            g_clients[i].used = false;
            g_clients[i].s = BAD_SOCK;
            break;
        }
    }
    pthread_mutex_unlock(&g_client_lk);
}

static void srv_client_shutdown_all(void) {
    pthread_mutex_lock(&g_client_lk);
    for (int i = 0; i < CONN_MAX; i++) {
        if (g_clients[i].used) shutdown(g_clients[i].s, SHUT_BOTH);
    }
    pthread_mutex_unlock(&g_client_lk);
}

static void wait_workers_exit(void) {
    pthread_mutex_lock(&g_worker_lk);
    while (g_workers > 0) pthread_cond_wait(&g_worker_cv, &g_worker_lk);
    pthread_mutex_unlock(&g_worker_lk);
}

typedef struct { hsock ls; bool relay; bool active; pthread_t thread; } Listener;
static Listener g_listeners[2];

static pthread_mutex_t g_addr_lk = PTHREAD_MUTEX_INITIALIZER;
static struct { char ip[48]; int n; } g_addr[CONN_MAX];
static bool address_take(const char *ip) {  // false: that address has as many as it may
    pthread_mutex_lock(&g_addr_lk);
    int free_at = -1, at = -1;
    for (int i = 0; i < CONN_MAX && at < 0; i++) {
        if (g_addr[i].n && !strcmp(g_addr[i].ip, ip)) at = i;
        else if (!g_addr[i].n && free_at < 0) free_at = i;
    }
    bool ok = true;
    if (at >= 0) ok = g_addr[at].n < CONN_PER_ADDRESS, g_addr[at].n += ok;
    else if (free_at >= 0) snprintf(g_addr[free_at].ip, sizeof g_addr[free_at].ip, "%s", ip), g_addr[free_at].n = 1;
    pthread_mutex_unlock(&g_addr_lk);
    return ok;
}
static void address_give(const char *ip) {
    pthread_mutex_lock(&g_addr_lk);
    for (int i = 0; i < CONN_MAX; i++)
        if (g_addr[i].n && !strcmp(g_addr[i].ip, ip)) {
            g_addr[i].n--;
            break;
        }
    pthread_mutex_unlock(&g_addr_lk);
}

static void *conn_thread(void *arg) {
    Accepted *a = arg;
    char ip[sizeof a->peer];
    snprintf(ip, sizeof ip, "%s", a->peer);
    char *colon = strrchr(ip, ':');
    if (colon) *colon = 0;
    if (a->relay) relay_conn_thread(a);
    else nex_conn_thread(a);
    address_give(ip);
    atomic_fetch_sub(&g_conns, 1);
    srv_worker_leave();
    return NULL;
}

static void *accept_thread(void *arg) {
    Listener *l = arg;
    while (!atomic_load(&g_stopping)) {
#ifdef _WIN32
        WSAPOLLFD pfd = {.fd = l->ls, .events = POLLIN};
        int pr = WSAPoll(&pfd, 1, 50);
#else
        struct pollfd pfd = {.fd = l->ls, .events = POLLIN};
        int pr = poll(&pfd, 1, 50);
#endif
        if (atomic_load(&g_stopping)) break;
        if (pr <= 0) continue;
        struct sockaddr_in a;
        socklen_t al = sizeof a;
        hsock c = accept(l->ls, (struct sockaddr *)&a, &al);
        if (c == BAD_SOCK) {
            if (atomic_load(&g_stopping)) break;
            sleep_ms(10);
            continue;
        }
        if (atomic_load(&g_stopping)) {
            sock_close(c);
            break;
        }
        if (atomic_fetch_add(&g_conns, 1) >= CONN_MAX) {
            atomic_fetch_sub(&g_conns, 1);
            sock_close(c);
            static uint64_t said;
            if (mono_ms() - said > 10000) said = mono_ms(), LOG("[server] too many connections: new ones turned away\n");
            continue;
        }
        char ip[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
        if (!address_take(ip)) {
            atomic_fetch_sub(&g_conns, 1);
            sock_close(c);
            static uint64_t said;
            if (mono_ms() - said > 10000) said = mono_ms(), LOG("[server] %s has too many connections: new ones turned away\n", ip);
            continue;
        }
        if (!srv_client_register(c)) {
            sock_close(c);
            address_give(ip);
            atomic_fetch_sub(&g_conns, 1);
            continue;
        }
        Accepted *x = calloc(1, sizeof *x);
        x->s = c;
        snprintf(x->peer, sizeof x->peer, "%s:%u", ip, ntohs(a.sin_port));
        x->relay = l->relay;
        srv_worker_enter();
        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 256 << 10);
        if (pthread_create(&t, &at, conn_thread, x) == 0) pthread_detach(t);
        else srv_worker_leave(), srv_client_unregister(c), sock_close(c), free(x), address_give(ip), atomic_fetch_sub(&g_conns, 1);
        pthread_attr_destroy(&at);
    }
    return NULL;
}

// listens on port (0: one the system picks) -> the port, or 0
static int listen_on(int idx, int port, bool relay) {
    hsock ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == BAD_SOCK) return 0;
#ifndef _WIN32  // (on Windows SO_REUSEADDR would let another program take the port too)
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
#endif
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (g_cfg.bind[0] && inet_pton(AF_INET, g_cfg.bind, &a.sin_addr) != 1) {
        LOG("[server] the address to listen on (%s) isn't an IPv4 address\n", g_cfg.bind);
        sock_close(ls);
        return 0;
    }
    a.sin_port = htons((uint16_t)port);
    socklen_t al = sizeof a;
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 64) || getsockname(ls, (struct sockaddr *)&a, &al)) {
        sock_close(ls);
        return 0;
    }
    Listener *l = &g_listeners[idx];
    l->ls = ls, l->relay = relay, l->active = true;
    if (pthread_create(&l->thread, NULL, accept_thread, l)) {
        l->active = false;
        sock_close(ls);
        l->ls = BAD_SOCK;
        return 0;
    }
    return ntohs(a.sin_port);
}

static void stop_listeners_locked(void) {
    atomic_store(&g_stopping, true);
    for (int i = 0; i < 2; i++) {
        if (g_listeners[i].active) {
            shutdown(g_listeners[i].ls, SHUT_BOTH);
            pthread_join(g_listeners[i].thread, NULL);
            sock_close(g_listeners[i].ls);
            g_listeners[i].ls = BAD_SOCK;
            g_listeners[i].active = false;
        }
    }
}

bool srv_selftest(void) { return crypto_selftest(); }

bool srv_start(void) {
#ifdef _WIN32
    WSADATA wsa;  // (counted: the game's own start is no matter)
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) { LOG("[server] Winsock didn't start\n"); return false; }
#endif
    pthread_mutex_lock(&g_srv_lk);
    if (g_running) {
        pthread_mutex_unlock(&g_srv_lk);
        return true;
    }
    if (!crypto_selftest()) {
        LOG("[server] the built-in cryptography fails its test vectors: not starting\n");
        pthread_mutex_unlock(&g_srv_lk);
        return false;
    }
    atomic_store(&g_stopping, false);
    if (g_cfg.seed) rnd_seed(g_cfg.seed);
    if (g_cfg.max_players < 1) g_cfg.max_players = 1;
    if (g_cfg.max_players > MAX_PLAYERS) g_cfg.max_players = MAX_PLAYERS;
    ghosts_init();
    habits_init();
    stats_init();
    ghosts_habits_backfill();
    int want = g_cfg.port, want_relay = g_cfg.relay_port ? g_cfg.relay_port : g_cfg.port ? g_cfg.port + 1 : 0;
    int port = listen_on(0, want, false);
    int relay = port ? listen_on(1, want_relay, true) : 0;
    if (!port || !relay) {
        stop_listeners_locked();
        LOG("[server] couldn't listen on TCP port %d%s%d (another server running?)\n", want, want ? " and " : "",
            want_relay);
        pthread_mutex_unlock(&g_srv_lk);
        return false;
    }
    g_cfg.port = port, g_cfg.relay_port = relay;
    g_running = true;
    pthread_mutex_unlock(&g_srv_lk);
    LOG("[server] bros35-server %s: the game server on TCP port %d, the relay on %d%s%s\n", SRV_VERSION, port, relay,
        g_cfg.bind[0] ? ", on " : "", g_cfg.bind);
    LOG("[server] lobbies wait %d s; up to %d player(s) a match; recorded runs: %s (players' habits: %d runs); a player "
        "alone with bots starts on the course they picked %d%% of the time%s%s%s\n",
        g_cfg.lobby_wait_s, g_cfg.max_players, g_cfg.ghost_dir[0] ? "on" : "off", habits_count(), g_cfg.own_course,
        g_cfg.bots_fast ? "; (test) fast bots" : "",
        g_cfg.bots_idle ? "; (test) idle bots" : "", g_cfg.seed ? "; (test) seeded dice" : "");
    lobby_start();
    return true;
}

void srv_stop(void) {
    pthread_mutex_lock(&g_srv_lk);
    if (!g_running && !g_listeners[0].active && !g_listeners[1].active) {
        pthread_mutex_unlock(&g_srv_lk);
        return;
    }
    stop_listeners_locked();
    lobby_stop();
    match_mark_all_over();
    srv_client_shutdown_all();
    wait_workers_exit();
    match_clear_all();
    g_running = false;
    pthread_mutex_unlock(&g_srv_lk);
    LOG("[server] bros35-server stopped\n");
}
