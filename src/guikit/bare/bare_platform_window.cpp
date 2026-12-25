#include "guikit/bare/bare_platform_window.hpp"

#if defined(KEEL_FREESTANDING)

#include "guikit/bare.hpp"
#include "guikit/context.hpp"
#include "guikit/sw.hpp"
#include "keel/bare/arch.h"
#include "keel/math.h"
#include "keel/static_array.h"
#include "keel/time.h"

namespace guikit::bare {

BarePlatformWindow::BarePlatformWindow(keel::bare::SystemSession* session) noexcept
    : m_session(session) {}

BarePlatformWindow::~BarePlatformWindow() {
    Destroy();
}

bool BarePlatformWindow::Create(const PlatformWindowDesc& desc, Context& ui, WindowHostCallbacks callbacks) {
    StopInputWorker();
    m_boundUi = &ui;
    m_callbacks = keel::move(callbacks);
    m_vsync = desc.vsync;
    m_closeRequested.store(false, keel::MemoryOrder::Release);
    m_activeCursor = CursorType::Default;

    if (!m_session) {
        m_session = GetActiveSystemSession();
    }

    if (m_session && m_session->has_framebuffer()) {
        const auto& fb = m_session->framebuffer_info();
        m_fbWidth = keel::as<keel::i32>(fb.width);
        m_fbHeight = keel::as<keel::i32>(fb.height);
        m_presenter.Attach(fb, m_session->vram_wc());
    } else {
        m_fbWidth = keel::max(320, desc.width);
        m_fbHeight = keel::max(240, desc.height);
    }

    m_input.SetViewportSize(m_fbWidth, m_fbHeight);
    m_workerPtrX = m_input.PointerX();
    m_workerPtrY = m_input.PointerY();
    m_workerPrevButtons = 0u;
    m_drainPrevButtons = 0u;
    m_queueHead = 0u;
    m_queueCount = 0u;

    m_presenter.UpdateCursor(m_input.PointerX(), m_input.PointerY(), m_activeCursor, true);
    m_presenter.Clear(ui.GetThemePalette().background);
    m_lastHotplugNs = keel::monotonic_ns();

    ui.SetClipboardCallbacks(
        [this]() -> keel::String {
            return m_clipboard.clone();
        },
        [this](keel::StringRef text) {
            m_clipboard.assign(text);
        }
    );

    if (m_callbacks.onResize) {
        m_callbacks.onResize(m_fbWidth, m_fbHeight);
    }

    if (m_session != nullptr && keel::bare::sched_is_active()) {
        keel::bare::SchedThreadOptions opts{};
        opts.name = "guikit_input";
        opts.stack_pages = 16u;
        opts.priority = keel::bare::SchedPriority::RealTime;
        const keel::u32 cpus = keel::bare::online_cpu_count();
        opts.cpu_affinity_mask = (cpus > 1u && cpus <= 64u) ? (keel::u64{1u} << (cpus - 1u)) : 0u;
        m_workerStop.store(false, keel::MemoryOrder::Release);
        const auto spawnRes = keel::bare::sched_spawn_thread_ex(&BarePlatformWindow::InputWorkerEntry, this, opts);
        if (spawnRes.is_ok()) {
            m_workerHandle = spawnRes.value();
            m_workerRunning.store(true, keel::MemoryOrder::Release);
        }
    }
    return true;
}

void BarePlatformWindow::Destroy() noexcept {
    StopInputWorker();
    m_presenter.Detach();
    m_boundUi = nullptr;
    m_callbacks = {};
    m_clipboard.clear();
}

void BarePlatformWindow::InputWorkerEntry(void* arg) noexcept {
    if (arg != nullptr) {
        static_cast<BarePlatformWindow*>(arg)->InputWorkerLoop();
    }
}

void BarePlatformWindow::StopInputWorker() noexcept {
    if (m_workerRunning.load(keel::MemoryOrder::Acquire)) {
        m_workerStop.store(true, keel::MemoryOrder::Release);
        keel::discard(keel::bare::sched_join_thread(m_workerHandle));
        m_workerHandle = 0u;
        m_workerRunning.store(false, keel::MemoryOrder::Release);
    }
}

void BarePlatformWindow::EnqueueInputEventLocked(const QueuedInputEvent& ev) noexcept {
    if (ev.kind == QueuedInputKind::UsbPointer && !ev.hasButtonTransition && m_queueCount > 0u) {
        const keel::usize tailIdx = (m_queueHead + m_queueCount - 1u) % kInputQueueCap;
        QueuedInputEvent& tail = m_inputQueue[tailIdx];
        if (tail.kind == QueuedInputKind::UsbPointer &&
            !tail.hasButtonTransition &&
            tail.usbPtr.is_absolute == ev.usbPtr.is_absolute) {
            if (ev.usbPtr.is_absolute) {
                tail.usbPtr.abs_x = ev.usbPtr.abs_x;
                tail.usbPtr.abs_y = ev.usbPtr.abs_y;
                tail.usbPtr.buttons = ev.usbPtr.buttons;
                tail.wheelAccum = keel::clamp(tail.wheelAccum + ev.wheelAccum, -120, 120);
                tail.timestampNs = ev.timestampNs;
                return;
            }
            const keel::i32 sumDx = keel::as<keel::i32>(tail.usbPtr.dx) + keel::as<keel::i32>(ev.usbPtr.dx);
            const keel::i32 sumDy = keel::as<keel::i32>(tail.usbPtr.dy) + keel::as<keel::i32>(ev.usbPtr.dy);
            if (sumDx >= -32768 && sumDx <= 32767 && sumDy >= -32768 && sumDy <= 32767) {
                tail.usbPtr.dx = keel::as<keel::i16>(sumDx);
                tail.usbPtr.dy = keel::as<keel::i16>(sumDy);
                tail.usbPtr.buttons = ev.usbPtr.buttons;
                tail.wheelAccum = keel::clamp(tail.wheelAccum + ev.wheelAccum, -120, 120);
                tail.timestampNs = ev.timestampNs;
                return;
            }
        }
    }

    if (m_queueCount >= kInputQueueCap) {
        // Prefer dropping an older coalescible move slot before evicting a discrete event.
        bool droppedMove = false;
        for (keel::usize i = 0u; i < m_queueCount; ++i) {
            const keel::usize idx = (m_queueHead + i) % kInputQueueCap;
            const QueuedInputEvent& slot = m_inputQueue[idx];
            if (slot.kind == QueuedInputKind::UsbPointer && !slot.hasButtonTransition && slot.wheelAccum == 0) {
                for (keel::usize j = i; j + 1u < m_queueCount; ++j) {
                    const keel::usize dstIdx = (m_queueHead + j) % kInputQueueCap;
                    const keel::usize srcIdx = (m_queueHead + j + 1u) % kInputQueueCap;
                    m_inputQueue[dstIdx] = m_inputQueue[srcIdx];
                }
                --m_queueCount;
                droppedMove = true;
                break;
            }
        }
        if (!droppedMove) {
            m_queueHead = (m_queueHead + 1u) % kInputQueueCap;
            --m_queueCount;
        }
    }

    const keel::usize writeIdx = (m_queueHead + m_queueCount) % kInputQueueCap;
    m_inputQueue[writeIdx] = ev;
    ++m_queueCount;
}

void BarePlatformWindow::InputWorkerLoop() noexcept {
    while (!m_workerStop.load(keel::MemoryOrder::Acquire)) {
        const keel::u64 nowNs = keel::monotonic_ns();
        bool anyEnqueued = false;

        if (m_session) {
            keel::StaticArray<keel::bare::Ps2KeyEvent, 16> ps2Events{};
            keel::usize nPs2 = 0u;
            if (m_session->ps2_keyboard().is_present()) {
                keel::bare::Ps2KeyEvent pev{};
                while (nPs2 < ps2Events.size() && m_session->ps2_keyboard().poll_event(pev)) {
                    ps2Events[nPs2++] = pev;
                }
            }

            keel::StaticArray<keel::bare::UsbKeyEvent, 16> keyEvents{};
            const keel::usize nk = m_session->poll_usb_keyboards(keyEvents.as_mut_ref());

            keel::StaticArray<keel::bare::UsbPointerEvent, 16> ptrEvents{};
            const keel::usize np = m_session->poll_usb_pointers(ptrEvents.as_mut_ref());

            bool hotplugChanged = false;
            if (nowNs - m_lastHotplugNs >= 250000000ULL) {
                m_lastHotplugNs = nowNs;
                const auto hp = m_session->poll_usb_hotplug();
                hotplugChanged = (hp.added > 0u || hp.removed > 0u);
            }

            const keel::i32 viewW = keel::max(1, m_fbWidth);
            const keel::i32 viewH = keel::max(1, m_fbHeight);
            for (keel::usize i = 0u; i < np; ++i) {
                const auto& ev = ptrEvents[i];
                keel::i32 nx = m_workerPtrX;
                keel::i32 ny = m_workerPtrY;
                if (ev.is_absolute) {
                    nx = keel::as<keel::i32>((keel::as<keel::u64>(ev.abs_x) * keel::as<keel::u64>(viewW - 1)) / 32767ULL);
                    ny = keel::as<keel::i32>((keel::as<keel::u64>(ev.abs_y) * keel::as<keel::u64>(viewH - 1)) / 32767ULL);
                } else {
                    nx = keel::clamp(m_workerPtrX + keel::as<keel::i32>(ev.dx), 0, viewW - 1);
                    ny = keel::clamp(m_workerPtrY + keel::as<keel::i32>(ev.dy), 0, viewH - 1);
                }
                if (nx != m_workerPtrX || ny != m_workerPtrY) {
                    m_workerPtrX = nx;
                    m_workerPtrY = ny;
                    m_presenter.MoveCursor(nx, ny);
                }
            }

            if (nPs2 > 0u || nk > 0u || np > 0u || hotplugChanged) {
                keel::LockGuard<keel::Mutex> guard(m_queueLock);
                for (keel::usize i = 0u; i < nPs2; ++i) {
                    QueuedInputEvent q{};
                    q.kind = QueuedInputKind::Ps2Key;
                    q.timestampNs = nowNs;
                    q.ps2 = ps2Events[i];
                    EnqueueInputEventLocked(q);
                }
                for (keel::usize i = 0u; i < nk; ++i) {
                    QueuedInputEvent q{};
                    q.kind = QueuedInputKind::UsbKey;
                    q.timestampNs = nowNs;
                    q.usbKey = keyEvents[i];
                    EnqueueInputEventLocked(q);
                }
                for (keel::usize i = 0u; i < np; ++i) {
                    QueuedInputEvent q{};
                    q.kind = QueuedInputKind::UsbPointer;
                    q.timestampNs = nowNs;
                    q.usbPtr = ptrEvents[i];
                    q.wheelAccum = keel::as<keel::i32>(ptrEvents[i].wheel);
                    q.usbPtr.wheel = 0;
                    q.hasButtonTransition = (ptrEvents[i].buttons != m_workerPrevButtons);
                    m_workerPrevButtons = ptrEvents[i].buttons;
                    EnqueueInputEventLocked(q);
                }
                if (hotplugChanged) {
                    QueuedInputEvent q{};
                    q.kind = QueuedInputKind::HotplugRepaint;
                    q.timestampNs = nowNs;
                    EnqueueInputEventLocked(q);
                }
                anyEnqueued = true;
            }
        }

        if (anyEnqueued) {
            m_queueCv.notify_one();
        }
        keel::bare::sched_sleep_ns(2000000ULL);
    }
}

bool BarePlatformWindow::DrainQueuedEvents(Context& ui) {
    bool anyEvent = false;
    bool hasMore = false;

    for (;;) {
        QueuedInputEvent ev{};
        bool have = false;
        {
            keel::LockGuard<keel::Mutex> guard(m_queueLock);
            if (m_queueCount > 0u) {
                ev = m_inputQueue[m_queueHead];
                m_queueHead = (m_queueHead + 1u) % kInputQueueCap;
                --m_queueCount;
                hasMore = (m_queueCount > 0u);
                have = true;
            }
        }
        if (!have) {
            break;
        }

        switch (ev.kind) {
            case QueuedInputKind::Ps2Key:
                anyEvent = m_input.HandlePs2KeyEvent(ev.ps2, ev.timestampNs, ui) || anyEvent;
                break;
            case QueuedInputKind::UsbKey:
                anyEvent = m_input.HandleUsbKeyEvent(ev.usbKey, ev.timestampNs, ui) || anyEvent;
                break;
            case QueuedInputKind::UsbPointer: {
                const bool btnTrans = ev.hasButtonTransition || (ev.usbPtr.buttons != m_drainPrevButtons);
                m_drainPrevButtons = ev.usbPtr.buttons;
                keel::i32 remWheel = ev.wheelAccum;
                ev.usbPtr.wheel = 0;
                if (remWheel != 0) {
                    const keel::i8 step = keel::as<keel::i8>(keel::clamp(remWheel, -127, 127));
                    ev.usbPtr.wheel = step;
                    remWheel -= keel::as<keel::i32>(step);
                }
                anyEvent = m_input.HandleUsbPointerEvent(ev.usbPtr, ui) || anyEvent;
                while (remWheel != 0) {
                    keel::bare::UsbPointerEvent extra{};
                    extra.buttons = ev.usbPtr.buttons;
                    extra.is_absolute = false;
                    const keel::i8 step = keel::as<keel::i8>(keel::clamp(remWheel, -127, 127));
                    extra.wheel = step;
                    remWheel -= keel::as<keel::i32>(step);
                    anyEvent = m_input.HandleUsbPointerEvent(extra, ui) || anyEvent;
                }
                if (btnTrans) {
                    // Preserve exact click coordinate on this frame; remaining events run next frame.
                    if (hasMore) {
                        ui.RequestRepaint(1);
                    }
                    keel::discard(m_input.PointerMoved());
                    return anyEvent;
                }
                break;
            }
            case QueuedInputKind::HotplugRepaint:
                ui.RequestRepaint(2);
                anyEvent = true;
                break;
        }
    }

    if (hasMore) {
        ui.RequestRepaint(1);
    }
    keel::discard(m_input.PointerMoved());
    return anyEvent;
}

keel::UniquePtr<ICanvas> BarePlatformWindow::CreateDefaultCanvas() {
    return guikit::sw::CreateSwCanvas(true);
}

void BarePlatformWindow::SetCursor(CursorType cursor) noexcept {
    if (cursor == m_activeCursor) {
        return;
    }
    m_activeCursor = cursor;
    m_presenter.SetCursorShape(m_activeCursor, cursor != CursorType::Hidden);
}

void BarePlatformWindow::RequestClose() noexcept {
    {
        keel::LockGuard<keel::Mutex> guard(m_queueLock);
        m_closeRequested.store(true, keel::MemoryOrder::Release);
    }
    m_queueCv.notify_one();
}

keel::StringRef BarePlatformWindow::GetPlatformName() const noexcept {
#if defined(__aarch64__)
    return "keel::bare (AArch64)";
#elif defined(__riscv)
    return "keel::bare (RISC-V 64)";
#elif defined(__loongarch__)
    return "keel::bare (LoongArch64)";
#elif defined(__x86_64__)
    return "keel::bare (x86_64 UEFI)";
#else
    return "keel::bare";
#endif
}

bool BarePlatformWindow::PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) {
    m_skipRenderThisStep = false;
    if (m_closeRequested.load(keel::MemoryOrder::Acquire)) {
        if (!m_callbacks.onCloseRequested || m_callbacks.onCloseRequested()) {
            return false;
        }
        m_closeRequested.store(false, keel::MemoryOrder::Release);
    }

    if (m_workerRunning.load(keel::MemoryOrder::Acquire)) {
        bool anyEvent = DrainQueuedEvents(ui);
        if (m_input.TickRepeat(keel::monotonic_ns(), ui)) {
            anyEvent = true;
        }
        if (!reactiveMode || anyEvent || ui.NeedsRepaint()) {
            return true;
        }
        if (sleepTimeoutMs == 0) {
            m_skipRenderThisStep = true;
            return true;
        }

        const keel::i32 waitMs = (sleepTimeoutMs < 0) ? 250 : sleepTimeoutMs;
        const keel::u64 endNs = keel::monotonic_ns() + keel::as<keel::u64>(waitMs) * 1000000ULL;
        while (keel::monotonic_ns() < endNs) {
            const keel::u64 nowNs = keel::monotonic_ns();
            if (nowNs >= endNs) break;
            const keel::u64 remMs = (endNs - nowNs + 999999ULL) / 1000000ULL;
            const keel::u64 waitChunkMs = m_input.HasActiveRepeat() ? keel::min<keel::u64>(remMs, 16u) : remMs;
            {
                keel::UniqueLock<keel::Mutex> lock(m_queueLock);
                keel::discard(m_queueCv.wait_for_ms(lock, waitChunkMs, [&]() noexcept {
                    return m_queueCount > 0u || m_closeRequested.load(keel::MemoryOrder::Acquire);
                }));
            }
            if (m_closeRequested.load(keel::MemoryOrder::Acquire)) {
                break;
            }
            if (DrainQueuedEvents(ui) || m_input.TickRepeat(keel::monotonic_ns(), ui) || ui.NeedsRepaint()) {
                anyEvent = true;
                break;
            }
        }
        if (!anyEvent && !ui.NeedsRepaint() && sleepTimeoutMs < 0) {
            m_skipRenderThisStep = true;
        }
        return true;
    }

    auto pollOnce = [&]() -> bool {
        const keel::u64 nowNs = keel::monotonic_ns();
        bool anyEvent = false;

        if (m_session) {
            if (m_session->ps2_keyboard().is_present()) {
                keel::bare::Ps2KeyEvent pev{};
                while (m_session->ps2_keyboard().poll_event(pev)) {
                    anyEvent = m_input.HandlePs2KeyEvent(pev, nowNs, ui) || anyEvent;
                }
            }

            keel::StaticArray<keel::bare::UsbKeyEvent, 16> keyEvents{};
            const keel::usize nk = m_session->poll_usb_keyboards(keyEvents.as_mut_ref());
            for (keel::usize i = 0u; i < nk; ++i) {
                anyEvent = m_input.HandleUsbKeyEvent(keyEvents[i], nowNs, ui) || anyEvent;
            }

            keel::StaticArray<keel::bare::UsbPointerEvent, 16> ptrEvents{};
            const keel::usize np = m_session->poll_usb_pointers(ptrEvents.as_mut_ref());
            for (keel::usize i = 0u; i < np; ++i) {
                anyEvent = m_input.HandleUsbPointerEvent(ptrEvents[i], ui) || anyEvent;
            }

            if (nowNs - m_lastHotplugNs >= 250000000ULL) {
                m_lastHotplugNs = nowNs;
                const auto hp = m_session->poll_usb_hotplug();
                if (hp.added > 0u || hp.removed > 0u) {
                    ui.RequestRepaint(2);
                }
            }
        }

        if (m_input.TickRepeat(nowNs, ui)) {
            anyEvent = true;
        }

        if (m_input.PointerMoved()) {
            m_presenter.MoveCursor(m_input.PointerX(), m_input.PointerY());
        }
        return anyEvent;
    };

    bool anyEvent = pollOnce();
    if (!reactiveMode || anyEvent || ui.NeedsRepaint()) {
        return true;
    }

    if (sleepTimeoutMs == 0) {
        m_skipRenderThisStep = true;
        return true;
    }

    const keel::i32 waitMs = (sleepTimeoutMs < 0) ? 250 : sleepTimeoutMs;
    const keel::u64 endNs = keel::monotonic_ns() + keel::as<keel::u64>(waitMs) * 1000000ULL;
    while (keel::monotonic_ns() < endNs) {
        keel::sleep_ms(4u);
        if (pollOnce() || ui.NeedsRepaint()) {
            anyEvent = true;
            break;
        }
    }
    if (!anyEvent && !ui.NeedsRepaint() && sleepTimeoutMs < 0) {
        m_skipRenderThisStep = true;
    }
    return true;
}

void BarePlatformWindow::PresentCpuFramebuffer(
    const keel::u32* pixels,
    keel::u32 width,
    keel::u32 height,
    keel::u32 stride,
    SurfacePixelFormat /*format*/,
    keel::ArrayRef<Rect> dirtyRects,
    bool fullRepaint,
    ICanvas& canvas
) noexcept {
    const keel::f32 pxPerDp = (m_boundUi != nullptr)
        ? m_boundUi->GetPixelsPerDp()
        : canvas.GetScale();
    m_presenter.Present(pixels, width, height, stride, dirtyRects, fullRepaint, pxPerDp);
}

} // namespace guikit::bare

#endif // KEEL_FREESTANDING
