// SPDX-License-Identifier: Apache-2.0
// Only the matched HWC uses these board-private operations.
#include "async-primary.h"
#include <cstdarg>

static chopin::AsyncPrimary copyQueue;

int k10aPerform(const gralloc_module_t* module, int op, ...) {
    auto* m = reinterpret_cast<const private_module_t*>(module);
    if (displayQueue.fd < 0 || !m || !m->framebuffer || !m->framebuffer->base ||
        m->info.xres != K10A_WIDTH || m->info.yres != K10A_HEIGHT ||
        m->info.bits_per_pixel != 32 || m->info.red.offset != 16 ||
        m->info.green.offset != 8 || m->info.blue.offset != 0 ||
        m->info.xoffset || m->info.yoffset || m->finfo.line_length != K10A_STRIDE ||
        m->finfo.smem_len < K10A_BYTES) return -ENODEV;
    if (op == K10A_HAS_FENCES) return copyQueue.start() ? 0 : -ENODEV;
    if (op != K10A_POST_CLIENT) return -ENOSYS;
    va_list args;
    va_start(args, op);
    K10AClient* client = va_arg(args, K10AClient*);
    va_end(args);
    if (!client) return -EINVAL;
    return copyQueue.submit(*client, reinterpret_cast<uint32_t*>(m->framebuffer->base));
}
