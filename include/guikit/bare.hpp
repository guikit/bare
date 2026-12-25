#pragma once

// ==============================================================================
// GuiKit Bare-Metal Platform Module (keel::bare Display/GLES3 HAL)
// Supports guikit::gl (OpenGL ES 3.0) + guikit::sw across x86_64 UEFI, AArch64,
// RISC-V 64, and LoongArch64
// ==============================================================================

#include "guikit/core.hpp"
#include "guikit/bare/input_keymap.hpp"
#include "guikit/bare/wc_presenter.hpp"

#if defined(KEEL_FREESTANDING)
#include "guikit/bare/bare_platform_window.hpp"
#include "guikit/sw.hpp"
#include "keel/bare/system_session.h"

namespace guikit::bare {

/// Sets the process-wide `keel::bare::SystemSession` bound by `BarePlatformWindow` and apps.
void SetActiveSystemSession(keel::bare::SystemSession* session) noexcept;

/// Returns the active `keel::bare::SystemSession`, or `nullptr` if none was initialized.
[[nodiscard]] keel::bare::SystemSession* GetActiveSystemSession() noexcept;

/// Creates a `BarePlatformWindow` attached to `GetActiveSystemSession()`.
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateBarePlatformWindow();

/// Registers `BarePlatformWindow` + `guikit::sw::SwCanvas` as the default `guikit::MainWindow` backend.
void RegisterBarePlatform() noexcept;

#if !defined(GUIKIT_BARE_BUILDING_LIBRARY)
namespace detail {
struct BareBackendAutoRegistrar {
    BareBackendAutoRegistrar() noexcept {
        if (GetDefaultPlatform().createWindow == nullptr) {
            RegisterBarePlatform();
        }
    }
};
inline const BareBackendAutoRegistrar g_bareBackendAutoRegistrar{};
} // namespace detail
#endif

} // namespace guikit::bare
#endif // KEEL_FREESTANDING
