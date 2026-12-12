# Third-party code, tools and licences

Checked 2026-12-09/10.

## In the program

| What | Licence | How we use it |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) 1.93.1 | MIT, (c) 2014-2026 Omar Cornut. LICENSE.txt read. | Draws the window (`hovercraft_audio_gui`) with its Win32 and DirectX 11 backends. Not kept in git; `dev\fetch.ps1` downloads it. Its notice goes in the About box and the installer. |
| Steinberg ASIO SDK 2.3.4 (`ASIO-SDK_2.3.4_2025-10-15.zip`, download.steinberg.net) | Dual: GPLv3 or Steinberg's proprietary licence. Its LICENSE.txt was read: "licensed under the terms of the Steinberg ASIO License, or alternatively under the terms of the General Public License (GPL) Version 3". | `asio.h`, `asiosys.h`, `iasiodrv.h` for the driver and the test host. We take the GPLv3 option. Not kept in git; `dev\fetch.ps1` downloads it. |

Dear ImGui carries two fonts, used when Windows' own Segoe UI is missing:
ProggyClean (MIT licence, Copyright (c) 2004, 2005 Tristan Grimmer) and
ProggyForever (MIT licence, Copyright (c) 2026 Disco Hello, Copyright (c)
2019, 2023 Tristan Grimmer), and Sean Barrett's stb_truetype, stb_rect_pack and
stb_textedit (public domain). The window's About box shows these notices.

### The MIT licence (Dear ImGui, ProggyClean, ProggyForever)

Copyright (c) 2014-2026 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

(The same text applies to ProggyClean and ProggyForever, with their copyright
lines above.)

The SDK's README forbids "ASIO" in product names; the trademark line
"ASIO is a registered trademark of Steinberg Media Technologies GmbH" goes in
the README, the installer and the About box; the logo only per Steinberg's
usage guidelines.

## Build tools (not shipped)

| What | Licence |
|---|---|
| [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) 20261202 (clang, lld, libc++, mingw-w64 headers and runtime) | Apache-2.0 with LLVM exception; mingw-w64 runtime under permissive licences (linked statically). |
| [CMake](https://cmake.org) 4.5.1 | BSD-3-Clause |
| [Ninja](https://ninja-build.org) 1.13.2 | Apache-2.0 |

## Looked at, may use later

| What | Licence | Use |
|---|---|---|
| [FlexASIO](https://github.com/dechamps/FlexASIO), [ASIOUtil](https://github.com/dechamps/ASIOUtil) | MIT | Ideas for WASAPI handling; keep their notice if code is taken. |
| [JACK2](https://github.com/jackaudio/jack2) (JackRouter) | GitHub shows GPL-2.0; JackRouter's own header not read | Reference only; no code copied unless its header says "or any later version". |
| [Ableton Link](https://github.com/Ableton/link) Link Audio (`LinkAudio.hpp`) | Dual: GPLv2-or-later or proprietary; GPLv2+ can be used in a GPLv3 program. | Later: the router as a Link Audio peer. |
