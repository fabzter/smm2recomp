// SMM2 v3.0.3 in-game options hook (UIOptionMenuSeq) and runtime RomFS UI SFX.
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod.h"
#include "romfs_overlay.h"
#include "smm1/smm1_audio.h"
#include "../../../runtime/game_registry.h"
#include "../../../runtime/ui/ingame_options.h"

extern uint64_t renderer_present_count(void);

// Verified v3.0.3 UIOptionMenuSeq state functions (main_643.c)
#define OPT_SEQ_CAPPEAR    MAIN_ADDR(0x1848720ull)
#define OPT_SEQ_CDISP      MAIN_ADDR(0x1849180ull)
#define OPT_SEQ_CUPLOAD    MAIN_ADDR(0x1849700ull)
#define OPT_SEQ_CDISAPPEAR MAIN_ADDR(0x1849880ull)

// UIOptionMenuPage 15 button slots at page + 0x7b8 .. page + 0xa10 (stride 0x28)
#define OPT_PAGE_BTN_BASE  0x7b8ull
#define OPT_PAGE_BTN_STEP  0x28ull
#define OPT_PAGE_BTN_COUNT 15

#define OPT_MOVE_COOLDOWN_NS 45000000ull  // 45 ms between cursor-move chirps
#define OPT_STALE_FRAMES     5ull
#define OPT_UI_SFX_VOL       0.25f        // matched to SMM2 menu mix alongside smm1_audio SMM1_COSTUME_MIX

static atomic_bool g_opt_visible = false;
static atomic_uint_fast32_t g_opt_alpha_bits = 0;
static atomic_bool g_opt_ok_focused = false;
static atomic_uint_fast64_t g_opt_last_frame = 0;
static uint32_t g_appear_frames = 0;

static bool on_heap(uint64_t a) {
    return a >= HEAP_BASE && a < HEAP_BASE + HEAP_MAX - 0x2000ull && !(a & 7ull);
}

static bool trace_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("RECOMP_INGAME_OPT_TRACE");
        cached = (v && v[0] && strcmp(v, "0") != 0) ? 1 : 0;
    }
    return cached != 0;
}

static void publish_btn_state(bool visible, float alpha, bool ok_focused, uint64_t frame) {
    uint32_t bits = 0;
    memcpy(&bits, &alpha, sizeof(bits));
    atomic_store_explicit(&g_opt_alpha_bits, bits, memory_order_relaxed);
    atomic_store_explicit(&g_opt_ok_focused, ok_focused, memory_order_relaxed);
    atomic_store_explicit(&g_opt_last_frame, frame, memory_order_relaxed);
    atomic_store_explicit(&g_opt_visible, visible, memory_order_release);
}

static void read_guest_ascii(uint64_t addr, char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (addr < HEAP_BASE || addr + cap > HEAP_BASE + HEAP_MAX) return;
    for (size_t i = 0; i + 1 < cap; i++) {
        uint8_t ch = g8(addr + i);
        if (ch == 0) {
            out[i] = '\0';
            return;
        }
        out[i] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
    }
    out[cap - 1] = '\0';
}

static void ensure_sfx_preload_async(void);

static void opt_seq_cappear(Cpu *c) {
    ensure_sfx_preload_async();
    uint64_t self = c->x[0];
    uint32_t pre_sub = on_heap(self) ? g32(self + 0x280ull) : 0;
    guest_call_orig(c, OPT_SEQ_CAPPEAR);
    uint32_t sub = on_heap(self) ? g32(self + 0x280ull) : 0;
    if (pre_sub == 0) g_appear_frames = 0;
    g_appear_frames++;
    float alpha = (float)g_appear_frames / 10.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    publish_btn_state(true, alpha, false, renderer_present_count());
    if (trace_enabled()) {
        static uint32_t last_sub = ~0u;
        if (sub != last_sub) {
            last_sub = sub;
            LOG("[ingame-opt] cAppear sub=%u f=%u alpha=%.2f\n", sub, g_appear_frames, alpha);
        }
    }
}

static void opt_seq_cdisp(Cpu *c) {
    g_appear_frames = 0;
    uint64_t self = c->x[0];
    guest_call_orig(c, OPT_SEQ_CDISP);

    uint64_t now_frame = renderer_present_count();
    if (!on_heap(self)) {
        publish_btn_state(false, 0.0f, false, now_frame);
        return;
    }

    uint32_t sub = g32(self + 0x280ull);
    uint32_t exit_flags = g32(self + 0x294ull);
    uint8_t flags_290 = g8(self + 0x290ull);
    uint64_t page = g64(self + 0x288ull);
    bool interactive = (sub == 3 && exit_flags == 0 && (flags_290 & 2u) == 0 && on_heap(page));

    if (!interactive) {
        publish_btn_state(false, 0.0f, false, now_frame);
        if (trace_enabled()) {
            static uint32_t last_non = ~0u;
            uint32_t key = (sub & 0xffu) | ((exit_flags & 0xffu) << 8) | ((uint32_t)(flags_290 & 0xffu) << 16);
            if (key != last_non) {
                last_non = key;
                LOG("[ingame-opt] cDisp inactive sub=%u exit=0x%x f290=0x%x page=0x%llx\n",
                    sub, exit_flags, (unsigned)flags_290, (unsigned long long)page);
            }
        }
        return;
    }

    // Inspect CursorMgr slot 0 active controller + identify L_OKBtn_00 among UIOptionMenuPage's 15 button slots.
    uint64_t ctls[OPT_PAGE_BTN_COUNT];
    char names[OPT_PAGE_BTN_COUNT][32];
    memset(ctls, 0, sizeof(ctls));
    memset(names, 0, sizeof(names));

    uint64_t focused_ctl = 0;
    int exact_ok_slot = -1;
    int fallback_ok_slot = -1;
    bool ok_focused = false;
    bool own_focus = false;
    bool any_btn_ctl = false;

    for (int i = 0; i < OPT_PAGE_BTN_COUNT; i++) {
        uint64_t btn = g64(page + OPT_PAGE_BTN_BASE + (uint64_t)i * OPT_PAGE_BTN_STEP);
        if (!on_heap(btn)) continue;

        uint64_t ctl = g64(btn + 0x218ull);
        ctls[i] = ctl;
        if (on_heap(ctl)) {
            any_btn_ctl = true;
            if (!focused_ctl) {
                uint64_t mgr = g64(ctl + 0x18ull);
                if (on_heap(mgr)) {
                    uint32_t slot_cnt = g32(mgr + 0x18ull);
                    uint64_t slots_arr = g64(mgr + 0x20ull);
                    if (slot_cnt > 0 && slot_cnt <= 16 && on_heap(slots_arr)) {
                        uint64_t slot0 = g64(slots_arr);
                        if (on_heap(slot0)) focused_ctl = g64(slot0 + 0x10ull);
                    }
                }
            }
        }

        uint64_t lay = g64(btn + 0x58ull);
        uint64_t pane = on_heap(lay) ? g64(lay + 0x48ull) : 0;
        if (on_heap(pane)) {
            read_guest_ascii(pane + 0xb0ull, names[i], sizeof(names[i]));
            if (exact_ok_slot < 0 && strcmp(names[i], "L_OKBtn_00") == 0) exact_ok_slot = i;
            else if (fallback_ok_slot < 0 && strstr(names[i], "OK") != NULL) fallback_ok_slot = i;
        }
    }
    int ok_slot = exact_ok_slot >= 0 ? exact_ok_slot : fallback_ok_slot;

    if (on_heap(focused_ctl)) {
        for (int i = 0; i < OPT_PAGE_BTN_COUNT; i++) {
            if (ctls[i] == focused_ctl) {
                own_focus = true;
                if (i == ok_slot) ok_focused = true;
            }
        }
    }

    // If a child sub-dialog stole the CursorMgr focus away from UIOptionMenuPage's buttons, hide our button.
    bool visible = !(any_btn_ctl && on_heap(focused_ctl) && !own_focus);
    if (!visible) ok_focused = false;

    publish_btn_state(visible, visible ? 1.0f : 0.0f, ok_focused, now_frame);

    if (trace_enabled()) {
        static bool dumped_page = false;
        static uint64_t last_page = 0;
        static bool last_vis = false;
        static bool last_ok = false;
        static uint64_t last_fctl = 0;
        if (page != last_page) {
            last_page = page;
            dumped_page = false;
        }
        if (!dumped_page) {
            dumped_page = true;
            LOG("[ingame-opt] cDisp page=0x%llx ok_slot=%d focused_ctl=0x%llx own_focus=%d\n",
                (unsigned long long)page, ok_slot, (unsigned long long)focused_ctl, own_focus ? 1 : 0);
            for (int i = 0; i < OPT_PAGE_BTN_COUNT; i++) {
                uint64_t btn = g64(page + OPT_PAGE_BTN_BASE + (uint64_t)i * OPT_PAGE_BTN_STEP);
                if (btn) {
                    LOG("[ingame-opt]   slot[%2d] btn=0x%llx ctl=0x%llx pane=\"%s\"\n",
                        i, (unsigned long long)btn, (unsigned long long)ctls[i], names[i]);
                }
            }
        } else if (visible != last_vis || ok_focused != last_ok || focused_ctl != last_fctl) {
            LOG("[ingame-opt] cDisp state vis=%d ok_focused=%d own_focus=%d fctl=0x%llx\n",
                visible ? 1 : 0, ok_focused ? 1 : 0, own_focus ? 1 : 0, (unsigned long long)focused_ctl);
        }
        last_vis = visible;
        last_ok = ok_focused;
        last_fctl = focused_ctl;
    }
}

static void opt_seq_cupload(Cpu *c) {
    g_appear_frames = 0;
    publish_btn_state(false, 0.0f, false, 0);
    guest_call_orig(c, OPT_SEQ_CUPLOAD);
    publish_btn_state(false, 0.0f, false, 0);
}

static void opt_seq_cdisappear(Cpu *c) {
    g_appear_frames = 0;
    publish_btn_state(false, 0.0f, false, 0);
    guest_call_orig(c, OPT_SEQ_CDISAPPEAR);
    publish_btn_state(false, 0.0f, false, 0);
}

RT_ON_RESET(ingame_options_guest_reset) {
    g_appear_frames = 0;
    publish_btn_state(false, 0.0f, false, 0);
}

void smm2_ingame_option_btn_state(bool *visible, float *alpha, bool *ok_focused) {
    if (!rt_is_smm2()) {
        if (visible) *visible = false;
        if (alpha) *alpha = 0.0f;
        if (ok_focused) *ok_focused = false;
        return;
    }
    bool vis = atomic_load_explicit(&g_opt_visible, memory_order_acquire);
    uint64_t last_frame = atomic_load_explicit(&g_opt_last_frame, memory_order_relaxed);
    uint32_t bits = atomic_load_explicit(&g_opt_alpha_bits, memory_order_relaxed);
    bool ok = atomic_load_explicit(&g_opt_ok_focused, memory_order_relaxed);

    float a = 0.0f;
    memcpy(&a, &bits, sizeof(a));

    uint64_t cur = renderer_present_count();
    if (vis && (cur < last_frame || (cur - last_frame) > OPT_STALE_FRAMES)) {
        vis = false;
        a = 0.0f;
        ok = false;
    }
    if (visible) *visible = vis;
    if (alpha) *alpha = a;
    if (ok_focused) *ok_focused = ok;
}

// ---- Runtime RomFS BWAV UI SFX
typedef struct {
    bool in_option_window;
    const char *name;
} SfxSpec;

static const SfxSpec k_sfx_specs[] = {
    [UI_SFX_OPEN]    = {true,  "se_ui_common_decideoption"},
    [UI_SFX_CLOSE]   = {false, "se_ui_common_closebtn00"},
    [UI_SFX_MOVE]    = {false, "se_ui_common_cursor04_b"},
    [UI_SFX_CONFIRM] = {false, "se_ui_common_decide00"},
    [UI_SFX_TOGGLE]  = {false, "se_ui_common_smalldecide00"},
    [UI_SFX_TAB]     = {false, "se_ui_common_select_tabmove"},
    [UI_SFX_BACK]    = {false, "se_ui_common_cancel00"},
    [UI_SFX_DENY]    = {false, "se_ui_common_decide_invalid"},
};

static pthread_mutex_t g_sfx_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_sfx_loaded = false;
static bool g_sfx_preload_started = false;
static SPcm *g_sfx_pcm[sizeof(k_sfx_specs) / sizeof(k_sfx_specs[0])];
static uint64_t g_last_move_ns = 0;

static void ensure_sfx_loaded_locked(void) {
    if (g_sfx_loaded) return;

    RovBuf opt_bars = {0};
    RovBuf common_bars = {0};
    bool has_opt = rov_read_game("Sound/Resource/UICmn_OptionWindow.bars", &opt_bars);
    bool has_common = rov_read_game("Sound/Resource/CommonUI.bars", &common_bars);

    // If RomFS isn't ready yet, retry cleanly on the next call instead of latching empty.
    if (!has_opt && !has_common && !g_romfs_dir) return;

    for (size_t i = 1; i < sizeof(k_sfx_specs) / sizeof(k_sfx_specs[0]); i++) {
        const SfxSpec *sp = &k_sfx_specs[i];
        if (!sp->name) continue;
        const RovBuf *src = sp->in_option_window ? &opt_bars : &common_bars;
        if (src->d && src->n > 0) {
            g_sfx_pcm[i] = smm1_bars_sound(src->d, src->n, sp->name);
        }
    }

    rov_free(&opt_bars);
    rov_free(&common_bars);
    g_sfx_loaded = true;
}

static void *sfx_preload_worker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_sfx_mu);
    ensure_sfx_loaded_locked();
    pthread_mutex_unlock(&g_sfx_mu);
    return NULL;
}

static void ensure_sfx_preload_async(void) {
    pthread_mutex_lock(&g_sfx_mu);
    bool should_spawn = !g_sfx_loaded && !g_sfx_preload_started;
    if (should_spawn) g_sfx_preload_started = true;
    pthread_mutex_unlock(&g_sfx_mu);
    if (!should_spawn) return;

    pthread_t th;
    if (pthread_create(&th, NULL, sfx_preload_worker, NULL) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&g_sfx_mu);
        g_sfx_preload_started = false;
        pthread_mutex_unlock(&g_sfx_mu);
    }
}

void smm2_ui_sfx(int sfx) {
    if (!rt_is_smm2()) return;
    if (sfx <= UI_SFX_NONE || (size_t)sfx >= sizeof(k_sfx_specs) / sizeof(k_sfx_specs[0])) return;

    pthread_mutex_lock(&g_sfx_mu);
    ensure_sfx_loaded_locked();
    SPcm *pcm = g_sfx_pcm[sfx];
    if (pcm && sfx == UI_SFX_MOVE) {
        uint64_t now = plat_now_ns();
        if (g_last_move_ns != 0 && now >= g_last_move_ns && (now - g_last_move_ns) < OPT_MOVE_COOLDOWN_NS) {
            pcm = NULL;
        } else {
            g_last_move_ns = now;
        }
    }
    pthread_mutex_unlock(&g_sfx_mu);

    if (pcm) smm1_play_vol(pcm, OPT_UI_SFX_VOL);
}

__attribute__((constructor)) static void ingame_options_register(void) {
    hle_override(OPT_SEQ_CAPPEAR,    opt_seq_cappear,    "mod: UIOptionMenuSeq cAppear");
    hle_override(OPT_SEQ_CDISP,      opt_seq_cdisp,      "mod: UIOptionMenuSeq cDisp");
    hle_override(OPT_SEQ_CUPLOAD,    opt_seq_cupload,    "mod: UIOptionMenuSeq cUploadAttention");
    hle_override(OPT_SEQ_CDISAPPEAR, opt_seq_cdisappear, "mod: UIOptionMenuSeq cDisappear");
}
