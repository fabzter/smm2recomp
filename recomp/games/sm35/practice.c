// Course Practice, the offline mode of Super Mario Bros. 35: the other modes (35-Player Battle, Special Battle,
// Coin Ranking) connect to a server (Nintendo's closed on 2021-03-31).
//
// Course Practice unlock and offline entry hooks ported from gminustwo/bros35 (MIT; see recomp/UPSTREAM.md).
// Spectating stubs remain weak here until Task 3 wires bots_client.c.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "../../runtime/hle.h"

static bool practice_offline_enabled(void) {
    // Task 4 adds g_settings.sm35_practice_offline; default true with env override until then.
    const char *v = getenv("RECOMP_SM35_PRACTICE_OFFLINE");
    if (!v || !*v) return true;
    return atoi(v) != 0;
}

// CourseData::IsUnlocked (games/sm35/patches.py): whether the course select shows a course as open. The game opens a
// course once it was reached in a 35-Player Battle (bit 1 of its save flag byte, `flags`); when offline practice is
// enabled, every course is open. The save's own flags stay as they are.
uint64_t rt_course_open(uint64_t flags) {
    if (!practice_offline_enabled()) return (flags >> 1) & 1;
    static int logged;
    if (!logged++)
        LOG("[sm35/practice] every course is open in Course Practice\n");
    return 1;
}

// The practice play manager's network state (games/sm35/patches.py): before each course the game waits for the
// network and logs in to its server, and without them it ends the game with a communication error. A practice game
// (mode 3, the only mode this manager runs) goes straight to playing the course: state 4, step 0, its timer reset.
int rt_practice_offline(uint64_t manager) {
    if (!practice_offline_enabled()) return 0;
    if (LD32(manager + 0x80) != 3) return 0;
    ST32(manager + 0x84, 4);
    ST32(manager + 0x88, 0);
    ST32(manager + 0xb0, 0);
    LOG("[sm35/practice] course start: playing offline (network check and server login skipped)\n");
    return 1;
}

// Weak spectating hooks invoked by games/sm35/patches.py; Task 3 overrides these in bots_client.c.
__attribute__((weak)) void rt_spectate_frame(Cpu *c) { (void)c; }
__attribute__((weak)) int rt_watch_choose(Cpu *c) { (void)c; return -1; }
