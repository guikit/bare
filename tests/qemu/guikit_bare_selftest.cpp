#include "guikit/actions/button.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/bare.hpp"
#include "guikit/display/canvas_widget.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/progress_bar.hpp"
#include "guikit/fields/input_field.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "keel/bare/arch.h"
#include "keel/math.h"
#include "keel/static_array.h"
#include "keel/string.h"

#if defined(KEEL_FREESTANDING)

namespace {

[[nodiscard]] bool CheckPass(bool cond, keel::StringRef label) noexcept {
    if (!cond) {
        keel::bare::console_write("[GUIKIT-BARE] FAIL: ");
        keel::bare::console_write(label);
        keel::bare::console_write("\n");
        return false;
    }
    return true;
}

[[nodiscard]] bool VerifyFreestandingMath() noexcept {
    bool ok = true;
    const keel::f64 fm = keel::fmod(1.0e200, 1.5);
    ok = CheckPass(keel::is_finite(fm) && fm >= 0.0 && fm < 1.5, "fmod(1e200, 1.5) UB-free range") && ok;
    ok = CheckPass(keel::abs(keel::sin(keel::kPi - 0.001) - keel::sin(0.001)) < 1.0e-12, "sin(pi-0.001) precision") && ok;
    ok = CheckPass(keel::abs(keel::cos(keel::kPi) + 1.0) < 1.0e-14, "cos(pi) == -1") && ok;
    ok = CheckPass(keel::abs(keel::atan2(1.0, 1.0) - keel::kPi * 0.25) < 1.0e-14, "atan2(1,1) == pi/4") && ok;
    ok = CheckPass(keel::abs(keel::sin(keel::asin(0.99)) - 0.99) < 1.0e-13, "sin(asin(0.99)) == 0.99") && ok;
    ok = CheckPass(keel::abs(keel::expm1(1.0e-9) - 1.0e-9) < 1.0e-17, "expm1(1e-9) no cancellation") && ok;
    ok = CheckPass(keel::abs(keel::log1p(1.0e-9) - 1.0e-9) < 1.0e-17, "log1p(1e-9) no cancellation") && ok;
    ok = CheckPass(keel::abs(keel::cbrt(27.0) - 3.0) < 1.0e-13, "cbrt(27) == 3") && ok;
    ok = CheckPass(keel::abs(keel::hypot(3.0, 4.0) - 5.0) < 1.0e-13, "hypot(3,4) == 5") && ok;
    ok = CheckPass(keel::abs(keel::tgamma(6.0) - 120.0) < 1.0e-9, "tgamma(6) == 120") && ok;
    return ok;
}

} // namespace

int main() {
    keel::bare::console_write("[GUIKIT-BARE] Starting GuiKit bare-metal UI selftest...\n");
    if (!CheckPass(VerifyFreestandingMath(), "freestanding IEEE-754 f64 math")) return 1;

    auto* session = guikit::bare::GetActiveSystemSession();
    if (!CheckPass(session != nullptr, "active SystemSession")) return 1;
    if (!CheckPass(session->has_framebuffer(), "framebuffer available")) return 1;

    const auto& fb = session->framebuffer_info();
    if (!CheckPass(fb.width >= 640u && fb.height >= 480u, "framebuffer resolution >= 640x480")) return 1;
    if (!CheckPass(!session->vram_wc().empty(), "WC VRAM mapped")) return 1;

    guikit::MainWindowConfig cfg{};
    cfg.title = "GuiKit Bare Selftest";
    cfg.width = keel::as<keel::i32>(fb.width);
    cfg.height = keel::as<keel::i32>(fb.height);
    cfg.vsync = false;
    cfg.reactiveMode = false;
    cfg.highDpi = false;
    cfg.iconAsset = "";
    cfg.initialThemeMode = guikit::ThemeMode::Dark;

    guikit::MainWindow app(cfg);

    // Prepare tiny 8x8 LUT data field for 2D shader pass verification
    keel::StaticArray<keel::f32, 64> fieldData{};
    for (keel::usize y = 0u; y < 8u; ++y) {
        for (keel::usize x = 0u; x < 8u; ++x) {
            fieldData[y * 8u + x] = keel::as<keel::f32>(x + y) / 14.0f;
        }
    }
    keel::StaticArray<keel::u32, 256> lut{};
    for (keel::u32 i = 0u; i < 256u; ++i) {
        lut[i] = 0xFF000000u | ((255u - i) << 16u) | ((i / 2u) << 8u) | i;
    }

    keel::i32 frame = 0;
    bool buttonClicked = false;
    guikit::Rect buttonRect{};
    keel::String inputVal = keel::String::from("BareOS");

    app.SetRenderCallback([&](guikit::Context& ui) {
        ++frame;

        auto root = guikit::Column(ui, {.gap = 12.0f, .padding = guikit::Padding{24.0f, 24.0f, 24.0f, 24.0f}});
        guikit::Heading(ui, {
            .label = "GuiKit Bare-Metal Selftest",
            .description = "Direct unikernel rendering via guikit::sw + keel::bare",
            .level = guikit::HeadingLevel::H1
        });

        {
            auto row = guikit::Row(ui, {.gap = 12.0f});
            const auto btnRes = guikit::Button(ui, "Click Me", {.variant = guikit::UiVariant::Primary});
            if (btnRes.rect.w > 0.0f && btnRes.rect.h > 0.0f) {
                buttonRect = btnRes.rect;
            }
            if (btnRes.clicked) {
                buttonClicked = true;
            }
            keel::discard(guikit::InputField(ui, inputVal, {.placeholder = "Enter text..."}));
        }

        guikit::ProgressBar(ui, 0.75, 0.0, 1.0, {.showValue = true, .variant = guikit::UiVariant::Success});

        // Exercise 2D LUT field pass and 3D depth-buffered scene pass inside SwCanvas
        keel::discard(guikit::CanvasWidget(
            ui,
            guikit::Vec2{480.0f, 220.0f},
            [&](guikit::ICanvas& canvas, guikit::Rect bounds, const guikit::Response&, const guikit::UiTheme&) {
                const guikit::Rect lutRect{bounds.x, bounds.y, bounds.w * 0.48f, bounds.h};
                const guikit::Rect scRect{bounds.x + bounds.w * 0.52f, bounds.y, bounds.w * 0.48f, bounds.h};

                guikit::GpuShaderPassDesc pass{};
                pass.widgetId = 0x101u;
                pass.plotRect = lutRect;
                pass.clipRect = lutRect;
                pass.bgColor = guikit::Color(16, 20, 28, 255);
                pass.dataField = keel::MdRef<keel::f32, 2>(keel::ArrayRef<keel::f32>(fieldData.data(), fieldData.size()), 8u, 8u);
                pass.lutAbgr256 = keel::ArrayRef<keel::u32>(lut.data(), lut.size());
                pass.dataNormOffset = 0.0f;
                pass.dataNormScale = 1.0f;
                canvas.DrawGpuShaderPass(pass, false);

                const keel::f32 cx = scRect.x + scRect.w * 0.5f;
                const keel::f32 cy = scRect.y + scRect.h * 0.5f;
                const guikit::Vertex3D tris[3] = {
                    {{cx, cy - 70.0f}, 0.5f, guikit::Color(255, 110, 80, 255)},
                    {{cx - 70.0f, cy + 60.0f}, 0.2f, guikit::Color(80, 210, 140, 255)},
                    {{cx + 70.0f, cy + 60.0f}, 0.3f, guikit::Color(90, 150, 255, 255)}
                };
                const guikit::Line3D axes[2] = {
                    {{cx - 80.0f, cy}, {cx + 80.0f, cy}, 0.4f, 0.4f, 2.0f, guikit::Color(240, 240, 255, 255)},
                    {{cx, cy - 80.0f}, {cx, cy + 80.0f}, 0.4f, 0.4f, 2.0f, guikit::Color(240, 240, 255, 255)}
                };
                guikit::Scene3DPassDesc scene{};
                scene.viewportRect = scRect;
                scene.opaqueVertices = keel::ArrayRef<guikit::Vertex3D>(tris, 3u);
                scene.lines = keel::ArrayRef<guikit::Line3D>(axes, 2u);
                canvas.DrawScene3D(scene);
            },
            {.alwaysDirty = true}
        ));
    });

    if (!CheckPass(app.Initialize(), "MainWindow Initialize()")) return 1;

    // Frame 1: initial layout solve; Frame 2: populates btnRes.rect from solved layout
    keel::discard(app.StepFrame());
    keel::discard(app.StepFrame());
    if (!CheckPass(buttonRect.w > 0.0f && buttonRect.h > 0.0f, "button layout rect resolved")) return 1;

    // Frame 3: inject pointer hover + left down between frames
    const guikit::Vec2 center{buttonRect.x + buttonRect.w * 0.5f, buttonRect.y + buttonRect.h * 0.5f};
    app.GetUi().OnMouseMove(center);
    app.GetUi().OnMouseDown(guikit::MouseButton::Left);
    keel::discard(app.StepFrame());
    // Frame 4: inject pointer left up between frames (triggers click on frame 4)
    app.GetUi().OnMouseUp(guikit::MouseButton::Left);
    keel::discard(app.StepFrame());
    // Frame 5: move software cursor without breaking frame state
    if (auto* bareWin = static_cast<guikit::bare::BarePlatformWindow*>(app.GetPlatformWindow())) {
        bareWin->Presenter().UpdateCursor(200, 200, guikit::CursorType::Pointer, true);
    }
    keel::discard(app.StepFrame());
    app.Close();

    bool ok = true;
    ok = CheckPass(buttonClicked, "synthetic button click fired") && ok;

    auto* bareWin = static_cast<guikit::bare::BarePlatformWindow*>(app.GetPlatformWindow());
    if (bareWin) {
        ok = CheckPass(bareWin->Presenter().PresentCount() >= 3u, "presenter frame count >= 3") && ok;
        ok = CheckPass(bareWin->Presenter().PixelsFlushed() > 0u, "presenter pixels flushed > 0") && ok;
    }

    // Verify WC VRAM actually contains non-zero rendered bytes (sample evenly across screen)
    const keel::ByteRef vramBytes = session->vram_wc();
    const keel::usize wordCount = vramBytes.size() / 4u;
    const auto* vram32 = reinterpret_cast<const keel::u32*>(vramBytes.data());
    keel::u32 sampleFirst = (wordCount > 0u) ? vram32[0] : 0u;
    bool hasNonZero = (sampleFirst != 0u);
    bool hasVariation = false;
    const keel::usize step = (wordCount > 4096u) ? (wordCount / 4096u) : 1u;
    for (keel::usize i = 0u; i < wordCount; i += step) {
        const keel::u32 px = vram32[i];
        if (px != 0u) hasNonZero = true;
        if (px != sampleFirst) hasVariation = true;
    }
    ok = CheckPass(hasNonZero, "VRAM contains non-zero pixels") && ok;
    ok = CheckPass(hasVariation, "VRAM contains varied UI content") && ok;

    if (!ok) {
        keel::bare::console_write("[GUIKIT-BARE] UI SELFTEST FAILED\n");
        return 1;
    }
    keel::bare::console_write("[GUIKIT-BARE] ALL UI TESTS PASSED\n");
    return 0;
}

#else
int main() {
    return 0;
}
#endif
