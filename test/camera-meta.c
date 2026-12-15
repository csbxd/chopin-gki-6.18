// SPDX-License-Identifier: Apache-2.0
/* Gralloc-extra state round trip on a private empty camera buffer.
 * No camera service, pixels, or addresses are accessed or printed.
 */
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct handle;
typedef const struct handle *(*get_handle)(const AHardwareBuffer *);
typedef int (*extra)(const struct handle *, int, void *);
typedef int (*set_status)(void *, uint32_t, uint32_t);

int main(void)
{
    void *nw = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    void *ge = dlopen("/vendor/lib64/libgralloc_extra.so", RTLD_NOW | RTLD_LOCAL);
    if (!nw || !ge) return 2;
    get_handle handle = (get_handle)dlsym(nw, "AHardwareBuffer_getNativeHandle");
    extra query = (extra)dlsym(ge, "gralloc_extra_query");
    extra perform = (extra)dlsym(ge, "gralloc_extra_perform");
    set_status set = (set_status)dlsym(ge, "gralloc_extra_sf_set_status");
    if (!handle || !query || !perform || !set) return 3;
    AHardwareBuffer_Desc desc = {.width=640, .height=480, .layers=1,
        .format=AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420, .usage=0x20003};
    AHardwareBuffer *a = NULL, *b = NULL;
    if (AHardwareBuffer_allocate(&desc, &a) || AHardwareBuffer_allocate(&desc, &b))
        return 4;
    uint32_t before[16]={0}, saved[16]={0}, value[16]={0}, readback[16]={0}, other[16]={0};
    int get = query(handle(a), 100, before);
    int peer = query(handle(b), 100, saved);
    memcpy(value, before, sizeof(value));
    set(value, 1u, 0);
    if (!memcmp(value, before, sizeof(value))) set(value, 1u, 1u);
    int put = perform(handle(a), 100, value);
    int round_trip = !get && !put && memcmp(value, before, sizeof(value)) &&
        !query(handle(a), 100, readback) && !memcmp(readback, value, sizeof(value));
    int isolated = !peer && !query(handle(b), 100, other) && !memcmp(other, saved, sizeof(saved));
    int restored = !get && !put && !perform(handle(a), 100, before) &&
        !query(handle(a), 100, readback) && !memcmp(readback, before, sizeof(before));
    AHardwareBuffer_release(b);
    AHardwareBuffer_release(a);
    printf("{\"query\":%d,\"write\":%d,\"round_trip\":%d,\"isolated\":%d,\"restored\":%d}\n",
           get, put, round_trip, isolated, restored);
    return round_trip && isolated && restored ? 0 : 1;
}
