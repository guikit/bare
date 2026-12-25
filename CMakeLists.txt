cmake_minimum_required(VERSION 3.21)
project(guikit_bare VERSION 1.0.0 LANGUAGES CXX)

if ((KEEL_BARE_FREESTANDING OR KEEL_FREESTANDING OR CMAKE_SYSTEM_NAME STREQUAL "Generic")
    AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|riscv64|loongarch64)$")
    enable_language(ASM)
endif()

if (PROJECT_IS_TOP_LEVEL)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

option(GUIKIT_BARE_BUILD_TESTS "Build GuiKit Bare unit and QEMU tests" ${PROJECT_IS_TOP_LEVEL})
option(GUIKIT_BARE_BUILD_LIVE "Build interactive GuiKit Bare graphical workstation image" ON)
option(GUIKIT_BARE_BUILD_SHOWROOM "Build GuiKit Showroom bare-metal boot image when showroom exists" ON)
option(GUIKIT_BARE_INSTALL "Enable CMake install targets for guikit_bare" ${PROJECT_IS_TOP_LEVEL})
option(GUIKIT_BARE_WITH_HIGHWAY "Enable Google Highway multi-target SIMD in guikit_bare" ON)

if (GUIKIT_BARE_BUILD_TESTS)
    enable_testing()
endif()

# Ensure keel::bare (and in freestanding mode, keel::keel + keel::font aliases) are loaded first
if (NOT TARGET keel::bare)
    set(KEEL_BARE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/bare/CMakeLists.txt")
        add_subdirectory(third_party/bare EXCLUDE_FROM_ALL)
    else()
        find_package(keel_bare REQUIRED CONFIG)
    endif()
endif()

if (NOT TARGET guikit::core)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../guikit/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../guikit" "${CMAKE_CURRENT_BINARY_DIR}/guikit" EXCLUDE_FROM_ALL)
    else()
        find_package(guikit REQUIRED)
    endif()
endif()

if (NOT TARGET guikit::text AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../text/CMakeLists.txt")
    set(GUIKIT_TEXT_BUILD_TESTS OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../text" "${CMAKE_CURRENT_BINARY_DIR}/text" EXCLUDE_FROM_ALL)
endif()

if (NOT TARGET guikit::sw)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../sw/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../sw" "${CMAKE_CURRENT_BINARY_DIR}/sw" EXCLUDE_FROM_ALL)
    else()
        find_package(guikit_sw REQUIRED)
    endif()
endif()

if (NOT TARGET guikit::gl)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../gl/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../gl" "${CMAKE_CURRENT_BINARY_DIR}/gl" EXCLUDE_FROM_ALL)
    else()
        find_package(guikit_gl REQUIRED)
    endif()
endif()

set(GUIKIT_BARE_SOURCES
    src/guikit/bare/input_keymap.cpp
    src/guikit/bare/wc_presenter.cpp
)
set(_BARE_USE_HWY OFF)
if (GUIKIT_BARE_WITH_HIGHWAY AND TARGET hwy)
    set(_BARE_USE_HWY ON)
    list(APPEND GUIKIT_BARE_SOURCES src/guikit/bare/wc_presenter_highway.cpp)
endif()

if (KEEL_BARE_FREESTANDING OR KEEL_FREESTANDING OR CMAKE_SYSTEM_NAME STREQUAL "Generic")
    list(APPEND GUIKIT_BARE_SOURCES
        src/guikit/bare/bare_platform_window.cpp
    )
endif()

add_library(guikit_bare STATIC ${GUIKIT_BARE_SOURCES})
add_library(guikit::bare ALIAS guikit_bare)
set_target_properties(guikit_bare PROPERTIES EXPORT_NAME bare)

target_compile_features(guikit_bare PUBLIC cxx_std_20)
target_include_directories(guikit_bare
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(guikit_bare PRIVATE GUIKIT_BARE_BUILDING_LIBRARY=1)
target_link_libraries(guikit_bare PUBLIC guikit::core guikit::sw guikit::gl keel::bare)
if (_BARE_USE_HWY)
    target_link_libraries(guikit_bare PRIVATE hwy)
    target_compile_definitions(guikit_bare PRIVATE GUIKIT_BARE_WITH_HIGHWAY=1)
    if (MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(src/guikit/bare/wc_presenter_highway.cpp PROPERTIES COMPILE_OPTIONS "/wd4127;/bigobj")
    endif()
endif()

set(_BARE_STANDALONE_HEADERS ${GUIKIT_BARE_BUILD_TESTS})
if (KEEL_BARE_FREESTANDING OR KEEL_FREESTANDING OR CMAKE_SYSTEM_NAME STREQUAL "Generic")
    set(_BARE_STANDALONE_HEADERS OFF)
endif()

if (COMMAND keel_enforce_guidelines)
    keel_enforce_guidelines(guikit_bare
        HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include"
        ALLOWED_ANGLE_PREFIXES "hwy/"
        STANDALONE_HEADERS ${_BARE_STANDALONE_HEADERS}
        TEST_NAME guikit_bare_header_purity_scan
    )
endif()

# Helper macro for building bootable GuiKit bare-metal applications with standard int main()
set(GUIKIT_BARE_TRAMPOLINE_CPP "${CMAKE_CURRENT_SOURCE_DIR}/src/guikit/bare/bare_main_trampoline.cpp" CACHE INTERNAL "GuiKit bare-metal main trampoline")

function(guikit_add_bare_app TARGET_NAME)
    cmake_parse_arguments(ARG "" "OUTPUT_NAME;ESP_DIR;OUTPUT_IMAGE" "SOURCES;LIBRARIES;INCLUDE_DIRS;COMPILE_DEFINITIONS;COMPILE_OPTIONS" ${ARGN})
    if (NOT COMMAND keel_bare_add_boot_image)
        message(FATAL_ERROR "guikit_add_bare_app(${TARGET_NAME}) requires freestanding keel_bare_add_boot_image.")
    endif()
    keel_bare_add_boot_image(${TARGET_NAME}
        OUTPUT_NAME "${ARG_OUTPUT_NAME}"
        ESP_DIR "${ARG_ESP_DIR}"
        OUTPUT_IMAGE "${ARG_OUTPUT_IMAGE}"
        SOURCES
            "${GUIKIT_BARE_TRAMPOLINE_CPP}"
            ${ARG_SOURCES}
        LIBRARIES
            guikit::bare
            ${ARG_LIBRARIES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
        COMPILE_DEFINITIONS ${ARG_COMPILE_DEFINITIONS}
        COMPILE_OPTIONS ${ARG_COMPILE_OPTIONS}
    )
endfunction()

# Host unit tests
if (GUIKIT_BARE_BUILD_TESTS AND NOT KEEL_BARE_FREESTANDING AND NOT CMAKE_SYSTEM_NAME STREQUAL "Generic")
    add_executable(test_bare_platform tests/test_bare_platform.cpp)
    target_link_libraries(test_bare_platform PRIVATE guikit::bare)
    if (COMMAND guikit_enforce_guidelines)
        guikit_enforce_guidelines(test_bare_platform)
    endif()
    add_test(NAME bare_platform COMMAND test_bare_platform)
endif()

# Freestanding QEMU boot images & automated selftest
if ((KEEL_BARE_FREESTANDING OR CMAKE_SYSTEM_NAME STREQUAL "Generic") AND COMMAND keel_bare_add_boot_image)
    set(_BARE_OS_DIR "${KEEL_BARE_SOURCE_DIR}")

    if (GUIKIT_BARE_BUILD_TESTS)
        guikit_add_bare_app(guikit_bare_selftest
            OUTPUT_NAME "guikit_bare_selftest"
            SOURCES tests/qemu/guikit_bare_selftest.cpp
            LIBRARIES guikit::bare
        )

        if (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
            find_program(QEMU_AARCH64_EXE NAMES qemu-system-aarch64 qemu-system-aarch64.exe HINTS "C:/Program Files/qemu")
            if (QEMU_AARCH64_EXE)
                set(_SELFTEST_IMG "${CMAKE_CURRENT_BINARY_DIR}/guikit_bare_selftest.img")
                set(_QEMU_ARGS "-M|virt|-cpu|cortex-a72|-smp|2|-m|1G|-display|none|-serial|stdio|-no-reboot|-device|ramfb|-device|virtio-rng-device|-device|qemu-xhci,id=xhci0,p2=4,p3=4|-device|usb-kbd,bus=xhci0.0,port=1|-device|usb-tablet,bus=xhci0.0,port=2|-semihosting-config|enable=on,target=native|-kernel|${_SELFTEST_IMG}")
                add_test(
                    NAME qemu_guikit_bare_selftest_aarch64
                    COMMAND "${CMAKE_COMMAND}"
                        "-DQEMU_EXE=${QEMU_AARCH64_EXE}"
                        "-DQEMU_ARGS=${_QEMU_ARGS}"
                        "-DEXPECTED_SUBSTRING=[GUIKIT-BARE] ALL UI TESTS PASSED"
                        "-DEXPECTED_EXIT_CODE=0"
                        -P "${_BARE_OS_DIR}/cmake/RunQemuTest.cmake"
                )
            endif()
        elseif (CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv64")
            find_program(QEMU_RISCV64_EXE NAMES qemu-system-riscv64 qemu-system-riscv64.exe HINTS "C:/Program Files/qemu")
            if (QEMU_RISCV64_EXE)
                set(_SELFTEST_IMG "${CMAKE_CURRENT_BINARY_DIR}/guikit_bare_selftest.img")
                set(_QEMU_ARGS "-M|virt,aia=aplic-imsic|-cpu|rv64|-smp|2|-m|1G|-display|none|-serial|stdio|-no-reboot|-device|ramfb|-device|virtio-rng-device|-device|qemu-xhci,id=xhci0,p2=4,p3=4|-device|usb-kbd,bus=xhci0.0,port=1|-device|usb-tablet,bus=xhci0.0,port=2|-kernel|${_SELFTEST_IMG}")
                add_test(
                    NAME qemu_guikit_bare_selftest_riscv64
                    COMMAND "${CMAKE_COMMAND}"
                        "-DQEMU_EXE=${QEMU_RISCV64_EXE}"
                        "-DQEMU_ARGS=${_QEMU_ARGS}"
                        "-DEXPECTED_SUBSTRING=[GUIKIT-BARE] ALL UI TESTS PASSED"
                        "-DEXPECTED_EXIT_CODE=0"
                        -P "${_BARE_OS_DIR}/cmake/RunQemuTest.cmake"
                )
            endif()
        elseif (CMAKE_SYSTEM_PROCESSOR STREQUAL "loongarch64")
            find_program(QEMU_LOONGARCH64_EXE NAMES qemu-system-loongarch64 qemu-system-loongarch64.exe HINTS "C:/Program Files/qemu")
            if (QEMU_LOONGARCH64_EXE)
                set(_QEMU_ARGS "-M|virt|-cpu|la464|-smp|2|-m|1G|-display|none|-serial|stdio|-no-reboot|-device|ramfb|-device|virtio-rng-pci,disable-legacy=on|-device|qemu-xhci,id=xhci0,p2=4,p3=4|-device|usb-kbd,bus=xhci0.0,port=1|-device|usb-tablet,bus=xhci0.0,port=2|-kernel|$<TARGET_FILE:guikit_bare_selftest>")
                add_test(
                    NAME qemu_guikit_bare_selftest_loongarch64
                    COMMAND "${CMAKE_COMMAND}"
                        "-DQEMU_EXE=${QEMU_LOONGARCH64_EXE}"
                        "-DQEMU_ARGS=${_QEMU_ARGS}"
                        "-DEXPECTED_SUBSTRING=[GUIKIT-BARE] ALL UI TESTS PASSED"
                        "-DEXPECTED_EXIT_CODE=0"
                        -P "${_BARE_OS_DIR}/cmake/RunQemuTest.cmake"
                )
            endif()
        elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
            find_program(QEMU_X86_64_EXE NAMES qemu-system-x86_64 qemu-system-x86_64.exe HINTS "C:/Program Files/qemu")
            find_file(GUIKIT_BARE_OVMF_CODE
                NAMES edk2-x86_64-code.fd OVMF_CODE.fd OVMF.fd
                HINTS
                    "C:/Program Files/qemu/share"
                    "/usr/share/OVMF"
                    "/usr/share/edk2/ovmf"
                    "/usr/share/qemu"
                    "/opt/homebrew/share/qemu"
            )
            if (QEMU_X86_64_EXE AND GUIKIT_BARE_OVMF_CODE)
                set(_SELFTEST_ESP "${CMAKE_CURRENT_BINARY_DIR}/guikit_bare_selftest_esp")
                set(_QEMU_ARGS "-machine|q35|-cpu|max|-smp|2|-m|512M|-display|none|-serial|stdio|-no-reboot|-device|isa-debug-exit,iobase=0xf4,iosize=0x04|-drive|if=pflash,format=raw,readonly=on,file=${GUIKIT_BARE_OVMF_CODE}|-drive|format=raw,file=fat:rw:${_SELFTEST_ESP}|-device|qemu-xhci,id=xhci0,p2=4,p3=4|-device|usb-kbd,bus=xhci0.0,port=1|-device|usb-tablet,bus=xhci0.0,port=2")
                add_test(
                    NAME qemu_guikit_bare_selftest_x86_64
                    COMMAND "${CMAKE_COMMAND}"
                        "-DQEMU_EXE=${QEMU_X86_64_EXE}"
                        "-DQEMU_ARGS=${_QEMU_ARGS}"
                        "-DEXPECTED_SUBSTRING=[GUIKIT-BARE] ALL UI TESTS PASSED"
                        "-DEXPECTED_EXIT_CODE=33"
                        -P "${_BARE_OS_DIR}/cmake/RunQemuTest.cmake"
                )
            endif()
        endif()
    endif()

    if (GUIKIT_BARE_BUILD_LIVE)
        guikit_add_bare_app(guikit_bare_live
            OUTPUT_NAME "guikit_bare_live"
            SOURCES apps/live/guikit_bare_live.cpp
            LIBRARIES guikit::bare
        )
    endif()
endif()

if (GUIKIT_BARE_INSTALL)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    install(TARGETS guikit_bare
        EXPORT guikitBareTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/guikit"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )
    install(EXPORT guikitBareTargets
        FILE guikitBareTargets.cmake
        NAMESPACE guikit::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/guikit_bare"
    )
    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/guikit_bareConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/guikit_bareConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/guikit_bare"
    )
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/guikit_bareConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/guikit_bareConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/guikit_bareConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/guikit_bare"
    )
endif()
