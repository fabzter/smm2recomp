// The game's side of a match against bots (adapted from MIT gminustwo/bros35/runtime/net/bots.c; see recomp/UPSTREAM.md):
// lets bots that send no input apply non-input messages, handles spectating across moving courses, and taps plain
// WebSocket relay writes to report RPC_TILE_DEATH (100) for replaying bots that die in their mini-screen tile.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../runtime/hle.h"
#include "sm35_backend.h"

#define RPC_TILE_DEATH_ID 100

typedef struct {
    int http;
    uint8_t hdr[14];
    int hn, need;
    uint64_t left;
    bool frag;
} RelayTap;

static uint64_t bots_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static bool server_match(void) {
    if (!rt_is_sm35()) return false;
    const Sm35ServerSpec *s = sm35_backend_active();
    return s && (s->proto == SM35_PROTO_BROS35_LOCAL || s->proto == SM35_PROTO_BROS35_REMOTE);
}

#define REMOTE_WAITING 0x4ca60
#define REMOTE_WAITING_WORD 0x3942D008u
#define MARIO_DEAD 0x18
#define REMOTE_APPLY 0x4cc80
#define REMOTE_EVENT_FREE 0x4958d0
#define REMOTE_VTABLE 0xd8de68
#define WATCH_SET 0x8120

static GuestFn g_remote_waiting;
static bool g_hooked;
static _Atomic uint64_t g_input_ms[35];
static _Atomic uint64_t g_reported, g_report;
static _Atomic uint64_t g_moved_ms[35];
static uint32_t g_frame_seen[35];
static uint64_t g_watch_switch_ms;
static bool g_fresh_runs = true;
static uint64_t g_tiles_at;
static int g_spectate_out_slot = -1;
static int g_spectate_seen_slot = -1;
static uint64_t g_spectate_out_since = 0;

static pthread_mutex_t g_tap_mu = PTHREAD_MUTEX_INITIALIZER;
static RelayTap g_tap;

static uint64_t call_game(Cpu *c, uint64_t addr, uint64_t a0, uint64_t a1) {
    Cpu save;
    memcpy(&save, c, sizeof save);
    c->x[0] = a0, c->x[1] = a1;
    guest_call(c, addr);
    uint64_t r = c->x[0];
    memcpy(c, &save, sizeof save);
    return r;
}

static int players_left(uint64_t mgr) {
    return mgr >= GUEST_LO && mgr < GUEST_HI ? (int)LD32(mgr + 0x12c) : -1;
}

static bool parked_dead(Cpu *c, uint64_t self) {
    for (uint64_t q = LD64(self + 0x210), end = LD64(self + 0x218); q && q < end; q += 8) {
        uint64_t ev = LD64(q);
        if (ev < GUEST_LO || ev >= GUEST_HI || LD8(ev) != 9) continue;
        call_game(c, MAIN_BASE + REMOTE_APPLY, self, ev);
        end = LD64(self + 0x218);
        for (uint64_t k = q; k + 8 < end; k += 8) ST64(k, LD64(k + 8));
        ST64(self + 0x218, end - 8);
        call_game(c, MAIN_BASE + REMOTE_EVENT_FREE, ev, 0);
        return true;
    }
    return false;
}

static void rt_remote_waiting(Cpu *c) {
    uint64_t self = c->x[0];
    if (g_remote_waiting) g_remote_waiting(c);
    if (!server_match()) return;

    int id = LD8(self + 0x1f0);
    uint64_t mario = LD64(self + 0x28);
    if (id < 35 && mario >= GUEST_LO && mario < GUEST_HI) {
        uint8_t how = LD8(mario + 0x189) & MARIO_DEAD;
        if (how && !LD8(self + 0x158)) {
            uint64_t bit = 1ull << id;
            if (!(atomic_fetch_or(&g_reported, bit) & bit)) {
                atomic_fetch_or(&g_report, bit);
                LOG("[sm35/bots] player %d's Mario %s in its tile, %u frames in, without its Dead: reporting\n",
                    id, how & 0x08 ? "died" : "fell", LD32(self + 0x154));
            }
        }
        if (how && !LD8(self + 0x158) && LD8(self + 0xb4) && parked_dead(c, self)) {
            LOG("[sm35/bots] player %d's Dead applied after park (%d players left)\n", id, players_left(LD64(self + 0x190)));
        }
    }
    if (!(c->x[0] & 1) || LD8(self + 0xb4)) return;

    uint64_t now = bots_mono_ms();
    if ((int32_t)LD32(self + 0x228) > 0) {
        if (id < 35) g_input_ms[id] = now;
        return;
    }
    if (id < 35 && g_input_ms[id] && now - g_input_ms[id] < 1500) return;

    uint64_t q = LD64(self + 0x210), end = LD64(self + 0x218);
    uint8_t frame = LD8(self + 0x188);
    for (; q && q < end; q += 8) {
        uint64_t ev = LD64(q);
        if (ev && LD8(ev) != 2 && LD8(ev + 3) == frame) {
            c->x[0] = 0;
            return;
        }
    }
}

static bool is_remote(uint64_t p) {
    return p >= GUEST_LO && p < GUEST_HI && LD64(p) == MAIN_BASE + REMOTE_VTABLE;
}

static int queued_input(uint64_t p) {
    int n = 0;
    for (uint64_t q = LD64(p + 0x210), end = LD64(p + 0x218); q && q < end && n < 64; q += 8) {
        uint64_t ev = LD64(q);
        n += ev >= GUEST_LO && ev < GUEST_HI && LD8(ev) == 2;
    }
    return n;
}

static bool watchable(Cpu *c, uint64_t mgr, int i) {
    uint64_t p = LD64(LD64(mgr + 0x110) + (uint64_t)i * 8);
    if (!p || p < GUEST_LO || p >= GUEST_HI || p == LD64(mgr + 0x118) || !LD8(p + 0x19d)) return false;
    return !(call_game(c, LD64(LD64(p) + 0xe0), p, 0) & 1);
}

static bool moving(int id, uint64_t now) {
    return id >= 0 && id < 35 && g_moved_ms[id] && now - g_moved_ms[id] < 1500;
}

static int pick_moving(Cpu *c, uint64_t mgr, int not_slot, uint64_t now, bool fresh) {
    int cand[35], n = 0;
    for (int i = 0; i < 35; i++) {
        if (i == not_slot) continue;
        uint64_t p = LD64(LD64(mgr + 0x110) + (uint64_t)i * 8);
        if (!is_remote(p)) continue;
        int id = LD8(p + 0x1f0);
        bool ok = fresh ? (id < 35 && LD32(p + 0x154) < 90 && !moving(id, now)) : moving(id, now);
        if (ok && watchable(c, mgr, i)) cand[n++] = i;
    }
    return n ? cand[rand() % n] : -1;
}

int rt_watch_choose(Cpu *c) {
    if (!server_match() || (c->x[30] != MAIN_BASE + 0x7894 && c->x[30] != MAIN_BASE + 0x7aac)) return -1;
    uint64_t mgr = c->x[0], now = bots_mono_ms();
    int i = pick_moving(c, mgr, -1, now, false);
    if (i < 0) i = pick_moving(c, mgr, -1, now, true);
    return i;
}

void rt_spectate_frame(Cpu *c) {
    if (!server_match()) return;
    uint64_t mgr = c->x[0], players = LD64(mgr + 0x110), now = bots_mono_ms();
    if (!players || players < GUEST_LO || players >= GUEST_HI) return;
    for (int i = 0; i < 35; i++) {
        uint64_t p = LD64(players + (uint64_t)i * 8);
        if (!is_remote(p)) continue;
        int id = LD8(p + 0x1f0);
        if (id >= 35) continue;
        uint32_t fr = LD32(p + 0x154);
        if (fr != g_frame_seen[id]) {
            if (fr > g_frame_seen[id]) g_moved_ms[id] = now;
            g_frame_seen[id] = fr;
        }
        if (fr && g_moved_ms[id] && now - g_moved_ms[id] > 2500 && !LD8(p + 0x158) && queued_input(p) >= 2) {
            uint64_t bit = 1ull << id;
            if (!(atomic_fetch_or(&g_reported, bit) & bit)) atomic_fetch_or(&g_report, bit);
        }
    }
    if (!g_tiles_at) g_tiles_at = now - 5000;
    else if (now - g_tiles_at >= 15000) g_tiles_at = now;

    if (LD32(mgr + 0x2a8) != 10) { g_spectate_out_slot = g_spectate_seen_slot = -1; return; }
    int slot = (int8_t)LD8(mgr + 0x2ad);
    if (slot < 0 || slot >= 35) return;
    if (slot != g_spectate_seen_slot) {
        g_spectate_seen_slot = slot, g_watch_switch_ms = now;
        return;
    }
    uint64_t w = LD64(players + (uint64_t)slot * 8);
    if (!is_remote(w)) return;
    int id = LD8(w + 0x1f0);
    if (id >= 35) return;
    bool out = LD8(w + 0x158);
    if (!out) g_spectate_out_slot = -1;
    else if (g_spectate_out_slot != slot) g_spectate_out_slot = slot, g_spectate_out_since = now;
    bool stuck = out && now - g_spectate_out_since >= 1500;
    bool still = !out && !(g_moved_ms[id] && now - g_moved_ms[id] < 3000);
    if ((!stuck && !still) || now - g_watch_switch_ms < (stuck ? 1500 : 5000)) return;
    g_watch_switch_ms = now;
    if (still && LD32(w + 0x154) < 90 && g_fresh_runs) g_fresh_runs = false;
    int to = pick_moving(c, mgr, slot, now, false);
    if (to < 0 && (stuck || g_fresh_runs)) to = pick_moving(c, mgr, slot, now, true);
    if (to < 0 && stuck) {
        int pick = (int8_t)(uint8_t)call_game(c, MAIN_BASE + 0x7f60, mgr, 0);
        if (pick >= 0 && pick < 35 && pick != slot) to = pick;
    }
    if (to >= 0) call_game(c, MAIN_BASE + WATCH_SET, mgr, (uint64_t)to);
}

RT_ON_RESET(sm35_bots_reset) {
    g_hooked = false;
    g_remote_waiting = NULL;
    g_spectate_out_slot = -1;
    g_spectate_seen_slot = -1;
    g_spectate_out_since = 0;
}

void sm35_bots_hooks_init(void) {
    if (!rt_is_sm35() || g_hooked) return;
    uint64_t a = MAIN_BASE + REMOTE_WAITING;
    g_remote_waiting = dispatch_lookup(a);
    if (!g_remote_waiting || LD32(a) != REMOTE_WAITING_WORD) {
        LOG("[sm35/bots] remote waiting check not found at expected offset; skipping hook\n");
        return;
    }
    hle_override_for(GAME_KIND_SM35, a, rt_remote_waiting, "sm35 remote player: waiting");
    g_hooked = true;
}

void bots_relay_connecting(void) {
    g_reported = 0;
    g_report = 0;
    for (int i = 0; i < 35; i++) g_input_ms[i] = 0, g_moved_ms[i] = 0, g_frame_seen[i] = 0;
    g_watch_switch_ms = 0;
    g_fresh_runs = true;
    g_tiles_at = 0;
    g_spectate_out_slot = -1;
    g_spectate_seen_slot = -1;
    g_spectate_out_since = 0;
    pthread_mutex_lock(&g_tap_mu);
    memset(&g_tap, 0, sizeof g_tap);
    pthread_mutex_unlock(&g_tap_mu);
}

static size_t bots_relay_sent(RelayTap *t, const uint8_t *p, size_t n, uint8_t *out, size_t outn) {
    for (size_t i = 0; i < n;) {
        if (t->http < 4) {
            t->http = p[i++] == "\r\n\r\n"[t->http] ? t->http + 1 : p[i - 1] == '\r' ? 1 : 0;
            continue;
        }
        if (t->left) {
            uint64_t k = n - i < t->left ? n - i : t->left;
            t->left -= k, i += (size_t)k;
            continue;
        }
        t->hdr[t->hn++] = p[i++];
        if (t->hn == 2) {
            int l7 = t->hdr[1] & 127;
            t->need = 2 + (l7 == 126 ? 2 : l7 == 127 ? 8 : 0) + (t->hdr[1] & 0x80 ? 4 : 0);
        }
        if (t->hn >= 2 && t->hn == t->need) {
            int l7 = t->hdr[1] & 127;
            uint64_t len = (uint64_t)l7;
            if (l7 == 126) len = (uint64_t)t->hdr[2] << 8 | t->hdr[3];
            if (l7 == 127) {
                len = 0;
                for (int k = 0; k < 8; k++) len = len << 8 | t->hdr[2 + k];
            }
            t->left = len, t->hn = 0;
            if ((t->hdr[0] & 15) < 8) t->frag = !(t->hdr[0] & 0x80);
        }
    }
    if (t->http < 4 || t->hn || t->left || t->frag) return 0;
    uint64_t due = atomic_exchange(&g_report, 0);
    size_t at = 0;
    for (int id = 0; id < 35 && due; id++) {
        if (!(due >> id & 1)) continue;
        if (at + 19 > outn) {
            atomic_fetch_or(&g_report, due & ~((1ull << id) - 1));
            break;
        }
        due &= ~(1ull << id);
        uint8_t pk[13] = {0x40 | (RPC_TILE_DEATH_ID >> 2), (uint8_t)(RPC_TILE_DEATH_ID << 6), 0, 0};
        uint64_t now = bots_mono_ms();
        for (int k = 0; k < 8; k++) pk[4 + k] = (uint8_t)(now >> (56 - 8 * k));
        pk[12] = (uint8_t)(id << 1);
        uint32_t key = (uint32_t)(now * 2654435761u) ^ 0x5A17C3E9u;
        out[at++] = 0x82;
        out[at++] = 0x80 | sizeof pk;
        for (int k = 0; k < 4; k++) out[at++] = (uint8_t)(key >> (8 * k));
        for (size_t k = 0; k < sizeof pk; k++) out[at++] = pk[k] ^ (uint8_t)(key >> (8 * (k & 3)));
    }
    return at;
}

size_t bots_relay_sent_extra(const uint8_t *tx, size_t n, uint8_t *out, size_t cap) {
    if (!out || !cap) return 0;
    pthread_mutex_lock(&g_tap_mu);
    size_t r = bots_relay_sent(&g_tap, tx, n, out, cap);
    pthread_mutex_unlock(&g_tap_mu);
    return r;
}
