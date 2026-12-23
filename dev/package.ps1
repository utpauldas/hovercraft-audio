<#
.SYNOPSIS
  Builds the release (its own names: "Hovercraft Audio", not "(dev)") in
  build-release\ and the one-file setup: dist\HovercraftAudio-Setup-<version>.exe.
  Nothing is installed; run the setup to install. Before it builds, it checks
  that THIRD-PARTY.md carries the notice of the mingw-w64 runtime as the
  compiler in .tools\ has it (that runtime is linked into the programs).

  -CheckOnly <setup file>: builds nothing; only the checks every built setup
  gets (the names that must never be in it, and Windows Defender), on that file.
  dev\release.ps1 runs them on the very file it is about to send, also with
  -NoBuild (1.0.0 bug round, 2026-12-13: -NoBuild skipped them).
#>
param([switch]$Clean, [string]$CheckOnly)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot

# The checks every setup gets before it may go anywhere. A name found, or a
# threat: the file is deleted and this stops.
function Test-SetupFile([string]$file) {
    if (-not (Test-Path -LiteralPath $file)) { throw "No setup to check: $file" }
    # Names of other programs that must never travel in this setup (the owner,
    # 2026-12-12: one came back in the setup again and again). They are kept in
    # .dev-state\never-in-setup.txt (one per line, not in git, so this public
    # source names none of them). Without that list (someone building from the
    # public source) it is said and not checked; the owner's releases refuse
    # without it (dev\release.ps1). One of them in the setup, as text or inside
    # a file it carries, stops it here.
    $neverFile = Join-Path $Root '.dev-state\never-in-setup.txt'
    $never = if (Test-Path $neverFile) { @(Get-Content $neverFile | ForEach-Object { $_.Trim() } | Where-Object { $_ -and -not $_.StartsWith('#') }) } else { @() }
    if ($never.Count -eq 0) { Write-Warning "no list of names to keep out ($neverFile): not checked" }
    $bytes = [IO.File]::ReadAllBytes($file)
    $text8 = [Text.Encoding]::GetEncoding(28591).GetString($bytes)
    $text16 = [Text.Encoding]::Unicode.GetString($bytes)
    $text16b = [Text.Encoding]::Unicode.GetString($bytes, 1, $bytes.Length - 1)  # (one byte on: odd places)
    foreach ($word in $never) {
        if ($text8.Contains($word) -or $text16.Contains($word) -or $text16b.Contains($word)) {
            Remove-Item -LiteralPath $file -Force
            throw "The setup holds '$word', a name that must never be in it ($neverFile). It was deleted; nothing goes out."
        }
    }
    if ($never.Count) { "names to keep out: none in $(Split-Path -Leaf $file) ($($never.Count) checked)" }

    # Windows Defender looks at every setup that is built (the owner, 2026-12-12: "always check
    # after building"). A threat found stops here; the setup is not sent anywhere.
    $mp = Join-Path $env:ProgramFiles 'Windows Defender\MpCmdRun.exe'
    if (-not (Test-Path $mp)) { throw "Windows Defender's MpCmdRun.exe is not there: the setup was not checked." }
    $scan = & $mp -Scan -ScanType 3 -File $file -DisableRemediation 2>&1
    $code = $LASTEXITCODE
    if ($code -eq 2) { throw "Windows Defender found a threat in $file`n$($scan -join "`n")" }
    if ($code -ne 0) { throw "Windows Defender could not check $file (exit $code)`n$($scan -join "`n")" }
    "Windows Defender: no threats in $(Split-Path -Leaf $file)"
}

if ($CheckOnly) {
    Test-SetupFile (Resolve-Path -LiteralPath $CheckOnly).Path
    return
}

$Tools = Join-Path $Root '.tools'
$llvm  = Get-ChildItem $Tools -Directory -Filter 'llvm-mingw-*' | Select-Object -First 1
$cmake = Get-ChildItem $Tools -Directory -Filter 'cmake-*' | Select-Object -First 1
if (-not $llvm -or -not $cmake) { throw 'Build tools missing: run dev\fetch.ps1 first.' }
$env:PATH = "$($llvm.FullName)\bin;$($cmake.FullName)\bin;$Tools\ninja;$env:PATH"

# THIRD-PARTY.md travels in the setup and carries the notice of the mingw-w64
# runtime, which is linked into every program (audit of 1.2.0, BLD-11). It has
# to be the notice of this very compiler: a newer llvm-mingw may come with
# another text. Compared line for line, ends of lines aside.
$notice = Join-Path $llvm.FullName 'x86_64-w64-mingw32\share\mingw32\COPYING.MinGW-w64-runtime.txt'
if (Test-Path -LiteralPath $notice) {
    function Get-Lines([string]$file) { (([IO.File]::ReadAllText($file) -replace "`r", '') -split "`n" | ForEach-Object { $_.TrimEnd() }) -join "`n" }
    if (-not (Get-Lines (Join-Path $Root 'THIRD-PARTY.md')).Contains((Get-Lines $notice).Trim())) {
        throw "THIRD-PARTY.md does not carry the mingw-w64 runtime's notice as this compiler has it: put the text of $notice there, word for word."
    }
} else {
    Write-Warning "this compiler has no ${notice}: the runtime's notice in THIRD-PARTY.md was not checked"
}

$build = Join-Path $Root 'build-release'
if ($Clean -and (Test-Path $build)) { Remove-Item $build -Recurse -Force }
# This build's own router and window (when run from build-release for a test) hold their exes.
Get-Process -Name 'hovercraft_audio', 'hovercraft_audio_gui' -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith("$build\bin", [StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force
cmake -S $Root -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAR_RELEASE=ON `
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ | Out-Null
if ($LASTEXITCODE) { throw 'cmake configure failed' }
cmake --build $build --target hovercraft_audio_setup
if ($LASTEXITCODE) { throw 'build failed' }

$version = (Select-String -Path (Join-Path $Root 'res\version.h') -Pattern 'AR_VERSION_TEXT "([^"]+)"').Matches[0].Groups[1].Value
# Every program says the same version in its Properties as res\version.h (a
# resource not built again once kept the old one: 0.2.1 showed 0.2.0 and 0.1.0).
foreach ($exe in 'hovercraft_audio.exe', 'hovercraft_audio_gui.exe', 'hovercraft_audio_setup.exe') {
    $v = (Get-Item (Join-Path $build "bin\$exe")).VersionInfo.FileVersion
    if ($v -ne $version) { throw "$exe says version '$v' in its Properties, res\version.h says $version" }
}
# ...and carries the icon as it is now.
$old = @(& (Join-Path $PSScriptRoot 'check-icon.ps1') -Programs @('hovercraft_audio.exe', 'hovercraft_audio_gui.exe', 'hovercraft_audio_setup.exe' | ForEach-Object { Join-Path $build "bin\$_" }))
if ($old.Count) { throw "not the icon in res\hovercraft_audio.ico: $($old -join ', ') (build with -Clean)" }
$dist = Join-Path $Root 'dist'
New-Item -ItemType Directory -Force $dist | Out-Null
$out = Join-Path $dist "HovercraftAudio-Setup-$version.exe"
Copy-Item (Join-Path $build 'bin\hovercraft_audio_setup.exe') $out -Force
# A stamp beside it (dev\release.ps1 writes one: the commit a setup was built
# from, and that its tests passed) was of the file this one replaced.
Remove-Item -LiteralPath "$out.stamp.txt" -Force -ErrorAction SilentlyContinue
"setup: $out ($([math]::Round((Get-Item $out).Length / 1MB, 1)) MB)"
Test-SetupFile $out
