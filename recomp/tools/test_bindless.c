// Unit tests for NVN bindless texture handle gathering (runtime/nvn/bindless.h)
// usage: make test-bindless
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvn/bindless.h"

static int failures;
#define CHECK(name, cond) \
    do { if (!(cond)) { printf("FAIL %s: %s (line %d)\n", name, #cond, __LINE__); failures++; return; } } while (0)

static void test_bindless_gather_dedup_and_cap(void) {
    // Non-indexed vertex stream: stride 16, handle at offset 4.
    // 12 vertices carrying zeros, duplicates, and 10 distinct handles (> BINDLESS_SLOTS == 8).
    uint32_t raw[12][4];
    memset(raw, 0, sizeof(raw));
    uint32_t seq[12] = {0, 0x101, 0x102, 0x101, 0, 0x103, 0x104, 0x105, 0x106, 0x107, 0x108, 0x109};
    for (int i = 0; i < 12; i++) raw[i][1] = seq[i];

    uint32_t out[BINDLESS_SLOTS];
    memset(out, 0xaa, sizeof(out));
    BlStream s = {.data = (const uint8_t *)raw, .size = sizeof(raw), .stride = 16, .div = 0, .off = 4};
    CmdRec r = {0};
    // non-indexed: first=0, count=12, base_inst=0, instances=1
    r.x[1] = 0;
    r.x[2] = 12;
    r.x[3] = 0;
    r.x[4] = 1;
    int overflow = bindless_gather(&r, false, &s, out);
    // Distinct non-zero in order: 101, 102, 103, 104, 105, 106, 107, 108, [overflow: 109]
    CHECK("non-indexed overflow == 1", overflow == 1);
    for (int i = 0; i < BINDLESS_SLOTS; i++) {
        CHECK("non-indexed slot value", out[i] == (uint32_t)(0x101 + i));
    }

    // Fewer distinct handles than BINDLESS_SLOTS: trailing slots zeroed.
    r.x[1] = 0;
    r.x[2] = 6;
    overflow = bindless_gather(&r, false, &s, out);
    CHECK("partial overflow == 0", overflow == 0);
    CHECK("partial slot 0", out[0] == 0x101);
    CHECK("partial slot 1", out[1] == 0x102);
    CHECK("partial slot 2", out[2] == 0x103);
    for (int i = 3; i < BINDLESS_SLOTS; i++) {
        CHECK("partial trailing zero", out[i] == 0);
    }

    // Indexed u16 draw with baseVertex = 1, covering 11 indices (10 distinct non-zero + dup + zero).
    uint16_t idx[11] = {0, 1, 2, 0, 4, 5, 6, 7, 8, 9, 10};
    // With baseVertex = 1: vertex ids = 1,2,3,1,5,6,7,8,9,10,11 -> handles 101,102,101,101,103,104,105,106,107,108,109
    CmdRec ri = {0};
    ri.x[1] = 1;  // u16
    ri.x[2] = 11;
    ri.x[3] = (uint64_t)(uintptr_t)idx;
    ri.x[4] = 1;  // baseVertex
    ri.x[5] = 0;  // baseInstance
    ri.x[6] = 1;  // instanceCount
    overflow = bindless_gather(&ri, true, &s, out);
    CHECK("indexed overflow == 1", overflow == 1);
    for (int i = 0; i < BINDLESS_SLOTS; i++) {
        CHECK("indexed slot value", out[i] == (uint32_t)(0x101 + i));
    }

    // Indexed u8 draw with negative baseVertex and zero handle skipping
    uint8_t idx8[4] = {1, 2, 3, 5};
    ri.x[1] = 0;  // u8
    ri.x[2] = 4;
    ri.x[3] = (uint64_t)(uintptr_t)idx8;
    ri.x[4] = (uint64_t)(int64_t)-1;  // ids = 0,1,2,4 -> handles 0, 101, 102, 0
    overflow = bindless_gather(&ri, true, &s, out);
    CHECK("u8 overflow == 0", overflow == 0);
    CHECK("u8 slot 0", out[0] == 0x101);
    CHECK("u8 slot 1", out[1] == 0x102);
    CHECK("u8 slot 2 zero", out[2] == 0);

    // Indexed u32 draw
    uint32_t idx32[3] = {5, 6, 7};
    ri.x[1] = 2;  // u32
    ri.x[2] = 3;
    ri.x[3] = (uint64_t)(uintptr_t)idx32;
    ri.x[4] = 0;
    overflow = bindless_gather(&ri, true, &s, out);
    CHECK("u32 overflow == 0", overflow == 0);
    CHECK("u32 slot 0", out[0] == 0x103);
    CHECK("u32 slot 1", out[1] == 0x104);
    CHECK("u32 slot 2", out[2] == 0x105);

    // NULL data returns 0 and zeroes out
    BlStream s_null = s;
    s_null.data = NULL;
    memset(out, 0x55, sizeof(out));
    CHECK("null data overflow == 0", bindless_gather(&r, false, &s_null, out) == 0);
    CHECK("null data zeroed", out[0] == 0 && out[BINDLESS_SLOTS - 1] == 0);
}

static void test_bindless_gather_instanced_divisor(void) {
    // 4 instances in buffer, stride 8, handle at offset 4.
    uint32_t inst_buf[4][2] = {
        {0, 0x201},
        {0, 0x202},
        {0, 0x203},
        {0, 0x204},
    };
    uint32_t out[BINDLESS_SLOTS];
    BlStream s = {.data = (const uint8_t *)inst_buf, .size = sizeof(inst_buf), .stride = 8, .div = 2, .off = 4};
    CmdRec r = {0};
    // non-indexed instanced: base_inst=2, instances=10 -> id = (2+i)/2 = 1,1,2,2,3,3,4,4,5,5 (4..5 out of bounds!)
    r.x[2] = 100;  // vertex count ignored when div > 0
    r.x[3] = 2;    // base_inst
    r.x[4] = 10;   // instances
    int overflow = bindless_gather(&r, false, &s, out);
    CHECK("instanced non-indexed overflow == 0", overflow == 0);
    CHECK("instanced non-indexed slot 0", out[0] == 0x202);
    CHECK("instanced non-indexed slot 1", out[1] == 0x203);
    CHECK("instanced non-indexed slot 2", out[2] == 0x204);
    CHECK("instanced non-indexed slot 3 zero (OOB skipped)", out[3] == 0);

    // Indexed instanced: base_inst=0, instances=4 -> id = 0,0,1,1
    CmdRec ri = {0};
    ri.x[2] = 6;
    ri.x[5] = 0;  // base_inst
    ri.x[6] = 4;  // instances
    overflow = bindless_gather(&ri, true, &s, out);
    CHECK("instanced indexed overflow == 0", overflow == 0);
    CHECK("instanced indexed slot 0", out[0] == 0x201);
    CHECK("instanced indexed slot 1", out[1] == 0x202);
    CHECK("instanced indexed slot 2 zero", out[2] == 0);

    // Tight size bound where off + 4 > size on the last element (size = 15 leaves bytes 12..14, not 12..15)
    BlStream s_tight = s;
    s_tight.size = 15;
    s_tight.div = 1;
    ri.x[5] = 0;
    ri.x[6] = 4;
    overflow = bindless_gather(&ri, true, &s_tight, out);
    CHECK("tight size overflow == 0", overflow == 0);
    CHECK("tight size slot 0", out[0] == 0x201);
    CHECK("tight size slot 1 zero (partial handle skipped)", out[1] == 0);
}

int main(void) {
    test_bindless_gather_dedup_and_cap();
    test_bindless_gather_instanced_divisor();
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("bindless: all pass\n");
    return 0;
}
