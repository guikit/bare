#include "guikit/actions/button.hpp"
#include "guikit/actions/segmented.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/bare.hpp"
#include "guikit/controls/slider.hpp"
#include "guikit/display/canvas_widget.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/level_meter.hpp"
#include "guikit/display/progress_bar.hpp"
#include "guikit/display/text.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/surfaces/card.hpp"
#include "keel/bare/arch.h"
#include "keel/bare/cpu.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"
#include "keel/static_array.h"
#include "keel/string.h"
#include "keel/time.h"

#if defined(KEEL_FREESTANDING)

namespace {

constexpr keel::usize kSpecRows = 48u;
constexpr keel::usize kSpecCols = 96u;
constexpr keel::usize kWaveSamples = 128u;
constexpr keel::usize kChannelCount = 8u;

struct LiveWorkstationState {
    keel::usize activeTab = 0u;
    bool darkTheme = true;

    // DSP tab state
    keel::usize waveformMode = 0u; // 0=Sine, 1=Square, 2=Saw, 3=Chirp
    keel::f32 freqHz = 440.0f;
    keel::f32 amp = 0.72f;
    keel::f32 noise = 0.08f;
    keel::f32 phase = 0.0f;
    keel::StaticArray<keel::f32, kWaveSamples> waveform{};
    keel::StaticArray<keel::f32, kChannelCount> meterDb{};
    keel::StaticArray<keel::f32, kSpecRows * kSpecCols> specField{};
    keel::StaticArray<keel::u32, 256> specLut{};
    keel::u64 specGen = 1u;
    keel::u32 specHead = 0u;

    // Audio synth output state
    bool audioPlaying = false;
    keel::f32 audioPhase = 0.0f;
    keel::u64 lastAudioFeedNs = 0u;
    keel::f32 backlightPct = 100.0f;
    keel::u8 appliedBacklightPct = 100u;

    // Storage & editor tab state
    keel::String editorText = keel::String::from(
        "# GuiKit Bare-Metal Workstation\n"
        "# EN/RU switching: Alt+Shift or Super+Space\n"
        "Привет, bare-metal C++20!\n"
    );
    keel::FixedString<128> fsStatus{};
    keel::Array<keel::String> dirEntries{};
    bool dirLoaded = false;

    // 3D & vector tab state
    keel::f32 yawDeg = 35.0f;
    keel::f32 pitchDeg = 22.0f;
    bool autoSpin = true;

    // FPS tracking
    keel::u64 lastFpsNs = 0u;
    keel::u32 frameAccum = 0u;
    keel::f32 fps = 0.0f;
    keel::u32 prng = 0x12345678u;

    [[nodiscard]] keel::f32 NextNoise() noexcept {
        prng ^= prng << 13u;
        prng ^= prng >> 17u;
        prng ^= prng << 5u;
        return (keel::as<keel::f32>(prng & 0xFFFFu) / 32768.0f) - 1.0f;
    }

    void InitLut() noexcept {
        // Turbo-inspired dark-to-bright colormap in ABGR8888
        for (keel::u32 i = 0u; i < 256u; ++i) {
            const keel::f32 t = keel::as<keel::f32>(i) / 255.0f;
            const keel::u32 r = keel::as<keel::u32>(keel::clamp(keel::round_i32(255.0f * keel::clamp(t * 2.2f - 0.5f, 0.0f, 1.0f)), 0, 255));
            const keel::u32 g = keel::as<keel::u32>(keel::clamp(keel::round_i32(255.0f * keel::sin(t * 3.14159265f)), 0, 255));
            const keel::u32 b = keel::as<keel::u32>(keel::clamp(keel::round_i32(255.0f * keel::clamp(1.2f - t * 1.9f, 0.1f, 1.0f)), 0, 255));
            specLut[i] = 0xFF000000u | (b << 16u) | (g << 8u) | r;
        }
    }

    void StepDsp(keel::f32 dt) noexcept {
        const keel::f32 twoPi = 6.2831853f;
        const keel::f32 normFreq = (freqHz / 220.0f);
        phase += dt * normFreq * 2.4f;
        if (phase > 1000.0f) phase -= 1000.0f;

        for (keel::usize i = 0u; i < kWaveSamples; ++i) {
            const keel::f32 u = keel::as<keel::f32>(i) / keel::as<keel::f32>(kWaveSamples);
            const keel::f32 ang = twoPi * (u * normFreq * 2.0f + phase);
            keel::f32 sample = 0.0f;
            if (waveformMode == 0u) {
                sample = keel::sin(ang);
            } else if (waveformMode == 1u) {
                sample = (keel::sin(ang) >= 0.0f) ? 1.0f : -1.0f;
            } else if (waveformMode == 2u) {
                const keel::f32 f = ang / twoPi;
                sample = 2.0f * (f - keel::floor(f + 0.5f));
            } else {
                sample = keel::sin(ang + 3.0f * u * u * normFreq);
            }
            waveform[i] = keel::clamp(sample * amp + NextNoise() * noise, -1.0f, 1.0f);
        }

        for (keel::usize ch = 0u; ch < kChannelCount; ++ch) {
            const keel::f32 band = 0.5f + 0.5f * keel::sin(phase * 1.3f + keel::as<keel::f32>(ch) * 0.85f);
            const keel::f32 lin = keel::clamp(amp * (0.35f + 0.65f * band) + noise * 0.25f, 0.001f, 1.0f);
            meterDb[ch] = 20.0f * keel::log10(lin);
        }

        // Write latest spectrogram row
        const keel::usize peakCol = keel::clamp(keel::as<keel::usize>(keel::round_i32((freqHz / 2000.0f) * keel::as<keel::f32>(kSpecCols - 1u))), keel::usize{0u}, kSpecCols - 1u);
        keel::f32* row = specField.data() + keel::as<keel::usize>(specHead) * kSpecCols;
        for (keel::usize c = 0u; c < kSpecCols; ++c) {
            const keel::f32 dist = keel::abs(keel::as<keel::f32>(c) - keel::as<keel::f32>(peakCol));
            const keel::f32 h2Dist = keel::abs(keel::as<keel::f32>(c) - keel::as<keel::f32>(keel::min(kSpecCols - 1u, peakCol * 2u)));
            const keel::f32 e1 = keel::exp(-dist * dist * 0.08f) * amp;
            const keel::f32 e2 = (waveformMode == 1u || waveformMode == 2u) ? (keel::exp(-h2Dist * h2Dist * 0.14f) * amp * 0.55f) : 0.0f;
            const keel::f32 n = (0.5f + 0.5f * NextNoise()) * noise;
            row[c] = keel::clamp(e1 + e2 + n, 0.0f, 1.0f);
        }
        specHead = (specHead + 1u) % keel::as<keel::u32>(kSpecRows);
        ++specGen;
    }

    void PumpAudio(keel::bare::AudioDriver* audio, keel::u64 nowNs) noexcept {
        if (!audioPlaying || !audio || !audio->is_running()) return;
        const keel::u32 sr = (audio->sample_rate() >= 8000u) ? audio->sample_rate() : 48000u;
        keel::usize targetFrames = 1024u;
        if (lastAudioFeedNs != 0u && nowNs > lastAudioFeedNs) {
            const keel::f32 dt = keel::clamp(keel::as<keel::f32>(nowNs - lastAudioFeedNs) * 1e-9f, 0.0f, 0.04f);
            targetFrames = keel::as<keel::usize>(keel::round_i32(dt * keel::as<keel::f32>(sr)));
            if (targetFrames < 128u) targetFrames = 128u;
            if (targetFrames > 2048u) targetFrames = 2048u;
        }
        lastAudioFeedNs = nowNs;
        const keel::f32 phaseInc = freqHz / keel::as<keel::f32>(sr);
        const keel::f32 gain = amp * 0.35f;
        const keel::f32 twoPi = 6.2831853f;
        keel::StaticArray<keel::f32, 2048u * 2u> pcm{};
        for (keel::usize f = 0u; f < targetFrames; ++f) {
            const keel::f32 p = audioPhase;
            keel::f32 s = 0.0f;
            if (waveformMode == 0u) {
                s = keel::sin(twoPi * p);
            } else if (waveformMode == 1u) {
                s = (p < 0.5f) ? 1.0f : -1.0f;
            } else if (waveformMode == 2u) {
                s = 2.0f * p - 1.0f;
            } else {
                s = keel::sin(twoPi * (p + 0.35f * p * p));
            }
            const keel::f32 sample = keel::clamp(s * gain + NextNoise() * noise * 0.25f, -0.95f, 0.95f);
            pcm[f * 2u + 0u] = sample;
            pcm[f * 2u + 1u] = sample;
            audioPhase += phaseInc;
            if (audioPhase >= 1.0f) audioPhase -= keel::floor(audioPhase);
        }
        keel::discard(audio->write_playback_f32(keel::ArrayRef<keel::f32>(pcm.data(), targetFrames * 2u)));
        audio->poll_service();
    }

    void RefreshDir() {
        dirEntries.clear();
        const auto err = keel::fs_read_dir("/data", [&](const keel::DirEntry& e) -> bool {
            dirEntries.push_back(keel::String::from(e.name));
            return dirEntries.size() < 32u;
        });
        if (err.is_ok()) {
            fsStatus = "Listed /data";
        } else {
            fsStatus = "No /data volume";
        }
        dirLoaded = true;
    }
};

struct Vec3f {
    keel::f32 x{0.0f};
    keel::f32 y{0.0f};
    keel::f32 z{0.0f};
};

[[nodiscard]] Vec3f RotateVec3(Vec3f v, keel::f32 yawRad, keel::f32 pitchRad) noexcept {
    const keel::f32 cy = keel::cos(yawRad);
    const keel::f32 sy = keel::sin(yawRad);
    const keel::f32 x1 = v.x * cy + v.z * sy;
    const keel::f32 z1 = -v.x * sy + v.z * cy;
    const keel::f32 cp = keel::cos(pitchRad);
    const keel::f32 sp = keel::sin(pitchRad);
    const keel::f32 y2 = v.y * cp - z1 * sp;
    const keel::f32 z2 = v.y * sp + z1 * cp;
    return Vec3f{x1, y2, z2};
}

} // namespace

int main() {
    auto* session = guikit::bare::GetActiveSystemSession();
    const keel::u32 fbW = (session && session->has_framebuffer()) ? session->framebuffer_info().width : 1280u;
    const keel::u32 fbH = (session && session->has_framebuffer()) ? session->framebuffer_info().height : 800u;

    guikit::MainWindowConfig cfg{};
    cfg.title = "GuiKit Bare-Metal Live Workstation";
    cfg.width = keel::as<keel::i32>(fbW);
    cfg.height = keel::as<keel::i32>(fbH);
    cfg.vsync = false;
    cfg.reactiveMode = false;
    cfg.highDpi = false;
    cfg.iconAsset = "";
    cfg.initialThemeMode = guikit::ThemeMode::Dark;

    guikit::MainWindow app(cfg);
    LiveWorkstationState st{};
    st.InitLut();
    st.lastFpsNs = keel::monotonic_ns();
    if (session && session->is_data_mounted()) {
        st.RefreshDir();
    } else {
        st.fsStatus = "RAM mode (no NVMe /data)";
    }
    if (session) {
        keel::discard(session->ensure_audio_driver());
        st.backlightPct = keel::as<keel::f32>(session->laptop_telemetry().backlight_percent);
        st.appliedBacklightPct = session->laptop_telemetry().backlight_percent;
        if (keel::bare::boot_cmdline().find("net=1") != keel::kInvalidIndex) {
            keel::discard(session->poll_network_hotplug(2000u));
        }
    }

    keel::discard(app.Run([&](guikit::Context& ui) {
        const keel::u64 nowNs = keel::monotonic_ns();
        ++st.frameAccum;
        if (nowNs - st.lastFpsNs >= 500000000ULL) {
            const keel::f32 elapsed = keel::as<keel::f32>(nowNs - st.lastFpsNs) * 1e-9f;
            st.fps = (elapsed > 0.0f) ? (keel::as<keel::f32>(st.frameAccum) / elapsed) : 0.0f;
            st.frameAccum = 0u;
            st.lastFpsNs = nowNs;
        }
        st.StepDsp(0.016f);
        if (session && st.audioPlaying) {
            st.PumpAudio(session->audio_driver(), nowNs);
        }
        if (st.autoSpin) {
            st.yawDeg += 0.7f;
            if (st.yawDeg >= 360.0f) st.yawDeg -= 360.0f;
        }

        auto* bareWin = static_cast<guikit::bare::BarePlatformWindow*>(app.GetPlatformWindow());
        const keel::StringRef kbdLayout =
            (bareWin && bareWin->Input().Layout() == guikit::bare::KeyboardLayout::RU) ? "RU" : "EN";
        const keel::u64 freeBytes =
            (session && session->pages()) ? (keel::as<keel::u64>(session->pages()->free_pages()) * 4096ULL) : 0ULL;
        const keel::u64 freeMb = freeBytes / (1024ULL * 1024ULL);

        auto root = guikit::Column(ui, {.gap = 10.0f, .padding = guikit::Padding{14.0f, 14.0f, 14.0f, 14.0f}});

        // Top telemetry header bar
        {
            auto hdr = guikit::Card(ui, {.direction = guikit::FlexDirection::Row, .gap = 12.0f, .align = guikit::Alignment::Center, .justify = guikit::Justify::SpaceBetween});
            {
                auto left = guikit::Row(ui, {.gap = 10.0f, .align = guikit::Alignment::Center});
                const auto archStr = keel::bare::arch_name(keel::bare::current_arch());
                guikit::Heading(ui, {
                    .label = ui.Format("GuiKit Bare OS — {}", archStr),
                    .level = guikit::HeadingLevel::H3
                });
                guikit::Text(ui, ui.Format("SMP: {} | Free: {} MiB | {}x{} | {:.1f} FPS | KBD: {}",
                                           keel::bare::online_cpu_count(), freeMb, fbW, fbH,
                                           keel::as<keel::f64>(st.fps), kbdLayout),
                             {.role = guikit::TextRole::BodySmall, .variant = guikit::UiVariant::Info});
            }
            if (guikit::Button(ui, st.darkTheme ? "Light Theme" : "Dark Theme", {.style = guikit::ButtonStyle::Soft})) {
                st.darkTheme = !st.darkTheme;
                app.SetShellThemePreset(st.darkTheme ? guikit::ThemePreset::Dark : guikit::ThemePreset::Light);
            }
        }

        // Workspace selector
        const keel::StringRef tabs[4] = {
            "1. DSP & Signal Studio",
            "2. Storage & Editor",
            "3. System & USB",
            "4. 3D & Vector"
        };
        keel::discard(guikit::Segmented(ui, st.activeTab, keel::ArrayRef<keel::StringRef>(tabs, 4u)));

        if (st.activeTab == 0u) {
            auto mainRow = guikit::Row(ui, {.gap = 12.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}});
            {
                auto ctrl = guikit::Card(ui, {.gap = 10.0f, .width = guikit::AxisSize::Fixed(300.0f), .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "Oscillator"});
                const keel::StringRef waves[4] = {"Sine", "Square", "Saw", "Chirp"};
                keel::discard(guikit::Segmented(ui, st.waveformMode, keel::ArrayRef<keel::StringRef>(waves, 4u)));
                keel::discard(guikit::Slider(ui, st.freqHz, 60.0f, 1800.0f, {.textLeft = "Freq", .valueFormat = "{:.0f} Hz"}));
                keel::discard(guikit::Slider(ui, st.amp, 0.05f, 1.0f, {.textLeft = "Amp", .valueFormat = "{:.2f}"}));
                keel::discard(guikit::Slider(ui, st.noise, 0.0f, 0.45f, {.textLeft = "Noise", .valueFormat = "{:.2f}"}));
                if (guikit::Button(ui, st.audioPlaying ? "Mute Audio" : "Play Audio",
                                   {.style = st.audioPlaying ? guikit::ButtonStyle::Soft : guikit::ButtonStyle::Solid,
                                    .variant = st.audioPlaying ? guikit::UiVariant::Warning : guikit::UiVariant::Primary})) {
                    if (session) {
                        if (!st.audioPlaying) {
                            if (!session->audio_driver()) {
                                keel::discard(session->ensure_audio_driver());
                            }
                            if (auto* ad = session->audio_driver()) {
                                if (ad->start().is_ok()) {
                                    st.audioPlaying = true;
                                    st.lastAudioFeedNs = 0u;
                                }
                            }
                        } else {
                            if (auto* ad = session->audio_driver()) {
                                ad->stop();
                            }
                            st.audioPlaying = false;
                        }
                    }
                }
                if (session && session->audio_driver()) {
                    guikit::Text(ui, ui.Format("Out: {} ({})", session->audio_driver()->backend_name(), session->audio_name()),
                                 {.role = guikit::TextRole::BodySmall, .variant = guikit::UiVariant::Success});
                } else {
                    guikit::Text(ui, "Out: No Audio Device", {.role = guikit::TextRole::BodySmall, .variant = guikit::UiVariant::Info});
                }
                keel::discard(guikit::LevelMeter(ui, keel::ArrayRef<keel::f32>(st.meterDb.data(), kChannelCount), -48.0f, 0.0f,
                                                 {.orientation = guikit::Orientation::Vertical, .height = guikit::AxisSize::Fixed(180.0f)}));
            }
            {
                auto vis = guikit::Card(ui, {.gap = 10.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "Waveform & 2D-LUT Waterfall"});
                keel::discard(guikit::CanvasWidget(
                    ui,
                    guikit::CanvasWidgetOptions{
                        .intrinsicSize = {640.0f, 220.0f},
                        .alwaysDirty = true,
                        .width = guikit::AxisSize{guikit::SizeMode::Stretch},
                        .height = guikit::AxisSize::Fixed(220.0f)
                    },
                    [&](guikit::ICanvas& canvas, guikit::Rect b, const guikit::Response&, const guikit::UiTheme& th) {
                        canvas.DrawRoundRect(b, 6.0f, guikit::Color(10, 14, 20, 255), th.palette.border);
                        const keel::f32 midY = b.y + b.h * 0.5f;
                        canvas.DrawLine({b.x, midY}, {b.x + b.w, midY}, guikit::Color(48, 60, 78, 255), 1.0f);
                        for (keel::usize i = 1u; i < kWaveSamples; ++i) {
                            const keel::f32 x0 = b.x + (keel::as<keel::f32>(i - 1u) / keel::as<keel::f32>(kWaveSamples - 1u)) * b.w;
                            const keel::f32 x1 = b.x + (keel::as<keel::f32>(i) / keel::as<keel::f32>(kWaveSamples - 1u)) * b.w;
                            const keel::f32 y0 = midY - st.waveform[i - 1u] * (b.h * 0.42f);
                            const keel::f32 y1 = midY - st.waveform[i] * (b.h * 0.42f);
                            canvas.DrawLine({x0, y0}, {x1, y1}, guikit::Color(64, 214, 178, 255), 2.0f);
                        }
                    }
                ));
                keel::discard(guikit::CanvasWidget(
                    ui,
                    guikit::CanvasWidgetOptions{
                        .intrinsicSize = {640.0f, 240.0f},
                        .alwaysDirty = true,
                        .width = guikit::AxisSize{guikit::SizeMode::Stretch},
                        .height = guikit::AxisSize{guikit::SizeMode::Stretch}
                    },
                    [&](guikit::ICanvas& canvas, guikit::Rect b, const guikit::Response&, const guikit::UiTheme&) {
                        guikit::GpuShaderPassDesc pass{};
                        pass.widgetId = 0x201u;
                        pass.plotRect = b;
                        pass.clipRect = b;
                        pass.bgColor = guikit::Color(8, 12, 18, 255);
                        pass.dataField = keel::MdRef<keel::f32, 2>(keel::ArrayRef<keel::f32>(st.specField.data(), st.specField.size()), kSpecRows, kSpecCols);
                        pass.lutAbgr256 = keel::ArrayRef<keel::u32>(st.specLut.data(), st.specLut.size());
                        pass.fullGeneration = st.specGen;
                        pass.headRow = st.specHead;
                        pass.dataNormOffset = 0.0f;
                        pass.dataNormScale = 1.0f;
                        canvas.DrawGpuShaderPass(pass, false);
                    }
                ));
            }
        } else if (st.activeTab == 1u) {
            auto mainRow = guikit::Row(ui, {.gap = 12.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}});
            {
                auto side = guikit::Card(ui, {.gap = 8.0f, .width = guikit::AxisSize::Fixed(280.0f), .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "/data Storage"});
                guikit::Text(ui, st.fsStatus.as_ref(), {.role = guikit::TextRole::BodySmall, .variant = guikit::UiVariant::Info});
                if (session && session->is_data_mounted()) {
                    guikit::Text(ui, ui.Format("Block: {}", session->block_device_name()));
                }
                if (guikit::Button(ui, "Refresh /data", {.style = guikit::ButtonStyle::Soft})) {
                    st.RefreshDir();
                }
                for (keel::usize i = 0u; i < st.dirEntries.size(); ++i) {
                    guikit::Text(ui, st.dirEntries[i].as_ref(), {.role = guikit::TextRole::BodySmall});
                }
            }
            {
                auto ed = guikit::Card(ui, {.gap = 8.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "Editor (/data/notes.txt)"});
                {
                    auto bar = guikit::Row(ui, {.gap = 8.0f});
                    if (guikit::Button(ui, "Save", {.variant = guikit::UiVariant::Primary})) {
                        const auto err = keel::fs_write_text("/data/notes.txt", st.editorText.as_ref());
                        st.fsStatus = err.is_ok() ? "Saved /data/notes.txt" : "Save failed (no /data)";
                        if (err.is_ok()) st.RefreshDir();
                    }
                    if (guikit::Button(ui, "Reload", {.style = guikit::ButtonStyle::Soft})) {
                        auto r = keel::fs_read_text("/data/notes.txt");
                        if (r.is_ok()) {
                            st.editorText = keel::move(r.value());
                            st.fsStatus = "Reloaded /data/notes.txt";
                        } else {
                            st.fsStatus = "Reload failed (missing file)";
                        }
                    }
                    if (guikit::Button(ui, "New", {.style = guikit::ButtonStyle::Ghost})) {
                        st.editorText.clear();
                        st.fsStatus = "Cleared buffer";
                    }
                }
                guikit::TextAreaOptions taOpts{};
                taOpts.showLineNumbers = true;
                taOpts.height = guikit::AxisSize{guikit::SizeMode::Stretch};
                keel::discard(guikit::TextArea(ui, st.editorText, taOpts));
            }
        } else if (st.activeTab == 2u) {
            auto mainRow = guikit::Row(ui, {.gap = 12.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}});
            {
                auto hw = guikit::Card(ui, {.gap = 8.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "Hardware & Buses"});
                if (session) {
                    guikit::Text(ui, ui.Format("PCIe Devices: {}", session->pcie_device_count()));
                    guikit::Text(ui, ui.Format("xHCI Buses: {} | Total IRQs: {}",
                                               session->xhci_bus_count(), session->total_xhci_irqs()));
                    guikit::Text(ui, ui.Format("PS/2 Keyboard: {} | AUX Mouse: {}",
                                               session->ps2_keyboard().is_present() ? "Present" : "No",
                                               session->ps2_mouse().is_present() ? "Present" : "No"));
                    guikit::Text(ui, ui.Format("I2C-HID Touchpads: {}",
                                               session->i2c_touchpad_count()));
                    guikit::Text(ui, ui.Format("Audio: {}",
                                               session->audio_driver() ? session->audio_name() : keel::StringRef("None")));
                    const auto tlm = session->laptop_telemetry();
                    guikit::Text(ui, ui.Format("CPU: {} MHz | Temp: {} C | Backlight: {}%",
                                               tlm.cpu_freq_mhz, tlm.cpu_temp_c, tlm.backlight_percent));
                    guikit::Text(ui, ui.Format("Storage (/data): {} ({})",
                                               session->is_data_mounted() ? "Mounted" : "Not mounted",
                                               session->block_device_name()));
                    guikit::Text(ui, ui.Format("Network: {} ({}) {}",
                                               session->is_network_up() ? "UP" : "Offline",
                                               session->nic_name(),
                                               session->ip_string()));
                    if (guikit::Button(ui, "Rescan USB Hot-Plug", {.variant = guikit::UiVariant::Primary})) {
                        const auto hp = session->poll_usb_hotplug();
                        if (!session->audio_driver()) {
                            keel::discard(session->ensure_audio_driver());
                        }
                        st.fsStatus = keel::format_small<128>("USB rescan: +{} -{}", hp.added, hp.removed);
                    }
                    if (!session->is_network_up()) {
                        if (guikit::Button(ui, "Connect Network (DHCP)", {.style = guikit::ButtonStyle::Soft})) {
                            const bool ok = session->poll_network_hotplug(2000u);
                            st.fsStatus = ok ? "Network connected" : "No link / DHCP failed";
                        }
                    }
                    {
                        auto pwrRow = guikit::Row(ui, {.gap = 8.0f});
                        if (guikit::Button(ui, "Reboot", {.style = guikit::ButtonStyle::Soft})) {
                            session->sync_storage();
                            keel::bare::system_reboot();
                        }
                        if (guikit::Button(ui, "Power Off", {.style = guikit::ButtonStyle::Soft, .variant = guikit::UiVariant::Danger})) {
                            session->sync_storage();
                            keel::bare::system_power_off();
                        }
                    }
                    guikit::Text(ui, st.fsStatus.as_ref(), {.role = guikit::TextRole::BodySmall, .variant = guikit::UiVariant::Info});
                }
            }
            {
                auto pres = guikit::Card(ui, {.gap = 8.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "Display & Presenter"});
                if (bareWin) {
                    const auto& pr = bareWin->Presenter();
                    const auto* disp = bareWin->GetDisplayDriver();
                    const auto* gles = bareWin->GetGlEs3Driver();
                    guikit::Text(ui, ui.Format("Platform: {}", bareWin->GetPlatformName()));
                    if (disp != nullptr) {
                        guikit::Text(ui, ui.Format("Display Driver: {} ({} buf)",
                                                   disp->backend_name(), disp->scanout_count()));
                    }
                    guikit::Text(ui, ui.Format("3D Renderer: {}",
                                               (bareWin->IsGpu3dActive() && gles != nullptr)
                                                   ? gles->backend_name()
                                                   : keel::StringRef("SwCanvas (CPU)")));
                    guikit::Text(ui, ui.Format("Framebuffer: {}x{} pitch={}",
                                               pr.Width(), pr.Height(), pr.FramebufferInfo().pitch_bytes));
                    if (bareWin->IsGpu3dActive()) {
                        guikit::Text(ui, ui.Format("GPU Swaps: {}", bareWin->GpuSwapCount()));
                    } else {
                        guikit::Text(ui, ui.Format("Frames Presented: {}", pr.PresentCount()));
                        guikit::Text(ui, ui.Format("Page Flips: {}", pr.FlipCount()));
                        guikit::Text(ui, ui.Format("Cursor Tile Flushes: {}", pr.CursorFlushCount()));
                        guikit::Text(ui, ui.Format("Pixels Flushed (WC): {}", pr.PixelsFlushed()));
                    }
                    guikit::ProgressBar(ui, keel::as<keel::f64>(keel::clamp(st.fps / 60.0f, 0.0f, 1.0f)), 0.0, 1.0,
                                        {.showValue = false, .variant = guikit::UiVariant::Success});
                    if (disp != nullptr) {
                        if (guikit::Slider(ui, st.backlightPct, 10.0f, 100.0f, {.textLeft = "Backlight", .valueFormat = "{:.0f}%"})) {
                            const keel::u8 targetBl = keel::as<keel::u8>(keel::clamp(keel::round_i32(st.backlightPct), 10, 100));
                            if (targetBl != st.appliedBacklightPct) {
                                keel::discard(const_cast<keel::bare::DisplayDriver*>(disp)->display_set_backlight_percent(targetBl));
                                st.appliedBacklightPct = targetBl;
                            }
                        }
                    }
                }
            }
        } else {
            auto mainRow = guikit::Row(ui, {.gap = 12.0f, .height = guikit::AxisSize{guikit::SizeMode::Stretch}});
            {
                auto ctrl = guikit::Card(ui, {.gap = 10.0f, .width = guikit::AxisSize::Fixed(280.0f), .height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "3D Camera"});
                keel::discard(guikit::Slider(ui, st.yawDeg, 0.0f, 360.0f, {.textLeft = "Yaw", .valueFormat = "{:.0f}°"}));
                keel::discard(guikit::Slider(ui, st.pitchDeg, -80.0f, 80.0f, {.textLeft = "Pitch", .valueFormat = "{:.0f}°"}));
                if (guikit::Button(ui, st.autoSpin ? "Pause Spin" : "Resume Spin", {.style = guikit::ButtonStyle::Soft})) {
                    st.autoSpin = !st.autoSpin;
                }
                guikit::Text(ui, "Кириллица и Latin: АБВГД abcde 012345", {.role = guikit::TextRole::BodySmall});
            }
            {
                auto stage = guikit::Card(ui, {.height = guikit::AxisSize{guikit::SizeMode::Stretch}, .title = "Software Z-Buffer 3D Cube"});
                keel::discard(guikit::CanvasWidget(
                    ui,
                    guikit::CanvasWidgetOptions{
                        .intrinsicSize = {640.0f, 420.0f},
                        .alwaysDirty = true,
                        .width = guikit::AxisSize{guikit::SizeMode::Stretch},
                        .height = guikit::AxisSize{guikit::SizeMode::Stretch}
                    },
                    [&](guikit::ICanvas& canvas, guikit::Rect b, const guikit::Response&, const guikit::UiTheme&) {
                        canvas.DrawRoundRect(b, 8.0f, guikit::Color(12, 16, 24, 255));
                        const keel::f32 deg2rad = 0.01745329f;
                        const keel::f32 yaw = st.yawDeg * deg2rad;
                        const keel::f32 pitch = st.pitchDeg * deg2rad;
                        const keel::f32 scale = keel::min(b.w, b.h) * 0.28f;
                        const keel::f32 cx = b.x + b.w * 0.5f;
                        const keel::f32 cy = b.y + b.h * 0.5f;

                        static constexpr Vec3f kCube[8] = {
                            {-1.0f, -1.0f, -1.0f}, { 1.0f, -1.0f, -1.0f},
                            { 1.0f,  1.0f, -1.0f}, {-1.0f,  1.0f, -1.0f},
                            {-1.0f, -1.0f,  1.0f}, { 1.0f, -1.0f,  1.0f},
                            { 1.0f,  1.0f,  1.0f}, {-1.0f,  1.0f,  1.0f}
                        };
                        static constexpr keel::u32 kFaces[12][3] = {
                            {0, 1, 2}, {0, 2, 3}, {4, 6, 5}, {4, 7, 6},
                            {0, 4, 5}, {0, 5, 1}, {3, 2, 6}, {3, 6, 7},
                            {0, 3, 7}, {0, 7, 4}, {1, 5, 6}, {1, 6, 2}
                        };
                        static constexpr guikit::Color kFaceCols[6] = {
                            guikit::Color(224, 92, 76, 255),
                            guikit::Color(68, 198, 146, 255),
                            guikit::Color(86, 152, 245, 255),
                            guikit::Color(238, 186, 64, 255),
                            guikit::Color(178, 108, 240, 255),
                            guikit::Color(58, 206, 224, 255)
                        };

                        guikit::Vertex3D proj[8]{};
                        for (keel::usize i = 0u; i < 8u; ++i) {
                            const Vec3f r = RotateVec3(kCube[i], yaw, pitch);
                            const keel::f32 persp = 3.2f / (3.2f - r.z * 0.65f);
                            proj[i].pos = {cx + r.x * scale * persp, cy + r.y * scale * persp};
                            proj[i].depth = r.z * 0.5f;
                        }
                        guikit::Vertex3D tris[36]{};
                        for (keel::usize f = 0u; f < 12u; ++f) {
                            const guikit::Color col = kFaceCols[f / 2u];
                            for (keel::usize v = 0u; v < 3u; ++v) {
                                tris[f * 3u + v] = proj[kFaces[f][v]];
                                tris[f * 3u + v].color = col;
                            }
                        }
                        guikit::Scene3DPassDesc scene{};
                        scene.viewportRect = b;
                        scene.opaqueVertices = keel::ArrayRef<guikit::Vertex3D>(tris, 36u);
                        canvas.DrawScene3D(scene);
                    }
                ));
            }
        }
    }));

    return 0;
}

#else
int main() {
    return 0;
}
#endif
