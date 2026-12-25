#include "guikit/bare.hpp"

#if defined(KEEL_FREESTANDING)

#include "keel/bare/arch.h"
#include "keel/bare/block_cache.h"
#include "keel/bare/exfat.h"
#include "keel/bare/framebuffer.h"
#include "keel/bare/page_alloc.h"
#include "keel/bare/partition.h"
#include "keel/bare/sched.h"
#include "keel/bare/system_session.h"
#include "keel/bare/usb_msc.h"
#include "keel/bare/vfs.h"
#include "keel/format.h"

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

struct UsbMscLiveMount {
    keel::bare::UsbMscDevice msc{};
    keel::bare::PartitionBlockDevice part{};
    keel::bare::BlockCache cache{};
    bool mounted = false;

    bool tryMount(keel::bare::SystemSession& session) noexcept {
        if (session.is_data_mounted()) {
            return false;
        }
        const auto buses = session.xhci_buses();
        for (keel::usize bi = 0u; bi < buses.size(); ++bi) {
            keel::bare::UsbBus* bus = buses[bi];
            if (bus == nullptr) continue;
            for (keel::usize di = 0u; di < keel::bare::UsbBus::kMaxDevices; ++di) {
                const keel::bare::UsbDeviceRecord* dev =
                    bus->find_by_interface_class(0x08u, keel::u8{0x06u}, keel::u8{0x50u}, di);
                if (dev == nullptr) break;
                if (msc.init(*bus, *dev).is_err()) {
                    msc.shutdown();
                    continue;
                }
                if (msc.block_size() != 512u || msc.block_count() < 8192u) {
                    msc.shutdown();
                    continue;
                }
                auto ptRes = keel::bare::parse_partitions(msc);
                if (ptRes.is_err()) {
                    msc.shutdown();
                    continue;
                }
                bool foundLive = false;
                keel::u64 firstLba = 0u;
                keel::u64 partBlocks = 0u;
                for (keel::usize pi = 0u; pi < ptRes.value().count; ++pi) {
                    const auto& pe = ptRes.value().entries[pi];
                    if (pe.name.as_ref() == "KEEL_LIVE") {
                        firstLba = pe.first_lba;
                        partBlocks = pe.block_count;
                        foundLive = true;
                        break;
                    }
                }
                if (!foundLive) {
                    msc.shutdown();
                    continue;
                }
                if (part.init(msc, firstLba, partBlocks).is_err() ||
                    cache.init(part, 64u).is_err()) {
                    msc.shutdown();
                    continue;
                }
                auto fsRes = keel::bare::ExfatFilesystem::mount(cache);
                if (fsRes.is_err()) {
                    msc.shutdown();
                    continue;
                }
                if (keel::bare::kernel_vfs().mount("/data", keel::move(fsRes.value())).is_err()) {
                    msc.shutdown();
                    continue;
                }
                mounted = true;
                guikit::bare::SetExternalDataVfsState(true, "USB-MSC");
                keel::println("[GUIKIT-BARE] Mounted /data from USB-MSC KEEL_LIVE partition");
                return true;
            }
        }
        return false;
    }

    void unmount() noexcept {
        if (!mounted) return;
        keel::discard(keel::bare::kernel_vfs().sync_all());
        keel::discard(keel::bare::kernel_vfs().unmount("/data"));
        keel::discard(cache.flush());
        msc.shutdown();
        mounted = false;
        guikit::bare::SetExternalDataVfsState(false, {});
    }
};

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
    UsbMscLiveMount usbLiveMount{};
    keel::discard(usbLiveMount.tryMount(session));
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
    usbLiveMount.unmount();
    session.shutdown();
    return rc;
}

#endif // KEEL_FREESTANDING
