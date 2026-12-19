<#
.SYNOPSIS
  Downloads what the build needs into this folder only (no admin, no install):
    .tools\                      compiler (llvm-mingw), CMake, Ninja
    third_party\downloads\       the Steinberg ASIO SDK (GPLv3 option), Dear ImGui
  Deleting the project folder removes all of it.

  Every file must be exactly the one written here (its SHA-256 fingerprint):
  a download that was changed on its way, or at its source, stops the build.
  A new version of a tool: change its address and its fingerprint together.
#>
$ErrorActionPreference = 'Stop'
$Root  = Split-Path -Parent $PSScriptRoot
$Dl    = Join-Path $Root 'third_party\downloads'
$Tools = Join-Path $Root '.tools'
New-Item -ItemType Directory -Force $Dl, $Tools | Out-Null

$items = @(
    @{ File = 'llvm-mingw.zip'; To = $Tools;           Url = 'https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/llvm-mingw-20261202-ucrt-x86_64.zip';
       Sha256 = '89853ceeae5863c9e69b13576d0da910b586aff5b250a3a4c2951cd71b497158' },
    @{ File = 'cmake.zip';      To = $Tools;           Url = 'https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-x86_64.zip';
       Sha256 = 'bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c' },
    @{ File = 'ninja.zip';      To = "$Tools\ninja";   Url = 'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip';
       Sha256 = '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65' },
    @{ File = 'asiosdk.zip';    To = "$Dl\asiosdk";    Url = 'https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip';
       Sha256 = 'd5ebf0c20dd2c5f43771fd0c1418f4b361bf52434ee670097cfa6b3a335e2eca' },
    @{ File = 'imgui.zip';      To = $Dl;              Url = 'https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.zip';
       Sha256 = '46995be2b3185c6132491673635945b0b18b22a4d28f31ef0e6f331ac165a267' }
)
foreach ($i in $items) {
    $zip = Join-Path $Dl $i.File
    if (-not (Test-Path $zip)) {
        "downloading $($i.File)"
        curl.exe -sSL --fail --retry 3 -o $zip $i.Url
        if ($LASTEXITCODE) { throw "download failed: $($i.Url)" }
    }
    $sha = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
    if ($sha -ne $i.Sha256) {
        Remove-Item -LiteralPath $zip -Force
        throw "$($i.File) is not the file expected (SHA-256 $sha, expected $($i.Sha256)). It was deleted: $($i.Url)"
    }
    # Windows' own tar unpacks zips many times faster than Expand-Archive.
    New-Item -ItemType Directory -Force $i.To | Out-Null
    & "$env:SystemRoot\System32\tar.exe" -xf $zip -C $i.To
    if ($LASTEXITCODE) { throw "could not unpack $($i.File)" }
}
'done'
