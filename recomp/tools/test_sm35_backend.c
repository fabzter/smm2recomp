// Unit tests for the pluggable SM35 server layer (games/sm35/sm35_backend.h) and embedded bros35-server core.
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../games/sm35/server/nexwire.h"
#include "../games/sm35/server/server.h"
#include "../games/sm35/sm35_backend.h"
#include "../runtime/net/netcfg.h"

// Minimal runtime stubs so sm35_backend.c and server/*.c run headless without SDL/GPU/game files.
static char g_test_data_root[256];
const char *rt_data_root(void) { return g_test_data_root; }
bool rt_is_sm35(void) { return true; }
void rt_log(const char *fmt, ...) { (void)fmt; }
void menu_notice(const char *text, double seconds) { (void)text; (void)seconds; }
void net_remember_name(uint32_t ip, const char *name) { (void)ip; (void)name; }
uint64_t net_nsa_id(void) { return 0x1122334455667788ull; }
size_t net_id_token(char *out, size_t cap) {
    static const char kTok[] = "test-local-jwt";
    if (!cap) return 0;
    size_t n = sizeof kTok - 1;
    if (n >= cap) n = cap - 1;
    memcpy(out, kTok, n);
    out[n] = 0;
    return n;
}
void bots_relay_connecting(void) {}
size_t bots_relay_sent_extra(const uint8_t *tx, size_t n, uint8_t *out, size_t cap) {
    (void)tx; (void)n; (void)out; (void)cap;
    return 0;
}

static bool tcp_can_connect_loopback(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(0x7F000001u);
    int r = connect(fd, (struct sockaddr *)&a, sizeof a);
    close(fd);
    return r == 0;
}

static void write_text(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(content, f);
    assert(fclose(f) == 0);
}

static void test_builtin_presets(void) {
    sm35_backend_init();
    assert(sm35_backend_count() == 4);

    const Sm35ServerSpec *s0 = sm35_backend_get(0);
    const Sm35ServerSpec *s1 = sm35_backend_get(1);
    const Sm35ServerSpec *s2 = sm35_backend_get(2);
    const Sm35ServerSpec *s3 = sm35_backend_get(3);
    assert(s0 && s1 && s2 && s3);

    assert(strcmp(s0->id, "local_bots") == 0);
    assert(s0->proto == SM35_PROTO_BROS35_LOCAL);
    assert(s0->offline_practice_default == true);
    assert(s0->from_ini == false);

    assert(strcmp(s1->id, "bros35_public") == 0);
    assert(s1->proto == SM35_PROTO_BROS35_REMOTE);
    assert(strcmp(s1->host, "34.66.199.179") == 0);
    assert(s1->port == 42400);
    assert(s1->supports_bots == true);
    assert(s1->offline_practice_default == true);
    assert(s1->from_ini == false);

    assert(strcmp(s2->id, "bros35_custom") == 0);
    assert(s2->proto == SM35_PROTO_BROS35_REMOTE);
    assert(s2->supports_bots == true);
    assert(s2->supports_custom_host == true);

    assert(strcmp(s3->id, "community_nex") == 0);
    assert(s3->proto == SM35_PROTO_NEX_TLS);
    assert(s3->offline_practice_default == false);
    assert(s3->supports_custom_host == true);

    assert(sm35_backend_find("bros35_public") == s1);
    assert(sm35_backend_find("does_not_exist") == NULL);
    printf("  ok test_builtin_presets\n");
}

static void test_ini_presets_parsing_and_edge_cases(void) {
    sm35_backend_init();
    char ini_path[320];
    snprintf(ini_path, sizeof ini_path, "%s/sm35_servers.ini", g_test_data_root);
    write_text(ini_path,
               "# comment line\n"
               "malformed line without equals\n"
               "[server.revamped]\n"
               "label=Mario 35 Revamped\n"
               "proto=nex_tls\n"
               "host=127.0.0.1\n"
               "port=20000\n"
               "relay_port=20001\n"
               "eagle_host=127.0.0.1\n"
               "tls_trust=any\n"
               "event_url=https://example/ev.zip\n"
               "line_missing_eq\n"
               "\n"
               "[server.lan35]\n"
               "proto=bros35\n"
               "host=192.168.1.50:42400\n"
               "\n"
               "[server.local_bots]\n"
               "proto=bros35\n"
               "host=9.9.9.9\n"
               "port=1234\n"
               "\n"
               "[server.badproto]\n"
               "proto=bogus\n"
               "host=1.2.3.4\n"
               "\n"
               "[server.emptyhost]\n"
               "proto=bros35\n"
               "host=\n"
               "\n"
               "[server.nex_none]\n"
               "proto=nex_tls\n"
               "host=127.0.0.1\n"
               "tls_trust=none\n"
               "\n"
               "[server.nex_plain]\n"
               "proto=nex_tls\n"
               "host=127.0.0.1\n"
               "tls_trust=plain\n"
               "\n"
               "[server.revamped]\n"
               "proto=bros35\n"
               "host=10.0.0.99\n");

    int loaded = sm35_backend_load_presets(ini_path);
    assert(loaded == 2);
    assert(sm35_backend_count() == 6);

    const Sm35ServerSpec *rev = sm35_backend_find("revamped");
    assert(rev != NULL);
    assert(rev->from_ini == true);
    assert(strcmp(rev->label, "Mario 35 Revamped") == 0);
    assert(rev->proto == SM35_PROTO_NEX_TLS);
    assert(strcmp(rev->host, "127.0.0.1") == 0);
    assert(rev->port == 20000);
    assert(rev->relay_port == 20001);
    assert(strcmp(rev->eagle_host, "127.0.0.1") == 0);
    assert(rev->tls_trust == NET_TRUST_ANY);
    assert(strcmp(rev->event_url, "https://example/ev.zip") == 0);

    const Sm35ServerSpec *lan = sm35_backend_find("lan35");
    assert(lan != NULL);
    assert(lan->from_ini == true);
    assert(lan->proto == SM35_PROTO_BROS35_REMOTE);
    assert(strcmp(lan->host, "192.168.1.50") == 0);
    assert(lan->port == 42400);

    const Sm35ServerSpec *lb = sm35_backend_find("local_bots");
    assert(lb != NULL);
    assert(lb->from_ini == false);
    assert(lb->proto == SM35_PROTO_BROS35_LOCAL);
    assert(strcmp(lb->host, "9.9.9.9") != 0);

    assert(sm35_backend_find("badproto") == NULL);
    assert(sm35_backend_find("emptyhost") == NULL);
    assert(sm35_backend_find("nex_none") == NULL);
    assert(sm35_backend_find("nex_plain") == NULL);

    // Reloading replaces INI presets cleanly without duplicating or dropping built-ins.
    int reloaded = sm35_backend_load_presets(ini_path);
    assert(reloaded == 2);
    assert(sm35_backend_count() == 6);

    // Missing INI clears previous INI presets while preserving built-ins.
    assert(sm35_backend_load_presets("/tmp/nonexistent-sm35-servers-12345.ini") == 0);
    assert(sm35_backend_count() == 4);
    assert(sm35_backend_find("revamped") == NULL);
    printf("  ok test_ini_presets_parsing_and_edge_cases\n");
}

static void test_auto_fallback_and_policy(void) {
    sm35_backend_init();
    assert(sm35_backend_set_preset_target("bros35_public", "127.0.0.1", 1, 0));
    assert(sm35_backend_select("bros35_public"));
    sm35_backend_set_local_ports(0, 0);

    // BOTS_AUTO against unreachable 127.0.0.1:1 falls back to local_bots.
    sm35_backend_set_bot_policy(SM35_BOTS_AUTO);
    assert(sm35_backend_boot());
    uint32_t ip = 0;
    assert(sm35_net_resolve("g21f12900-lp1.s.n.srv.nintendo.net", &ip));
    assert(sm35_local_match_active() == true);
    assert(ip == 0x0A353501u);  // 10.53.53.1 (host order)
    sm35_backend_shutdown();

    // BOTS_ALWAYS forces local_bots without probing.
    assert(sm35_backend_select("bros35_public"));
    sm35_backend_set_bot_policy(SM35_BOTS_ALWAYS);
    assert(sm35_backend_boot());
    ip = 0;
    assert(sm35_net_resolve("g21f12900-lp1.s.n.srv.nintendo.net", &ip));
    assert(sm35_local_match_active() == true);
    assert(ip == 0x0A353501u);
    sm35_backend_shutdown();

    // BOTS_PLAYERS stays on remote even when unreachable.
    assert(sm35_backend_select("bros35_public"));
    sm35_backend_set_bot_policy(SM35_BOTS_PLAYERS);
    assert(sm35_backend_boot());
    ip = 0;
    assert(sm35_net_resolve("g21f12900-lp1.s.n.srv.nintendo.net", &ip));
    assert(sm35_local_match_active() == false);
    assert(ip == 0x7F000001u);  // 127.0.0.1 (host order)
    sm35_backend_shutdown();

    printf("  ok test_auto_fallback_and_policy\n");
}

static void test_community_nex_routing_allowlist(void) {
    sm35_backend_init();
    assert(sm35_backend_set_preset_target("community_nex", "127.0.0.1", 20000, 20001));
    assert(sm35_backend_select("community_nex"));
    assert(sm35_backend_boot());

    uint32_t ip = 0;
    assert(sm35_net_resolve("g21f12900-lp1.s.n.srv.nintendo.net", &ip));
    assert(ip == 0x7F000001u);
    assert(!sm35_net_resolve("example.com", &ip));

    uint16_t port = 443;
    bool use_tls = false;
    ip = 0x7F000001u;
    assert(sm35_net_map_connect(&ip, &port, &use_tls));
    assert(ip == 0x7F000001u);
    assert(port == 20000);
    assert(use_tls == true);

    port = 20001;
    use_tls = false;
    ip = 0x7F000001u;
    assert(sm35_net_map_connect(&ip, &port, &use_tls));
    assert(ip == 0x7F000001u);
    assert(port == 20001);
    assert(use_tls == true);

    port = 443;
    ip = 0x08080808u;
    assert(!sm35_net_map_connect(&ip, &port, &use_tls));

    sm35_backend_shutdown();
    printf("  ok test_community_nex_routing_allowlist\n");
}

static void test_embedded_server_start_stop_restart(void) {
    sm35_backend_init();
    assert(srv_selftest());
    assert(sm35_backend_select("local_bots"));
    sm35_backend_set_local_ports(0, 0);

    assert(sm35_backend_boot());
    uint16_t p1 = (uint16_t)g_cfg.port;
    uint16_t r1 = (uint16_t)g_cfg.relay_port;
    assert(p1 > 0 && r1 > 0);
    assert(tcp_can_connect_loopback(p1));
    assert(tcp_can_connect_loopback(r1));

    // Verify local mapping points 10.53.53.1 -> 127.0.0.1:p1 (plain) and 10.53.53.2 -> 127.0.0.1:r1 (plain).
    uint32_t ip = 0x0A353501u;
    uint16_t port = 443;
    bool use_tls = true;
    assert(sm35_net_map_connect(&ip, &port, &use_tls));
    assert(ip == 0x7F000001u && port == p1 && use_tls == false);

    ip = 0x0A353502u;
    port = 443;
    use_tls = true;
    assert(sm35_net_map_connect(&ip, &port, &use_tls));
    assert(ip == 0x7F000001u && port == r1 && use_tls == false);

    // Stop and confirm both ports are released cleanly.
    sm35_backend_shutdown();
    assert(!tcp_can_connect_loopback(p1));
    assert(!tcp_can_connect_loopback(r1));

    // Restart immediately on the exact same ports (zero EADDRINUSE leak).
    sm35_backend_set_local_ports(p1, r1);
    assert(sm35_backend_boot());
    assert((uint16_t)g_cfg.port == p1);
    assert((uint16_t)g_cfg.relay_port == r1);
    assert(tcp_can_connect_loopback(p1));
    assert(tcp_can_connect_loopback(r1));

    sm35_backend_shutdown();
    assert(!tcp_can_connect_loopback(p1));
    assert(!tcp_can_connect_loopback(r1));
    printf("  ok test_embedded_server_start_stop_restart\n");
}

static void test_login_token_format(void) {
    sm35_backend_init();
    const char *id = sm35_player_id();
    assert(id != NULL && strlen(id) == 32);
    uint64_t expected_pid = pid_of_id(id);
    assert(expected_pid != 0);

    char tok[256], want[256];
    uint64_t pid = 0;

    // local_bots: wait=0, no players=1
    assert(sm35_backend_select("local_bots"));
    assert(sm35_net_id_token(tok, sizeof tok, &pid));
    snprintf(want, sizeof want, "bros35-match;wait=0;id=%s", id);
    assert(strcmp(tok, want) == 0);
    assert(pid == expected_pid);

    // bros35_public (Auto, wait=45)
    assert(sm35_backend_select("bros35_public"));
    sm35_backend_set_bot_policy(SM35_BOTS_AUTO);
    sm35_backend_set_match_wait(45);
    pid = 0;
    assert(sm35_net_id_token(tok, sizeof tok, &pid));
    snprintf(want, sizeof want, "bros35-match;wait=45;id=%s", id);
    assert(strcmp(tok, want) == 0);
    assert(pid == expected_pid);

    // bros35_public (Players only, wait clamped to 300)
    sm35_backend_set_bot_policy(SM35_BOTS_PLAYERS);
    sm35_backend_set_match_wait(999);
    pid = 0;
    assert(sm35_net_id_token(tok, sizeof tok, &pid));
    snprintf(want, sizeof want, "bros35-match;wait=300;id=%s;players=1", id);
    assert(strcmp(tok, want) == 0);
    assert(pid == expected_pid);

    // community_nex: delegates to local JWT
    assert(sm35_backend_select("community_nex"));
    pid = 0;
    assert(sm35_net_id_token(tok, sizeof tok, &pid));
    assert(strcmp(tok, "test-local-jwt") == 0);
    assert(pid == 0x1122334455667788ull);

    sm35_backend_set_bot_policy(SM35_BOTS_AUTO);
    sm35_backend_set_match_wait(30);
    printf("  ok test_login_token_format\n");
}

static void test_embedded_server_drains_active_client(void) {
    sm35_backend_init();
    assert(sm35_backend_select("local_bots"));
    sm35_backend_set_local_ports(0, 0);
    assert(sm35_backend_boot());
    uint16_t p1 = (uint16_t)g_cfg.port;
    uint16_t r1 = (uint16_t)g_cfg.relay_port;

    // Keep an idle TCP client connected so conn_thread blocks inside recv() waiting for HTTP upgrade.
    int cli = socket(AF_INET, SOCK_STREAM, 0);
    assert(cli >= 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(p1);
    a.sin_addr.s_addr = htonl(0x7F000001u);
    assert(connect(cli, (struct sockaddr *)&a, sizeof a) == 0);
    usleep(30000);

    // Shutdown must wake/close the client socket and drain conn_thread promptly.
    sm35_backend_shutdown();
    char b = 0;
    ssize_t n = recv(cli, &b, 1, 0);
    assert(n <= 0);
    close(cli);

    // Restart cleanly on the exact same ports.
    sm35_backend_set_local_ports(p1, r1);
    assert(sm35_backend_boot());
    assert(tcp_can_connect_loopback(p1));
    assert(tcp_can_connect_loopback(r1));
    sm35_backend_shutdown();
    printf("  ok test_embedded_server_drains_active_client\n");
}

static void test_nexwire_ws_length_bounds(void) {
    static const uint8_t kWrap[10] = {0x82, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t kMsb[10]  = {0x82, 0x7F, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    static const uint8_t kBig[10]  = {0x82, 0x7F, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01};
    const uint8_t *bad[] = {kWrap, kMsb, kBig};
    for (size_t i = 0; i < 3; i++) {
        WsReader r;
        ws_reader_init(&r, false);
        ws_reader_feed(&r, bad[i], 10);
        int op = 0;
        const uint8_t *d = NULL;
        size_t n = 0;
        assert(!ws_reader_next(&r, &op, &d, &n));
        ws_reader_free(&r);
    }

    // Valid masked 2-byte binary frame ("hi").
    uint8_t valid[8] = {0x82, 0x82, 0x11, 0x22, 0x33, 0x44, (uint8_t)('h' ^ 0x11), (uint8_t)('i' ^ 0x22)};
    WsReader r;
    ws_reader_init(&r, false);
    ws_reader_feed(&r, valid, sizeof valid);
    int op = 0;
    const uint8_t *d = NULL;
    size_t n = 0;
    assert(ws_reader_next(&r, &op, &d, &n));
    assert(op == 2 && n == 2 && memcmp(d, "hi", 2) == 0);
    ws_reader_free(&r);
    printf("  ok test_nexwire_ws_length_bounds\n");
}

static void test_tls_trust_copy_and_cache_clearing(void) {
    sm35_backend_init();
    char ini_path[320];
    snprintf(ini_path, sizeof ini_path, "%s/sm35_servers_cache.ini", g_test_data_root);
    write_text(ini_path,
               "[server.pinned_nex]\n"
               "proto=nex_tls\n"
               "host=127.0.0.1\n"
               "port=20000\n"
               "relay_port=20001\n"
               "eagle_host=127.0.0.3\n"
               "tls_trust=pin\n"
               "tls_pin=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
               "\n"
               "[server.ca_nex]\n"
               "proto=nex_tls\n"
               "host=127.0.0.1\n"
               "port=20000\n"
               "tls_trust=local-ca\n"
               "tls_ca=/tmp/test-sm35-ca.pem\n");

    assert(sm35_backend_load_presets(ini_path) == 2);

    // SPKI pin copied into caller buffer under lock.
    assert(sm35_backend_select("pinned_nex"));
    assert(sm35_backend_boot());
    assert(sm35_net_dest_allowed(0x7F000001u));
    assert(sm35_net_dest_allowed(0x7F000003u));
    uint8_t pin[32] = {0};
    bool has_pin = false;
    char ca[128] = {0};
    assert(sm35_net_tls_trust(pin, &has_pin, ca, sizeof ca) == NET_TRUST_PIN);
    assert(has_pin == true);
    assert(pin[0] == 0x01 && pin[1] == 0x23 && pin[31] == 0xef);
    assert(ca[0] == 0);

    // sm35_backend_select() clears cached target state (nex/eagle IPs and pin validity).
    assert(sm35_backend_select("pinned_nex"));
    assert(!sm35_net_dest_allowed(0x7F000001u));
    assert(!sm35_net_dest_allowed(0x7F000003u));
    has_pin = true;
    assert(sm35_net_tls_trust(pin, &has_pin, ca, sizeof ca) == NET_TRUST_PIN);
    assert(has_pin == false);

    // Local CA path copied into caller buffer under lock.
    assert(sm35_backend_select("ca_nex"));
    assert(sm35_backend_boot());
    assert(sm35_net_tls_trust(pin, &has_pin, ca, sizeof ca) == NET_TRUST_LOCAL_CA);
    assert(has_pin == false);
    assert(strcmp(ca, "/tmp/test-sm35-ca.pem") == 0);
    sm35_backend_shutdown();

    // Custom host getter copies under lock and setter clears remote cached target state.
    assert(sm35_backend_select("bros35_custom"));
    sm35_backend_set_bot_policy(SM35_BOTS_PLAYERS);
    sm35_backend_set_custom_host("127.0.0.1:42400");
    char host_buf[128] = {0};
    assert(sm35_backend_get_custom_host(host_buf, sizeof host_buf) == true);
    assert(strcmp(host_buf, "127.0.0.1:42400") == 0);
    assert(sm35_backend_boot());
    uint32_t ip = 0;
    assert(sm35_net_resolve("g21f12900-lp1.s.n.srv.nintendo.net", &ip));
    assert(ip == 0x7F000001u);
    assert(sm35_net_dest_allowed(0x7F000001u));
    assert(sm35_net_is_relay_target(0x7F000001u, 42401));

    sm35_backend_set_custom_host("127.0.0.2:43000");
    assert(sm35_backend_get_custom_host(host_buf, sizeof host_buf) == true);
    assert(strcmp(host_buf, "127.0.0.2:43000") == 0);
    assert(!sm35_net_dest_allowed(0x7F000001u));
    assert(!sm35_net_is_relay_target(0x7F000001u, 42401));

    // Empty custom host returns false and NUL-terminates caller buffer.
    sm35_backend_set_custom_host("");
    assert(sm35_backend_get_custom_host(host_buf, sizeof host_buf) == false);
    assert(host_buf[0] == 0);

    sm35_backend_set_bot_policy(SM35_BOTS_AUTO);
    sm35_backend_shutdown();
    sm35_backend_load_presets("/tmp/nonexistent-sm35-servers-12345.ini");
    printf("  ok test_tls_trust_copy_and_cache_clearing\n");
}

int main(void) {
    char tmpl[] = "/tmp/test_sm35_backend_XXXXXX";
    assert(mkdtemp(tmpl) != NULL);
    snprintf(g_test_data_root, sizeof g_test_data_root, "%s", tmpl);

    test_builtin_presets();
    test_ini_presets_parsing_and_edge_cases();
    test_auto_fallback_and_policy();
    test_community_nex_routing_allowlist();
    test_embedded_server_start_stop_restart();
    test_login_token_format();
    test_embedded_server_drains_active_client();
    test_nexwire_ws_length_bounds();
    test_tls_trust_copy_and_cache_clearing();

    // Clean up temp files created during tests.
    char cmd[360];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_test_data_root);
    (void)system(cmd);

    printf("sm35 backend: all pass\n");
    return 0;
}
