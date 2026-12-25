#pragma once

#include "guikit/core/geometry.hpp"
#include "guikit/graphics/color.hpp"
#include "guikit/input/input_types.hpp"
#include "keel/array.h"
#include "keel/atomic.h"
#include "keel/bare/gpu_hal.h"
#include "keel/core.h"
#include "keel/ref.h"
#include "keel/static_array.h"
#include "keel/sync.h"

namespace guikit::bare {

/// Write-Combining-safe dirty-rect framebuffer presenter with non-destructive software cursor.
///
/// Converts `ABGR8888_Premul` RAM backbuffer pixels to `keel::bare::FramebufferInfo`
/// (`Bgra8888`, `Rgba8888`, or `BitMask`) using 64-bit sequential writes (`volatile keel::u64*`)
/// and NEVER reads from Write-Combining VRAM.
class BareWcPresenter {
public:
    static constexpr keel::i32 kCursorBoxSize = 24;

    BareWcPresenter() noexcept = default;

    /// Configures target framebuffer metadata and WC VRAM mapping.
    void Attach(const keel::bare::FramebufferInfo& fbInfo, keel::MutByteRef vramWc) noexcept;
    /// Attaches a unified `keel::bare::DisplayDriver` (supports single- and multi-buffer flip/flush).
    void AttachDisplay(keel::bare::DisplayDriver& display) noexcept;
    void Detach() noexcept;

    [[nodiscard]] keel::bare::DisplayDriver* AttachedDisplay() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_display;
    }

    [[nodiscard]] bool IsAttached() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return IsAttachedLocked();
    }
    [[nodiscard]] keel::u32 Width() const noexcept { return m_fb.width; }
    [[nodiscard]] keel::u32 Height() const noexcept { return m_fb.height; }
    [[nodiscard]] const keel::bare::FramebufferInfo& FramebufferInfo() const noexcept { return m_fb; }

    /// Fills the entire attached WC framebuffer with a solid opaque background color.
    void Clear(Color bgColor) noexcept;

    /// Flushes dirty rectangles (in logical dp scaled by `dirtyRectScale` -> physical pixels)
    /// from `srcAbgr` into WC VRAM with software cursor overlay.
    void Present(
        const keel::u32* srcAbgr,
        keel::u32 srcW,
        keel::u32 srcH,
        keel::u32 srcStride,
        keel::ArrayRef<Rect> dirtyRects,
        bool fullRepaint,
        keel::f32 dirtyRectScale = 1.0f,
        bool waitVsync = true
    ) noexcept;

    /// Updates cursor position/shape/visibility and immediately repaints ONLY old + new cursor rects
    /// from the committed RAM front surface when no full UI frame occurred.
    void UpdateCursor(keel::i32 x, keel::i32 y, CursorType cursor, bool visible = true) noexcept;

    /// Enables or disables software cursor compositing (disable when using a hardware cursor plane).
    void SetHardwareCursorEnabled(bool enabled) noexcept;
    [[nodiscard]] bool IsHardwareCursorEnabled() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_hwCursorEnabled;
    }

    /// Sets cursor DPI scale factor (clamped to `[1.0f, 2.5f]`) for software and 64x64 hardware cursors.
    void SetCursorScale(keel::f32 dpiScale) noexcept;

    /// Rasterizes a built-in outlined cursor shape into a 64x64 BGRA8888 buffer (for VirtIO-GPU cursorq).
    static void RasterizeCursorBgra64(
        CursorType type,
        keel::u32* outBgra64x64,
        keel::u32& outHotX,
        keel::u32& outHotY,
        keel::f32 dpiScale = 1.0f
    ) noexcept;

    /// Moves the software cursor while preserving its active shape and visibility.
    void MoveCursor(keel::i32 x, keel::i32 y) noexcept;

    /// Updates cursor shape and visibility while preserving the real-time cursor position.
    void SetCursorShape(CursorType cursor, bool visible = true) noexcept;

    [[nodiscard]] keel::i32 CursorX() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        if (m_cursorMovePending.load(keel::MemoryOrder::Acquire)) {
            const keel::i32 dx = UnpackCursorX(m_desiredCursorPacked.load(keel::MemoryOrder::Acquire));
            return (IsAttachedLocked() && m_fb.width > 0u)
                ? keel::clamp(dx, 0, keel::as<keel::i32>(m_fb.width) - 1)
                : dx;
        }
        return m_cursorX;
    }
    [[nodiscard]] keel::i32 CursorY() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        if (m_cursorMovePending.load(keel::MemoryOrder::Acquire)) {
            const keel::i32 dy = UnpackCursorY(m_desiredCursorPacked.load(keel::MemoryOrder::Acquire));
            return (IsAttachedLocked() && m_fb.height > 0u)
                ? keel::clamp(dy, 0, keel::as<keel::i32>(m_fb.height) - 1)
                : dy;
        }
        return m_cursorY;
    }
    [[nodiscard]] CursorType ActiveCursor() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_cursorType;
    }
    [[nodiscard]] bool IsCursorVisible() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_cursorVisible;
    }

    [[nodiscard]] keel::u64 PresentCount() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_presentCount;
    }
    [[nodiscard]] keel::u64 FlipCount() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_flipCount;
    }
    [[nodiscard]] keel::u64 CursorFlushCount() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_cursorFlushCount;
    }
    [[nodiscard]] keel::u64 PixelsFlushed() const noexcept {
        keel::LockGuard<keel::Mutex> guard(m_lock);
        return m_pixelsFlushed;
    }

private:
    struct IntRect {
        keel::i32 x0{0};
        keel::i32 y0{0};
        keel::i32 x1{0};
        keel::i32 y1{0};

        [[nodiscard]] constexpr bool Empty() const noexcept { return x0 >= x1 || y0 >= y1; }
    };

    [[nodiscard]] bool IsAttachedLocked() const noexcept {
        if (m_display != nullptr) {
            return m_display->display_fb_info().is_valid() && !m_display->display_scanout_bytes().empty();
        }
        return m_fb.is_valid() && !m_vram.empty();
    }
    [[nodiscard]] IntRect CursorBoundsLocked(keel::i32 x, keel::i32 y, CursorType type) const noexcept;
    void FlushRectLocked(IntRect rect, bool notifyDisplay = false) noexcept;
    void UpdateCursorLocked(keel::i32 x, keel::i32 y, CursorType cursor, bool visible) noexcept;

    [[nodiscard]] static constexpr keel::u64 PackCursorPos(keel::i32 x, keel::i32 y) noexcept {
        return (keel::as<keel::u64>(keel::as<keel::u32>(x)) << 32u) |
               keel::as<keel::u64>(keel::as<keel::u32>(y));
    }
    [[nodiscard]] static constexpr keel::i32 UnpackCursorX(keel::u64 packed) noexcept {
        return keel::as<keel::i32>(keel::as<keel::u32>(packed >> 32u));
    }
    [[nodiscard]] static constexpr keel::i32 UnpackCursorY(keel::u64 packed) noexcept {
        return keel::as<keel::i32>(keel::as<keel::u32>(packed & 0xFFFFFFFFULL));
    }

    mutable keel::Mutex m_lock{};
    keel::bare::DisplayDriver* m_display{nullptr};
    keel::bare::FramebufferInfo m_fb{};
    keel::MutByteRef m_vram{};
    keel::Array<keel::u32> m_stagingRow;

    keel::Array<keel::u32> m_frontSurface;
    keel::u32 m_frontW{0u};
    keel::u32 m_frontH{0u};
    bool m_hasFrontSurface{false};

    keel::i32 m_cursorX{0};
    keel::i32 m_cursorY{0};
    keel::Atomic<keel::u64> m_desiredCursorPacked{0u};
    keel::Atomic<bool> m_cursorMovePending{false};
    CursorType m_cursorType{CursorType::Default};
    bool m_cursorVisible{true};
    bool m_hwCursorEnabled{false};
    keel::f32 m_cursorScale{1.0f};

    bool m_hasDrawnCursor{false};
    IntRect m_lastDrawnCursorRect{};

    keel::u64 m_presentCount{0u};
    keel::u64 m_flipCount{0u};
    keel::u64 m_cursorFlushCount{0u};
    keel::u64 m_pixelsFlushed{0u};
};

} // namespace guikit::bare
