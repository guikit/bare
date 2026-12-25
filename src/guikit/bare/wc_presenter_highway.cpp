#if defined(GUIKIT_BARE_WITH_HIGHWAY) && GUIKIT_BARE_WITH_HIGHWAY

#include "keel/core.h"

#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "guikit/bare/wc_presenter_highway.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

HWY_BEFORE_NAMESPACE();
namespace guikit::bare::detail::HWY_NAMESPACE {

namespace hn = hwy::HWY_NAMESPACE;

void ConvertAbgrRowToBgraImpl(keel::u32* dst, const keel::u32* src, keel::usize count) {
    keel::usize i = 0u;
#if HWY_TARGET != HWY_SCALAR
    const hn::ScalableTag<keel::u32> d32;
    const keel::usize lanes = hn::Lanes(d32);
    const auto maskG = hn::Set(d32, 0x0000FF00u);
    const auto maskRB = hn::Set(d32, 0x00FF00FFu);
    const auto maskA = hn::Set(d32, 0xFF000000u);
    for (; i + lanes <= count; i += lanes) {
        const auto v = hn::LoadU(d32, src + i);
        const auto rb = hn::And(v, maskRB);
        const auto swapped = hn::And(hn::Or(hn::ShiftLeft<16>(rb), hn::ShiftRight<16>(rb)), maskRB);
        const auto out = hn::Or(hn::Or(maskA, hn::And(v, maskG)), swapped);
        hn::StoreU(out, d32, dst + i);
    }
#endif
    for (; i < count; ++i) {
        const keel::u32 px = src[i];
        dst[i] = 0xFF000000u | ((px & 0xFFu) << 16u) | (px & 0x0000FF00u) | ((px >> 16u) & 0xFFu);
    }
}

void ConvertAbgrRowToRgbaImpl(keel::u32* dst, const keel::u32* src, keel::usize count) {
    keel::usize i = 0u;
#if HWY_TARGET != HWY_SCALAR
    const hn::ScalableTag<keel::u32> d32;
    const keel::usize lanes = hn::Lanes(d32);
    const auto maskA = hn::Set(d32, 0xFF000000u);
    for (; i + lanes <= count; i += lanes) {
        hn::StoreU(hn::Or(hn::LoadU(d32, src + i), maskA), d32, dst + i);
    }
#endif
    for (; i < count; ++i) {
        dst[i] = src[i] | 0xFF000000u;
    }
}

} // namespace guikit::bare::detail::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace guikit::bare::detail {
namespace {
HWY_EXPORT(ConvertAbgrRowToBgraImpl);
HWY_EXPORT(ConvertAbgrRowToRgbaImpl);
} // namespace

void ConvertAbgrRowToBgraHwy(keel::u32* dst, const keel::u32* src, keel::usize count) noexcept {
    HWY_DYNAMIC_DISPATCH(ConvertAbgrRowToBgraImpl)(dst, src, count);
}

void ConvertAbgrRowToRgbaHwy(keel::u32* dst, const keel::u32* src, keel::usize count) noexcept {
    HWY_DYNAMIC_DISPATCH(ConvertAbgrRowToRgbaImpl)(dst, src, count);
}

} // namespace guikit::bare::detail
#endif // HWY_ONCE

#endif // GUIKIT_BARE_WITH_HIGHWAY
