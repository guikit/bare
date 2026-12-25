#include "guikit/actions/button.hpp"
#include "guikit/bare.hpp"
#include "guikit/context.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/sw.hpp"
#include "keel/array.h"
#include "keel/io.h"

namespace {

keel::i32 g_failures = 0;

void Check(bool cond, keel::StringRef msg) noexcept {
    if (!cond) {
        keel::eprintln("[FAIL] {}", msg);
        ++g_failures;
    }
}

template <typename A, typename B>
void CheckEq(const A& a, const B& b, keel::StringRef msg) noexcept {
    if (!(a == b)) {
        keel::eprintln("[FAIL] {}", msg);
        ++g_failures;
    }
}

[[nodiscard]] keel::bare::FramebufferInfo MakeBgraFb(keel::u32 w, keel::u32 h) noexcept {
    keel::bare::FramebufferInfo fb{};
    fb.width = w;
    fb.height = h;
    fb.pitch_bytes = w * 4u;
    fb.format = keel::bare::PixelFormat::Bgra8888;
    fb.phys_base = 0x10000000ULL;
    return fb;
}

[[nodiscard]] keel::bare::FramebufferInfo MakeRgbaFb(keel::u32 w, keel::u32 h) noexcept {
    keel::bare::FramebufferInfo fb = MakeBgraFb(w, h);
    fb.format = keel::bare::PixelFormat::Rgba8888;
    return fb;
}

[[nodiscard]] keel::bare::FramebufferInfo MakeBitMaskFb(keel::u32 w, keel::u32 h) noexcept {
    keel::bare::FramebufferInfo fb = MakeBgraFb(w, h);
    fb.configure_bitmasks(0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u);
    return fb;
}

void TestWcPresenterPixelFormats() {
    constexpr keel::u32 kW = 32u;
    constexpr keel::u32 kH = 16u;
    const keel::u32 srcPx = 0xFFAABBCCu; // ABGR8888_Premul: R=0xCC, G=0xBB, B=0xAA, A=0xFF

    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, srcPx);
    keel::Array<keel::u8> vram;
    vram.resize(keel::as<keel::usize>(kW) * kH * 4u, 0u);

    guikit::bare::BareWcPresenter presenter;

    // 1. Bgra8888: R<->B swapped, opaque alpha
    presenter.Attach(MakeBgraFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(0, 0, guikit::CursorType::Hidden, false);
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    const auto* outBgra = reinterpret_cast<const keel::u32*>(vram.data());
    CheckEq(outBgra[0], 0xFFCCBBAAu, "Bgra8888 pixel 0 swizzle");
    CheckEq(outBgra[keel::as<keel::usize>(kW) * kH - 1u], 0xFFCCBBAAu, "Bgra8888 last pixel swizzle");
    CheckEq(presenter.PresentCount(), keel::u64{1u}, "PresentCount == 1");
    CheckEq(presenter.PixelsFlushed(), keel::as<keel::u64>(kW) * kH, "PixelsFlushed == w*h");

    // 2. Rgba8888: direct passthrough with alpha forced to 0xFF
    keel::mem_set(vram.data(), 0, vram.size());
    presenter.Attach(MakeRgbaFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(0, 0, guikit::CursorType::Hidden, false);
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    const auto* outRgba = reinterpret_cast<const keel::u32*>(vram.data());
    CheckEq(outRgba[0], 0xFFAABBCCu, "Rgba8888 passthrough");

    // 3. BitMask: 0x00FF0000 R, 0x0000FF00 G, 0x000000FF B
    keel::mem_set(vram.data(), 0, vram.size());
    const auto maskFb = MakeBitMaskFb(kW, kH);
    presenter.Attach(maskFb, keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(0, 0, guikit::CursorType::Hidden, false);
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    const auto* outMask = reinterpret_cast<const keel::u32*>(vram.data());
    CheckEq(outMask[0], maskFb.encode_rgb(0xCCu, 0xBBu, 0xAAu, 0xFFu), "BitMask encode");

    // 4. Odd non-4-aligned width (37px) verifying all 4 SIMD lanes + scalar tail pixel-for-pixel
    constexpr keel::u32 kOddW = 37u;
    constexpr keel::u32 kOddH = 5u;
    keel::Array<keel::u32> oddSrc;
    oddSrc.resize(keel::as<keel::usize>(kOddW) * kOddH, 0u);
    for (keel::usize i = 0u; i < oddSrc.size(); ++i) {
        const keel::u32 r = keel::as<keel::u32>((i * 7u + 3u) & 0xFFu);
        const keel::u32 g = keel::as<keel::u32>((i * 13u + 5u) & 0xFFu);
        const keel::u32 b = keel::as<keel::u32>((i * 29u + 11u) & 0xFFu);
        oddSrc[i] = 0xAA000000u | (b << 16u) | (g << 8u) | r;
    }
    keel::Array<keel::u8> oddVram;
    oddVram.resize(keel::as<keel::usize>(kOddW) * kOddH * 4u, 0u);
    presenter.Attach(MakeBgraFb(kOddW, kOddH), keel::MutByteRef(oddVram.data(), oddVram.size()));
    presenter.UpdateCursor(0, 0, guikit::CursorType::Hidden, false);
    presenter.Present(oddSrc.data(), kOddW, kOddH, kOddW, {}, true);
    const auto* oddOut = reinterpret_cast<const keel::u32*>(oddVram.data());
    bool oddOk = true;
    for (keel::u32 y = 0u; y < kOddH; ++y) {
        for (keel::u32 x = 0u; x < (kOddW & ~1u); ++x) {
            const keel::usize idx = keel::as<keel::usize>(y) * kOddW + x;
            const keel::u32 px = oddSrc[idx];
            const keel::u32 expect = 0xFF000000u | ((px & 0xFFu) << 16u) | (px & 0x0000FF00u) | ((px >> 16u) & 0xFFu);
            if (oddOut[idx] != expect) {
                oddOk = false;
            }
        }
    }
    Check(oddOk, "Bgra8888 odd-width SIMD + scalar tail swizzle exact");
}

void TestWcPresenterDirtyRectAndCursorOverlay() {
    constexpr keel::u32 kW = 128u;
    constexpr keel::u32 kH = 96u;
    const keel::u32 baseSrc = 0xFF102030u; // R=0x30, G=0x20, B=0x10 -> BGRA 0xFF302010
    const keel::u32 baseBg = 0xFF302010u;
    const keel::u32 patchSrc = 0xFF0080FFu; // R=0xFF, G=0x80, B=0x00 -> BGRA 0xFFFF8000
    const keel::u32 patchBg = 0xFFFF8000u;

    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, baseSrc);
    keel::Array<keel::u8> vram;
    vram.resize(keel::as<keel::usize>(kW) * kH * 4u, 0u);
    auto* vram32 = reinterpret_cast<keel::u32*>(vram.data());

    guikit::bare::BareWcPresenter presenter;
    presenter.Attach(MakeBgraFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(80, 50, guikit::CursorType::Hidden, false);
    presenter.Present(src.data(), kW, kH, kW, {}, true);

    // Mutate entire RAM backbuffer, but flush only a small dirty rect [10..20) x [12..22)
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = patchSrc;
    }
    const guikit::Rect dirty[1] = {guikit::Rect{10.0f, 12.0f, 10.0f, 10.0f}};
    presenter.Present(src.data(), kW, kH, kW, keel::ArrayRef<guikit::Rect>(dirty, 1u), false);

    CheckEq(vram32[keel::as<keel::usize>(15u) * kW + 15u], patchBg, "dirty rect interior updated");
    CheckEq(vram32[keel::as<keel::usize>(5u) * kW + 5u], baseBg, "outside dirty rect (5,5) untouched");
    CheckEq(vram32[keel::as<keel::usize>(40u) * kW + 40u], baseBg, "outside dirty rect (40,40) untouched");

    // Restore uniform backbuffer and test non-destructive zero-frame cursor moves
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = baseSrc;
    }
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    const keel::u64 flushBefore = presenter.CursorFlushCount();

    presenter.UpdateCursor(20, 20, guikit::CursorType::Default, true);
    Check(presenter.CursorFlushCount() > flushBefore, "cursor flush count incremented");

    // Verify RAM backbuffer was NEVER touched by cursor rendering
    bool ramClean = true;
    for (keel::usize i = 0u; i < src.size(); ++i) {
        if (src[i] != baseSrc) {
            ramClean = false;
            break;
        }
    }
    Check(ramClean, "RAM backbuffer unmodified by cursor overlay");

    // Verify cursor pixels appeared around (20, 20)
    bool sawCursorPixelAtOld = false;
    for (keel::u32 y = 20u; y < 40u; ++y) {
        for (keel::u32 x = 20u; x < 34u; ++x) {
            if (vram32[keel::as<keel::usize>(y) * kW + x] != baseBg) {
                sawCursorPixelAtOld = true;
            }
        }
    }
    Check(sawCursorPixelAtOld, "cursor visible at (20,20)");

    // Move cursor to (80, 50) WITHOUT calling Present(): old tile must be restored cleanly
    presenter.UpdateCursor(80, 50, guikit::CursorType::Pointer, true);
    bool oldRestored = true;
    for (keel::u32 y = 20u; y < 40u; ++y) {
        for (keel::u32 x = 20u; x < 34u; ++x) {
            if (vram32[keel::as<keel::usize>(y) * kW + x] != baseBg) {
                oldRestored = false;
            }
        }
    }
    Check(oldRestored, "old cursor tile restored without Present()");

    bool sawCursorPixelAtNew = false;
    for (keel::u32 y = 45u; y < 72u; ++y) {
        for (keel::u32 x = 70u; x < 95u; ++x) {
            if (vram32[keel::as<keel::usize>(y) * kW + x] != baseBg) {
                sawCursorPixelAtNew = true;
            }
        }
    }
    Check(sawCursorPixelAtNew, "new cursor visible at (80,50)");

    // Smart cursor dirty-rect skip: when a dirty rect fully covers the cursor,
    // PixelsFlushed must equal ONLY the expanded dirty rect area (no redundant cursor tile flush).
    const keel::u64 flushedBefore = presenter.PixelsFlushed();
    const guikit::Rect coverDirty[1] = {guikit::Rect{60.0f, 30.0f, 50.0f, 50.0f}};
    presenter.Present(src.data(), kW, kH, kW, keel::ArrayRef<guikit::Rect>(coverDirty, 1u), false);
    const keel::u64 flushedDelta = presenter.PixelsFlushed() - flushedBefore;
    // coverDirty expanded by +-2 -> [58..112) x [28..82) -> 54 * 54 = 2916 pixels
    CheckEq(flushedDelta, keel::u64{54u * 54u}, "dirty rect covering cursor skips redundant cursor tile flush");
}

void TestInputTranslatorUsbHidEnRuAndRepeat() {
    guikit::Context ui;
    guikit::bare::BareInputTranslator tr;
    tr.SetViewportSize(1280, 800);
    CheckEq(tr.Layout(), guikit::bare::KeyboardLayout::EN, "initial layout EN");

    // HID usage 0x09 (physical 'F') in EN -> "f"
    keel::bare::UsbKeyEvent evF{};
    evF.usage = 0x09u;
    evF.pressed = true;
    Check(tr.HandleUsbKeyEvent(evF, 100000000ULL, ui), "press F in EN");
    evF.pressed = false;
    Check(tr.HandleUsbKeyEvent(evF, 120000000ULL, ui), "release F in EN");

    // Toggle EN -> RU via LeftAlt (0xE2, bit 0x04) + LeftShift (0xE1, bit 0x02)
    keel::bare::UsbKeyEvent evAlt{};
    evAlt.usage = 0xE2u;
    evAlt.modifiers = 0x04u;
    evAlt.pressed = true;
    Check(tr.HandleUsbKeyEvent(evAlt, 200000000ULL, ui), "press LeftAlt");
    Check(tr.Modifiers().alt, "alt modifier active");
    CheckEq(tr.Layout(), guikit::bare::KeyboardLayout::EN, "still EN with only Alt");

    keel::bare::UsbKeyEvent evShift{};
    evShift.usage = 0xE1u;
    evShift.modifiers = 0x06u;
    evShift.pressed = true;
    Check(tr.HandleUsbKeyEvent(evShift, 210000000ULL, ui), "press LeftShift");
    Check(tr.Modifiers().shift, "shift modifier active");
    CheckEq(tr.Layout(), guikit::bare::KeyboardLayout::RU, "toggled to RU");

    // Release modifiers
    evShift.pressed = false;
    evShift.modifiers = 0x04u;
    Check(tr.HandleUsbKeyEvent(evShift, 220000000ULL, ui), "release LeftShift");
    evAlt.pressed = false;
    evAlt.modifiers = 0x00u;
    Check(tr.HandleUsbKeyEvent(evAlt, 230000000ULL, ui), "release LeftAlt");
    Check(!tr.Modifiers().alt, "alt cleared");
    Check(!tr.Modifiers().shift, "shift cleared");

    // Press physical 'F' (0x09) in RU -> Cyrillic "а" (UTF-8 0xD0 0xB0)
    evF.usage = 0x09u;
    evF.modifiers = 0x00u;
    evF.pressed = true;
    Check(tr.HandleUsbKeyEvent(evF, 300000000ULL, ui), "press F in RU");

    // Repeat should NOT fire before kRepeatDelayNs, SHOULD fire after
    Check(!tr.TickRepeat(300000000ULL + guikit::bare::BareInputTranslator::kRepeatDelayNs - 1000ULL, ui), "no early repeat");
    Check(tr.TickRepeat(300000000ULL + guikit::bare::BareInputTranslator::kRepeatDelayNs + 1000ULL, ui), "repeat fired");

    // Release key stops repeat
    evF.pressed = false;
    Check(tr.HandleUsbKeyEvent(evF, 800000000ULL, ui), "release F in RU");
    Check(!tr.TickRepeat(1500000000ULL, ui), "repeat stopped after release");

    auto textItems = ui.ConsumePendingTextInput();
    Check(textItems.size() >= 3u, "text items count >= 3");
    if (textItems.size() >= 3u) {
        CheckEq(textItems[0].as_ref(), keel::StringRef("f"), "EN text == 'f'");
        CheckEq(textItems[1].as_ref(), keel::StringRef("\xD0\xB0"), "RU text == 'а'");
        CheckEq(textItems[2].as_ref(), keel::StringRef("\xD0\xB0"), "RU repeat text == 'а'");
    }
}

void TestInputTranslatorPointerAndPs2() {
    guikit::Context ui;
    guikit::bare::BareInputTranslator tr;
    tr.SetViewportSize(1280, 800);

    // Absolute usb-tablet top-right
    keel::bare::UsbPointerEvent absEv{};
    absEv.is_absolute = true;
    absEv.abs_x = 32767u;
    absEv.abs_y = 0u;
    absEv.buttons = 0x01u;
    absEv.wheel = 2;
    Check(tr.HandleUsbPointerEvent(absEv, ui), "absolute pointer event");
    CheckEq(tr.PointerX(), 1279, "abs pointer X == 1279");
    CheckEq(tr.PointerY(), 0, "abs pointer Y == 0");
    Check(tr.PointerMoved(), "PointerMoved latched");
    Check(!tr.PointerMoved(), "PointerMoved cleared");

    // Relative mouse move
    keel::bare::UsbPointerEvent relEv{};
    relEv.is_absolute = false;
    relEv.dx = -79;
    relEv.dy = 50;
    relEv.buttons = 0x00u;
    Check(tr.HandleUsbPointerEvent(relEv, ui), "relative pointer event");
    CheckEq(tr.PointerX(), 1200, "rel pointer X == 1200");
    CheckEq(tr.PointerY(), 50, "rel pointer Y == 50");

    // PS/2 extended Up arrow (0xE0 0x48)
    CheckEq(guikit::bare::BareInputTranslator::MapPs2ScancodeToKey(0x48u, true), guikit::Key::Up, "PS/2 extended Up");
    keel::bare::Ps2KeyEvent ps2Ev{};
    ps2Ev.scancode = 0x48u;
    ps2Ev.extended = true;
    ps2Ev.pressed = true;
    Check(tr.HandlePs2KeyEvent(ps2Ev, 1000ULL, ui), "PS/2 press Up");
    ps2Ev.pressed = false;
    Check(tr.HandlePs2KeyEvent(ps2Ev, 2000ULL, ui), "PS/2 release Up");
}

void TestEndToEndSwCanvasAndWcPresenter() {
    constexpr keel::u32 kW = 320u;
    constexpr keel::u32 kH = 200u;

    keel::Array<keel::u32> ramFb;
    ramFb.resize(keel::as<keel::usize>(kW) * kH, 0u);
    keel::Array<keel::u8> vram;
    vram.resize(keel::as<keel::usize>(kW) * kH * 4u, 0u);

    auto canvas = guikit::sw::CreateSwCanvas(true);
    auto* cpuSurf = canvas->QueryCpuSurface();
    Check(cpuSurf != nullptr, "SwCanvas exposes ICpuSurfaceCanvas");
    if (!cpuSurf) return;
    cpuSurf->SetTarget(ramFb.data(), kW, kH, kW);

    guikit::Context ui;
    ui.BeginFrame(guikit::Vec2{keel::as<keel::f32>(kW), keel::as<keel::f32>(kH)}, 1.0f, 1.0f);
    {
        auto col = guikit::Column(ui, {.padding = guikit::Padding{12.0f, 12.0f, 12.0f, 12.0f}});
        guikit::Heading(ui, {.label = "Bare UI", .level = guikit::HeadingLevel::H2});
        keel::discard(guikit::Button(ui, "Action", {.variant = guikit::UiVariant::Primary}));
    }
    ui.EndFrame(*canvas);

    guikit::bare::BareWcPresenter presenter;
    presenter.Attach(MakeBgraFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(160, 100, guikit::CursorType::Default, true);
    presenter.Present(ramFb.data(), kW, kH, kW, {}, true);

    const auto* out32 = reinterpret_cast<const keel::u32*>(vram.data());
    const keel::u32 firstPx = out32[0];
    bool hasDistinctPixels = false;
    for (keel::usize i = 1u; i < keel::as<keel::usize>(kW) * kH; ++i) {
        if (out32[i] != firstPx) {
            hasDistinctPixels = true;
            break;
        }
    }
    Check(hasDistinctPixels, "end-to-end SwCanvas + BareWcPresenter renders varied pixels");
    CheckEq(presenter.PresentCount(), keel::u64{1u}, "end-to-end PresentCount == 1");
}

void TestWcPresenterFrontSurfaceIsolation() {
    constexpr keel::u32 kW = 128u;
    constexpr keel::u32 kH = 96u;
    const keel::u32 baseSrc = 0xFF102030u; // ABGR -> R=0x30, G=0x20, B=0x10 -> BGRA 0xFF302010
    const keel::u32 baseBg = 0xFF302010u;
    const keel::u32 dirtyUncommitted = 0xFF00FF00u; // Bright green uncommitted frame clear/draw

    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, baseSrc);
    keel::Array<keel::u8> vram;
    vram.resize(keel::as<keel::usize>(kW) * kH * 4u, 0u);
    auto* vram32 = reinterpret_cast<keel::u32*>(vram.data());

    guikit::bare::BareWcPresenter presenter;
    presenter.Attach(MakeBgraFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(10, 10, guikit::CursorType::Default, true);
    presenter.Present(src.data(), kW, kH, kW, {}, true);

    // Simulate CPU#0 clearing/drawing into m_cpuFramebuffer mid-frame WITHOUT calling Present()
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = dirtyUncommitted;
    }

    // Simulate CPU#1 moving the cursor and updating shape concurrently mid-frame
    presenter.MoveCursor(30, 30);
    presenter.MoveCursor(70, 50);
    presenter.SetCursorShape(guikit::CursorType::Pointer, true);

    // Restored old cursor tile at (30, 30) MUST still show baseBg with zero uncommitted green pixels
    bool isolatedOk = true;
    for (keel::u32 y = 26u; y < 52u; ++y) {
        for (keel::u32 x = 26u; x < 48u; ++x) {
            if (vram32[keel::as<keel::usize>(y) * kW + x] != baseBg) {
                isolatedOk = false;
            }
        }
    }
    Check(isolatedOk, "m_frontSurface isolates cursor moves from uncommitted mid-frame writes");

    // Confirm cursor remained at (70, 50) after SetCursorShape
    CheckEq(presenter.CursorX(), 70, "SetCursorShape preserves cursor X");
    CheckEq(presenter.CursorY(), 50, "SetCursorShape preserves cursor Y");
    CheckEq(presenter.ActiveCursor(), guikit::CursorType::Pointer, "SetCursorShape updates shape");

    // Verify no green leaked anywhere in VRAM
    bool noGreenLeak = true;
    for (keel::usize i = 0u; i < keel::as<keel::usize>(kW) * kH; ++i) {
        if (vram32[i] == dirtyUncommitted) {
            noGreenLeak = false;
            break;
        }
    }
    Check(noGreenLeak, "zero uncommitted pixels leaked into WC VRAM");

    // Non-blocking MoveCursor updates desired position and stays coherent across Present().
    presenter.MoveCursor(92, 44);
    CheckEq(presenter.CursorX(), 92, "MoveCursor updates cursor X");
    CheckEq(presenter.CursorY(), 44, "MoveCursor updates cursor Y");
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    CheckEq(presenter.CursorX(), 92, "Cursor X preserved across Present()");
    CheckEq(presenter.CursorY(), 44, "Cursor Y preserved across Present()");

    // Verify signed negative/out-of-range coordinates round-trip and clamp cleanly in packed Atomic<u64>.
    presenter.MoveCursor(-15, 500);
    CheckEq(presenter.CursorX(), 0, "MoveCursor negative X clamped to 0");
    CheckEq(presenter.CursorY(), 95, "MoveCursor oversized Y clamped to height - 1");
}

void TestWcPresenterScaledDirtyRects() {
    constexpr keel::u32 kW = 128u;
    constexpr keel::u32 kH = 96u;
    constexpr keel::u32 baseSrc = 0xFF332211u;  // ABGR (R=11, G=22, B=33)
    constexpr keel::u32 baseBg = 0xFF112233u;   // BGRA
    constexpr keel::u32 patchSrc = 0xFF66EE44u; // ABGR (R=44, G=EE, B=66)
    constexpr keel::u32 patchBg = 0xFF44EE66u;  // BGRA

    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, baseSrc);
    keel::Array<keel::u8> vram;
    vram.resize(keel::as<keel::usize>(kW) * kH * 4u, 0u);
    auto* vram32 = reinterpret_cast<keel::u32*>(vram.data());

    guikit::bare::BareWcPresenter presenter;
    presenter.Attach(MakeBgraFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.UpdateCursor(0, 0, guikit::CursorType::Default, false);
    presenter.Present(src.data(), kW, kH, kW, {}, true);

    // 150% UI zoom: logical {10, 10, 40, 40} -> physical [15..75) x [15..75) (expanded [13..77))
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = patchSrc;
    }
    const guikit::Rect dirty150[1] = {guikit::Rect{10.0f, 10.0f, 40.0f, 40.0f}};
    presenter.Present(src.data(), kW, kH, kW, keel::ArrayRef<guikit::Rect>(dirty150, 1u), false, 1.5f);
    CheckEq(vram32[keel::as<keel::usize>(65u) * kW + 65u], patchBg, "150% scaled dirty rect updates (65,65)");
    CheckEq(vram32[keel::as<keel::usize>(8u) * kW + 8u], baseBg, "150% scaled dirty rect leaves (8,8) untouched");
    CheckEq(vram32[keel::as<keel::usize>(90u) * kW + 90u], baseBg, "150% scaled dirty rect leaves (90,90) untouched");

    // Reset VRAM and test 75% UI zoom: logical {40, 40, 40, 40} -> physical [30..60) x [30..60) (expanded [28..62))
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = baseSrc;
    }
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = patchSrc;
    }
    const guikit::Rect dirty75[1] = {guikit::Rect{40.0f, 40.0f, 40.0f, 40.0f}};
    presenter.Present(src.data(), kW, kH, kW, keel::ArrayRef<guikit::Rect>(dirty75, 1u), false, 0.75f);
    CheckEq(vram32[keel::as<keel::usize>(45u) * kW + 45u], patchBg, "75% scaled dirty rect updates (45,45)");
    CheckEq(vram32[keel::as<keel::usize>(70u) * kW + 70u], baseBg, "75% scaled dirty rect leaves (70,70) untouched");
}

void TestWcPresenterHardwareCursorAndRasterize64() {
    constexpr keel::u32 kW = 64u;
    constexpr keel::u32 kH = 64u;
    constexpr keel::u32 baseSrc = 0xFF332211u;
    constexpr keel::u32 baseBg = 0xFF112233u;

    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, baseSrc);
    keel::Array<keel::u8> vram;
    vram.resize(keel::as<keel::usize>(kW) * kH * 4u, 0u);
    auto* vram32 = reinterpret_cast<keel::u32*>(vram.data());

    guikit::bare::BareWcPresenter presenter;
    presenter.Attach(MakeBgraFb(kW, kH), keel::MutByteRef(vram.data(), vram.size()));
    presenter.SetHardwareCursorEnabled(true);
    Check(presenter.IsHardwareCursorEnabled(), "hardware cursor enabled");
    presenter.UpdateCursor(16, 16, guikit::CursorType::Default, true);
    presenter.Present(src.data(), kW, kH, kW, {}, true);

    bool vramUnmodifiedBySwCursor = true;
    for (keel::usize i = 0u; i < keel::as<keel::usize>(kW) * kH; ++i) {
        if (vram32[i] != baseBg) {
            vramUnmodifiedBySwCursor = false;
            break;
        }
    }
    Check(vramUnmodifiedBySwCursor, "software cursor skipped when hardware cursor enabled");

    keel::Array<keel::u32> curImg;
    curImg.resize(64u * 64u, 0xDEADBEEFu);
    keel::u32 hotX = 99u;
    keel::u32 hotY = 99u;
    guikit::bare::BareWcPresenter::RasterizeCursorBgra64(guikit::CursorType::Pointer, curImg.data(), hotX, hotY);
    CheckEq(hotX, 5u, "pointer cursor hotX == 5");
    CheckEq(hotY, 1u, "pointer cursor hotY == 1");
    CheckEq(curImg[63u * 64u + 63u], 0u, "cursor image background is transparent");
    keel::usize outlineCount = 0u;
    keel::usize fillCount = 0u;
    for (keel::usize i = 0u; i < curImg.size(); ++i) {
        if (curImg[i] == 0xFF0C0E12u) ++outlineCount;
        else if (curImg[i] == 0xFFFCFCFFu) ++fillCount;
    }
    Check(outlineCount > 0u && fillCount > 0u, "cursor image contains outline and fill pixels");

    // HiDPI scaling checks: 1.5x and 2.0x scale hotspot and increase pixel coverage within 64x64
    keel::u32 hotX15 = 0u, hotY15 = 0u;
    guikit::bare::BareWcPresenter::RasterizeCursorBgra64(guikit::CursorType::Pointer, curImg.data(), hotX15, hotY15, 1.5f);
    CheckEq(hotX15, 8u, "pointer cursor hotX at 1.5x == 8");
    CheckEq(hotY15, 2u, "pointer cursor hotY at 1.5x == 2");
    keel::usize cov15 = 0u;
    for (keel::usize i = 0u; i < curImg.size(); ++i) {
        if (curImg[i] != 0u) ++cov15;
    }

    keel::u32 hotX20 = 0u, hotY20 = 0u;
    guikit::bare::BareWcPresenter::RasterizeCursorBgra64(guikit::CursorType::Pointer, curImg.data(), hotX20, hotY20, 2.0f);
    CheckEq(hotX20, 10u, "pointer cursor hotX at 2.0x == 10");
    CheckEq(hotY20, 2u, "pointer cursor hotY at 2.0x == 2");
    keel::usize cov20 = 0u;
    for (keel::usize i = 0u; i < curImg.size(); ++i) {
        if (curImg[i] != 0u) ++cov20;
    }
    Check(cov15 > (outlineCount + fillCount) && cov20 > cov15, "HiDPI cursor coverage increases with scale");
}

void TestWcPresenterDoubleBufferedDisplayDriver() {
    class MockDoubleDisplay final : public keel::bare::DisplayDriver {
    public:
        MockDoubleDisplay(keel::u32 w, keel::u32 h) : m_fb(MakeBgraFb(w, h)) {
            const keel::usize bytes = keel::as<keel::usize>(w) * keel::as<keel::usize>(h) * 4u;
            m_buf[0].resize(bytes, 0u);
            m_buf[1].resize(bytes, 0u);
        }

        [[nodiscard]] keel::bare::GpuBackendKind backend_kind() const noexcept override {
            return keel::bare::GpuBackendKind::Intel;
        }
        [[nodiscard]] keel::StringRef backend_name() const noexcept override { return "mock-double"; }
        [[nodiscard]] keel::bare::DisplayCaps display_caps() const noexcept override {
            return keel::bare::DisplayCaps{false, true, true, false, false, m_fb.width, m_fb.height};
        }
        [[nodiscard]] keel::u32 display_width() const noexcept override { return m_fb.width; }
        [[nodiscard]] keel::u32 display_height() const noexcept override { return m_fb.height; }
        [[nodiscard]] const keel::bare::FramebufferInfo& display_fb_info() const noexcept override { return m_fb; }
        [[nodiscard]] keel::MutByteRef display_scanout_bytes() noexcept override {
            return scanout_bytes(back_scanout_index());
        }
        [[nodiscard]] keel::ByteRef display_scanout_bytes() const noexcept override {
            return scanout_bytes(back_scanout_index());
        }
        [[nodiscard]] keel::u32 scanout_count() const noexcept override { return 2u; }
        [[nodiscard]] keel::u32 active_scanout_index() const noexcept override { return m_active; }
        [[nodiscard]] keel::u32 back_scanout_index() const noexcept override { return 1u - m_active; }
        [[nodiscard]] keel::MutByteRef scanout_bytes(keel::u32 idx) noexcept override {
            return (idx < 2u) ? keel::MutByteRef(m_buf[idx].data(), m_buf[idx].size()) : keel::MutByteRef{};
        }
        [[nodiscard]] keel::ByteRef scanout_bytes(keel::u32 idx) const noexcept override {
            return (idx < 2u) ? keel::ByteRef(m_buf[idx].data(), m_buf[idx].size()) : keel::ByteRef{};
        }
        [[nodiscard]] keel::Error flip_scanout(keel::u32 idx, bool wait_vsync = true) noexcept override {
            if (idx >= 2u) return keel::Error{keel::ErrorCode::InvalidArgument, 0};
            m_active = idx;
            m_lastWaitVsync = wait_vsync;
            ++m_flipCalls;
            return keel::Error::ok();
        }
        void display_flush_rect(keel::u32 x, keel::u32 y, keel::u32 w, keel::u32 h) noexcept override {
            ++m_flushRectCalls;
            keel::bare::copy_dirty_rect_bgra32(
                scanout_bytes(m_active),
                scanout_bytes(back_scanout_index()),
                m_fb.width, m_fb.height, m_fb.pitch_bytes,
                x, y, w, h
            );
        }

        keel::bare::FramebufferInfo m_fb{};
        keel::Array<keel::u8> m_buf[2]{};
        keel::u32 m_active = 0u;
        keel::u64 m_flipCalls = 0u;
        keel::u64 m_flushRectCalls = 0u;
        bool m_lastWaitVsync = true;
    };

    constexpr keel::u32 kW = 128u;
    constexpr keel::u32 kH = 96u;
    constexpr keel::u32 kBaseSrc = 0xFF302010u; // ABGR -> R=0x10, G=0x20, B=0x30 -> BGRA 0xFF102030
    constexpr keel::u32 kBaseBg = 0xFF102030u;
    constexpr keel::u32 kPatchSrc = 0xFF0080FFu; // ABGR -> R=0xFF, G=0x80, B=0x00 -> BGRA 0xFFFF8000
    constexpr keel::u32 kPatchBg = 0xFFFF8000u;

    MockDoubleDisplay disp(kW, kH);
    guikit::bare::BareWcPresenter presenter;
    presenter.AttachDisplay(disp);
    Check(presenter.AttachedDisplay() == &disp, "AttachedDisplay points to mock double-buffered driver");
    presenter.SetHardwareCursorEnabled(false);

    // 1. Clear() fills back buffer 1 and flips it to active front buffer 1.
    presenter.Clear(guikit::Color(0x10u, 0x20u, 0x30u, 0xFFu));
    CheckEq(presenter.FlipCount(), keel::u64{1u}, "double-buf Clear() increments FlipCount to 1");
    CheckEq(disp.active_scanout_index(), 1u, "double-buf Clear() flips buffer 1 active");
    const auto* activeAfterClear = reinterpret_cast<const keel::u32*>(disp.m_buf[1].data());
    CheckEq(activeAfterClear[0], kBaseBg, "double-buf Clear() writes BGRA color into active buffer");

    // 2. Full repaint renders into back buffer 0 and flips to buffer 0 with waitVsync=false.
    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, kBaseSrc);
    presenter.UpdateCursor(20, 20, guikit::CursorType::Hidden, false);
    presenter.Present(src.data(), kW, kH, kW, {}, true, 1.0f, false);
    CheckEq(presenter.FlipCount(), keel::u64{2u}, "double-buf full Present() increments FlipCount to 2");
    CheckEq(disp.active_scanout_index(), 0u, "double-buf full Present() flips buffer 0 active");
    Check(!disp.m_lastWaitVsync, "double-buf full Present() forwards waitVsync=false");
    CheckEq(disp.m_flushRectCalls, keel::u64{0u}, "double-buf full Present() does not call display_flush_rect");

    // 3. Partial dirty-rect updates ONLY rect in back buffer 1 and copies it into active front buffer 0.
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = kPatchSrc;
    }
    const guikit::Rect dirty[1] = {guikit::Rect{10.0f, 12.0f, 10.0f, 10.0f}};
    presenter.Present(src.data(), kW, kH, kW, keel::ArrayRef<guikit::Rect>(dirty, 1u), false);
    CheckEq(disp.active_scanout_index(), 0u, "double-buf partial Present() keeps active buffer 0");
    CheckEq(disp.m_flushRectCalls, keel::u64{1u}, "double-buf partial Present() calls display_flush_rect once");
    const auto* front0 = reinterpret_cast<const keel::u32*>(disp.m_buf[0].data());
    CheckEq(front0[keel::as<keel::usize>(15u) * kW + 15u], kPatchBg, "double-buf dirty rect interior copied to front");
    CheckEq(front0[keel::as<keel::usize>(5u) * kW + 5u], kBaseBg, "double-buf outside dirty rect (5,5) untouched");
    CheckEq(front0[keel::as<keel::usize>(50u) * kW + 50u], kBaseBg, "double-buf outside dirty rect (50,50) untouched");

    // 4. Software-cursor fallback on double-buffered driver flushes old+new tiles to active front buffer 0.
    for (keel::usize i = 0u; i < src.size(); ++i) {
        src[i] = kBaseSrc;
    }
    presenter.Present(src.data(), kW, kH, kW, {}, true, 1.0f, true); // flips back to buffer 1
    CheckEq(disp.active_scanout_index(), 1u, "double-buf restore full Present() flips to buffer 1");
    const keel::u64 flushesBeforeCur = disp.m_flushRectCalls;
    presenter.UpdateCursor(20, 20, guikit::CursorType::Default, true);
    Check(disp.m_flushRectCalls > flushesBeforeCur, "double-buf UpdateCursor flushes cursor tile");
    presenter.MoveCursor(80, 50);
    const auto* front1 = reinterpret_cast<const keel::u32*>(disp.m_buf[1].data());
    bool oldRestored = true;
    for (keel::u32 y = 20u; y < 40u; ++y) {
        for (keel::u32 x = 20u; x < 34u; ++x) {
            if (front1[keel::as<keel::usize>(y) * kW + x] != kBaseBg) {
                oldRestored = false;
            }
        }
    }
    Check(oldRestored, "double-buf MoveCursor restores old tile on active front buffer");
    bool sawNewCursor = false;
    for (keel::u32 y = 50u; y < 70u; ++y) {
        for (keel::u32 x = 80u; x < 94u; ++x) {
            if (front1[keel::as<keel::usize>(y) * kW + x] != kBaseBg) {
                sawNewCursor = true;
            }
        }
    }
    Check(sawNewCursor, "double-buf MoveCursor draws cursor on active front buffer");
}

void TestWcPresenterSingleBufferFlushDisplayDriver() {
    class MockSingleDisplay final : public keel::bare::DisplayDriver {
    public:
        MockSingleDisplay(keel::u32 w, keel::u32 h) : m_fb(MakeBgraFb(w, h)) {
            m_buf.resize(keel::as<keel::usize>(w) * keel::as<keel::usize>(h) * 4u, 0u);
        }

        [[nodiscard]] keel::bare::GpuBackendKind backend_kind() const noexcept override {
            return keel::bare::GpuBackendKind::VirtioGpu;
        }
        [[nodiscard]] keel::StringRef backend_name() const noexcept override { return "mock-single"; }
        [[nodiscard]] keel::bare::DisplayCaps display_caps() const noexcept override {
            return keel::bare::DisplayCaps{true, false, false, false, false, m_fb.width, m_fb.height};
        }
        [[nodiscard]] keel::u32 display_width() const noexcept override { return m_fb.width; }
        [[nodiscard]] keel::u32 display_height() const noexcept override { return m_fb.height; }
        [[nodiscard]] const keel::bare::FramebufferInfo& display_fb_info() const noexcept override { return m_fb; }
        [[nodiscard]] keel::MutByteRef display_scanout_bytes() noexcept override {
            return keel::MutByteRef(m_buf.data(), m_buf.size());
        }
        [[nodiscard]] keel::ByteRef display_scanout_bytes() const noexcept override {
            return keel::ByteRef(m_buf.data(), m_buf.size());
        }
        void display_flush_rect(keel::u32 x, keel::u32 y, keel::u32 w, keel::u32 h) noexcept override {
            ++m_flushRectCalls;
            m_lastX = x;
            m_lastY = y;
            m_lastW = w;
            m_lastH = h;
        }
        void display_flush_full() noexcept override {
            ++m_flushFullCalls;
        }

        keel::bare::FramebufferInfo m_fb{};
        keel::Array<keel::u8> m_buf{};
        keel::u64 m_flushFullCalls = 0u;
        keel::u64 m_flushRectCalls = 0u;
        keel::u32 m_lastX = 0u;
        keel::u32 m_lastY = 0u;
        keel::u32 m_lastW = 0u;
        keel::u32 m_lastH = 0u;
    };

    constexpr keel::u32 kW = 128u;
    constexpr keel::u32 kH = 96u;
    MockSingleDisplay disp(kW, kH);
    guikit::bare::BareWcPresenter presenter;
    presenter.AttachDisplay(disp);
    presenter.SetHardwareCursorEnabled(true);

    keel::Array<keel::u32> src;
    src.resize(keel::as<keel::usize>(kW) * kH, 0xFF223344u);
    presenter.Present(src.data(), kW, kH, kW, {}, true);
    CheckEq(disp.m_flushFullCalls, keel::u64{1u}, "single-buf full Present() calls display_flush_full");
    CheckEq(disp.m_flushRectCalls, keel::u64{0u}, "single-buf full Present() skips display_flush_rect");
    CheckEq(presenter.FlipCount(), keel::u64{0u}, "single-buf driver never increments FlipCount");

    // Logical {11, 12, 9, 10} expanded by +-2 -> [9..22) x [10..24), X aligned to 2px -> [8..22) x [10..24) => 14x14
    const guikit::Rect dirty[1] = {guikit::Rect{11.0f, 12.0f, 9.0f, 10.0f}};
    presenter.Present(src.data(), kW, kH, kW, keel::ArrayRef<guikit::Rect>(dirty, 1u), false, 1.0f);
    CheckEq(disp.m_flushRectCalls, keel::u64{1u}, "single-buf partial Present() calls display_flush_rect once");
    CheckEq(disp.m_lastX, 8u, "single-buf partial flush X aligned to 2px (8)");
    CheckEq(disp.m_lastY, 10u, "single-buf partial flush Y (10)");
    CheckEq(disp.m_lastW, 14u, "single-buf partial flush W (14)");
    CheckEq(disp.m_lastH, 14u, "single-buf partial flush H (14)");
}

} // namespace

int main() {
    TestWcPresenterPixelFormats();
    TestWcPresenterDirtyRectAndCursorOverlay();
    TestInputTranslatorUsbHidEnRuAndRepeat();
    TestInputTranslatorPointerAndPs2();
    TestEndToEndSwCanvasAndWcPresenter();
    TestWcPresenterFrontSurfaceIsolation();
    TestWcPresenterScaledDirtyRects();
    TestWcPresenterHardwareCursorAndRasterize64();
    TestWcPresenterDoubleBufferedDisplayDriver();
    TestWcPresenterSingleBufferFlushDisplayDriver();
    if (g_failures == 0) {
        keel::println("[PASS] test_bare_platform (10/10 tests)");
        return 0;
    }
    keel::eprintln("[FAIL] test_bare_platform: {} failure(s)", g_failures);
    return 1;
}
