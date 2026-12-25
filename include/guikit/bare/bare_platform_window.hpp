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
#include "keel/static_array.h"
#include "keel/sync.h"

namespace guikit::bare {

/// Bare-metal `IPlatformWindow` backed by `keel::bare::SystemSession`, `BareWcPresenter`,
/// `BareInputTranslator`, and `guikit::sw::SwCanvas`.
class BarePlatformWindow final : public IPlatformWindow {
public:
    explicit BarePlatformWindow(keel::bare::SystemSession* session = nullptr) noexcept;
    ~BarePlatformWindow() override;

    BarePlatformWindow(const BarePlatformWindow&) = delete;
    BarePlatformWindow& operator=(const BarePlatformWindow&) = delete;

    bool Create(const PlatformWindowDesc& desc, Context& ui, WindowHostCallbacks callbacks) override;
    void Destroy() noexcept override;

    bool PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) override;
    void SwapBuffers() noexcept override {}

    [[nodiscard]] keel::UniquePtr<ICanvas> CreateDefaultCanvas() override;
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
    [[nodiscard]] bool ShouldRenderFrame() const noexcept override { return !m_skipRenderThisStep; }
    [[nodiscard]] bool IsVsyncEnabled() const noexcept override { return m_vsync; }
    void SetVsyncEnabled(bool enabled) noexcept override { m_vsync = enabled; }
    void SetCursor(CursorType cursor) noexcept override;
    void RequestClose() noexcept override;
    [[nodiscard]] keel::StringRef GetPlatformName() const noexcept override;

    [[nodiscard]] BareWcPresenter& Presenter() noexcept { return m_presenter; }
    [[nodiscard]] const BareWcPresenter& Presenter() const noexcept { return m_presenter; }
    [[nodiscard]] BareInputTranslator& Input() noexcept { return m_input; }
    [[nodiscard]] const BareInputTranslator& Input() const noexcept { return m_input; }
    [[nodiscard]] keel::bare::SystemSession* Session() const noexcept { return m_session; }

private:
    static constexpr keel::usize kInputQueueCap = 256u;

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

    keel::bare::SystemSession* m_session{nullptr};
    Context* m_boundUi{nullptr};
    WindowHostCallbacks m_callbacks{};
    BareWcPresenter m_presenter{};
    BareInputTranslator m_input{};
    keel::String m_clipboard;
    keel::i32 m_fbWidth{1280};
    keel::i32 m_fbHeight{800};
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
};

} // namespace guikit::bare

#endif // KEEL_FREESTANDING
