// SPDX-License-Identifier: GPL-2.0-only
#include "../chopin/chopin-scp-wire.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    u8 pkt[K10A_PACKET_BYTES];
    /* 100 Hz accelerometer configuration, compared with vendor CRC32. */
    k10a_nano_config(pkt,1,1,false,102400);
    assert(!memcmp(pkt+30,"\xf8\xac\x4b\x6a",4));
    k10a_nano_config(pkt,2,1,true,102400);
    assert(!memcmp(pkt+30,"\xa6\x32\xb2\xea",4));
    k10a_nano_config(pkt,3,1,true,102400);
    assert(!memcmp(pkt+30,"\x2a\xf3\x85\xa3",4));
    assert(K10A_FIFO_BYTES==0xfffc8);
    u32 pos=0,count=0;
    do {
        assert(k10a_fifo_valid(pos,0,K10A_FIFO_BYTES));
        assert(!k10a_fifo_valid(pos+1,0,K10A_FIFO_BYTES));
        assert(!k10a_fifo_valid(0,pos+7,K10A_FIFO_BYTES));
        assert(!k10a_fifo_valid(pos,0,0xfffd8));
        pos=k10a_next(pos);
        assert(++count<=23830);
    } while (pos);
    assert(count==23830);
    assert(!k10a_fifo_valid(0,K10A_FIFO_BYTES,K10A_FIFO_BYTES));
    assert(!k10a_fifo_valid(0,0,0));
    printf("3 packet vectors, %u FIFO positions, alignment and wrap passed\n",count);
}
