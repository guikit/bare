#include "guikit/actions/button.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/bare.hpp"
#include "guikit/display/canvas_widget.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/progress_bar.hpp"
#include "guikit/fields/input_field.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/views/image_view.hpp"
#include "keel/bare/arch.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"
#include "keel/number.h"
#include "keel/static_array.h"
#include "keel/string.h"
#include "keel/time.h"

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
    if (session->is_data_mounted()) {
        keel::bare::console_write("[GUIKIT-BARE] /data mounted on ");
        keel::bare::console_write(session->block_device_name());
        if (keel::fs_exists("/data/firmware/i915/adlp_guc_70.bin")) {
            keel::bare::console_write(" (guc fw present)");
        }
        keel::bare::console_write("\n");
    }
    if (!CheckPass(session->has_framebuffer(), "framebuffer available")) return 1;
    if (!CheckPass(session->display_driver() != nullptr, "DisplayDriver available")) return 1;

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

    // Tiny 16x12 RGB float image to exercise guikit.imageview.v1 through VirGL TGSI compiler
    constexpr keel::u32 kImgW = 16u;
    constexpr keel::u32 kImgH = 12u;
    keel::StaticArray<keel::f32, kImgW * kImgH * 3u> imgRgb{};
    for (keel::u32 y = 0u; y < kImgH; ++y) {
        for (keel::u32 x = 0u; x < kImgW; ++x) {
            const keel::usize base = (keel::as<keel::usize>(y) * kImgW + x) * 3u;
            imgRgb[base + 0u] = keel::as<keel::f32>(x) / keel::as<keel::f32>(kImgW - 1u);
            imgRgb[base + 1u] = keel::as<keel::f32>(y) / keel::as<keel::f32>(kImgH - 1u);
            imgRgb[base + 2u] = 0.5f;
        }
    }
    guikit::ImageViewParams imgParams{};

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

        // Exercise 2D LUT field pass, 3D scene pass, and ImageView GPU shader pass side by side
        {
            auto visRow = guikit::Row(ui, {.gap = 12.0f});
            keel::discard(guikit::CanvasWidget(
                ui,
                guikit::Vec2{420.0f, 180.0f},
                [&](guikit::ICanvas& canvas, guikit::Rect bounds, const guikit::Response&, const guikit::UiTheme&) {
                    const guikit::Rect lutRect{bounds.x, bounds.y, bounds.w * 0.48f, bounds.h};
                    const guikit::Rect scRect{bounds.x + bounds.w * 0.52f, bounds.y, bounds.w * 0.48f, bounds.h};

                    static constexpr keel::StringRef kSelftestPolarFrag = R"(
#ifdef GL_ES
precision highp float;
#endif
varying vec2 v_uv;
uniform vec4 u_PlotRect;
uniform sampler2D u_DataTex;
uniform sampler2D u_LutTex;
void main() {
    vec2 p = (v_uv - 0.5) * 2.0;
    float r = clamp(length(p), 0.0, 1.0);
    float ang = mod(atan(p.x, p.y) + 6.2831853, 6.2831853) / 6.2831853;
    float d = texture2D(u_DataTex, vec2(r, ang)).r;
    vec4 c = texture2D(u_LutTex, vec2(d, 0.5));
    gl_FragColor = vec4(c.rgb, 1.0);
}
)";
                    guikit::GpuShaderPassDesc pass{};
                    pass.widgetId = 0x101u;
                    pass.shader = {
                        .shaderId = "selftest.polar.v1",
                        .glslEs2 = kSelftestPolarFrag
                    };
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
                        {{cx, cy - 60.0f}, 0.5f, guikit::Color(255, 110, 80, 255)},
                        {{cx - 60.0f, cy + 50.0f}, 0.2f, guikit::Color(80, 210, 140, 255)},
                        {{cx + 60.0f, cy + 50.0f}, 0.3f, guikit::Color(90, 150, 255, 255)}
                    };
                    const guikit::Line3D axes[2] = {
                        {{cx - 70.0f, cy}, {cx + 70.0f, cy}, 0.4f, 0.4f, 2.0f, guikit::Color(240, 240, 255, 255)},
                        {{cx, cy - 70.0f}, {cx, cy + 70.0f}, 0.4f, 0.4f, 2.0f, guikit::Color(240, 240, 255, 255)}
                    };
                    guikit::Scene3DPassDesc scene{};
                    scene.viewportRect = scRect;
                    scene.opaqueVertices = keel::ArrayRef<guikit::Vertex3D>(tris, 3u);
                    scene.lines = keel::ArrayRef<guikit::Line3D>(axes, 2u);
                    canvas.DrawScene3D(scene);
                },
                {.alwaysDirty = true}
            ));

            const auto imgData = guikit::ImageViewData::FromFloat(
                keel::ArrayRef<keel::f32>(imgRgb.data(), imgRgb.size()),
                kImgW, kImgH, 3u, 55u
            );
            keel::discard(guikit::ImageView(ui, imgData, imgParams, {
                .showSidebar = false,
                .showTopToolbar = false,
                .showStatusBar = false,
                .width = 160.0f,
                .height = 180.0f,
                .minHeight = 96.0f
            }));
        }
    });

    if (!CheckPass(app.Initialize(), "MainWindow Initialize()")) return 1;

    // Warm-up frames (initialize shaders, glyph atlas, and all 3 VirGL VBO ring slots)
    keel::discard(app.StepFrame());
    keel::discard(app.StepFrame());
    keel::discard(app.StepFrame());
    const keel::u64 cmds0 = session->has_virtio_gpu() ? session->virtio_gpu().ctrl_cmd_count() : 0u;
    const keel::u64 t0Ns = keel::monotonic_ns();
    // Steady frame 1: populates btnRes.rect from solved layout
    keel::discard(app.StepFrame());
    if (!CheckPass(buttonRect.w > 0.0f && buttonRect.h > 0.0f, "button layout rect resolved")) return 1;

    // Steady frame 2: inject pointer hover + left down between frames
    const guikit::Vec2 center{buttonRect.x + buttonRect.w * 0.5f, buttonRect.y + buttonRect.h * 0.5f};
    app.GetUi().OnMouseMove(center);
    app.GetUi().OnMouseDown(guikit::MouseButton::Left);
    keel::discard(app.StepFrame());
    // Steady frame 3: inject pointer left up between frames (triggers click)
    app.GetUi().OnMouseUp(guikit::MouseButton::Left);
    keel::discard(app.StepFrame());
    // Steady frame 4: move software cursor without breaking frame state
    if (auto* bareWin = static_cast<guikit::bare::BarePlatformWindow*>(app.GetPlatformWindow())) {
        bareWin->Presenter().UpdateCursor(200, 200, guikit::CursorType::Pointer, true);
    }
    keel::discard(app.StepFrame());
    const keel::u64 cmds1 = session->has_virtio_gpu() ? session->virtio_gpu().ctrl_cmd_count() : 0u;
    const keel::u64 t1Ns = keel::monotonic_ns();

    // Live runtime renderer backend toggle verification (F11 path)
    auto* bareWin = static_cast<guikit::bare::BarePlatformWindow*>(app.GetPlatformWindow());
    const bool initialGpu = (bareWin != nullptr && bareWin->IsGpu3dActive());
    bool toggleOk = true;
    if (bareWin != nullptr) {
        if (initialGpu) {
            toggleOk = CheckPass(app.ToggleRendererBackend(), "ToggleRendererBackend GPU -> CPU") && toggleOk;
            toggleOk = CheckPass(!bareWin->IsGpu3dActive(), "IsGpu3dActive() false after GPU -> CPU") && toggleOk;
            keel::discard(app.StepFrame());
            toggleOk = CheckPass(app.ToggleRendererBackend(), "ToggleRendererBackend CPU -> GPU") && toggleOk;
            toggleOk = CheckPass(bareWin->IsGpu3dActive(), "IsGpu3dActive() true after CPU -> GPU") && toggleOk;
            keel::discard(app.StepFrame());
            keel::bare::console_write("[GUIKIT-BARE] ToggleRendererBackend GPU->CPU->GPU OK\n");
        } else {
            toggleOk = CheckPass(!app.ToggleRendererBackend(), "ToggleRendererBackend no-op on 2D display") && toggleOk;
            toggleOk = CheckPass(!bareWin->IsGpu3dActive(), "IsGpu3dActive() stays false on 2D display") && toggleOk;
        }
    }
    app.Close();

    bool ok = toggleOk;
    ok = CheckPass(buttonClicked, "synthetic button click fired") && ok;

    const bool usingGpu = (bareWin != nullptr && bareWin->IsGpu3dActive());
    if (bareWin) {
        if (usingGpu) {
            if (bareWin->IsVirglActive() && session->has_virtio_gpu()) {
                const keel::u64 steadyCmds = cmds1 - cmds0;
                const keel::u64 elapsedUs = (t1Ns >= t0Ns) ? ((t1Ns - t0Ns) / 1000ULL) : 0ULL;
                char numBuf[32]{};
                keel::bare::console_write("[GUIKIT-BARE] VirGL 4-frame telemetry: ctrl_cmds=");
                keel::bare::console_write(keel::format_u64_to(steadyCmds, 10, false, keel::MutStringRef(numBuf, sizeof(numBuf))));
                keel::bare::console_write(" elapsed_us=");
                keel::bare::console_write(keel::format_u64_to(elapsedUs, 10, false, keel::MutStringRef(numBuf, sizeof(numBuf))));
                keel::bare::console_write("\n");
                ok = CheckPass(steadyCmds <= 12u, "VirGL steady frames batch into <= 3 ctrl_cmds/frame") && ok;
            }
            ok = CheckPass(bareWin->GpuSwapCount() >= 3u, "GPU swap count >= 3") && ok;
            ok = CheckPass(bareWin->ReadbackGpuFrame(), "GPU scanout readback succeeded") && ok;
        } else {
            ok = CheckPass(bareWin->Presenter().PresentCount() >= 3u, "presenter frame count >= 3") && ok;
            ok = CheckPass(bareWin->Presenter().PixelsFlushed() > 0u, "presenter pixels flushed > 0") && ok;
        }
    }

    // Verify active scanout buffer actually contains non-zero rendered bytes (sample evenly across screen)
    const keel::ByteRef vramBytes = bareWin
        ? bareWin->ActiveScanoutBytes()
        : keel::ByteRef(session->vram_wc().data(), session->vram_wc().size());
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

    // Verify multi-flush VBO preservation: both top UI band (Flush #1 before GPU shader pass)
    // and lower UI/canvas band must contain varied non-background pixels.
    auto bandHasVariation = [&](keel::u32 yStart, keel::u32 yEnd) noexcept -> bool {
        const keel::u32 hClamped = (yEnd <= fb.height) ? yEnd : fb.height;
        if (yStart >= hClamped || fb.width == 0u) return false;
        const keel::usize pitchPx = keel::as<keel::usize>(fb.pitch_bytes) / 4u;
        const keel::u32 firstPx = vram32[keel::as<keel::usize>(yStart) * pitchPx];
        for (keel::u32 y = yStart; y < hClamped; y += 2u) {
            const keel::usize rowOff = keel::as<keel::usize>(y) * pitchPx;
            for (keel::u32 x = 0u; x < fb.width; x += 2u) {
                if (rowOff + keel::as<keel::usize>(x) < wordCount &&
                    vram32[rowOff + keel::as<keel::usize>(x)] != firstPx) {
                    return true;
                }
            }
        }
        return false;
    };
    ok = CheckPass(bandHasVariation(24u, 96u), "top UI band preserved across multi-flush") && ok;
    ok = CheckPass(bandHasVariation(140u, 320u), "lower UI/canvas band contains varied content") && ok;

    if (keel::bare::boot_cmdline().find("test_laptop=1") != keel::kInvalidIndex) {
        // Storage check
        ok = CheckPass(session->is_data_mounted(), "laptop /data mounted") && ok;
        ok = CheckPass(keel::fs_exists("/data/welcome.txt"), "laptop /data/welcome.txt exists") && ok;
        if (session->is_data_mounted()) {
            keel::bare::console_write("[GUIKIT-BARE] Laptop Storage OK: ");
            keel::bare::console_write(session->block_device_name());
            keel::bare::console_write("\n");
        }

        // Audio check
        const keel::Error audioErr = session->ensure_audio_driver();
        keel::bare::AudioDriver* audio = session->audio_driver();
        ok = CheckPass(audioErr.is_ok() && audio != nullptr, "laptop audio driver initialized") && ok;
        if (audio != nullptr) {
            const keel::Error startErr = audio->start();
            ok = CheckPass(startErr.is_ok(), "laptop audio start") && ok;
            if (startErr.is_ok()) {
                keel::StaticArray<keel::f32, 256> silence{};
                const keel::usize written = audio->write_playback_f32(
                    keel::ArrayRef<keel::f32>(silence.data(), silence.size()));
                audio->poll_service();
                ok = CheckPass(written > 0u, "laptop audio write_playback_f32") && ok;
                audio->stop();
            }
            keel::bare::console_write("[GUIKIT-BARE] Laptop Audio OK: ");
            keel::bare::console_write(audio->backend_name());
            keel::bare::console_write(" codec=");
            keel::bare::console_write(audio->codec_name());
            keel::bare::console_write("\n");
        }

        // Network check
        const bool netUp = session->poll_network_hotplug(3000u);
        ok = CheckPass(netUp && session->is_network_up(), "laptop NIC up with DHCP") && ok;
        if (session->is_network_up()) {
            keel::bare::console_write("[GUIKIT-BARE] Laptop NIC OK: ");
            keel::bare::console_write(session->nic_name());
            keel::bare::console_write(" ip=");
            keel::bare::console_write(session->ip_string());
            keel::bare::console_write("\n");
        }

        // Input / Power telemetry check
        const auto tel = session->laptop_telemetry();
        keel::FixedString<128> pwrLine{};
        keel::format_into(pwrLine,
                          "[GUIKIT-BARE] Laptop Input/Power OK: mouse={} touchpads={} mhz={} temp={}C bl={}%\n",
                          session->ps2_mouse().is_present() ? "yes" : "no",
                          session->i2c_touchpad_count(),
                          tel.cpu_freq_mhz,
                          tel.cpu_temp_c,
                          tel.backlight_percent);
        keel::bare::console_write(pwrLine.as_ref());
    }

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
