#pragma once

#include "guikit/backend/i_platform_window.hpp"
#include "guikit/bare/input_keymap.hpp"
#include "guikit/bare/wc_presenter.hpp"
#include "keel/core.h"
#include "keel/string.h"

#if defined(KEEL_FREESTANDING)
#include "keel/atomic.h"
#include "keel/bare/cpu.h"
#include "keel/bare/sched.h"
#include "keel/bare/system_session.h"
#include "keel/bare/gpu_hal.h"
#include "keel/static_array.h"
#include "keel/sync.h"

namespace guikit::bare {

/// Registers or clears an externally mounted `/data` VFS device (e.g. USB Mass Storage `KEEL_LIVE`).
void SetExternalDataVfsState(bool mounted, keel::StringRef deviceName) noexcept;
[[nodiscard]] bool IsExternalDataVfsMounted() noexcept;
[[nodiscard]] keel::StringRef GetExternalDataVfsDeviceName() noexcept;

/// Bare-metal `IPlatformWindow` backed by `keel::bare::SystemSession`, unified
/// `DisplayDriver` / `GlEs3Driver` HAL, `BareWcPresenter`, and `BareInputTranslator`.
class BarePlatformWindow final : public IPlatformWindow {
public:
    explicit BarePlatformWindow(keel::bare::SystemSession* session = nullptr) noexcept;
    ~BarePlatformWindow() override;

    BarePlatformWindow(const BarePlatformWindow&) = delete;
    BarePlatformWindow& operator=(const BarePlatformWindow&) = delete;

    bool Create(const PlatformWindowDesc& desc, Context& ui, WindowHostCallbacks callbacks) override;
    void Destroy() noexcept override;

    bool PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) override;
    bool MakeContextCurrent() noexcept override;
    void SwapBuffers() noexcept override;
    [[nodiscard]] GlProcAddressFn GetGlProcAddressFn() const noexcept override;

    [[nodiscard]] keel::UniquePtr<ICanvas> CreateDefaultCanvas() override;
    [[nodiscard]] keel::UniquePtr<ICanvas> CreateAlternateCanvas(bool preferCpu) override;
    void PresentCpuFramebuffer(
        const keel::u32* pixels,
        keel::u32 width,
        keel::u32 height,
        keel::u32 stride,
        SurfacePixelFormat format,
        keel::ArrayRef<Rect> dirtyRects,
        bool fullRepaint,
        ICanvas& canvas
    ) noexcept override;

    [[nodiscard]] keel::i32 GetFramebufferWidth() const noexcept override { return m_fbWidth; }
    [[nodiscard]] keel::i32 GetFramebufferHeight() const noexcept override { return m_fbHeight; }
    [[nodiscard]] keel::f32 GetDpiScale() const noexcept override { return m_dpiScale; }
    [[nodiscard]] keel::f32 GetDisplayPixelsPerMm() const noexcept override { return m_pixelsPerMm; }
    [[nodiscard]] bool ShouldRenderFrame() const noexcept override { return !m_skipRenderThisStep; }
    [[nodiscard]] bool IsVsyncEnabled() const noexcept override { return m_vsync; }
    void SetVsyncEnabled(bool enabled) noexcept override {
        m_vsync = enabled;
        if (m_gles3 != nullptr) {
            m_gles3->gles_set_vsync(enabled);
        }
    }
    void SetCursor(CursorType cursor) noexcept override;
    void RequestClose() noexcept override;
    [[nodiscard]] keel::StringRef GetPlatformName() const noexcept override;
    void QueryPlatformDiagnostics(PlatformDiagnostics& out) const noexcept override;

    [[nodiscard]] BareWcPresenter& Presenter() noexcept { return m_presenter; }
    [[nodiscard]] const BareWcPresenter& Presenter() const noexcept { return m_presenter; }
    [[nodiscard]] BareInputTranslator& Input() noexcept { return m_input; }
    [[nodiscard]] const BareInputTranslator& Input() const noexcept { return m_input; }
    [[nodiscard]] keel::bare::SystemSession* Session() const noexcept { return m_session; }
    [[nodiscard]] keel::bare::DisplayDriver* GetDisplayDriver() const noexcept { return m_display; }
    [[nodiscard]] keel::bare::GlEs3Driver* GetGlEs3Driver() const noexcept { return m_gles3; }
    [[nodiscard]] bool IsGpu3dActive() const noexcept { return m_gpu3dActive; }
    [[nodiscard]] bool IsVirglActive() const noexcept {
        return m_gpu3dActive && m_gles3 != nullptr &&
               m_gles3->backend_kind() == keel::bare::GpuBackendKind::VirtioGpu;
    }
    [[nodiscard]] keel::StringRef ActiveGpuBackendName() const noexcept;
    [[nodiscard]] keel::ByteRef ActiveScanoutBytes() const noexcept;
    [[nodiscard]] keel::u64 GpuSwapCount() const noexcept { return m_gpuSwapCount; }
    [[nodiscard]] bool ReadbackGpuFrame() noexcept;

private:
    static constexpr keel::usize kInputQueueCap = 256u;
    static constexpr keel::usize kMaxRenderWorkers = 7u;
    using TileBodyFn = void(*)(keel::u32 tileIdx, void* bodyCtx);

    enum class QueuedInputKind : keel::u8 {
        Ps2Key = 0,
        UsbKey = 1,
        UsbPointer = 2,
        HotplugRepaint = 3
    };

    struct QueuedInputEvent {
        QueuedInputKind kind{QueuedInputKind::UsbPointer};
        bool hasButtonTransition{false};
        keel::u64 timestampNs{0u};
        keel::bare::Ps2KeyEvent ps2{};
        keel::bare::UsbKeyEvent usbKey{};
        keel::bare::UsbPointerEvent usbPtr{};
        keel::i32 wheelAccum{0};
    };

    static void InputWorkerEntry(void* arg) noexcept;
    void InputWorkerLoop() noexcept;
    void StopInputWorker() noexcept;
    void EnqueueInputEventLocked(const QueuedInputEvent& ev) noexcept;
    bool DrainQueuedEvents(Context& ui);

    static void RenderWorkerEntry(void* arg) noexcept;
    static void ParallelTileEntry(keel::u32 tileCount, void* userCtx, TileBodyFn tileBody, void* bodyCtx) noexcept;
    void RenderWorkerLoop() noexcept;
    void StartRenderPool() noexcept;
    void StopRenderPool() noexcept;
    void DispatchParallelTiles(keel::u32 tileCount, TileBodyFn tileBody, void* bodyCtx) noexcept;
    void UpdateDisplayMetrics(const keel::bare::FramebufferInfo& fb) noexcept;
    void PollDisplayResize(Context& ui);

    keel::bare::SystemSession* m_session{nullptr};
    keel::bare::DisplayDriver* m_display{nullptr};
    keel::bare::GlEs3Driver* m_gles3{nullptr};
    bool m_gpu3dActive{false};
    keel::u64 m_gpuSwapCount{0u};
    Context* m_boundUi{nullptr};
    WindowHostCallbacks m_callbacks{};
    BareWcPresenter m_presenter{};
    BareInputTranslator m_input{};
    keel::String m_clipboard;
    keel::i32 m_fbWidth{1280};
    keel::i32 m_fbHeight{800};
    bool m_highDpi{true};
    keel::f32 m_dpiScale{1.0f};
    keel::f32 m_pixelsPerMm{96.0f / 25.4f};
    bool m_vsync{true};
    keel::Atomic<bool> m_closeRequested{false};
    bool m_skipRenderThisStep{false};
    CursorType m_activeCursor{CursorType::Default};
    keel::u64 m_lastHotplugNs{0u};

    keel::Mutex m_queueLock{};
    keel::CondVar m_queueCv{};
    keel::StaticArray<QueuedInputEvent, kInputQueueCap> m_inputQueue{};
    keel::usize m_queueHead{0u};
    keel::usize m_queueCount{0u};
    keel::u8 m_workerPrevButtons{0u};
    keel::u8 m_drainPrevButtons{0u};
    keel::i32 m_workerPtrX{640};
    keel::i32 m_workerPtrY{400};
    keel::Atomic<bool> m_workerRunning{false};
    keel::Atomic<bool> m_workerStop{false};
    keel::u64 m_workerHandle{0u};

    keel::Mutex m_renderLock{};
    keel::CondVar m_renderWorkCv{};
    keel::CondVar m_renderDoneCv{};
    keel::u64 m_renderEpoch{0u};
    keel::u32 m_renderTileCount{0u};
    TileBodyFn m_renderTileBody{nullptr};
    void* m_renderBodyCtx{nullptr};
    keel::Atomic<keel::u32> m_renderNextTile{0u};
    keel::u32 m_renderPendingWorkers{0u};
    bool m_renderStop{false};
    keel::Atomic<bool> m_renderPoolRunning{false};
    keel::StaticArray<keel::u64, kMaxRenderWorkers> m_renderWorkerHandles{};
    keel::u32 m_renderWorkerCount{0u};
};

} // namespace guikit::bare

#endif // KEEL_FREESTANDING
