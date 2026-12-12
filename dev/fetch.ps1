<#
.SYNOPSIS
  Downloads what the build needs into this folder only (no admin, no install):
    .tools\                      compiler (llvm-mingw), CMake, Ninja
    third_party\downloads\       the Steinberg ASIO SDK (GPLv3 option), Dear ImGui
  Deleting the project folder removes all of it.
#>
$ErrorActionPreference = 'Stop'
$Root  = Split-Path -Parent $PSScriptRoot
$Dl    = Join-Path $Root 'third_party\downloads'
$Tools = Join-Path $Root '.tools'
New-Item -ItemType Directory -Force $Dl, $Tools | Out-Null

$items = @(
    @{ File = 'llvm-mingw.zip'; To = $Tools;           Url = 'https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/llvm-mingw-20261202-ucrt-x86_64.zip' },
    @{ File = 'cmake.zip';      To = $Tools;           Url = 'https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-x86_64.zip' },
    @{ File = 'ninja.zip';      To = "$Tools\ninja";   Url = 'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip' },
    @{ File = 'asiosdk.zip';    To = "$Dl\asiosdk";    Url = 'https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip' },
    @{ File = 'imgui.zip';      To = $Dl;              Url = 'https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.zip' }
)
foreach ($i in $items) {
    $zip = Join-Path $Dl $i.File
    if (-not (Test-Path $zip)) {
        "downloading $($i.File)"
        curl.exe -sSL --fail -o $zip $i.Url
        if ($LASTEXITCODE) { throw "download failed: $($i.Url)" }
    }
    Expand-Archive $zip $i.To -Force
}
'done'
