// Chopin MT6893, libcodec2_mtk_vdec.so (arm64), exact-build overlay.
// Local labels are virtual addresses relative to the beginning of the DSO.
.text
.org 0xe273
bm_tag:
.org 0x332fc
// The destructor has already stopped and joined the producer(s).
    mov x0, x19
    bl cancel_for_stop
.org 0x33950
cancel:
.org 0x33970
// x20 is saved/restored by cancel. Use it for the lock hand-off flag
// instead of keeping a pointer to this->mFetchLock.
    mov w20, w1
    ldr w8, [x0, #0x24]
    cmp w8, #1
    b.le reset
    adr x1, bm_tag
.org 0x339a4
reset:
    cbnz w20, take_fetch
    add x0, x19, #0x4c
    bl write_lock
    mov w8, #5
    str wzr, [x19, #0x190]
    str x8, [x19, #0x178]
    add x0, x19, #0x4c
    bl write_unlock
take_fetch:
    add x0, x19, #0x3e8
    nop
    bl lock
.org 0x33d64
// The original list disposal, notifications and mBufferLock release
// have finished. Only a pool replacement keeps the fetch lock.
    cbnz w20, keep_fetch
    add x0, x19, #0x3e8
    bl unlock
keep_fetch:
    ldr w8, [x19, #0x24]
    cmp w8, #1
    b.le cancel_done
    adr x1, bm_tag
.org 0x33da0
cancel_done:
.org 0x33f68
    bl cancel_for_swap
.org 0x33fd0
// setBuffersParams owns both mFetchLock and the configuration write
// lock here. Publish state 1 together with the new count and geometry.
// This is the normal post-cancel path (w24 = 1 at 0x33fc0).
    str w24, [x22, #0x190]
    mov x0, x25
    bl write_unlock
    add x0, x22, #0x3e8
    bl unlock
    b wake_fetch
cancel_for_stop:
    mov w1, wzr
    b cancel
cancel_for_swap:
    mov w1, #1
    b cancel
.rept 8
    nop
.endr
.org 0x34018
wake_fetch:
.org 0xfe880
lock:
.org 0xfe8a0
unlock:
.org 0xfea20
write_lock:
.org 0xfea30
write_unlock:
