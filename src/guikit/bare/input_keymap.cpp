#include "guikit/bare/input_keymap.hpp"
#include "guikit/context.hpp"
#include "keel/utf8.h"

namespace guikit::bare {

namespace {

[[nodiscard]] bool IsRepeatableKey(Key key) noexcept {
    if (key == Key::None || key == Key::CapsLock || key == Key::Insert ||
        key == Key::PrintScreen || key == Key::Pause || key == Key::Escape) {
        return false;
    }
    return true;
}

[[nodiscard]] keel::u32 RuCodepointForKey(Key key, bool upper) noexcept {
    // Standard Russian JCUKEN physical key mapping
    switch (key) {
        case Key::Grave:        return upper ? 0x0401u : 0x0451u; // Ё / ё
        case Key::Q:            return upper ? 0x0419u : 0x0439u; // Й
        case Key::W:            return upper ? 0x0426u : 0x0446u; // Ц
        case Key::E:            return upper ? 0x0423u : 0x0443u; // У
        case Key::R:            return upper ? 0x041Au : 0x043Au; // К
        case Key::T:            return upper ? 0x0415u : 0x0435u; // Е
        case Key::Y:            return upper ? 0x041Du : 0x043Du; // Н
        case Key::U:            return upper ? 0x0413u : 0x0433u; // Г
        case Key::I:            return upper ? 0x0428u : 0x0448u; // Ш
        case Key::O:            return upper ? 0x0429u : 0x0449u; // Щ
        case Key::P:            return upper ? 0x0417u : 0x0437u; // З
        case Key::LeftBracket:  return upper ? 0x0425u : 0x0445u; // Х
        case Key::RightBracket: return upper ? 0x042Au : 0x044Au; // Ъ
        case Key::A:            return upper ? 0x0424u : 0x0444u; // Ф
        case Key::S:            return upper ? 0x042Bu : 0x044Bu; // Ы
        case Key::D:            return upper ? 0x0412u : 0x0432u; // В
        case Key::F:            return upper ? 0x0410u : 0x0430u; // А
        case Key::G:            return upper ? 0x041Fu : 0x043Fu; // П
        case Key::H:            return upper ? 0x0420u : 0x0440u; // Р
        case Key::J:            return upper ? 0x041Eu : 0x043Eu; // О
        case Key::K:            return upper ? 0x041Bu : 0x043Bu; // Л
        case Key::L:            return upper ? 0x0414u : 0x0434u; // Д
        case Key::Semicolon:    return upper ? 0x0416u : 0x0436u; // Ж
        case Key::Apostrophe:   return upper ? 0x042Du : 0x044Du; // Э
        case Key::Z:            return upper ? 0x042Fu : 0x044Fu; // Я
        case Key::X:            return upper ? 0x0427u : 0x0447u; // Ч
        case Key::C:            return upper ? 0x0421u : 0x0441u; // С
        case Key::V:            return upper ? 0x041Cu : 0x043Cu; // М
        case Key::B:            return upper ? 0x0418u : 0x0438u; // И
        case Key::N:            return upper ? 0x0422u : 0x0442u; // Т
        case Key::M:            return upper ? 0x042Cu : 0x044Cu; // Ь
        case Key::Comma:        return upper ? 0x0411u : 0x0431u; // Б
        case Key::Period:       return upper ? 0x042Eu : 0x044Eu; // Ю
        case Key::Slash:        return upper ? keel::u32{','} : keel::u32{'.'};
        default:                return 0u;
    }
}

[[nodiscard]] char EnCharForKey(Key key, bool shift, bool caps) noexcept {
    if (key >= Key::A && key <= Key::Z) {
        const keel::u32 idx = keel::as<keel::u32>(keel::to_underlying(key) - keel::to_underlying(Key::A));
        const bool upper = shift ^ caps;
        return keel::as<char>((upper ? keel::u32{'A'} : keel::u32{'a'}) + idx);
    }
    if (key >= Key::Digit0 && key <= Key::Digit9) {
        static constexpr char kNorm[10] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9'};
        static constexpr char kShft[10] = {')', '!', '@', '#', '$', '%', '^', '&', '*', '('};
        const keel::usize idx = keel::as<keel::usize>(keel::to_underlying(key) - keel::to_underlying(Key::Digit0));
        return shift ? kShft[idx] : kNorm[idx];
    }
    switch (key) {
        case Key::Space:        return ' ';
        case Key::Minus:        return shift ? '_' : '-';
        case Key::Equal:        return shift ? '+' : '=';
        case Key::LeftBracket:  return shift ? '{' : '[';
        case Key::RightBracket: return shift ? '}' : ']';
        case Key::Backslash:    return shift ? '|' : '\\';
        case Key::Semicolon:    return shift ? ':' : ';';
        case Key::Apostrophe:   return shift ? '"' : '\'';
        case Key::Grave:        return shift ? '~' : '`';
        case Key::Comma:        return shift ? '<' : ',';
        case Key::Period:       return shift ? '>' : '.';
        case Key::Slash:        return shift ? '?' : '/';
        case Key::Numpad0:      return '0';
        case Key::Numpad1:      return '1';
        case Key::Numpad2:      return '2';
        case Key::Numpad3:      return '3';
        case Key::Numpad4:      return '4';
        case Key::Numpad5:      return '5';
        case Key::Numpad6:      return '6';
        case Key::Numpad7:      return '7';
        case Key::Numpad8:      return '8';
        case Key::Numpad9:      return '9';
        case Key::NumpadAdd:    return '+';
        case Key::NumpadSubtract: return '-';
        case Key::NumpadMultiply: return '*';
        case Key::NumpadDivide: return '/';
        case Key::NumpadDecimal: return '.';
        default:                return '\0';
    }
}

} // namespace

Key BareInputTranslator::MapUsbHidUsageToKey(keel::u8 usage) noexcept {
    if (usage >= 0x04u && usage <= 0x1Du) {
        return keel::from_underlying<Key>(keel::to_underlying(Key::A) + keel::as<keel::u16>(usage - 0x04u));
    }
    if (usage >= 0x1Eu && usage <= 0x26u) {
        return keel::from_underlying<Key>(keel::to_underlying(Key::Digit1) + keel::as<keel::u16>(usage - 0x1Eu));
    }
    if (usage >= 0x3Au && usage <= 0x45u) {
        return keel::from_underlying<Key>(keel::to_underlying(Key::F1) + keel::as<keel::u16>(usage - 0x3Au));
    }
    switch (usage) {
        case 0x27u: return Key::Digit0;
        case 0x28u: return Key::Enter;
        case 0x29u: return Key::Escape;
        case 0x2Au: return Key::Backspace;
        case 0x2Bu: return Key::Tab;
        case 0x2Cu: return Key::Space;
        case 0x2Du: return Key::Minus;
        case 0x2Eu: return Key::Equal;
        case 0x2Fu: return Key::LeftBracket;
        case 0x30u: return Key::RightBracket;
        case 0x31u: return Key::Backslash;
        case 0x33u: return Key::Semicolon;
        case 0x34u: return Key::Apostrophe;
        case 0x35u: return Key::Grave;
        case 0x36u: return Key::Comma;
        case 0x37u: return Key::Period;
        case 0x38u: return Key::Slash;
        case 0x39u: return Key::CapsLock;
        case 0x46u: return Key::PrintScreen;
        case 0x48u: return Key::Pause;
        case 0x49u: return Key::Insert;
        case 0x4Au: return Key::Home;
        case 0x4Bu: return Key::PageUp;
        case 0x4Cu: return Key::Delete;
        case 0x4Du: return Key::End;
        case 0x4Eu: return Key::PageDown;
        case 0x4Fu: return Key::Right;
        case 0x50u: return Key::Left;
        case 0x51u: return Key::Down;
        case 0x52u: return Key::Up;
        case 0x54u: return Key::NumpadDivide;
        case 0x55u: return Key::NumpadMultiply;
        case 0x56u: return Key::NumpadSubtract;
        case 0x57u: return Key::NumpadAdd;
        case 0x58u: return Key::NumpadEnter;
        case 0x59u: return Key::Numpad1;
        case 0x5Au: return Key::Numpad2;
        case 0x5Bu: return Key::Numpad3;
        case 0x5Cu: return Key::Numpad4;
        case 0x5Du: return Key::Numpad5;
        case 0x5Eu: return Key::Numpad6;
        case 0x5Fu: return Key::Numpad7;
        case 0x60u: return Key::Numpad8;
        case 0x61u: return Key::Numpad9;
        case 0x62u: return Key::Numpad0;
        case 0x63u: return Key::NumpadDecimal;
        default:    return Key::None;
    }
}

Key BareInputTranslator::MapPs2ScancodeToKey(keel::u8 scancode, bool extended) noexcept {
    if (extended) {
        switch (scancode) {
            case 0x1Cu: return Key::NumpadEnter;
            case 0x35u: return Key::NumpadDivide;
            case 0x47u: return Key::Home;
            case 0x48u: return Key::Up;
            case 0x49u: return Key::PageUp;
            case 0x4Bu: return Key::Left;
            case 0x4Du: return Key::Right;
            case 0x4Fu: return Key::End;
            case 0x50u: return Key::Down;
            case 0x51u: return Key::PageDown;
            case 0x52u: return Key::Insert;
            case 0x53u: return Key::Delete;
            default:    return Key::None;
        }
    }
    switch (scancode) {
        case 0x01u: return Key::Escape;
        case 0x02u: return Key::Digit1;
        case 0x03u: return Key::Digit2;
        case 0x04u: return Key::Digit3;
        case 0x05u: return Key::Digit4;
        case 0x06u: return Key::Digit5;
        case 0x07u: return Key::Digit6;
        case 0x08u: return Key::Digit7;
        case 0x09u: return Key::Digit8;
        case 0x0Au: return Key::Digit9;
        case 0x0Bu: return Key::Digit0;
        case 0x0Cu: return Key::Minus;
        case 0x0Du: return Key::Equal;
        case 0x0Eu: return Key::Backspace;
        case 0x0Fu: return Key::Tab;
        case 0x10u: return Key::Q;
        case 0x11u: return Key::W;
        case 0x12u: return Key::E;
        case 0x13u: return Key::R;
        case 0x14u: return Key::T;
        case 0x15u: return Key::Y;
        case 0x16u: return Key::U;
        case 0x17u: return Key::I;
        case 0x18u: return Key::O;
        case 0x19u: return Key::P;
        case 0x1Au: return Key::LeftBracket;
        case 0x1Bu: return Key::RightBracket;
        case 0x1Cu: return Key::Enter;
        case 0x1Eu: return Key::A;
        case 0x1Fu: return Key::S;
        case 0x20u: return Key::D;
        case 0x21u: return Key::F;
        case 0x22u: return Key::G;
        case 0x23u: return Key::H;
        case 0x24u: return Key::J;
        case 0x25u: return Key::K;
        case 0x26u: return Key::L;
        case 0x27u: return Key::Semicolon;
        case 0x28u: return Key::Apostrophe;
        case 0x29u: return Key::Grave;
        case 0x2Bu: return Key::Backslash;
        case 0x2Cu: return Key::Z;
        case 0x2Du: return Key::X;
        case 0x2Eu: return Key::C;
        case 0x2Fu: return Key::V;
        case 0x30u: return Key::B;
        case 0x31u: return Key::N;
        case 0x32u: return Key::M;
        case 0x33u: return Key::Comma;
        case 0x34u: return Key::Period;
        case 0x35u: return Key::Slash;
        case 0x37u: return Key::NumpadMultiply;
        case 0x39u: return Key::Space;
        case 0x3Au: return Key::CapsLock;
        case 0x3Bu: return Key::F1;
        case 0x3Cu: return Key::F2;
        case 0x3Du: return Key::F3;
        case 0x3Eu: return Key::F4;
        case 0x3Fu: return Key::F5;
        case 0x40u: return Key::F6;
        case 0x41u: return Key::F7;
        case 0x42u: return Key::F8;
        case 0x43u: return Key::F9;
        case 0x44u: return Key::F10;
        case 0x4Au: return Key::NumpadSubtract;
        case 0x4Eu: return Key::NumpadAdd;
        case 0x57u: return Key::F11;
        case 0x58u: return Key::F12;
        default:    return Key::None;
    }
}

void BareInputTranslator::SetViewportSize(keel::i32 width, keel::i32 height) noexcept {
    m_viewW = keel::max(1, width);
    m_viewH = keel::max(1, height);
    m_pointerX = keel::clamp(m_pointerX, 0, m_viewW - 1);
    m_pointerY = keel::clamp(m_pointerY, 0, m_viewH - 1);
}

void BareInputTranslator::SyncModifierBitsFromUsb(keel::u8 usbMods) noexcept {
    m_mods.ctrl = (usbMods & 0x11u) != 0u;
    m_mods.shift = (usbMods & 0x22u) != 0u;
    m_mods.alt = (usbMods & 0x44u) != 0u;
    m_mods.super = (usbMods & 0x88u) != 0u;
}

void BareInputTranslator::EmitTextForKey(Key key, Context& ui) {
    if (m_mods.ctrl || m_mods.alt || m_mods.super) return;

    if (m_layout == KeyboardLayout::RU) {
        const keel::u32 cp = RuCodepointForKey(key, m_mods.shift ^ m_capsLock);
        if (cp != 0u) {
            char buf[8]{};
            const keel::usize n = keel::utf8_encode(cp, buf);
            if (n > 0u) {
                ui.OnTextInput(keel::StringRef(buf, n));
            }
            return;
        }
    }
    const char ch = EnCharForKey(key, m_mods.shift, m_capsLock);
    if (ch != '\0') {
        ui.OnTextInput(keel::StringRef(&ch, 1u));
    }
}

void BareInputTranslator::EmitKeyPress(Key key, keel::u64 nowNs, bool isRepeat, Context& ui) {
    if (key == Key::CapsLock && !isRepeat) {
        m_capsLock = !m_capsLock;
    }
    if (key == Key::Space && m_mods.super && !isRepeat) {
        ToggleLayout();
        return;
    }
    ui.OnKeyDown(key, m_mods);
    EmitTextForKey(key, ui);
    if (IsRepeatableKey(key)) {
        m_repeatKey = key;
        m_nextRepeatNs = nowNs + (isRepeat ? kRepeatPeriodNs : kRepeatDelayNs);
    }
}

void BareInputTranslator::EmitKeyRelease(Key key, Context& ui) {
    if (m_repeatKey == key) {
        m_repeatKey = Key::None;
    }
    ui.OnKeyUp(key, m_mods);
}

bool BareInputTranslator::HandleUsbKeyEvent(const keel::bare::UsbKeyEvent& ev, keel::u64 nowNs, Context& ui) {
    const bool prevAlt = m_mods.alt;
    const bool prevShift = m_mods.shift;
    SyncModifierBitsFromUsb(ev.modifiers);

    // Pure modifier transition event (HID usages 0xE0..0xE7)
    if (ev.usage >= 0xE0u && ev.usage <= 0xE7u) {
        if (ev.pressed && ((m_mods.alt && m_mods.shift) && !(prevAlt && prevShift))) {
            ToggleLayout();
        }
        if (ev.pressed) {
            ui.OnKeyDown(Key::None, m_mods);
        } else {
            ui.OnKeyUp(Key::None, m_mods);
        }
        return true;
    }

    const Key key = MapUsbHidUsageToKey(ev.usage);
    if (key == Key::None) return false;

    if (ev.pressed) {
        EmitKeyPress(key, nowNs, false, ui);
    } else {
        EmitKeyRelease(key, ui);
    }
    return true;
}

bool BareInputTranslator::HandlePs2KeyEvent(const keel::bare::Ps2KeyEvent& ev, keel::u64 nowNs, Context& ui) {
    // Handle PS/2 Set 1 modifier scancodes
    const bool prevAlt = m_mods.alt;
    const bool prevShift = m_mods.shift;
    if (ev.scancode == 0x2Au || ev.scancode == 0x36u) {
        m_mods.shift = ev.pressed;
        if (ev.pressed && m_mods.alt && !prevShift) ToggleLayout();
        if (ev.pressed) ui.OnKeyDown(Key::None, m_mods); else ui.OnKeyUp(Key::None, m_mods);
        return true;
    }
    if (ev.scancode == 0x1Du) {
        m_mods.ctrl = ev.pressed;
        if (ev.pressed) ui.OnKeyDown(Key::None, m_mods); else ui.OnKeyUp(Key::None, m_mods);
        return true;
    }
    if (ev.scancode == 0x38u) {
        m_mods.alt = ev.pressed;
        if (ev.pressed && m_mods.shift && !prevAlt) ToggleLayout();
        if (ev.pressed) ui.OnKeyDown(Key::None, m_mods); else ui.OnKeyUp(Key::None, m_mods);
        return true;
    }
    if (ev.extended && (ev.scancode == 0x5Bu || ev.scancode == 0x5Cu)) {
        m_mods.super = ev.pressed;
        if (ev.pressed) ui.OnKeyDown(Key::None, m_mods); else ui.OnKeyUp(Key::None, m_mods);
        return true;
    }

    const Key key = MapPs2ScancodeToKey(ev.scancode, ev.extended);
    if (key == Key::None) return false;
    if (ev.pressed) {
        EmitKeyPress(key, nowNs, false, ui);
    } else {
        EmitKeyRelease(key, ui);
    }
    return true;
}

bool BareInputTranslator::HandleUsbPointerEvent(const keel::bare::UsbPointerEvent& ev, Context& ui) {
    keel::i32 nx = m_pointerX;
    keel::i32 ny = m_pointerY;
    if (ev.is_absolute) {
        nx = keel::as<keel::i32>((keel::as<keel::u64>(ev.abs_x) * keel::as<keel::u64>(m_viewW - 1)) / 32767ULL);
        ny = keel::as<keel::i32>((keel::as<keel::u64>(ev.abs_y) * keel::as<keel::u64>(m_viewH - 1)) / 32767ULL);
    } else {
        nx = keel::clamp(m_pointerX + keel::as<keel::i32>(ev.dx), 0, m_viewW - 1);
        ny = keel::clamp(m_pointerY + keel::as<keel::i32>(ev.dy), 0, m_viewH - 1);
    }

    bool anyChanged = false;
    if (nx != m_pointerX || ny != m_pointerY) {
        m_pointerX = nx;
        m_pointerY = ny;
        m_pointerMoved = true;
        anyChanged = true;
        ui.OnMouseMove(Vec2(keel::as<keel::f32>(m_pointerX), keel::as<keel::f32>(m_pointerY)));
    }

    const keel::u8 changed = keel::as<keel::u8>(ev.buttons ^ m_prevButtons);
    if (changed != 0u) {
        anyChanged = true;
        struct BtnMap { keel::u8 mask; MouseButton btn; };
        static constexpr BtnMap kMaps[3] = {
            {0x01u, MouseButton::Left},
            {0x02u, MouseButton::Right},
            {0x04u, MouseButton::Middle}
        };
        for (keel::usize i = 0u; i < 3u; ++i) {
            if ((changed & kMaps[i].mask) != 0u) {
                if ((ev.buttons & kMaps[i].mask) != 0u) {
                    ui.OnMouseDown(kMaps[i].btn);
                } else {
                    ui.OnMouseUp(kMaps[i].btn);
                }
            }
        }
        m_prevButtons = ev.buttons;
    }

    if (ev.wheel != 0) {
        anyChanged = true;
        ui.OnMouseWheel(0.0f, keel::as<keel::f32>(ev.wheel));
    }
    return anyChanged;
}

bool BareInputTranslator::TickRepeat(keel::u64 nowNs, Context& ui) {
    if (m_repeatKey == Key::None || nowNs < m_nextRepeatNs) {
        return false;
    }
    EmitKeyPress(m_repeatKey, nowNs, true, ui);
    return true;
}

} // namespace guikit::bare
