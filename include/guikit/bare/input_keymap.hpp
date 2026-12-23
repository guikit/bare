#pragma once

#include "guikit/input/keymap.hpp"
#include "keel/bare/ps2_kbd.h"
#include "keel/bare/usb_hid.h"
#include "keel/core.h"

namespace guikit {
class Context;
} // namespace guikit

namespace guikit::bare {

enum class KeyboardLayout : keel::u8 {
    EN = 0,
    RU = 1
};

/// Translates `keel::bare` USB HID / PS/2 keyboard and USB pointer events into `guikit::Context` input calls.
/// Supports modifiers (`0xE0..0xE7`), `EN`/`RU` layout toggle (`Alt+Shift` or `Super+Space`),
/// typematic key repeat, absolute `usb-tablet` (`0..32767`), and relative USB mouse movement.
class BareInputTranslator {
public:
    static constexpr keel::u64 kRepeatDelayNs = 400000000ULL;
    static constexpr keel::u64 kRepeatPeriodNs = 33000000ULL;

    BareInputTranslator() noexcept = default;

    void SetViewportSize(keel::i32 width, keel::i32 height) noexcept;

    /// Returns true if any input event affected UI state or pointer position.
    bool HandleUsbKeyEvent(const keel::bare::UsbKeyEvent& ev, keel::u64 nowNs, Context& ui);
    bool HandlePs2KeyEvent(const keel::bare::Ps2KeyEvent& ev, keel::u64 nowNs, Context& ui);
    bool HandleUsbPointerEvent(const keel::bare::UsbPointerEvent& ev, Context& ui);
    bool TickRepeat(keel::u64 nowNs, Context& ui);

    [[nodiscard]] KeyModifiers Modifiers() const noexcept { return m_mods; }
    [[nodiscard]] KeyboardLayout Layout() const noexcept { return m_layout; }
    void SetLayout(KeyboardLayout layout) noexcept { m_layout = layout; }
    void ToggleLayout() noexcept {
        m_layout = (m_layout == KeyboardLayout::EN) ? KeyboardLayout::RU : KeyboardLayout::EN;
    }

    [[nodiscard]] keel::i32 PointerX() const noexcept { return m_pointerX; }
    [[nodiscard]] keel::i32 PointerY() const noexcept { return m_pointerY; }
    [[nodiscard]] bool PointerMoved() noexcept {
        const bool m = m_pointerMoved;
        m_pointerMoved = false;
        return m;
    }
    [[nodiscard]] bool HasActiveRepeat() const noexcept { return m_repeatKey != Key::None; }

    [[nodiscard]] static Key MapUsbHidUsageToKey(keel::u8 usage) noexcept;
    [[nodiscard]] static Key MapPs2ScancodeToKey(keel::u8 scancode, bool extended) noexcept;

private:
    void EmitKeyPress(Key key, keel::u64 nowNs, bool isRepeat, Context& ui);
    void EmitKeyRelease(Key key, Context& ui);
    void EmitTextForKey(Key key, Context& ui);
    void SyncModifierBitsFromUsb(keel::u8 usbMods) noexcept;

    keel::i32 m_viewW{1280};
    keel::i32 m_viewH{800};
    keel::i32 m_pointerX{640};
    keel::i32 m_pointerY{400};
    bool m_pointerMoved{false};
    keel::u8 m_prevButtons{0u};

    KeyModifiers m_mods{};
    bool m_capsLock{false};
    KeyboardLayout m_layout{KeyboardLayout::EN};

    // Typematic repeat state
    Key m_repeatKey{Key::None};
    keel::u64 m_nextRepeatNs{0u};
};

} // namespace guikit::bare
