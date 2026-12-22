cmake_minimum_required(VERSION 3.20)
project(hovercraft_audio LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The Steinberg ASIO SDK, used under its GPLv3 option (dev\fetch.ps1 puts it here).
set(ASIOSDK_DIR "${CMAKE_SOURCE_DIR}/third_party/downloads/asiosdk/ASIOSDK" CACHE PATH "ASIO SDK")
if(NOT EXISTS "${ASIOSDK_DIR}/common/iasiodrv.h")
  message(FATAL_ERROR "ASIO SDK not found in ${ASIOSDK_DIR}. Run dev\\fetch.ps1 first.")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_compile_definitions(UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
# The release (the setup file) uses its own names, so it and the dev build can
# sit on one PC (src/common/names.h). dev\package.ps1 builds it in build-release.
option(AR_RELEASE "Build the release, with the release names" OFF)
if(AR_RELEASE)
  add_compile_definitions(AR_RELEASE=1)
endif()
include_directories(res)
# The resource files take the version from res/version.h through res/app.rc,
# which CMake does not see: without this a new version kept the old one in the
# files' Properties (0.2.1 installed showed 0.2.0 and 0.1.0, 2026-12-11).
set_source_files_properties(res/router.rc res/gui.rc res/setup.rc res/driver.rc res/ctl.rc PROPERTIES
  OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/res/version.h;${CMAKE_SOURCE_DIR}/res/app.rc;${CMAKE_SOURCE_DIR}/res/setup.manifest;${CMAKE_SOURCE_DIR}/res/hovercraft_audio.ico;${CMAKE_SOURCE_DIR}/res/hand_open.cur;${CMAKE_SOURCE_DIR}/res/hand_closed.cur")
add_compile_options(-Wall -Wno-unknown-pragmas -Wno-missing-braces)
# Everything static: the driver runs inside other people's apps and must not
# need any DLL of ours or of the compiler's.
add_link_options(-static)

add_library(ar_common STATIC src/common/routes.cpp)
target_include_directories(ar_common PUBLIC src/common)

# The sound devices (Windows sound, any ASIO driver, the test clock): used by
# the router, and by the driver itself to play straight to the device while no
# router runs.
add_library(ar_devices STATIC src/router/null_device.cpp src/router/wasapi_device.cpp src/router/asio_device.cpp)
target_include_directories(ar_devices PUBLIC "${ASIOSDK_DIR}/common" src/router)
target_link_libraries(ar_devices PUBLIC ole32 avrt winmm advapi32 uuid)

# The router: no console window (it runs in the background, with a tray icon).
add_executable(hovercraft_audio WIN32 src/router/main.cpp src/router/updater.cpp src/router/app_capture.cpp res/router.rc)
target_link_libraries(hovercraft_audio PRIVATE ar_common ar_devices shell32 ole32 uuid winhttp bcrypt version)
target_link_options(hovercraft_audio PRIVATE -municode)

add_library(hovercraft_audio_driver SHARED src/driver/driver.cpp src/driver/driver.def res/driver.rc)
set_target_properties(hovercraft_audio_driver PROPERTIES PREFIX "")
target_link_libraries(hovercraft_audio_driver PRIVATE ar_devices)

add_executable(hovercraft_audio_ctl src/tools/ctl.cpp res/ctl.rc)
target_link_options(hovercraft_audio_ctl PRIVATE -municode)

# A dev tool: one app's sound through Windows' per-app capture (not shipped).
add_executable(loopback_probe src/tools/loopback_probe.cpp)
target_link_libraries(loopback_probe PRIVATE ole32 uuid)
target_link_options(loopback_probe PRIVATE -municode)

add_executable(ar_test_host src/tests/test_host.cpp)
target_include_directories(ar_test_host PRIVATE "${ASIOSDK_DIR}/common")
target_link_libraries(ar_test_host PRIVATE ole32 uuid)
target_link_options(ar_test_host PRIVATE -municode)

add_executable(ar_unit_tests src/tests/unit_tests.cpp)
target_link_libraries(ar_unit_tests PRIVATE ar_common)

# Stands for the setup in the Update test (tests\run-tests.ps1).
add_executable(ar_fake_setup WIN32 src/tests/fake_setup.cpp)
target_link_libraries(ar_fake_setup PRIVATE shell32)
target_link_options(ar_fake_setup PRIVATE -municode)

# The window, drawn with Dear ImGui (MIT; dev\fetch.ps1 puts it here).
set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/downloads/imgui-1.93.1" CACHE PATH "Dear ImGui")
if(EXISTS "${IMGUI_DIR}/imgui.cpp")
  add_library(ar_imgui STATIC
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
  target_include_directories(ar_imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  target_link_libraries(ar_imgui PUBLIC d3d11 dxgi d3dcompiler dwmapi gdi32 imm32)

  add_executable(hovercraft_audio_gui WIN32 src/gui/gui.cpp res/gui.rc)
  target_link_libraries(hovercraft_audio_gui PRIVATE ar_common ar_imgui shell32)
  target_link_options(hovercraft_audio_gui PRIVATE -municode)

  # The setup (release only): one file with every program inside as a resource.
  if(AR_RELEASE)
    set(AR_PAYLOAD_RC "${CMAKE_BINARY_DIR}/setup_payload.rc")
    set(AR_PAYLOAD_DEPS hovercraft_audio hovercraft_audio_driver hovercraft_audio_gui hovercraft_audio_ctl)
    file(GENERATE OUTPUT ${AR_PAYLOAD_RC} CONTENT
"// Made by CMake: the programs inside the setup (ids as in src/setup/setup.cpp).
101 RCDATA \"$<TARGET_FILE:hovercraft_audio>\"
102 RCDATA \"$<TARGET_FILE:hovercraft_audio_driver>\"
103 RCDATA \"$<TARGET_FILE:hovercraft_audio_gui>\"
104 RCDATA \"$<TARGET_FILE:hovercraft_audio_ctl>\"
106 RCDATA \"${CMAKE_SOURCE_DIR}/LICENSE\"
107 RCDATA \"${CMAKE_SOURCE_DIR}/README.md\"
108 RCDATA \"${CMAKE_SOURCE_DIR}/THIRD-PARTY.md\"
109 RCDATA \"${CMAKE_SOURCE_DIR}/GUIDE.md\"
")
    # The files by their known names (OBJECT_DEPENDS takes no generator expressions here).
    set(AR_BIN "${CMAKE_BINARY_DIR}/bin")
    set(AR_PAYLOAD_FILES "${AR_BIN}/hovercraft_audio.exe;${AR_BIN}/hovercraft_audio_driver.dll;${AR_BIN}/hovercraft_audio_gui.exe;${AR_BIN}/hovercraft_audio_ctl.exe")
    set_source_files_properties(${AR_PAYLOAD_RC} PROPERTIES GENERATED TRUE
      OBJECT_DEPENDS "${AR_PAYLOAD_FILES};${CMAKE_SOURCE_DIR}/LICENSE;${CMAKE_SOURCE_DIR}/README.md;${CMAKE_SOURCE_DIR}/THIRD-PARTY.md;${CMAKE_SOURCE_DIR}/GUIDE.md")
    add_executable(hovercraft_audio_setup WIN32 src/setup/setup.cpp res/setup.rc ${AR_PAYLOAD_RC})
    add_dependencies(hovercraft_audio_setup ${AR_PAYLOAD_DEPS})
    target_link_libraries(hovercraft_audio_setup PRIVATE ar_common ar_imgui ole32 shell32 uuid advapi32 version)
    # The DLLs it is linked with (d3d11, D3DCOMPILER_47, dwmapi, VERSION...) are
    # found in System32 only, never in its own folder (Downloads), also when it
    # is started as administrator straight away (1.0.0 bug round, 2026-12-13).
    target_link_options(hovercraft_audio_setup PRIVATE -municode -Wl,--dependent-load-flag=0x800)
  endif()
else()
  message(WARNING "Dear ImGui not found: the window is not built. Run dev\\fetch.ps1.")
endif()
