// Regression test: dispatch.c caches cleared by RT_ON_RESET across in-place game hot-swaps.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"

static const char *const k_test_sym = "_ZN2nn3mem17StandardAllocator10InitializeEPvmb";
static uint64_t g_fake_sym_addr = 0x7004111100ull;
static int g_lookup_calls;
static int g_fn_a_calls, g_fn_b_calls, g_ovr_smm2_calls, g_ovr_sm35_calls;
static GameKind g_active_kind = GAME_KIND_SMM2;

static void fake_fn_a(Cpu *c) { (void)c; g_fn_a_calls++; }
static void fake_fn_b(Cpu *c) { (void)c; g_fn_b_calls++; }
static void ovr_smm2(Cpu *c) { (void)c; g_ovr_smm2_calls++; }
static void ovr_sm35(Cpu *c) { (void)c; g_ovr_sm35_calls++; }

static uint64_t g_addrs_a[1] = {0x7000100000ull};
static GuestFn g_fns_a[1] = {fake_fn_a};
static uint64_t g_addrs_b[1] = {0x7000200000ull};
static GuestFn g_fns_b[1] = {fake_fn_b};
static uint64_t g_cnt = 1;
static GameLibTables g_tbl = {
    .abi = GAMELIB_ABI,
    .id = "test",
    .main_addrs = g_addrs_a,
    .sdk_addrs = g_addrs_a,
    .main_fns = g_fns_a,
    .sdk_fns = g_fns_a,
    .main_count = &g_cnt,
    .sdk_count = &g_cnt,
};

const GameLibTables *gamelib_tables(void) { return &g_tbl; }
uint64_t loader_find_symbol(const char *name) {
    if (strcmp(name, k_test_sym) == 0) {
        g_lookup_calls++;
        return g_fake_sym_addr;
    }
    return 0;
}
const char *loader_symbol_at(uint64_t addr, uint64_t *offset) {
    (void)addr;
    if (offset) *offset = 0;
    return "stub";
}
void fnprof_dump_ring(void) {}
Cpu *kernel_current_cpu(void) { return NULL; }
extern const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);
void plat_commit(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void plat_crash_handler_install(void) {}
void plat_fatal_notice(void) {}
uint64_t plat_now_ns(void) { return 0; }
void plat_print_backtrace(void) {}
int plat_protect(uint64_t addr, uint64_t size, int prot) { (void)addr; (void)size; (void)prot; return 0; }
const char *plat_symbol(uint64_t addr, uint64_t *offset) {
    (void)addr;
    if (offset) *offset = 0;
    return "plat";
}
const GameDescriptor *rt_active_game(void) {
    static const GameDescriptor d_smm2 = {.kind = GAME_KIND_SMM2, .id = "smm2"};
    static const GameDescriptor d_sm35 = {.kind = GAME_KIND_SM35, .id = "sm35"};
    return g_active_kind == GAME_KIND_SM35 ? &d_sm35 : &d_smm2;
}
void rt_unwind_point(void) {}
void usermods_note_crash(void) {}

// Keep empty HLE impl section linkable in standalone test binary.
HLE_FUNC("__dummy_test_hle__", dummy_hle) { (void)c; }

#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__)
extern const ResetFn __start_resets[], __stop_resets[];
#elif defined(_WIN32)
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

static void run_resets(void) {
    const ResetFn *s = __start_resets, *e = __stop_resets;
    __asm__("" : "+r"(s), "+r"(e));
    for (const ResetFn *p = s; p < e; p++)
        if (*p) (*p)();
}

int main(void) {
    dispatch_init();

    // 1. guest_sym caches across repeated calls within a single game boot.
    uint64_t a1 = guest_sym(k_test_sym);
    uint64_t a2 = guest_sym(k_test_sym);
    assert(a1 == 0x7004111100ull);
    assert(a2 == a1);
    assert(g_lookup_calls == 1);

    // 2. rt_host_fn_name reflects game A's function table.
    uint64_t off = 0;
    const char *n1 = rt_host_fn_name((uint64_t)(uintptr_t)fake_fn_a, &off);
    assert(n1 && strcmp(n1, "f_7000100000") == 0);

    // 3. Hot-swap: run RT_ON_RESET hooks, change symbol address and tables to game B.
    run_resets();
    g_fake_sym_addr = 0x7004222200ull;
    g_tbl.main_addrs = g_addrs_b;
    g_tbl.main_fns = g_fns_b;
    g_tbl.sdk_addrs = g_addrs_b;
    g_tbl.sdk_fns = g_fns_b;
    dispatch_init();

    uint64_t b1 = guest_sym(k_test_sym);
    assert(b1 == 0x7004222200ull);
    assert(g_lookup_calls == 2);

    const char *n2 = rt_host_fn_name((uint64_t)(uintptr_t)fake_fn_b, &off);
    assert(n2 && strcmp(n2, "f_7000200000") == 0);

    // 4. Thread-local dcache invalidates on dispatch_init() (g_dispatch_gen bump) at the same guest address.
    Cpu cpu = {0};
    static uint64_t shared_addrs[1] = {0x7000300000ull};
    g_tbl.main_addrs = shared_addrs;
    g_tbl.sdk_addrs = shared_addrs;
    g_tbl.main_fns = g_fns_a;
    g_tbl.sdk_fns = g_fns_a;
    g_fn_a_calls = g_fn_b_calls = 0;
    dispatch_init();
    cpu.pc = 0x7000300000ull;
    rt_dispatch(&cpu);
    assert(g_fn_a_calls == 1 && g_fn_b_calls == 0);
    g_tbl.main_fns = g_fns_b;
    g_tbl.sdk_fns = g_fns_b;
    dispatch_init();
    cpu.pc = 0x7000300000ull;
    rt_dispatch(&cpu);
    assert(g_fn_a_calls == 1 && g_fn_b_calls == 1);

    // 5. hle_override_for() scopes overrides strictly to the matching active game.
    uint64_t ovr_addr = 0x7000400000ull;
    hle_override_for(GAME_KIND_SMM2, ovr_addr, ovr_smm2, "ovr_smm2");
    hle_override_for(GAME_KIND_SM35, ovr_addr, ovr_sm35, "ovr_sm35");
    g_ovr_smm2_calls = g_ovr_sm35_calls = 0;
    g_active_kind = GAME_KIND_SMM2;
    cpu.pc = ovr_addr;
    rt_dispatch(&cpu);
    assert(g_ovr_smm2_calls == 1 && g_ovr_sm35_calls == 0);
    g_active_kind = GAME_KIND_SM35;
    cpu.pc = ovr_addr;
    rt_dispatch(&cpu);
    assert(g_ovr_smm2_calls == 1 && g_ovr_sm35_calls == 1);

    printf("dispatch reset: all pass\n");
    return 0;
}
