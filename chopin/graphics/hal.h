// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "wire.h"
#include <android/hardware/graphics/mapper/4.0/IMapper.h>
#include <gralloctypes/Gralloc4.h>
#include <system/graphics.h>

namespace chopin {
namespace g4 = android::gralloc4;
namespace common = aidl::android::hardware::graphics::common;
using android::hardware::graphics::mapper::V4_0::IMapper;
using android::hardware::graphics::mapper::V4_0::Error;
using android::hardware::graphics::common::V1_2::PixelFormat;
using android::hardware::hidl_handle;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using Bytes = hidl_vec<uint8_t>;
using Info = IMapper::BufferDescriptorInfo;

static_assert(uint32_t(HAL_PIXEL_FORMAT_RGBA_8888) == RGBA &&
              uint32_t(HAL_PIXEL_FORMAT_RGBA_1010102) == RGB10 &&
              uint32_t(HAL_PIXEL_FORMAT_YCbCr_420_888) == YUV420 &&
              uint32_t(HAL_PIXEL_FORMAT_YV12) == YV12);

inline bool describe(const Info& info, Wire& w, Layout& l) {
    if (info.layerCount != 1 || info.reservedSize > maxReserved) return false;
    w = {};
    w.magic = Wire::tag;
    w.version = 1;
    w.desc = {info.width, info.height, uint32_t(info.format), uint32_t(info.reservedSize),
              info.usage};
    memcpy(w.name, info.name.c_str(), std::min(info.name.size(), sizeof(w.name) - 1));
    return layout(w.desc, l);
}
} // namespace chopin
