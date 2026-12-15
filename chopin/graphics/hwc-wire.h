// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <hardware/gralloc.h>

// Private gralloc0 operations shared by this board's framebuffer and HWC.
enum { K10A_HAS_FENCES = 0x43480010, K10A_POST_CLIENT = 0x43480011 };
struct K10AClient {
    buffer_handle_t buffer;
    int acquire;
    int present;
};
