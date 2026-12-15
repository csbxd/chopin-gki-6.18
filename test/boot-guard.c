// SPDX-License-Identifier: Apache-2.0
#include "../chopin/boot/guard.h"
#include <assert.h>

static void fix_crc(uint8_t buf[32])
{
    uint32_t crc=(uint32_t)crc32(0,buf,28);
    memcpy(buf+28,&crc,4);
}

int main(void)
{
    assert(no_containers("{\"total\":2,\"ram_total_kb\":7718340,\"running\":[]}\n"));
    assert(!no_containers("{\"total\":2,\"ram_total_kb\":7718340,\"running\":[{}]}"));
    assert(!no_containers("{\"total\":2,\"ram_total_kb\":7718340,\"running\":[]"));
    assert(!no_containers("{\"total\":2,\"ram_total_kb\":7718340,\"running\":[]}junk"));
    for (int i=0;i<6;i++) {
        assert(layouts[i].ok_a==((layouts[i].a >> 7) && (layouts[i].a & 0x70)));
        assert((layouts[i].b & 0x80) && (layouts[i].b & 0x70));
        assert(layouts[i].active==((layouts[i].a & 15)<(layouts[i].b & 15)));
        uint8_t buf[32]="_a\0\0BCAB\1\2";
        buf[12]=layouts[i].a;
        buf[14]=layouts[i].b;
        fix_crc(buf);
        for (int j=0;j<6;j++) assert(exact_record(buf,j)==(i==j));
        for (int j=0;j<32;j++) {
            for (int k=0;k<8;k++) {
                uint8_t bad[32];
                memcpy(bad,buf,32);
                bad[j]^=(1u<<k);
                assert(!exact_record(bad,i));
                if (j<28) {
                    fix_crc(bad);
                    assert(!exact_record(bad,i));
                }
            }
        }
        assert(single_attempt(buf)==(i==HANDOFF_SELECTED));
        assert(exact_record(buf,i==HANDOFF_SELECTED ? HANDOFF_SINGLE : i));
    }
    const char *scan="power=1 isolated=0 pins=3 gates=15 dsi=0 mode=1 height=2400 samples=100 "
        "left=7,1,4352,100,1 right=7,1,4352,99,3\ncorners owned=1 verified=1\n";
    assert(scan_valid(scan));
    assert(scan_valid("power=1 isolated=0 pins=3 gates=15 height=2400 samples=100 "
                      "left=7,6,4352,98,4 right=7,6,4352,99,4\ncorners owned=1 verified=1\n"));
    assert(!scan_valid("power=1 isolated=0 pins=3 gates=15 height=2400 samples=100 "
                       "left=7,4,4352,98,4 right=7,5,4352,99,4\ncorners owned=1 verified=1\n"));
    assert(!scan_valid(scan+1));
    char bad[256];
    strcpy(bad,scan);
    strstr(bad,",99,3")[1]='0';
    assert(!scan_valid(bad));
    strcpy(bad,scan);
    strstr(bad,"verified=1")[9]='0';
    assert(!scan_valid(bad));
    unsigned count;
    int good[]={0,0,10,23,17,79999,439,450,11,80500,443};
    int reject[]={1,1,9,22,16,80000,440,451,10,71000,400};
    for (int test=-1;test<11;test++) {
        char buffer[512];
        int x[11];
        memcpy(x,good,sizeof(x));
        if (test>=0) x[test]=reject[test];
        snprintf(buffer,sizeof(buffer),"active=%d stopping=%d samples=%d last=%d zones=%d "
                 "peak=%d cell=%d limit=%d level=%d max_chip=%d max_cell=%d\n",
                 x[0],x[1],x[2],x[3],x[4],x[5],x[6],x[7],x[8],x[9],x[10]);
        assert(ready_sample(buffer,25,0,&count)==(test<0));
        if (test<0) {
            assert(count==10);
            assert(!ready_sample(buffer,22,0,&count));
            assert(!ready_sample(buffer,25,1,&count));
            strcat(buffer,"other");
            assert(!ready_sample(buffer,25,0,&count));
        }
    }
    puts("boot guard: six phases, 1536 bit errors and 1344 changed layouts, screen and sensor gates passed");
}
