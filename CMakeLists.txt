cmake_minimum_required(VERSION 3.24)
if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS deployment target")
endif()
project(fuckMail VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

file(READ "${CMAKE_SOURCE_DIR}/scripts/toolchain.json" FM_TOOLCHAIN_JSON)
string(JSON FM_QT_VERSION GET "${FM_TOOLCHAIN_JSON}" qt)
find_package(Qt6 ${FM_QT_VERSION} EXACT REQUIRED COMPONENTS Quick QuickControls2 Network Widgets Multimedia)
qt_standard_project_setup(REQUIRES 6.8)
include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 ${FM_QT_VERSION} EXACT REQUIRED COMPONENTS Test QuickPrivate)
endif()
option(FM_GUI_ONLY "Compile only the Qt client while editing UI; not an installable app" OFF)
if(FM_GUI_ONLY)
    add_subdirectory(gui)
    message(STATUS "GUI-only developer compilation: engine, packaging and integration tests are excluded")
    return()
endif()
find_program(FM_CARGO cargo REQUIRED)

set(FM_CARGO_PROFILE debug)
set(FM_CARGO_PROFILE_ARGS)
set(FM_CARGO_TEST_PROFILE_ARGS)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(FM_CARGO_PROFILE release)
    set(FM_CARGO_PROFILE_ARGS --release)
    set(FM_CARGO_TEST_PROFILE_ARGS --profile release-test)
endif()
set(FM_RUST_BIN_DIR "${CMAKE_SOURCE_DIR}/target/${FM_CARGO_PROFILE}")
add_custom_target(fm-rust ALL
    COMMAND "${FM_CARGO}" build --workspace --locked ${FM_CARGO_PROFILE_ARGS}
        --target-dir "${CMAKE_SOURCE_DIR}/target"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Build the shared Rust engine and CLI"
    USES_TERMINAL)

add_subdirectory(gui)
add_dependencies(fuckmail-gui fm-rust)

# Give developer launches exactly the same sibling-engine discovery as a package.
add_custom_target(fm-client-runtime ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${FM_RUST_BIN_DIR}/fm-engine${CMAKE_EXECUTABLE_SUFFIX}"
        "${FM_RUST_BIN_DIR}/fm${CMAKE_EXECUTABLE_SUFFIX}"
        "$<TARGET_FILE_DIR:fuckmail-gui>"
    DEPENDS fuckmail-gui fm-rust)

# App registration belongs to the configured build, never to each user's account
# setup. The source file and staged copies are ignored local/package artifacts.
# A macOS app keeps it in Resources: a signed bundle's MacOS folder holds only code.
if(APPLE)
    set(FM_GUI_CLIENT_CONFIG_DIR "$<TARGET_BUNDLE_CONTENT_DIR:fuckmail-gui>/Resources")
else()
    set(FM_GUI_CLIENT_CONFIG_DIR "$<TARGET_FILE_DIR:fuckmail-gui>")
endif()
set(FM_GOOGLE_CLIENT_CONFIG "$ENV{FM_GOOGLE_CLIENT_CONFIG}")
if(NOT FM_GOOGLE_CLIENT_CONFIG)
    set(FM_GOOGLE_CLIENT_CONFIG "${CMAKE_SOURCE_DIR}/.tools/google-oauth-client.json")
elseif(NOT IS_ABSOLUTE "${FM_GOOGLE_CLIENT_CONFIG}" OR NOT EXISTS "${FM_GOOGLE_CLIENT_CONFIG}")
    message(FATAL_ERROR "FM_GOOGLE_CLIENT_CONFIG must name an existing absolute desktop-client file")
endif()
if(EXISTS "${FM_GOOGLE_CLIENT_CONFIG}")
    add_custom_command(TARGET fm-client-runtime POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${FM_GOOGLE_CLIENT_CONFIG}"
            "${FM_RUST_BIN_DIR}/google-oauth-client.json"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${FM_GOOGLE_CLIENT_CONFIG}"
            "${FM_GUI_CLIENT_CONFIG_DIR}/google-oauth-client.json")
else()
    add_custom_command(TARGET fm-client-runtime POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E rm -f "${FM_RUST_BIN_DIR}/google-oauth-client.json"
            "${FM_GUI_CLIENT_CONFIG_DIR}/google-oauth-client.json")
    message(STATUS "Google app registration is not configured; browser sign-in will report this in Settings")
endif()

install(TARGETS fuckmail-gui BUNDLE DESTINATION . RUNTIME DESTINATION bin)
if(APPLE)
    set(FM_INSTALL_BIN "fuckMail.app/Contents/MacOS")
    set(FM_INSTALL_CLIENT_CONFIG "fuckMail.app/Contents/Resources")
    set(FM_INSTALL_LICENSES "fuckMail.app/Contents/Resources/licenses")
else()
    set(FM_INSTALL_BIN bin)
    set(FM_INSTALL_CLIENT_CONFIG "${FM_INSTALL_BIN}")
    set(FM_INSTALL_LICENSES "${FM_INSTALL_BIN}/licenses")
endif()
install(PROGRAMS
    "${FM_RUST_BIN_DIR}/fm-engine${CMAKE_EXECUTABLE_SUFFIX}"
    "${FM_RUST_BIN_DIR}/fm${CMAKE_EXECUTABLE_SUFFIX}"
    DESTINATION "${FM_INSTALL_BIN}")
if(EXISTS "${FM_GOOGLE_CLIENT_CONFIG}")
    install(FILES "${FM_GOOGLE_CLIENT_CONFIG}" DESTINATION "${FM_INSTALL_CLIENT_CONFIG}" RENAME "google-oauth-client.json")
endif()
# License texts for fuckMail and everything it redistributes; THIRD_PARTY_NOTICES.md
# explains which text covers which component.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(FM_RUST_NOTICES "${CMAKE_BINARY_DIR}/THIRD-PARTY-RUST.txt")
add_custom_command(OUTPUT "${FM_RUST_NOTICES}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/third_party_notices.py"
        --cargo "${FM_CARGO}" --output "${FM_RUST_NOTICES}"
    DEPENDS "${CMAKE_SOURCE_DIR}/Cargo.lock" "${CMAKE_SOURCE_DIR}/scripts/third_party_notices.py"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Collect Rust crate license notices")
add_custom_target(fm-third-party-notices DEPENDS "${FM_RUST_NOTICES}")
add_dependencies(fm-client-runtime fm-third-party-notices)
install(FILES
    "${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
    "${CMAKE_SOURCE_DIR}/gui/fonts/LICENSE-Geist.txt"
    "${FM_RUST_NOTICES}"
    DESTINATION "${FM_INSTALL_LICENSES}")
# Qt and FFmpeg ship as separate shared libraries; redistributing them requires their texts.
foreach(FM_LICENSE_TEXT Qt-LGPL-3.0 Qt-GPL-3.0 FFmpeg-LGPL-2.1)
    install(FILES "${CMAKE_SOURCE_DIR}/gui/third_party/qt/${FM_LICENSE_TEXT}.txt"
        DESTINATION "${FM_INSTALL_LICENSES}" RENAME "LICENSE-${FM_LICENSE_TEXT}.txt")
endforeach()
install(FILES "${CMAKE_SOURCE_DIR}/LICENSE" DESTINATION "${FM_INSTALL_LICENSES}" RENAME "LICENSE-fuckMail.txt")
install(FILES "${CMAKE_SOURCE_DIR}/gui/third_party/litehtml/LICENSE"
    DESTINATION "${FM_INSTALL_LICENSES}" RENAME "LICENSE-litehtml.txt")
install(FILES "${CMAKE_SOURCE_DIR}/gui/third_party/litehtml/src/gumbo/LICENSE"
    DESTINATION "${FM_INSTALL_LICENSES}" RENAME "LICENSE-gumbo.txt")
# The normal OS plugin remains selected by Qt. Ship offscreen too so the exact
# relocated development artifact can run its headless integration checks in CI.
if(APPLE)
    install(FILES "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>"
        DESTINATION "fuckMail.app/Contents/PlugIns/platforms")
endif()
# The per-user Windows installer cannot run vc_redist (it needs admin), so the
# MSVC runtime DLLs ship beside the executables instead of Qt's vc_redist copy.
if(WIN32)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION "${FM_INSTALL_BIN}")
    include(InstallRequiredSystemLibraries)
endif()
qt_generate_deploy_qml_app_script(
    TARGET fuckmail-gui OUTPUT_SCRIPT FM_DEPLOY_SCRIPT
    INCLUDE_PLUGINS qoffscreen
    NO_COMPILER_RUNTIME
    NO_UNSUPPORTED_PLATFORM_ERROR)
install(SCRIPT "${FM_DEPLOY_SCRIPT}")

if(BUILD_TESTING)
    set(FM_GUI_TEST_ENV "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1")
    if(WIN32)
        # Offscreen uses Qt's basic font database, not the Windows platform
        # font database. Read the host's normal fonts; do not bundle SDK fonts.
        list(APPEND FM_GUI_TEST_ENV "QT_QPA_FONTDIR=$ENV{SystemRoot}/Fonts")
    endif()
    # Optimized test binaries require their own cold compilation (including dev
    # dependencies). Do not charge that build against the execution watchdog.
    add_test(NAME rust-test-build COMMAND "${FM_CARGO}" test --workspace --locked --no-run
        ${FM_CARGO_TEST_PROFILE_ARGS} --target-dir "${CMAKE_SOURCE_DIR}/target")
    set_tests_properties(rust-test-build PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 900 FIXTURES_SETUP rust_test_binaries RESOURCE_LOCK fm_cargo)
    add_test(NAME rust-workspace COMMAND "${FM_CARGO}" test --workspace --locked
        ${FM_CARGO_TEST_PROFILE_ARGS} --target-dir "${CMAKE_SOURCE_DIR}/target")
    set_tests_properties(rust-workspace PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        # The durable-profile suite exceeds ten minutes on hosted Windows runners.
        # Individual operation watchdogs and application latency targets remain.
        TIMEOUT 1800 FIXTURES_REQUIRED rust_test_binaries RESOURCE_LOCK fm_cargo)
    # --smoke exercises a disposable profile and must exit nonzero on load/IPC errors.
    add_test(NAME gui-smoke COMMAND "$<TARGET_FILE:fuckmail-gui>" --smoke)
    set_tests_properties(gui-smoke PROPERTIES TIMEOUT 45
        ENVIRONMENT "${FM_GUI_TEST_ENV}")
    add_test(NAME gui-live-empty COMMAND "$<TARGET_FILE:fuckmail-gui>" --self-test-live-empty)
    set_tests_properties(gui-live-empty PROPERTIES TIMEOUT 45
        ENVIRONMENT "${FM_GUI_TEST_ENV}")
    add_test(NAME gui-integration COMMAND "$<TARGET_FILE:fuckmail-gui>" --self-test)
    # Includes the bounded main walkthrough plus five fresh GUI restarts and
    # their independent CLI readback. Match the existing package-test allowance;
    # individual operation and input-to-paint budgets are unchanged.
    set_tests_properties(gui-integration PROPERTIES TIMEOUT 180
        ENVIRONMENT "${FM_GUI_TEST_ENV};FM_GUI_TEST_TRACE=1")
    add_test(NAME gui-attachments COMMAND "$<TARGET_FILE:fuckmail-gui>" --self-test --self-test-attachments)
    set_tests_properties(gui-attachments PROPERTIES TIMEOUT 90
        ENVIRONMENT "${FM_GUI_TEST_ENV};FM_GUI_TEST_TRACE=1")
    # --workspace keeps rust-test-build's feature set; `-p fm-engine` builds
    # fm-ipc differently and recompiles the engine inside this timeout.
    add_test(NAME gui-startup-recovery COMMAND "${FM_CARGO}" test --workspace --test sessions
        --locked ${FM_CARGO_TEST_PROFILE_ARGS} --target-dir "${CMAKE_SOURCE_DIR}/target"
        gui_startup_recovers_after_writer_closes -- --ignored --exact --nocapture)
    set_tests_properties(gui-startup-recovery PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 90 FIXTURES_REQUIRED rust_test_binaries RESOURCE_LOCK fm_cargo
        ENVIRONMENT "${FM_GUI_TEST_ENV};FM_GUI_TEST_EXECUTABLE=$<TARGET_FILE:fuckmail-gui>")
endif()
