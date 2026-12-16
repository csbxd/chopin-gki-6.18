// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "hal.h"
#include <vector>

namespace chopin {

struct Mutable {
    int32_t dataspace, blend;
};
static_assert(sizeof(Mutable) <= page);
using Type = IMapper::MetadataType;
using Description = IMapper::MetadataTypeDescription;

inline const std::vector<Description>& metadataList() {
    using namespace android::gralloc4;
    static const std::vector<Description> list{
        {MetadataType_BufferId, "", true, false}, {MetadataType_Name, "", true, false},
        {MetadataType_Width, "", true, false}, {MetadataType_Height, "", true, false},
        {MetadataType_LayerCount, "", true, false},
        {MetadataType_PixelFormatRequested, "", true, false},
        {MetadataType_PixelFormatFourCC, "", true, false},
        {MetadataType_PixelFormatModifier, "", true, false},
        {MetadataType_Usage, "", true, false}, {MetadataType_AllocationSize, "", true, false},
        {MetadataType_ProtectedContent, "", true, false},
        {MetadataType_Compression, "", true, false}, {MetadataType_Interlaced, "", true, false},
        {MetadataType_ChromaSiting, "", true, false}, {MetadataType_PlaneLayouts, "", true, false},
        {MetadataType_Crop, "", true, false}, {MetadataType_Dataspace, "", true, true},
        {MetadataType_BlendMode, "", true, true},
        {MetadataType_Smpte2086, "", true, false}, {MetadataType_Cta861_3, "", true, false},
        {MetadataType_Smpte2094_40, "", true, false}, {MetadataType_Smpte2094_10, "", true, false},
    };
    return list;
}

inline std::vector<common::PlaneLayout> planes(const Descriptor& d, const Layout& l) {
    using namespace android::gralloc4;
    std::vector<common::PlaneLayout> v(semiPlanar(l) ? 2 : l.chromaStride ? 3 : 1);
    for (size_t i = 0; i < v.size(); ++i) {
        auto& p = v[i];
        p.offsetInBytes = i == 0 ? 0 : (i == 1 ? l.vOffset : l.uOffset);
        p.strideInBytes = i ? l.chromaStride : l.stride * l.bytes;
        p.totalSizeInBytes = p.strideInBytes * (i ? l.rows / 2 : l.rows);
        p.horizontalSubsampling = p.verticalSubsampling = i ? 2 : 1;
        p.widthInSamples = d.width / p.horizontalSubsampling;
        p.heightInSamples = d.height / p.verticalSubsampling;
        p.sampleIncrementInBits = l.bytes * 8;
        auto add = [&](const common::ExtendableType& type, int offset, int bits) {
            common::PlaneLayoutComponent component;
            component.type = type;
            component.offsetInBits = offset;
            component.sizeInBits = bits;
            p.components.push_back(component);
        };
        if (semiPlanar(l) && i) {
            p.sampleIncrementInBits = 16;
            add(PlaneLayoutComponentType_CR, 0, 8);
            add(PlaneLayoutComponentType_CB, 8, 8);
        } else if (l.chromaStride) {
            add(!i ? PlaneLayoutComponentType_Y :
                i == 1 ? PlaneLayoutComponentType_CR : PlaneLayoutComponentType_CB, 0, 8);
        } else if (d.format == BLOB) {
            add(PlaneLayoutComponentType_R, 0, 8);
        } else if (d.format == RGB565) {
            add(PlaneLayoutComponentType_R, 11, 5);
            add(PlaneLayoutComponentType_G, 5, 6);
            add(PlaneLayoutComponentType_B, 0, 5);
        } else {
            const int bits = d.format == FP16 ? 16 : d.format == RGB10 ? 10 : 8;
            add(PlaneLayoutComponentType_R, d.format == BGRA ? 2 * bits : 0, bits);
            add(PlaneLayoutComponentType_G, bits, bits);
            add(PlaneLayoutComponentType_B, d.format == BGRA ? 0 : 2 * bits, bits);
            if (d.format != RGBX && d.format != FLEX && d.format != RGB)
                add(PlaneLayoutComponentType_A, 3 * bits, d.format == RGB10 ? 2 : bits);
        }
    }
    return v;
}

inline Error encode(const Wire& w, const Layout& l, const Mutable& m, const Type& t, Bytes& bytes) {
    using namespace android::gralloc4;
    const auto& d = w.desc;
    int status;
    if (t == MetadataType_BufferId && w.id) status = encodeBufferId(w.id, &bytes);
    else if (t == MetadataType_Name) status = encodeName(w.name, &bytes);
    else if (t == MetadataType_Width) status = encodeWidth(d.width, &bytes);
    else if (t == MetadataType_Height) status = encodeHeight(d.height, &bytes);
    else if (t == MetadataType_LayerCount) status = encodeLayerCount(1, &bytes);
    else if (t == MetadataType_PixelFormatRequested)
        status = encodePixelFormatRequested(PixelFormat(d.format), &bytes);
    else if (t == MetadataType_PixelFormatFourCC) status = encodePixelFormatFourCC(l.fourcc, &bytes);
    else if (t == MetadataType_PixelFormatModifier) status = encodePixelFormatModifier(0, &bytes);
    else if (t == MetadataType_Usage) status = encodeUsage(d.usage, &bytes);
    else if (t == MetadataType_AllocationSize) status = encodeAllocationSize(l.total, &bytes);
    else if (t == MetadataType_ProtectedContent) status = encodeProtectedContent(0, &bytes);
    else if (t == MetadataType_Compression) status = encodeCompression(Compression_None, &bytes);
    else if (t == MetadataType_Interlaced) status = encodeInterlaced(Interlaced_None, &bytes);
    else if (t == MetadataType_ChromaSiting)
        status = encodeChromaSiting(l.chromaStride ? ChromaSiting_Unknown : ChromaSiting_None, &bytes);
    else if (t == MetadataType_PlaneLayouts) status = encodePlaneLayouts(planes(d, l), &bytes);
    else if (t == MetadataType_Crop) {
        common::Rect crop{};
        crop.right = d.width;
        crop.bottom = d.height;
        status = encodeCrop(std::vector<common::Rect>(semiPlanar(l) ? 2 : l.chromaStride ? 3 : 1, crop), &bytes);
    } else if (t == MetadataType_Dataspace) {
        status = encodeDataspace(common::Dataspace(__atomic_load_n(&m.dataspace, __ATOMIC_ACQUIRE)), &bytes);
    } else if (t == MetadataType_BlendMode) {
        status = encodeBlendMode(common::BlendMode(__atomic_load_n(&m.blend, __ATOMIC_ACQUIRE)), &bytes);
    } else if (t == MetadataType_Smpte2086) status = encodeSmpte2086({}, &bytes);
    else if (t == MetadataType_Cta861_3) status = encodeCta861_3({}, &bytes);
    else if (t == MetadataType_Smpte2094_40) status = encodeSmpte2094_40({}, &bytes);
    else if (t == MetadataType_Smpte2094_10) status = encodeSmpte2094_10({}, &bytes);
    else return Error::UNSUPPORTED;
    return status ? Error::BAD_VALUE : Error::NONE;
}

inline Error update(Mutable& m, const Type& t, const Bytes& data) {
    if (data.size() > 256) return Error::BAD_VALUE;
    if (t == g4::MetadataType_Dataspace) {
        common::Dataspace value;
        if (g4::decodeDataspace(data, &value)) return Error::BAD_VALUE;
        __atomic_store_n(&m.dataspace, int32_t(value), __ATOMIC_RELEASE);
    } else if (t == g4::MetadataType_BlendMode) {
        common::BlendMode value;
        if (g4::decodeBlendMode(data, &value)) return Error::BAD_VALUE;
        __atomic_store_n(&m.blend, int32_t(value), __ATOMIC_RELEASE);
    } else return Error::UNSUPPORTED;
    return Error::NONE;
}
} // namespace chopin
