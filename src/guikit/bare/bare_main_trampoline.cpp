#include "guikit/bare.hpp"

#if defined(KEEL_FREESTANDING)

#include "keel/bare/arch.h"
#include "keel/bare/framebuffer.h"
#include "keel/bare/page_alloc.h"
#include "keel/bare/sched.h"
#include "keel/bare/system_session.h"

namespace guikit::bare {

namespace {
keel::bare::SystemSession* g_activeSession = nullptr;
} // namespace

void SetActiveSystemSession(keel::bare::SystemSession* session) noexcept {
    g_activeSession = session;
}

keel::bare::SystemSession* GetActiveSystemSession() noexcept {
    return g_activeSession;
}

keel::UniquePtr<IPlatformWindow> CreateBarePlatformWindow() {
    return keel::make_unique<BarePlatformWindow>(GetActiveSystemSession());
}

void RegisterBarePlatform() noexcept {
    guikit::sw::RegisterSwVectorBackend();
    RegisterDefaultPlatform(PlatformRegistration{
        .createWindow = &CreateBarePlatformWindow,
        .createCanvas = nullptr,
        .graphicsApi = GraphicsApi::None
    });
}

} // namespace guikit::bare

#if defined(__ELF__)
extern "C" int guikit_bare_cpp_main_argv(int argc, char* argv[]) __asm__("_Z4mainiPPc") __attribute__((weak));
extern "C" int guikit_bare_cpp_main_void() __asm__("_Z4mainv") __attribute__((weak));
extern "C" int guikit_bare_c_main(int argc, char* argv[]) __asm__("main") __attribute__((weak));
#else
extern "C" int main(int argc, char* argv[]);
#endif

namespace {

constexpr keel::usize kMainThreadStackPages = 512u; // 2 MiB MMU-guarded stack

keel::i32 InvokeUserMain() noexcept {
    static char arg0[] = "guikit_bare";
    char* argv[2] = {arg0, nullptr};
#if defined(__ELF__)
    if (&guikit_bare_cpp_main_argv != nullptr) {
        return keel::as<keel::i32>(guikit_bare_cpp_main_argv(1, argv));
    }
    if (&guikit_bare_cpp_main_void != nullptr) {
        return keel::as<keel::i32>(guikit_bare_cpp_main_void());
    }
    if (&guikit_bare_c_main != nullptr) {
        return keel::as<keel::i32>(guikit_bare_c_main(1, argv));
    }
    return 1;
#else
    return keel::as<keel::i32>(main(1, argv));
#endif
}

struct BareMainThreadCtx {
    keel::i32 rc = 1;
};

void BareMainThreadEntry(void* arg) noexcept {
    auto* ctx = static_cast<BareMainThreadCtx*>(arg);
    if (ctx != nullptr) {
        ctx->rc = InvokeUserMain();
    }
}

} // namespace

extern "C" keel::i32 bare_kernel_main(
    keel::bare::PageBitmapAllocator& phys_pages,
    const keel::bare::FramebufferInfo* fb
) noexcept {
    keel::bare::SystemSession session;
    keel::bare::SystemSessionConfig cfg{};
    cfg.map_framebuffer = true;
    cfg.init_3d_gles3 = true;
    cfg.init_input = true;
    cfg.mount_data_vfs = true;
    // Never auto-format an unknown blank NVMe disk on real hardware unless explicitly opted in.
    cfg.format_blank_data_disk = (keel::bare::boot_cmdline().find("format_blank_data=1") != keel::kInvalidIndex);
    cfg.init_network = false;

    keel::discard(session.init(phys_pages, fb, cfg));
    guikit::bare::SetActiveSystemSession(&session);
    guikit::bare::RegisterBarePlatform();

    keel::i32 rc = 1;
    if (keel::bare::sched_is_active()) {
        BareMainThreadCtx ctx{};
        keel::bare::SchedThreadOptions opts{};
        opts.name = "guikit_main";
        opts.stack_pages = kMainThreadStackPages;
        opts.priority = keel::bare::SchedPriority::Normal;
        opts.cpu_affinity_mask = (keel::bare::online_cpu_count() > 1u) ? keel::u64{1u} : keel::u64{0u};
        auto spawned = keel::bare::sched_spawn_thread_ex(
            &BareMainThreadEntry,
            &ctx,
            opts
        );
        if (spawned.is_ok()) {
            const keel::Error joinErr = keel::bare::sched_join_thread(spawned.value());
            if (joinErr.is_ok()) {
                rc = ctx.rc;
            }
        } else {
            rc = InvokeUserMain();
        }
    } else {
        rc = InvokeUserMain();
    }

    guikit::bare::SetActiveSystemSession(nullptr);
    session.shutdown();
    return rc;
}

#endif // KEEL_FREESTANDING
