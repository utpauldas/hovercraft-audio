// Hovercraft Audio - the names the program goes by, for the dev build and the release.
// Copyright (C) 2026 Samz Paul. Licensed under the GNU GPL version 3.
//
// The dev build (dev\build.ps1, switched on and off by dev\switch.ps1) and the
// installed release use different names everywhere: driver, class id, shared
// memory, pipe. So both can sit on one PC without touching each other.
// CMake's AR_RELEASE option picks the release names.
//
// The program was called "Audio Router" up to 0.2.8 (renamed by the owner,
// 2026-12-12: an older program of that name exists). What people see is new:
// the program "Hovercraft Audio", the driver "Hovercraft" in an app's list of
// ASIO drivers, the files, folders and icons. What nobody sees stays as it was
// (AR_ID_W, the class ids): an app that still has the old driver loaded finds
// the new router, VirtualDJ finds the driver by its class id, and Windows'
// Apps-list and sign-in entries are updated in place.
#pragma once

#if defined(AR_RELEASE) && AR_RELEASE
#define AR_NAME "Hovercraft Audio"
#define AR_DRIVER_NAME "Hovercraft"
#define AR_OLD_NAME "Audio Router"
#define AR_ID_W L"AudioRouter"
#define AR_CLSID_TEXT L"{3DAAA404-6030-49CC-BFE9-C7F9F9ACB1A8}"
#define AR_CLSID_INIT {0x3daaa404, 0x6030, 0x49cc, {0xbf, 0xe9, 0xc7, 0xf9, 0xf9, 0xac, 0xb1, 0xa8}}
#else
#define AR_NAME "Hovercraft Audio (dev)"
#define AR_DRIVER_NAME "Hovercraft (dev)"
#define AR_OLD_NAME "Audio Router (dev)"
#define AR_ID_W L"AudioRouterDev"
#define AR_CLSID_TEXT L"{5B3855B1-DA6A-417C-8579-7B3EAFA9A15E}"
#define AR_CLSID_INIT {0x5b3855b1, 0xda6a, 0x417c, {0x85, 0x79, 0x7b, 0x3e, 0xaf, 0xa9, 0xa1, 0x5e}}
#endif

#define AR_WIDEN2(x) L##x
#define AR_WIDEN(x) AR_WIDEN2(x)
#define AR_NAME_W AR_WIDEN(AR_NAME)
#define AR_DRIVER_NAME_W AR_WIDEN(AR_DRIVER_NAME)
#define AR_OLD_NAME_W AR_WIDEN(AR_OLD_NAME)

// The program's files (CMake gives the programs these names too).
#define AR_ROUTER_EXE L"hovercraft_audio.exe"
#define AR_GUI_EXE L"hovercraft_audio_gui.exe"
#define AR_CTL_EXE L"hovercraft_audio_ctl.exe"
#define AR_DRIVER_DLL L"hovercraft_audio_driver.dll"
#define AR_SETUP_EXE L"hovercraft_audio_setup.exe"
// The per-user folder (%LOCALAPPDATA%\...) and the old one it is moved from.
#define AR_STATE_FOLDER L"Hovercraft Audio"
#define AR_OLD_STATE_FOLDER L"Audio Router"
// One setup at a time on the whole computer (1.0.0 bug round, 2026-12-13): the
// setup holds the first from its start to its end, the part of it that runs as
// administrator the second while it makes changes (so the setup's own elevated
// copy never waits for the setup that started it).
#define AR_SETUP_MUTEX_W L"Global\\" AR_ID_W L".Setup"
#define AR_SETUP_MACHINE_MUTEX_W L"Global\\" AR_ID_W L".Setup.Machine"

namespace ar {
// Both drivers' class ids, so the router never opens either as the device under it.
constexpr const wchar_t* kOwnClsids[] = {L"{5B3855B1-DA6A-417C-8579-7B3EAFA9A15E}",
                                         L"{3DAAA404-6030-49CC-BFE9-C7F9F9ACB1A8}"};
// The files the program had as Audio Router (up to 0.2.8): an update removes them.
constexpr const wchar_t* kOldFiles[] = {L"audio_router.exe", L"audio_router_driver.dll", L"audio_router_gui.exe",
                                        L"audio_router_ctl.exe", L"audio_router_setup.exe"};
}  // namespace ar
