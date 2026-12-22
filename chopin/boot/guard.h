// SPDX-License-Identifier: Apache-2.0
// Exact K10A PixelOS A/B layouts. Reject another ROM layout or pending OTA.
#ifndef CHOPIN_BOOT_GUARD_H
#define CHOPIN_BOOT_GUARD_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>

enum slot_phase {
    HANDOFF_INCOMING, HANDOFF_FALLBACK, HANDOFF_ACTIVE, HANDOFF_CONTROL,
    HANDOFF_SELECTED, HANDOFF_SINGLE, HANDOFF_PERSISTENT_A, HANDOFF_A_SUCCESS_TRIES
};

struct slot_layout {
    uint8_t a, b;
    int active, current, ok_a;
};
static const struct slot_layout layouts[] = {
    [HANDOFF_INCOMING]        = {0x0f, 0x9e, 0, 0, 0},
    [HANDOFF_FALLBACK]        = {0x0e, 0xef, 1, 0, 0},
    [HANDOFF_ACTIVE]          = {0x9e, 0xef, 1, 0, 1},
    [HANDOFF_CONTROL]         = {0x9e, 0x9f, 1, 1, 1},
    // Android's SetActiveBootSlot keeps successful_boot intact. Only the
    // subsequent one-attempt record clears A's previous success bit.
    [HANDOFF_SELECTED]        = {0xef, 0x9e, 0, 1, 1},
    [HANDOFF_SINGLE]          = {0x1f, 0x9e, 0, 1, 0},
    [HANDOFF_PERSISTENT_A]    = {0x9f, 0x9e, 0, 0, 1},
    [HANDOFF_A_SUCCESS_TRIES] = {0xef, 0x9e, 0, 0, 1},
};

static inline bool exact_record(const uint8_t raw[32], enum slot_phase phase)
{
    if ((unsigned)phase>=sizeof(layouts)/sizeof(layouts[0])) return false;
    uint32_t saved;
    memcpy(&saved,raw+28,4);
    return (!memcmp(raw,"_a\0\0",4) || !memcmp(raw,"_b\0\0",4)) &&
        !memcmp(raw+4,"BCAB\1\2\0\0",8) &&
        raw[12]==layouts[phase].a && raw[14]==layouts[phase].b &&
        !raw[13] && !raw[15] && !memcmp(raw+16,(uint8_t[12]){0},12) &&
        saved==(uint32_t)crc32(0,raw,28);
}

static inline bool single_attempt(uint8_t raw[32])
{
    if (!exact_record(raw,HANDOFF_SELECTED)) return false;
    raw[12]=layouts[HANDOFF_SINGLE].a;
    uint32_t crc=(uint32_t)crc32(0,raw,28);
    memcpy(raw+28,&crc,4);
    return exact_record(raw,HANDOFF_SINGLE);
}

static inline bool ready_sample(const char *line,int now,int expected,unsigned *count)
{
    int active,stopping,samples,last,zones,peak,cell,limit,level,max_chip,max_cell;
    char extra;
    if (sscanf(line,"active=%d stopping=%d samples=%d last=%d zones=%d peak=%d cell=%d "
               "limit=%d level=%d max_chip=%d max_cell=%d %c",
               &active,&stopping,&samples,&last,&zones,&peak,&cell,&limit,&level,
               &max_chip,&max_cell,&extra)!=11) return false;
    if (active!=expected || stopping!=0 || samples<10 || last<=0 || last>now || now-last>=10 ||
        zones!=17 || (limit!=600 && limit!=0) ||
        (limit && (peak<=0 || peak>=117000 || cell<=0 || cell>=limit)) ||
        level<0 || level>100 || max_chip<peak || max_cell<cell) return false;
    *count=(unsigned)samples;
    return true;
}

static inline bool no_containers(const char *text)
{
    unsigned total,kb;
    int end=0;
    if (sscanf(text,"{\"total\":%u,\"ram_total_kb\":%u,\"running\":[]}%n",&total,&kb,&end)!=2 ||
        !end || !kb) return false;
    return text[end]=='\0' || !strcmp(text+end,"\n");
}

static inline bool scan_valid(const char *text)
{
    const char *prefix="power=1 isolated=0 pins=3 gates=15 ";
    const char *left=strstr(text,"left=7,1,4352,");
    const char *right=strstr(text,"right=7,1,4352,");
    int l,lt,r,rt;
    return !strncmp(text,prefix,strlen(prefix)) &&
        strstr(text,"height=2400 samples=100 ") && strstr(text,"corners owned=1 verified=1") &&
        left && right && sscanf(left,"left=7,1,4352,%d,%d",&l,&lt)==2 &&
        sscanf(right,"right=7,1,4352,%d,%d",&r,&rt)==2 &&
        l>=50 && l<=100 && r>=50 && r<=100 && lt>0 && rt>0;
}
#endif
