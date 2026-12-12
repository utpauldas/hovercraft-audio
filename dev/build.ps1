<#
.SYNOPSIS
  Builds Hovercraft Audio with the tools in .tools\ (fetched by dev\fetch.ps1).
  Output: build\bin\. Nothing outside this folder is used or changed.
#>
param([switch]$Clean)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Tools = Join-Path $Root '.tools'

$llvm  = Get-ChildItem $Tools -Directory -Filter 'llvm-mingw-*' | Select-Object -First 1
$cmake = Get-ChildItem $Tools -Directory -Filter 'cmake-*' | Select-Object -First 1
if (-not $llvm -or -not $cmake) { throw 'Build tools missing: run dev\fetch.ps1 first.' }
$env:PATH = "$($llvm.FullName)\bin;$($cmake.FullName)\bin;$Tools\ninja;$env:PATH"

$build = Join-Path $Root 'build'
if ($Clean -and (Test-Path $build)) { Remove-Item $build -Recurse -Force }

# A running router or test host holds its exe: stop the router first.
Get-Process -Name 'hovercraft_audio', 'ar_test_host' -ErrorAction SilentlyContinue |
    Where-Object { $_.Path -and $_.Path.StartsWith("$build\bin", [StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force

cmake -S $Root -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ | Out-Null
if ($LASTEXITCODE) { throw 'cmake configure failed' }
cmake --build $build
if ($LASTEXITCODE) { throw 'build failed' }
"built: $build\bin"
