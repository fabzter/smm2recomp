// Default for net_pretend_online() (runtime/net/online.h): a game's mod code may define it instead.
#include "online.h"

#include <stdint.h>
#include <stdlib.h>

#include "../game_registry.h"
#include "netcfg.h"

// Weak defaults for SM35 backend bridge hooks (overridden by games/sm35/sm35_backend.c in unified builds).
__attribute__((weak)) bool sm35_net_online(void) { return false; }
__attribute__((weak)) bool sm35_net_resolve(const char *host, uint32_t *ip_out) { (void)host; (void)ip_out; return false; }
__attribute__((weak)) bool sm35_net_map_connect(uint32_t *ip, uint16_t *port, bool *use_tls) {
    (void)ip; (void)port; (void)use_tls;
    return false;
}
__attribute__((weak)) bool sm35_net_dest_allowed(uint32_t ip) { (void)ip; return false; }
__attribute__((weak)) bool sm35_net_is_relay_target(uint32_t orig_ip, uint16_t mapped_port) {
    (void)orig_ip; (void)mapped_port;
    return false;
}
__attribute__((weak)) bool sm35_local_match_active(void) { return false; }
__attribute__((weak)) int sm35_net_tls_trust(uint8_t pin_out[32], bool *has_pin_out, char *ca_out, size_t ca_cap) {
    (void)pin_out;
    (void)ca_cap;
    if (has_pin_out) *has_pin_out = false;
    if (ca_out && ca_cap) ca_out[0] = 0;
    return NET_TRUST_ROOTS;
}
__attribute__((weak)) size_t sm35_net_relay_extra_tx(const uint8_t *tx, size_t n, uint8_t *out, size_t cap) {
    (void)tx; (void)n; (void)out; (void)cap;
    return 0;
}
__attribute__((weak)) bool sm35_net_id_token(char *out, size_t cap, uint64_t *pid_out) {
    (void)out; (void)cap; (void)pid_out;
    return false;
}

__attribute__((weak)) bool net_pretend_online(void) {
    static int on = -1;
    if (on < 0) on = getenv("RECOMP_PRETEND_ONLINE") && atoi(getenv("RECOMP_PRETEND_ONLINE")) != 0;
    return on;
}

bool net_online(void) {
    if (rt_is_sm35()) return sm35_net_online();
    return net_pretend_online() || net_real_sockets();
}
