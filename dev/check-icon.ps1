<#
.SYNOPSIS
  Says which of the given programs do not carry res\hovercraft_audio.ico as it is
  now (every size of it). Prints nothing when all do. A new icon was once not
  built in: the programs kept the old one (2026-12-20).
#>
param([Parameter(Mandatory)][string[]]$Programs)
$ErrorActionPreference = 'Stop'
$latin = [Text.Encoding]::GetEncoding(28591)
$ico = [IO.File]::ReadAllBytes((Join-Path (Split-Path -Parent $PSScriptRoot) 'res\hovercraft_audio.ico'))
$pictures = for ($i = 0; $i -lt [BitConverter]::ToUInt16($ico, 4); $i++) {
    $latin.GetString($ico, [BitConverter]::ToInt32($ico, 6 + 16 * $i + 12), [BitConverter]::ToInt32($ico, 6 + 16 * $i + 8))
}
foreach ($p in $Programs) {
    $text = $latin.GetString([IO.File]::ReadAllBytes($p))
    if (@($pictures | Where-Object { $text.IndexOf($_, [StringComparison]::Ordinal) -lt 0 }).Count) { Split-Path -Leaf $p }
}
