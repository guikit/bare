#include "guikit/bare/wc_presenter.hpp"
#include "keel/math.h"
#include "keel/memory.h"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define GUIKIT_BARE_SIMD_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define GUIKIT_BARE_SIMD_SSE2 1
#endif

namespace guikit::bare {

#if defined(GUIKIT_BARE_WITH_HIGHWAY) && GUIKIT_BARE_WITH_HIGHWAY
namespace detail {
void ConvertAbgrRowToBgraHwy(keel::u32* dst, const keel::u32* src, keel::usize count) noexcept;
void ConvertAbgrRowToRgbaHwy(keel::u32* dst, const keel::u32* src, keel::usize count) noexcept;
} // namespace detail
#endif

namespace {

enum class CursorPixel : keel::u8 {
    Transparent = 0,
    Outline = 1,
    Fill = 2
};

/// Hotspot offset and mask evaluator for built-in crisp outlined cursors.
struct CursorSample {
    keel::i32 hotX{0};
    keel::i32 hotY{0};
    keel::i32 w{16};
    keel::i32 h{16};
};

[[nodiscard]] constexpr CursorSample GetCursorMetrics(CursorType type) noexcept {
    switch (type) {
        case CursorType::Text:
            return CursorSample{7, 9, 15, 19};
        case CursorType::Crosshair:
            return CursorSample{9, 9, 19, 19};
        case CursorType::ResizeEW:
        case CursorType::ResizeCol:
            return CursorSample{9, 5, 19, 11};
        case CursorType::ResizeNS:
        case CursorType::ResizeRow:
            return CursorSample{5, 9, 11, 19};
        case CursorType::ResizeNWSE:
        case CursorType::ResizeNESW:
            return CursorSample{8, 8, 17, 17};
        case CursorType::Move:
            return CursorSample{9, 9, 19, 19};
        case CursorType::Pointer:
        case CursorType::Grab:
        case CursorType::Grabbing:
            return CursorSample{5, 1, 16, 19};
        default:
            return CursorSample{0, 0, 14, 20};
    }
}

[[nodiscard]] CursorPixel SampleArrowMask(keel::i32 x, keel::i32 y) noexcept {
    static constexpr const char* kArrow[20] = {
        "X.............",
        "XX............",
        "XOX...........",
        "XOOX..........",
        "XOOOX.........",
        "XOOOOX........",
        "XOOOOOX.......",
        "XOOOOOOX......",
        "XOOOOOOOX.....",
        "XOOOOOOOOX....",
        "XOOOOOOOOOX...",
        "XOOOOOXXXXXX..",
        "XOOXOOX.......",
        "XOX.XOOX......",
        "XX..XOOX......",
        "X....XOOX.....",
        ".....XOOX.....",
        "......XX......",
        "..............",
        ".............."
    };
    if (y < 0 || y >= 20 || x < 0 || x >= 14) return CursorPixel::Transparent;
    const char ch = kArrow[y][x];
    if (ch == 'X') return CursorPixel::Outline;
    if (ch == 'O') return CursorPixel::Fill;
    return CursorPixel::Transparent;
}

[[nodiscard]] CursorPixel SampleCursorMask(CursorType type, keel::i32 lx, keel::i32 ly) noexcept {
    const CursorSample m = GetCursorMetrics(type);
    if (lx < 0 || ly < 0 || lx >= m.w || ly >= m.h) return CursorPixel::Transparent;

    switch (type) {
        case CursorType::Hidden:
            return CursorPixel::Transparent;

        case CursorType::Text: {
            const keel::i32 dx = keel::abs(lx - 7);
            const bool isTopBar = (ly == 1 && dx <= 4);
            const bool isBotBar = (ly == 17 && dx <= 4);
            const bool isStem = (ly >= 1 && ly <= 17 && dx == 0);
            if (isTopBar || isBotBar || isStem) return CursorPixel::Fill;
            const bool outTop = (ly <= 2 && dx <= 5);
            const bool outBot = (ly >= 16 && dx <= 5);
            const bool outStem = (ly >= 1 && ly <= 17 && dx <= 1);
            if (outTop || outBot || outStem) return CursorPixel::Outline;
            return CursorPixel::Transparent;
        }

        case CursorType::Crosshair: {
            const keel::i32 dx = keel::abs(lx - 9);
            const keel::i32 dy = keel::abs(ly - 9);
            if ((dx == 0 && dy >= 2 && dy <= 7) || (dy == 0 && dx >= 2 && dx <= 7)) return CursorPixel::Fill;
            if ((dx <= 1 && dy >= 1 && dy <= 8) || (dy <= 1 && dx >= 1 && dx <= 8)) return CursorPixel::Outline;
            return CursorPixel::Transparent;
        }

        case CursorType::ResizeEW:
        case CursorType::ResizeCol: {
            const keel::i32 dy = keel::abs(ly - 5);
            const bool fill = (dy == 0 && lx >= 2 && lx <= 16) ||
                              (lx <= 5 && dy <= lx - 1 && lx >= 1) ||
                              (lx >= 13 && dy <= 17 - lx && lx <= 17);
            if (fill) return CursorPixel::Fill;
            const bool out = (dy <= 1 && lx >= 1 && lx <= 17) ||
                             (lx <= 6 && dy <= lx) ||
                             (lx >= 12 && dy <= 18 - lx);
            if (out) return CursorPixel::Outline;
            return CursorPixel::Transparent;
        }

        case CursorType::ResizeNS:
        case CursorType::ResizeRow: {
            const keel::i32 dx = keel::abs(lx - 5);
            const bool fill = (dx == 0 && ly >= 2 && ly <= 16) ||
                              (ly <= 5 && dx <= ly - 1 && ly >= 1) ||
                              (ly >= 13 && dx <= 17 - ly && ly <= 17);
            if (fill) return CursorPixel::Fill;
            const bool out = (dx <= 1 && ly >= 1 && ly <= 17) ||
                             (ly <= 6 && dx <= ly) ||
                             (ly >= 12 && dx <= 18 - ly);
            if (out) return CursorPixel::Outline;
            return CursorPixel::Transparent;
        }

        case CursorType::ResizeNWSE: {
            const keel::i32 d = keel::abs(lx - ly);
            if (lx >= 2 && lx <= 14 && ly >= 2 && ly <= 14 && d == 0) return CursorPixel::Fill;
            if ((lx >= 2 && lx <= 6 && ly == 2) || (ly >= 2 && ly <= 6 && lx == 2)) return CursorPixel::Fill;
            if ((lx >= 10 && lx <= 14 && ly == 14) || (ly >= 10 && ly <= 14 && lx == 14)) return CursorPixel::Fill;
            if (lx >= 1 && lx <= 15 && ly >= 1 && ly <= 15 && d <= 1) return CursorPixel::Outline;
            if ((lx >= 1 && lx <= 7 && ly <= 3) || (ly >= 1 && ly <= 7 && lx <= 3)) return CursorPixel::Outline;
            if ((lx >= 9 && lx <= 15 && ly >= 13) || (ly >= 9 && ly <= 15 && lx >= 13)) return CursorPixel::Outline;
            return CursorPixel::Transparent;
        }

        case CursorType::ResizeNESW:
            return SampleCursorMask(CursorType::ResizeNWSE, (m.w - 1) - lx, ly);

        case CursorType::Pointer:
        case CursorType::Grab:
        case CursorType::Grabbing: {
            static constexpr const char* kHand[19] = {
                "....XX..........",
                "...XOOX.........",
                "...XOOX.........",
                "...XOOX.........",
                "...XOOXXXX......",
                "...XOOXOOXXX....",
                "...XOOXOOXOOXX..",
                ".XXXOOXOOXOOXOX.",
                "XOOXOOOOOOOOOOOX",
                "XOOXOOOOOOOOOOOX",
                ".XOOOOOOOOOOOOOX",
                ".XOOOOOOOOOOOOOX",
                "..XOOOOOOOOOOOOX",
                "..XOOOOOOOOOOOX.",
                "...XOOOOOOOOOOX.",
                "...XOOOOOOOOOX..",
                "....XOOOOOOOX...",
                "....XXXXXXXXX...",
                "................"
            };
            const char ch = kHand[ly][lx];
            if (ch == 'X') return CursorPixel::Outline;
            if (ch == 'O') return CursorPixel::Fill;
            return CursorPixel::Transparent;
        }

        default:
            return SampleArrowMask(lx, ly);
    }
}

[[nodiscard]] inline keel::u32 EncodeAbgrToFb(
    const keel::bare::FramebufferInfo& fb,
    keel::u32 abgrPremul
) noexcept {
    // Framebuffer pixel is opaque RGB extracted from premultiplied ABGR8888
    const keel::u32 r = abgrPremul & 0xFFu;
    const keel::u32 g = (abgrPremul >> 8u) & 0xFFu;
    const keel::u32 b = (abgrPremul >> 16u) & 0xFFu;

    if (fb.format == keel::bare::PixelFormat::Bgra8888) {
        return 0xFF000000u | (r << 16u) | (g << 8u) | b;
    }
    if (fb.format == keel::bare::PixelFormat::Rgba8888) {
        return 0xFF000000u | (b << 16u) | (g << 8u) | r;
    }
    return fb.encode_rgb(keel::as<keel::u8>(r), keel::as<keel::u8>(g), keel::as<keel::u8>(b), 0xFFu);
}

inline void ConvertAbgrRowToBgra(keel::u32* dst, const keel::u32* src, keel::usize count) noexcept {
#if defined(GUIKIT_BARE_WITH_HIGHWAY) && GUIKIT_BARE_WITH_HIGHWAY
    detail::ConvertAbgrRowToBgraHwy(dst, src, count);
    return;
#else
    keel::usize i = 0u;
#if defined(GUIKIT_BARE_SIMD_NEON)
    const uint32x4_t maskG  = vdupq_n_u32(0x0000FF00u);
    const uint32x4_t maskRB = vdupq_n_u32(0x00FF00FFu);
    const uint32x4_t maskA  = vdupq_n_u32(0xFF000000u);
    for (; i + 4u <= count; i += 4u) {
        const uint32x4_t v = vld1q_u32(src + i);
        const uint32x4_t rb = vandq_u32(v, maskRB);
        const uint32x4_t swapped = vandq_u32(vorrq_u32(vshlq_n_u32(rb, 16), vshrq_n_u32(rb, 16)), maskRB);
        const uint32x4_t out = vorrq_u32(vorrq_u32(maskA, vandq_u32(v, maskG)), swapped);
        vst1q_u32(dst + i, out);
    }
#elif defined(GUIKIT_BARE_SIMD_SSE2)
    const __m128i maskG  = _mm_set1_epi32(0x0000FF00);
    const __m128i maskRB = _mm_set1_epi32(0x00FF00FF);
    const __m128i maskA  = _mm_set1_epi32(keel::as<keel::i32>(0xFF000000u));
    for (; i + 4u <= count; i += 4u) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const __m128i rb = _mm_and_si128(v, maskRB);
        const __m128i swapped = _mm_and_si128(_mm_or_si128(_mm_slli_epi32(rb, 16), _mm_srli_epi32(rb, 16)), maskRB);
        const __m128i out = _mm_or_si128(_mm_or_si128(maskA, _mm_and_si128(v, maskG)), swapped);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
    }
#endif
    for (; i < count; ++i) {
        const keel::u32 px = src[i];
        dst[i] = 0xFF000000u | ((px & 0xFFu) << 16u) | (px & 0x0000FF00u) | ((px >> 16u) & 0xFFu);
    }
#endif
}

inline void WriteRowSequentialWc(keel::u8* dst, const keel::u32* src, keel::usize pixelCount) noexcept {
    const keel::usize totalBytes = pixelCount * 4u;
    keel::usize off = 0u;
    if ((reinterpret_cast<keel::usize>(dst) & 7u) == 0u &&
        (reinterpret_cast<keel::usize>(src) & 7u) == 0u) {
        const auto* src64 = reinterpret_cast<const keel::u64*>(src);
        auto* dst64 = reinterpret_cast<volatile keel::u64*>(dst);
        const keel::usize qwords = totalBytes / 8u;
        for (keel::usize i = 0u; i < qwords; ++i) {
            dst64[i] = src64[i];
        }
        off = qwords * 8u;
    }
    if (off < totalBytes) {
        const keel::usize pStart = off / 4u;
        auto* dst32 = reinterpret_cast<volatile keel::u32*>(dst);
        for (keel::usize i = pStart; i < pixelCount; ++i) {
            dst32[i] = src[i];
        }
    }
}

} // namespace

void BareWcPresenter::Attach(const keel::bare::FramebufferInfo& fbInfo, keel::MutByteRef vramWc) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    m_display = nullptr;
    m_flipCount = 0u;
    m_fb = fbInfo;
    m_vram = vramWc;
    m_hasDrawnCursor = false;
    m_lastDrawnCursorRect = {};
    m_frontSurface.clear();
    m_frontW = 0u;
    m_frontH = 0u;
    m_hasFrontSurface = false;
    if (m_fb.width > 0u) {
        m_stagingRow.resize(keel::as<keel::usize>(m_fb.width) + 4u, 0u);
        m_cursorX = keel::as<keel::i32>(m_fb.width / 2u);
        m_cursorY = keel::as<keel::i32>(m_fb.height / 2u);
    }
    m_desiredCursorPacked.store(PackCursorPos(m_cursorX, m_cursorY), keel::MemoryOrder::Release);
    m_cursorMovePending.store(false, keel::MemoryOrder::Release);
}

void BareWcPresenter::AttachDisplay(keel::bare::DisplayDriver& display) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    if (m_display != &display) {
        m_flipCount = 0u;
    }
    m_display = &display;
    m_fb = display.display_fb_info();
    m_vram = display.display_scanout_bytes();
    m_hasDrawnCursor = false;
    m_lastDrawnCursorRect = {};
    m_frontSurface.clear();
    m_frontW = 0u;
    m_frontH = 0u;
    m_hasFrontSurface = false;
    if (m_fb.width > 0u) {
        m_stagingRow.resize(keel::as<keel::usize>(m_fb.width) + 4u, 0u);
        m_cursorX = keel::as<keel::i32>(m_fb.width / 2u);
        m_cursorY = keel::as<keel::i32>(m_fb.height / 2u);
    }
    m_desiredCursorPacked.store(PackCursorPos(m_cursorX, m_cursorY), keel::MemoryOrder::Release);
    m_cursorMovePending.store(false, keel::MemoryOrder::Release);
}

void BareWcPresenter::Detach() noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    m_display = nullptr;
    m_flipCount = 0u;
    m_fb = {};
    m_vram = {};
    m_frontSurface.clear();
    m_frontW = 0u;
    m_frontH = 0u;
    m_hasFrontSurface = false;
    m_hasDrawnCursor = false;
    m_lastDrawnCursorRect = {};
    m_cursorMovePending.store(false, keel::MemoryOrder::Release);
}

void BareWcPresenter::Clear(Color bgColor) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    if (m_display != nullptr) {
        m_fb = m_display->display_fb_info();
        m_vram = m_display->display_scanout_bytes();
    }
    if (!IsAttachedLocked() || m_fb.width == 0u || m_fb.height == 0u) {
        return;
    }
    const keel::usize widthPx = keel::as<keel::usize>(m_fb.width);
    const keel::usize totalPx = widthPx * keel::as<keel::usize>(m_fb.height);
    if (m_stagingRow.size() < widthPx) {
        m_stagingRow.resize(widthPx + 4u, 0u);
    }

    // Mirror cleared background into committed front surface so real-time cursor moves are safe before Frame 1.
    const keel::u32 bgAbgr =
        0xFF000000u |
        (keel::as<keel::u32>(bgColor.b) << 16u) |
        (keel::as<keel::u32>(bgColor.g) << 8u) |
        keel::as<keel::u32>(bgColor.r);
    if (m_frontSurface.size() != totalPx) {
        m_frontSurface.resize(totalPx, bgAbgr);
    }
    keel::u32* frontPtr = m_frontSurface.data();
    for (keel::usize i = 0u; i < totalPx; ++i) {
        frontPtr[i] = bgAbgr;
    }
    m_frontW = m_fb.width;
    m_frontH = m_fb.height;
    m_hasFrontSurface = true;

    const keel::u32 fbPx = m_fb.encode_rgb(bgColor.r, bgColor.g, bgColor.b, 255u);
    keel::u32* stage = m_stagingRow.data();
    for (keel::usize x = 0u; x < widthPx; ++x) {
        stage[x] = fbPx;
    }
    const keel::usize rowBytes = widthPx * 4u;
    for (keel::u32 y = 0u; y < m_fb.height; ++y) {
        const keel::usize byteOff = keel::as<keel::usize>(y) * m_fb.pitch_bytes;
        if (byteOff + rowBytes <= m_vram.size()) {
            WriteRowSequentialWc(m_vram.data() + byteOff, stage, widthPx);
        }
    }
    if (m_display != nullptr) {
        if (m_display->display_caps().has_page_flip && m_display->scanout_count() > 1u) {
            if (m_display->flip_scanout(m_display->back_scanout_index(), false).is_ok()) {
                ++m_flipCount;
            }
            m_fb = m_display->display_fb_info();
            m_vram = m_display->display_scanout_bytes();
        } else {
            m_display->display_flush_full();
        }
    }
    m_hasDrawnCursor = false;
    m_lastDrawnCursorRect = {};
}

BareWcPresenter::IntRect BareWcPresenter::CursorBoundsLocked(keel::i32 x, keel::i32 y, CursorType type) const noexcept {
    if (type == CursorType::Hidden || !m_fb.is_valid()) {
        return IntRect{};
    }
    const CursorSample m = GetCursorMetrics(type);
    const keel::f32 s = keel::clamp(m_cursorScale, 1.0f, 2.5f);
    const keel::i32 sw = keel::min(64, keel::max(1, keel::round_i32(keel::as<keel::f32>(m.w) * s)));
    const keel::i32 sh = keel::min(64, keel::max(1, keel::round_i32(keel::as<keel::f32>(m.h) * s)));
    const keel::i32 sHotX = keel::clamp(keel::round_i32(keel::as<keel::f32>(m.hotX) * s), 0, sw - 1);
    const keel::i32 sHotY = keel::clamp(keel::round_i32(keel::as<keel::f32>(m.hotY) * s), 0, sh - 1);
    return IntRect{
        keel::max(0, x - sHotX),
        keel::max(0, y - sHotY),
        keel::min(keel::as<keel::i32>(m_fb.width), x - sHotX + sw),
        keel::min(keel::as<keel::i32>(m_fb.height), y - sHotY + sh)
    };
}

void BareWcPresenter::FlushRectLocked(IntRect rect, bool notifyDisplay) noexcept {
    if (m_display != nullptr) {
        m_fb = m_display->display_fb_info();
        m_vram = m_display->display_scanout_bytes();
    }
    if (!IsAttachedLocked() || !m_hasFrontSurface || m_frontW == 0u || m_frontH == 0u) return;

    const keel::u32* srcAbgr = m_frontSurface.data();
    const keel::u32 srcW = m_frontW;
    const keel::u32 srcH = m_frontH;
    const keel::u32 srcStride = m_frontW;

    const keel::i32 maxW = keel::min(keel::as<keel::i32>(m_fb.width), keel::as<keel::i32>(srcW));
    const keel::i32 maxH = keel::min(keel::as<keel::i32>(m_fb.height), keel::as<keel::i32>(srcH));
    // Align X to 2-pixel (8-byte) boundaries for sequential 64-bit WC writes
    const keel::i32 x0 = keel::max(0, rect.x0 & ~1);
    const keel::i32 x1 = keel::min(maxW, (rect.x1 + 1) & ~1);
    const keel::i32 y0 = keel::max(0, rect.y0);
    const keel::i32 y1 = keel::min(maxH, rect.y1);
    if (x0 >= x1 || y0 >= y1) return;

    const keel::usize spanPx = keel::as<keel::usize>(x1 - x0);
    if (m_stagingRow.size() < spanPx) {
        m_stagingRow.resize(spanPx + 4u, 0u);
    }

    const bool drawCur = !m_hwCursorEnabled && m_cursorVisible && (m_cursorType != CursorType::Hidden);
    const CursorSample curM = GetCursorMetrics(m_cursorType);
    const keel::f32 curScale = keel::clamp(m_cursorScale, 1.0f, 2.5f);
    const keel::i32 curSw = keel::min(64, keel::max(1, keel::round_i32(keel::as<keel::f32>(curM.w) * curScale)));
    const keel::i32 curSh = keel::min(64, keel::max(1, keel::round_i32(keel::as<keel::f32>(curM.h) * curScale)));
    const keel::i32 curHotX = keel::clamp(keel::round_i32(keel::as<keel::f32>(curM.hotX) * curScale), 0, curSw - 1);
    const keel::i32 curHotY = keel::clamp(keel::round_i32(keel::as<keel::f32>(curM.hotY) * curScale), 0, curSh - 1);
    const keel::i32 curX0 = m_cursorX - curHotX;
    const keel::i32 curY0 = m_cursorY - curHotY;
    const keel::u32 curOutlineFb = m_fb.encode_rgb(12u, 14u, 18u, 255u);
    const keel::u32 curFillFb = m_fb.encode_rgb(252u, 252u, 255u, 255u);

    keel::u32* stage = m_stagingRow.data();
    for (keel::i32 y = y0; y < y1; ++y) {
        const keel::u32* srcRow = srcAbgr + keel::as<keel::usize>(y) * srcStride + x0;
        if (m_fb.format == keel::bare::PixelFormat::Bgra8888) {
            ConvertAbgrRowToBgra(stage, srcRow, spanPx);
        } else if (m_fb.format == keel::bare::PixelFormat::Rgba8888) {
#if defined(GUIKIT_BARE_WITH_HIGHWAY) && GUIKIT_BARE_WITH_HIGHWAY
            detail::ConvertAbgrRowToRgbaHwy(stage, srcRow, spanPx);
#else
            for (keel::usize i = 0u; i < spanPx; ++i) {
                stage[i] = srcRow[i] | 0xFF000000u;
            }
#endif
        } else {
            for (keel::usize i = 0u; i < spanPx; ++i) {
                stage[i] = EncodeAbgrToFb(m_fb, srcRow[i]);
            }
        }

        if (drawCur && y >= curY0 && y < curY0 + curSh) {
            const keel::i32 ly = keel::clamp(keel::as<keel::i32>(keel::as<keel::f32>(y - curY0) / curScale), 0, curM.h - 1);
            const keel::i32 ovX0 = keel::max(x0, curX0);
            const keel::i32 ovX1 = keel::min(x1, curX0 + curSw);
            for (keel::i32 x = ovX0; x < ovX1; ++x) {
                const keel::i32 lx = keel::clamp(keel::as<keel::i32>(keel::as<keel::f32>(x - curX0) / curScale), 0, curM.w - 1);
                const CursorPixel cp = SampleCursorMask(m_cursorType, lx, ly);
                if (cp == CursorPixel::Outline) {
                    stage[x - x0] = curOutlineFb;
                } else if (cp == CursorPixel::Fill) {
                    stage[x - x0] = curFillFb;
                }
            }
        }

        const keel::usize byteOff = keel::as<keel::usize>(y) * m_fb.pitch_bytes + keel::as<keel::usize>(x0) * 4u;
        if (byteOff + spanPx * 4u <= m_vram.size()) {
            WriteRowSequentialWc(m_vram.data() + byteOff, stage, spanPx);
        }
    }
    m_pixelsFlushed += keel::as<keel::u64>(spanPx) * keel::as<keel::u64>(y1 - y0);
    if (notifyDisplay && m_display != nullptr) {
        m_display->display_flush_rect(
            keel::as<keel::u32>(x0),
            keel::as<keel::u32>(y0),
            keel::as<keel::u32>(x1 - x0),
            keel::as<keel::u32>(y1 - y0)
        );
    }
}

void BareWcPresenter::Present(
    const keel::u32* srcAbgr,
    keel::u32 srcW,
    keel::u32 srcH,
    keel::u32 srcStride,
    keel::ArrayRef<Rect> dirtyRects,
    bool fullRepaint,
    keel::f32 dirtyRectScale,
    bool waitVsync
) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    if (m_display != nullptr) {
        m_fb = m_display->display_fb_info();
        m_vram = m_display->display_scanout_bytes();
    }
    if (!IsAttachedLocked() || !srcAbgr || srcW == 0u || srcH == 0u || srcStride < srcW) return;

    const keel::u32 copyW = keel::min(m_fb.width, srcW);
    const keel::u32 copyH = keel::min(m_fb.height, srcH);
    const keel::usize frontPixels = keel::as<keel::usize>(copyW) * keel::as<keel::usize>(copyH);
    if (!m_hasFrontSurface || m_frontW != copyW || m_frontH != copyH || m_frontSurface.size() != frontPixels) {
        m_frontSurface.resize(frontPixels, 0u);
        m_frontW = copyW;
        m_frontH = copyH;
        m_hasFrontSurface = true;
        fullRepaint = true;
    }

    auto copyRectToFront = [&](IntRect r) noexcept {
        const keel::i32 x0 = keel::max(0, r.x0);
        const keel::i32 y0 = keel::max(0, r.y0);
        const keel::i32 x1 = keel::min(keel::as<keel::i32>(copyW), r.x1);
        const keel::i32 y1 = keel::min(keel::as<keel::i32>(copyH), r.y1);
        if (x0 >= x1 || y0 >= y1) return;
        const keel::usize rowBytes = keel::as<keel::usize>(x1 - x0) * sizeof(keel::u32);
        for (keel::i32 y = y0; y < y1; ++y) {
            keel::mem_copy(
                m_frontSurface.data() + keel::as<keel::usize>(y) * m_frontW + x0,
                srcAbgr + keel::as<keel::usize>(y) * srcStride + x0,
                rowBytes
            );
        }
    };

    if (m_cursorMovePending.exchange(false, keel::MemoryOrder::AcqRel)) {
        const keel::u64 packed = m_desiredCursorPacked.load(keel::MemoryOrder::Acquire);
        m_cursorX = keel::clamp(UnpackCursorX(packed), 0, keel::as<keel::i32>(m_fb.width) - 1);
        m_cursorY = keel::clamp(UnpackCursorY(packed), 0, keel::as<keel::i32>(m_fb.height) - 1);
    }

    const IntRect newCurRect = (!m_hwCursorEnabled && m_cursorVisible) ? CursorBoundsLocked(m_cursorX, m_cursorY, m_cursorType) : IntRect{};

    if (fullRepaint || dirtyRects.empty()) {
        const IntRect fullRect{0, 0, keel::as<keel::i32>(copyW), keel::as<keel::i32>(copyH)};
        copyRectToFront(fullRect);
        FlushRectLocked(fullRect, false);
        if (m_display != nullptr) {
            if (m_display->display_caps().has_page_flip && m_display->scanout_count() > 1u) {
                if (m_display->flip_scanout(m_display->back_scanout_index(), waitVsync).is_ok()) {
                    ++m_flipCount;
                }
                m_fb = m_display->display_fb_info();
                m_vram = m_display->display_scanout_bytes();
            } else {
                m_display->display_flush_full();
            }
        }
    } else {
        auto rectContains = [](IntRect outer, IntRect inner) noexcept -> bool {
            return inner.Empty() ||
                   (outer.x0 <= inner.x0 && outer.y0 <= inner.y0 &&
                    outer.x1 >= inner.x1 && outer.y1 >= inner.y1);
        };
        const keel::f32 scale = (dirtyRectScale > 0.01f) ? dirtyRectScale : 1.0f;
        const keel::i32 maxW = keel::as<keel::i32>(copyW);
        const keel::i32 maxH = keel::as<keel::i32>(copyH);
        bool oldCurCovered = !m_hasDrawnCursor || m_lastDrawnCursorRect.Empty();
        bool newCurCovered = newCurRect.Empty();

        for (keel::usize i = 0u; i < dirtyRects.size(); ++i) {
            const Rect& r = dirtyRects[i];
            if (r.w <= 0.0f || r.h <= 0.0f) continue;
            const keel::i32 rx0 = keel::floor_i32(r.x * scale) - 2;
            const keel::i32 ry0 = keel::floor_i32(r.y * scale) - 2;
            const keel::i32 rx1 = keel::ceil_i32(r.Right() * scale) + 2;
            const keel::i32 ry1 = keel::ceil_i32(r.Bottom() * scale) + 2;
            const IntRect expRect{
                keel::max(0, rx0 & ~1),
                keel::max(0, ry0),
                keel::min(maxW, (rx1 + 1) & ~1),
                keel::min(maxH, ry1)
            };
            copyRectToFront(expRect);
            if (!oldCurCovered && rectContains(expRect, m_lastDrawnCursorRect)) {
                oldCurCovered = true;
            }
            if (!newCurCovered && rectContains(expRect, newCurRect)) {
                newCurCovered = true;
            }
        }

        // Skip redundant cursor tile flushes when dirty rects already cover them.
        if (!oldCurCovered) {
            FlushRectLocked(m_lastDrawnCursorRect, true);
        }
        for (keel::usize i = 0u; i < dirtyRects.size(); ++i) {
            const Rect& r = dirtyRects[i];
            if (r.w <= 0.0f || r.h <= 0.0f) continue;
            const keel::i32 rx0 = keel::floor_i32(r.x * scale) - 2;
            const keel::i32 ry0 = keel::floor_i32(r.y * scale) - 2;
            const keel::i32 rx1 = keel::ceil_i32(r.Right() * scale) + 2;
            const keel::i32 ry1 = keel::ceil_i32(r.Bottom() * scale) + 2;
            FlushRectLocked(IntRect{rx0, ry0, rx1, ry1}, true);
        }
        if (!newCurCovered) {
            FlushRectLocked(newCurRect, true);
        }
    }

    m_lastDrawnCursorRect = newCurRect;
    m_hasDrawnCursor = !newCurRect.Empty();
    ++m_presentCount;

    if (m_cursorMovePending.exchange(false, keel::MemoryOrder::AcqRel)) {
        const keel::u64 packed = m_desiredCursorPacked.load(keel::MemoryOrder::Acquire);
        UpdateCursorLocked(UnpackCursorX(packed), UnpackCursorY(packed), m_cursorType, m_cursorVisible);
    }
}

void BareWcPresenter::UpdateCursorLocked(keel::i32 x, keel::i32 y, CursorType cursor, bool visible) noexcept {
    if (!IsAttachedLocked()) {
        m_cursorX = x;
        m_cursorY = y;
        m_cursorType = cursor;
        m_cursorVisible = visible;
        return;
    }

    const keel::i32 clampedX = keel::clamp(x, 0, keel::as<keel::i32>(m_fb.width) - 1);
    const keel::i32 clampedY = keel::clamp(y, 0, keel::as<keel::i32>(m_fb.height) - 1);
    if (clampedX == m_cursorX && clampedY == m_cursorY &&
        cursor == m_cursorType && visible == m_cursorVisible) {
        return;
    }

    const IntRect oldRect = m_hasDrawnCursor ? m_lastDrawnCursorRect : IntRect{};
    m_cursorX = clampedX;
    m_cursorY = clampedY;
    m_cursorType = cursor;
    m_cursorVisible = visible;

    if (m_hwCursorEnabled || !m_hasFrontSurface || m_frontW == 0u || m_frontH == 0u) {
        return;
    }

    const IntRect newRect = m_cursorVisible ? CursorBoundsLocked(m_cursorX, m_cursorY, m_cursorType) : IntRect{};
    if (!oldRect.Empty()) {
        FlushRectLocked(oldRect, true);
    }
    if (!newRect.Empty()) {
        FlushRectLocked(newRect, true);
    }
    m_lastDrawnCursorRect = newRect;
    m_hasDrawnCursor = !newRect.Empty();
    ++m_cursorFlushCount;
}

void BareWcPresenter::UpdateCursor(keel::i32 x, keel::i32 y, CursorType cursor, bool visible) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    const keel::i32 clampedX = (IsAttachedLocked() && m_fb.width > 0u)
        ? keel::clamp(x, 0, keel::as<keel::i32>(m_fb.width) - 1)
        : x;
    const keel::i32 clampedY = (IsAttachedLocked() && m_fb.height > 0u)
        ? keel::clamp(y, 0, keel::as<keel::i32>(m_fb.height) - 1)
        : y;
    m_desiredCursorPacked.store(PackCursorPos(clampedX, clampedY), keel::MemoryOrder::Release);
    m_cursorMovePending.store(false, keel::MemoryOrder::Release);
    UpdateCursorLocked(x, y, cursor, visible);
}

void BareWcPresenter::SetHardwareCursorEnabled(bool enabled) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    if (m_hwCursorEnabled == enabled) {
        return;
    }
    const IntRect oldRect = (!m_hwCursorEnabled && m_hasDrawnCursor) ? m_lastDrawnCursorRect : IntRect{};
    m_hwCursorEnabled = enabled;
    m_hasDrawnCursor = false;
    m_lastDrawnCursorRect = {};
    if (enabled && !oldRect.Empty()) {
        FlushRectLocked(oldRect, true);
    }
}

void BareWcPresenter::SetCursorScale(keel::f32 dpiScale) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    const keel::f32 clamped = keel::clamp(dpiScale, 1.0f, 2.5f);
    if (clamped == m_cursorScale) {
        return;
    }
    const IntRect oldRect = (!m_hwCursorEnabled && m_hasDrawnCursor) ? m_lastDrawnCursorRect : IntRect{};
    m_cursorScale = clamped;
    if (!m_hwCursorEnabled && m_hasFrontSurface && m_frontW > 0u && m_frontH > 0u) {
        if (!oldRect.Empty()) {
            FlushRectLocked(oldRect, true);
        }
        const IntRect newRect = m_cursorVisible ? CursorBoundsLocked(m_cursorX, m_cursorY, m_cursorType) : IntRect{};
        if (!newRect.Empty()) {
            FlushRectLocked(newRect, true);
        }
        m_lastDrawnCursorRect = newRect;
        m_hasDrawnCursor = !newRect.Empty();
    }
}

void BareWcPresenter::RasterizeCursorBgra64(
    CursorType type,
    keel::u32* outBgra64x64,
    keel::u32& outHotX,
    keel::u32& outHotY,
    keel::f32 dpiScale
) noexcept {
    outHotX = 0u;
    outHotY = 0u;
    if (!outBgra64x64) return;
    keel::mem_zero(outBgra64x64, 64u * 64u * sizeof(keel::u32));
    if (type == CursorType::Hidden) return;

    const CursorSample m = GetCursorMetrics(type);
    const keel::f32 s = keel::clamp(dpiScale, 1.0f, 2.5f);
    const keel::i32 sw = keel::min(64, keel::max(1, keel::round_i32(keel::as<keel::f32>(m.w) * s)));
    const keel::i32 sh = keel::min(64, keel::max(1, keel::round_i32(keel::as<keel::f32>(m.h) * s)));
    outHotX = keel::as<keel::u32>(keel::clamp(keel::round_i32(keel::as<keel::f32>(m.hotX) * s), 0, sw - 1));
    outHotY = keel::as<keel::u32>(keel::clamp(keel::round_i32(keel::as<keel::f32>(m.hotY) * s), 0, sh - 1));
    constexpr keel::u32 kOutlineBgra = 0xFF0C0E12u;
    constexpr keel::u32 kFillBgra = 0xFFFCFCFFu;
    for (keel::i32 y = 0; y < sh; ++y) {
        const keel::i32 sy = keel::clamp(keel::as<keel::i32>(keel::as<keel::f32>(y) / s), 0, m.h - 1);
        for (keel::i32 x = 0; x < sw; ++x) {
            const keel::i32 sx = keel::clamp(keel::as<keel::i32>(keel::as<keel::f32>(x) / s), 0, m.w - 1);
            const CursorPixel cp = SampleCursorMask(type, sx, sy);
            if (cp == CursorPixel::Outline) {
                outBgra64x64[keel::as<keel::usize>(y) * 64u + keel::as<keel::usize>(x)] = kOutlineBgra;
            } else if (cp == CursorPixel::Fill) {
                outBgra64x64[keel::as<keel::usize>(y) * 64u + keel::as<keel::usize>(x)] = kFillBgra;
            }
        }
    }
}

void BareWcPresenter::MoveCursor(keel::i32 x, keel::i32 y) noexcept {
    m_desiredCursorPacked.store(PackCursorPos(x, y), keel::MemoryOrder::Release);
    m_cursorMovePending.store(true, keel::MemoryOrder::Release);
    if (!m_lock.try_lock()) {
        return;
    }
    if (m_hwCursorEnabled) {
        keel::discard(m_cursorMovePending.exchange(false, keel::MemoryOrder::AcqRel));
        const keel::u64 packed = m_desiredCursorPacked.load(keel::MemoryOrder::Acquire);
        m_cursorX = IsAttachedLocked()
            ? keel::clamp(UnpackCursorX(packed), 0, keel::as<keel::i32>(m_fb.width) - 1)
            : UnpackCursorX(packed);
        m_cursorY = IsAttachedLocked()
            ? keel::clamp(UnpackCursorY(packed), 0, keel::as<keel::i32>(m_fb.height) - 1)
            : UnpackCursorY(packed);
        m_lock.unlock();
        return;
    }
    keel::discard(m_cursorMovePending.exchange(false, keel::MemoryOrder::AcqRel));
    const keel::u64 packed = m_desiredCursorPacked.load(keel::MemoryOrder::Acquire);
    UpdateCursorLocked(UnpackCursorX(packed), UnpackCursorY(packed), m_cursorType, m_cursorVisible);
    m_lock.unlock();
}

void BareWcPresenter::SetCursorShape(CursorType cursor, bool visible) noexcept {
    keel::LockGuard<keel::Mutex> guard(m_lock);
    m_cursorMovePending.store(false, keel::MemoryOrder::Release);
    const keel::u64 packed = m_desiredCursorPacked.load(keel::MemoryOrder::Acquire);
    UpdateCursorLocked(UnpackCursorX(packed), UnpackCursorY(packed), cursor, visible);
}

} // namespace guikit::bare
