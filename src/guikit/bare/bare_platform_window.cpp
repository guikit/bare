#include "guikit/bare/bare_platform_window.hpp"

#if defined(KEEL_FREESTANDING)

#include "guikit/bare.hpp"
#include "guikit/context.hpp"
#include "guikit/gl.hpp"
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
    m_highDpi = desc.highDpi;
    m_vsync = desc.vsync;
    m_closeRequested.store(false, keel::MemoryOrder::Release);
    m_activeCursor = CursorType::Default;

    if (!m_session) {
        m_session = GetActiveSystemSession();
    }

    m_display = (m_session != nullptr) ? m_session->display_driver() : nullptr;
    if (m_display != nullptr) {
        const auto& fb = m_display->display_fb_info();
        m_fbWidth = keel::as<keel::i32>(fb.width);
        m_fbHeight = keel::as<keel::i32>(fb.height);
        UpdateDisplayMetrics(fb);
        m_presenter.AttachDisplay(*m_display);
    } else if (m_session != nullptr && m_session->has_framebuffer()) {
        const auto& fb = m_session->framebuffer_info();
        m_fbWidth = keel::as<keel::i32>(fb.width);
        m_fbHeight = keel::as<keel::i32>(fb.height);
        UpdateDisplayMetrics(fb);
        m_presenter.Attach(fb, m_session->vram_wc());
    } else {
        m_fbWidth = keel::max(320, desc.width);
        m_fbHeight = keel::max(240, desc.height);
        m_dpiScale = 1.0f;
        m_pixelsPerMm = 96.0f / 25.4f;
    }
    m_presenter.SetCursorScale(m_dpiScale);

    m_input.SetViewportSize(m_fbWidth, m_fbHeight);
    m_workerPtrX = m_input.PointerX();
    m_workerPtrY = m_input.PointerY();
    m_workerPrevButtons = 0u;
    m_drainPrevButtons = 0u;
    m_queueHead = 0u;
    m_queueCount = 0u;

    m_gles3 = nullptr;
    m_gpu3dActive = false;
    m_gpuSwapCount = 0u;
    if (m_session != nullptr) {
        if (m_session->gles3_driver() == nullptr) {
            keel::discard(m_session->ensure_gles3_driver(1u));
        }
        m_gles3 = m_session->gles3_driver();
        if (m_gles3 != nullptr && m_gles3->gles_is_initialized()) {
            m_gles3->gles_make_current();
            m_gles3->gles_set_vsync(m_vsync);
            m_gpu3dActive = true;
        } else {
            m_gles3 = nullptr;
        }
    }

    const bool useHwCursor = (m_display != nullptr && m_display->display_caps().has_hw_cursor);
    m_presenter.SetHardwareCursorEnabled(useHwCursor);
    if (!m_gpu3dActive) {
        m_presenter.Clear(ui.GetThemePalette().background);
    }
    if (useHwCursor) {
        keel::Array<keel::u32> curImg;
        curImg.resize(64u * 64u, 0u);
        keel::u32 hotX = 0u;
        keel::u32 hotY = 0u;
        BareWcPresenter::RasterizeCursorBgra64(m_activeCursor, curImg.data(), hotX, hotY, m_dpiScale);
        m_display->display_set_cursor_image(
            curImg.data(), hotX, hotY,
            keel::as<keel::u32>(m_input.PointerX()),
            keel::as<keel::u32>(m_input.PointerY()),
            m_activeCursor != CursorType::Hidden
        );
    } else {
        m_presenter.UpdateCursor(
            m_input.PointerX(), m_input.PointerY(),
            m_activeCursor, m_activeCursor != CursorType::Hidden
        );
    }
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
    StopRenderPool();
    StopInputWorker();
    m_gpu3dActive = false;
    m_gles3 = nullptr;
    m_display = nullptr;
    m_presenter.Detach();
    m_boundUi = nullptr;
    m_callbacks = {};
    m_clipboard.clear();
}

bool BarePlatformWindow::MakeContextCurrent() noexcept {
    if (m_gpu3dActive && m_gles3 != nullptr) {
        m_gles3->gles_make_current();
    }
    return true;
}

void BarePlatformWindow::SwapBuffers() noexcept {
    if (m_gpu3dActive && m_gles3 != nullptr) {
        m_gles3->gles_swap_buffers();
        ++m_gpuSwapCount;
    }
}

GlProcAddressFn BarePlatformWindow::GetGlProcAddressFn() const noexcept {
    return (m_gpu3dActive && m_gles3 != nullptr) ? m_gles3->gles_proc_address_fn() : nullptr;
}

keel::StringRef BarePlatformWindow::ActiveGpuBackendName() const noexcept {
    if (m_gpu3dActive && m_gles3 != nullptr) {
        return m_gles3->backend_name();
    }
    if (m_display != nullptr) {
        return m_display->backend_name();
    }
    return "none";
}

keel::ByteRef BarePlatformWindow::ActiveScanoutBytes() const noexcept {
    if (m_display != nullptr) {
        return m_display->scanout_bytes(m_display->active_scanout_index());
    }
    if (m_session != nullptr) {
        return m_session->active_scanout_bytes();
    }
    return {};
}

bool BarePlatformWindow::ReadbackGpuFrame() noexcept {
    if (!m_gpu3dActive || m_gles3 == nullptr) {
        return false;
    }
    m_gles3->gles_flush();
    if (m_gles3->gles_readback_scanout().is_err()) {
        return false;
    }
    return !ActiveScanoutBytes().empty();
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

void BarePlatformWindow::RenderWorkerEntry(void* arg) noexcept {
    if (arg != nullptr) {
        static_cast<BarePlatformWindow*>(arg)->RenderWorkerLoop();
    }
}

void BarePlatformWindow::ParallelTileEntry(
    keel::u32 tileCount,
    void* userCtx,
    TileBodyFn tileBody,
    void* bodyCtx
) noexcept {
    if (tileBody == nullptr || tileCount == 0u) return;
    if (userCtx == nullptr) {
        for (keel::u32 i = 0u; i < tileCount; ++i) {
            tileBody(i, bodyCtx);
        }
        return;
    }
    static_cast<BarePlatformWindow*>(userCtx)->DispatchParallelTiles(tileCount, tileBody, bodyCtx);
}

void BarePlatformWindow::StartRenderPool() noexcept {
    if (m_renderPoolRunning.load(keel::MemoryOrder::Acquire)) return;
    if (m_session == nullptr || !keel::bare::sched_is_active()) return;
    const keel::u32 cpus = keel::bare::online_cpu_count();
    if (cpus <= 1u) return;

    const keel::u32 targetWorkers = keel::min<keel::u32>(cpus - 1u, keel::as<keel::u32>(kMaxRenderWorkers));
    m_renderStop = false;
    m_renderEpoch = 0u;
    m_renderPendingWorkers = 0u;
    m_renderWorkerCount = 0u;

    for (keel::u32 i = 0u; i < targetWorkers; ++i) {
        keel::bare::SchedThreadOptions opts{};
        opts.name = "guikit_sw_tile";
        opts.stack_pages = 32u;
        opts.priority = keel::bare::SchedPriority::Normal;
        const auto spawnRes = keel::bare::sched_spawn_thread_ex(&BarePlatformWindow::RenderWorkerEntry, this, opts);
        if (spawnRes.is_ok()) {
            m_renderWorkerHandles[m_renderWorkerCount++] = spawnRes.value();
        }
    }
    if (m_renderWorkerCount > 0u) {
        m_renderPoolRunning.store(true, keel::MemoryOrder::Release);
    }
}

void BarePlatformWindow::StopRenderPool() noexcept {
    if (m_renderWorkerCount == 0u) return;
    {
        keel::LockGuard<keel::Mutex> lock(m_renderLock);
        m_renderStop = true;
        m_renderPoolRunning.store(false, keel::MemoryOrder::Release);
        m_renderWorkCv.notify_all();
    }
    for (keel::u32 i = 0u; i < m_renderWorkerCount; ++i) {
        keel::discard(keel::bare::sched_join_thread(m_renderWorkerHandles[i]));
        m_renderWorkerHandles[i] = 0u;
    }
    m_renderWorkerCount = 0u;
    m_renderStop = false;
}

void BarePlatformWindow::RenderWorkerLoop() noexcept {
    keel::u64 seenEpoch = 0u;
    for (;;) {
        keel::u32 tileCount = 0u;
        TileBodyFn tileBody = nullptr;
        void* bodyCtx = nullptr;
        {
            keel::UniqueLock<keel::Mutex> lock(m_renderLock);
            m_renderWorkCv.wait(lock, [&]() noexcept {
                return m_renderStop || m_renderEpoch != seenEpoch;
            });
            if (m_renderStop) {
                break;
            }
            seenEpoch = m_renderEpoch;
            tileCount = m_renderTileCount;
            tileBody = m_renderTileBody;
            bodyCtx = m_renderBodyCtx;
        }

        if (tileBody != nullptr) {
            for (;;) {
                const keel::u32 idx = m_renderNextTile.fetch_add(1u, keel::MemoryOrder::AcqRel);
                if (idx >= tileCount) break;
                tileBody(idx, bodyCtx);
            }
        }

        {
            keel::LockGuard<keel::Mutex> lock(m_renderLock);
            if (m_renderPendingWorkers > 0u) {
                --m_renderPendingWorkers;
            }
            if (m_renderPendingWorkers == 0u) {
                m_renderDoneCv.notify_one();
            }
        }
    }
}

void BarePlatformWindow::DispatchParallelTiles(
    keel::u32 tileCount,
    TileBodyFn tileBody,
    void* bodyCtx
) noexcept {
    if (!m_renderPoolRunning.load(keel::MemoryOrder::Acquire) || tileCount <= 1u) {
        for (keel::u32 i = 0u; i < tileCount; ++i) {
            tileBody(i, bodyCtx);
        }
        return;
    }

    {
        keel::LockGuard<keel::Mutex> lock(m_renderLock);
        if (m_renderStop || m_renderWorkerCount == 0u) {
            for (keel::u32 i = 0u; i < tileCount; ++i) {
                tileBody(i, bodyCtx);
            }
            return;
        }
        m_renderTileCount = tileCount;
        m_renderTileBody = tileBody;
        m_renderBodyCtx = bodyCtx;
        m_renderNextTile.store(0u, keel::MemoryOrder::Release);
        m_renderPendingWorkers = m_renderWorkerCount;
        ++m_renderEpoch;
        m_renderWorkCv.notify_all();
    }

    // Calling UI thread participates in work stealing alongside background workers.
    for (;;) {
        const keel::u32 idx = m_renderNextTile.fetch_add(1u, keel::MemoryOrder::AcqRel);
        if (idx >= tileCount) break;
        tileBody(idx, bodyCtx);
    }

    {
        keel::UniqueLock<keel::Mutex> lock(m_renderLock);
        m_renderDoneCv.wait(lock, [&]() noexcept {
            return m_renderPendingWorkers == 0u;
        });
        m_renderTileBody = nullptr;
        m_renderBodyCtx = nullptr;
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
                    if (m_display != nullptr && m_display->display_caps().has_hw_cursor) {
                        m_display->display_move_cursor(
                            keel::as<keel::u32>(nx),
                            keel::as<keel::u32>(ny),
                            m_activeCursor != CursorType::Hidden
                        );
                    } else if (!m_gpu3dActive) {
                        m_presenter.MoveCursor(nx, ny);
                    }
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
    const keel::StringRef dispName = (m_display != nullptr) ? m_display->backend_name() : keel::StringRef("none");
    if (m_gpu3dActive && m_gles3 != nullptr) {
        m_gles3->gles_make_current();
        if (auto glCanvas = guikit::gl::CreateGlEs3Canvas(m_gles3->gles_proc_address_fn(), true)) {
            keel::bare::console_write("[GUIKIT-BARE] Active renderer: OpenGL ES 3.0 (");
            keel::bare::console_write(m_gles3->backend_name());
            keel::bare::console_write(" on ");
            keel::bare::console_write(dispName);
            keel::bare::console_write(")\n");
            return glCanvas;
        }
        keel::bare::console_write("[GUIKIT-BARE] GLES3 canvas init failed; falling back to SwCanvas\n");
        m_gpu3dActive = false;
        m_gles3 = nullptr;
        if (m_session != nullptr) {
            m_session->release_gles3_driver();
        }
        m_presenter.Clear(m_boundUi ? m_boundUi->GetThemePalette().background : Color(16, 20, 28, 255));
    }
    auto swCanvas = keel::make_unique<guikit::sw::SwCanvas>(true);
    StartRenderPool();
    if (m_renderPoolRunning.load(keel::MemoryOrder::Acquire)) {
        swCanvas->SetParallelExecutor(&BarePlatformWindow::ParallelTileEntry, this, m_renderWorkerCount + 1u);
        keel::bare::console_write("[GUIKIT-BARE] Active renderer: SwCanvas (Pure C++20 Software, SMP on ");
    } else {
        keel::bare::console_write("[GUIKIT-BARE] Active renderer: SwCanvas (Pure C++20 Software on ");
    }
    keel::bare::console_write(dispName);
    keel::bare::console_write(")\n");
    return swCanvas;
}

keel::UniquePtr<ICanvas> BarePlatformWindow::CreateAlternateCanvas(bool preferCpu) {
    if (preferCpu) {
        if (m_gpu3dActive && m_gles3 != nullptr) {
            m_gles3->gles_flush();
        }
        m_gpu3dActive = false;
        const bool useHwCursor = (m_display != nullptr && m_display->display_caps().has_hw_cursor);
        m_presenter.SetHardwareCursorEnabled(useHwCursor);
        if (!useHwCursor) {
            m_presenter.UpdateCursor(
                m_input.PointerX(), m_input.PointerY(),
                m_activeCursor, m_activeCursor != CursorType::Hidden
            );
        }
        auto swCanvas = keel::make_unique<guikit::sw::SwCanvas>(true);
        StartRenderPool();
        if (m_renderPoolRunning.load(keel::MemoryOrder::Acquire)) {
            swCanvas->SetParallelExecutor(&BarePlatformWindow::ParallelTileEntry, this, m_renderWorkerCount + 1u);
        }
        keel::bare::console_write("[GUIKIT-BARE] Switched renderer -> SwCanvas (CPU SMP)\n");
        return swCanvas;
    }

    if (m_gles3 == nullptr && m_session != nullptr) {
        if (m_session->gles3_driver() == nullptr) {
            keel::discard(m_session->ensure_gles3_driver(1u));
        }
        m_gles3 = m_session->gles3_driver();
    }
    if (m_gles3 == nullptr || !m_gles3->gles_is_initialized()) {
        return nullptr;
    }
    m_gles3->gles_make_current();
    m_gles3->gles_set_vsync(m_vsync);
    if (auto glCanvas = guikit::gl::CreateGlEs3Canvas(m_gles3->gles_proc_address_fn(), true)) {
        m_gpu3dActive = true;
        m_presenter.SetHardwareCursorEnabled(true);
        keel::bare::console_write("[GUIKIT-BARE] Switched renderer -> OpenGL ES 3.0 (GPU)\n");
        return glCanvas;
    }
    return nullptr;
}

void BarePlatformWindow::SetCursor(CursorType cursor) noexcept {
    if (cursor == m_activeCursor) {
        return;
    }
    m_activeCursor = cursor;
    if (m_display != nullptr && m_display->display_caps().has_hw_cursor) {
        keel::Array<keel::u32> curImg;
        curImg.resize(64u * 64u, 0u);
        keel::u32 hotX = 0u;
        keel::u32 hotY = 0u;
        BareWcPresenter::RasterizeCursorBgra64(m_activeCursor, curImg.data(), hotX, hotY, m_dpiScale);
        m_display->display_set_cursor_image(
            curImg.data(), hotX, hotY,
            keel::as<keel::u32>(m_workerPtrX),
            keel::as<keel::u32>(m_workerPtrY),
            cursor != CursorType::Hidden
        );
    } else {
        m_presenter.SetCursorShape(m_activeCursor, cursor != CursorType::Hidden);
    }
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

namespace {
bool g_externalDataMounted = false;
keel::FixedString<32> g_externalDataDevName{};
} // namespace

void SetExternalDataVfsState(bool mounted, keel::StringRef deviceName) noexcept {
    g_externalDataMounted = mounted;
    if (mounted) {
        g_externalDataDevName.assign(deviceName);
    } else {
        g_externalDataDevName.clear();
    }
}

bool IsExternalDataVfsMounted() noexcept {
    return g_externalDataMounted;
}

keel::StringRef GetExternalDataVfsDeviceName() noexcept {
    return g_externalDataDevName.as_ref();
}

void BarePlatformWindow::QueryPlatformDiagnostics(PlatformDiagnostics& out) const noexcept {
    out.platformName.assign(GetPlatformName());
    out.gpuBackendName.assign(ActiveGpuBackendName());
    out.rendererName.assign(m_gpu3dActive ? "GlEs3Canvas (GPU)" : "SwCanvas (SMP)");
    out.simdTargetName.assign(GetActiveSimdTargetName());
    out.cpuOnlineCount = keel::max<keel::u32>(1u, keel::bare::online_cpu_count());
    out.renderWorkerCount = m_renderWorkerCount;
    out.presentCount = m_presenter.PresentCount();
    out.cursorFlushCount = m_presenter.CursorFlushCount();
    out.pixelsFlushed = m_presenter.PixelsFlushed();
    out.gpuSwapCount = m_gpuSwapCount;
    out.gpu3dActive = m_gpu3dActive;
    out.vsyncActive = m_vsync;
    if (m_display != nullptr) {
        const auto caps = m_display->display_caps();
        out.hwCursorActive = caps.has_hw_cursor;
        out.edidActive = caps.has_edid;
    }
    if (m_session != nullptr && m_session->is_data_mounted()) {
        out.dataVfsMounted = true;
        out.storageDeviceName.assign(m_session->block_device_name());
    } else if (IsExternalDataVfsMounted()) {
        out.dataVfsMounted = true;
        out.storageDeviceName.assign(GetExternalDataVfsDeviceName());
    }
}

void BarePlatformWindow::UpdateDisplayMetrics(const keel::bare::FramebufferInfo& fb) noexcept {
    const keel::u32 dpi = fb.effective_dpi();
    const keel::f32 q = keel::clamp(
        keel::as<keel::f32>(keel::round_i32((keel::as<keel::f32>(dpi) / 96.0f) * 4.0f)) * 0.25f,
        1.0f,
        3.0f
    );
    m_dpiScale = m_highDpi ? q : 1.0f;
    m_pixelsPerMm = (fb.width > 0u && fb.width_mm >= 50u)
        ? (keel::as<keel::f32>(fb.width) / keel::as<keel::f32>(fb.width_mm))
        : (keel::as<keel::f32>(dpi) / 25.4f);
}

void BarePlatformWindow::PollDisplayResize(Context& ui) {
    if (!m_session || !m_display) {
        return;
    }
    keel::u32 oldResId = 0u;
    const bool hasGles3 = (m_gles3 != nullptr);
    if (!m_session->poll_display_resize(hasGles3, oldResId)) {
        return;
    }
    const auto& fb = m_display->display_fb_info();
    m_fbWidth = keel::as<keel::i32>(fb.width);
    m_fbHeight = keel::as<keel::i32>(fb.height);
    UpdateDisplayMetrics(fb);
    m_input.SetViewportSize(m_fbWidth, m_fbHeight);
    m_workerPtrX = keel::clamp(m_workerPtrX, 0, keel::max(0, m_fbWidth - 1));
    m_workerPtrY = keel::clamp(m_workerPtrY, 0, keel::max(0, m_fbHeight - 1));
    m_presenter.AttachDisplay(*m_display);
    m_presenter.SetCursorScale(m_dpiScale);
    const bool useHwCur = m_display->display_caps().has_hw_cursor;
    m_presenter.SetHardwareCursorEnabled(useHwCur || m_gpu3dActive);
    if (hasGles3) {
        keel::discard(m_gles3->resize_default_framebuffer(oldResId, fb.width, fb.height));
        if (m_gpu3dActive) {
            m_gles3->gles_make_current();
        }
    }
    if (useHwCur) {
        keel::Array<keel::u32> curImg;
        curImg.resize(64u * 64u, 0u);
        keel::u32 hotX = 0u;
        keel::u32 hotY = 0u;
        BareWcPresenter::RasterizeCursorBgra64(m_activeCursor, curImg.data(), hotX, hotY, m_dpiScale);
        m_display->display_set_cursor_image(
            curImg.data(), hotX, hotY,
            keel::as<keel::u32>(m_workerPtrX),
            keel::as<keel::u32>(m_workerPtrY),
            m_activeCursor != CursorType::Hidden
        );
    }
    if (m_callbacks.onResize) {
        m_callbacks.onResize(m_fbWidth, m_fbHeight);
    }
    ui.RequestRepaint(2);
}

bool BarePlatformWindow::PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) {
    m_skipRenderThisStep = false;
    PollDisplayResize(ui);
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
            if (m_display != nullptr && m_display->display_caps().has_hw_cursor) {
                m_display->display_move_cursor(
                    keel::as<keel::u32>(m_input.PointerX()),
                    keel::as<keel::u32>(m_input.PointerY()),
                    m_activeCursor != CursorType::Hidden
                );
            } else if (!m_gpu3dActive) {
                m_presenter.MoveCursor(m_input.PointerX(), m_input.PointerY());
            }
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
    m_presenter.Present(pixels, width, height, stride, dirtyRects, fullRepaint, pxPerDp, m_vsync);
}

} // namespace guikit::bare

#endif // KEEL_FREESTANDING
