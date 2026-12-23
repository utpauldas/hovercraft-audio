<#
.SYNOPSIS
  Copies Hovercraft Audio's source, as git has it, into a folder of its own for
  the public source repository (GitHub), and checks that nothing private went
  with it. Nothing is sent anywhere: pushing that folder is a separate step.

  Taken: every file git tracks in this folder, except the owner's own notes
  (dev\announce-where-and-how.md). The files are copied as they lie in the
  folder, so it stops first when one of them has a change that is not
  committed (audit of 1.2.0, BLD-8: such a change would have gone public
  without being in any commit here); a file that git does not know yet is
  not taken, and is named. Then every file is searched for what must
  not be public: the words in .dev-state\never-public.txt (one per line, not in
  git: e-mail addresses, test computers' install ids, names of private
  projects...) and in .dev-state\never-in-setup.txt. One found: the folder is
  deleted and nothing is left to push.

  .\dev\export-public.ps1 -To D:\somewhere\hovercraft-audio-public
#>
param([Parameter(Mandatory)][string]$To)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$skip = @('dev/announce-where-and-how.md')

# Only what git has goes public: the files are copied from the folder, so they
# must be as the last commit has them. (git's own words stay on the screen:
# Windows PowerShell would stop on a mere warning if its stderr were taken.)
$notTaken = @($skip | ForEach-Object { ":(exclude)$_" })
$pending = @(& git -C $Root status --porcelain --untracked-files=no -- . $notTaken)
if ($LASTEXITCODE) { throw 'git status failed: cannot tell whether the source is committed. Nothing was exported.' }
if ($pending.Count) {
    throw "These files have changes that are not committed. Commit or undo them first; nothing was exported:`n$($pending -join "`n")"
}
$commit = "$(& git -C $Root rev-parse HEAD)".Trim()
if ($LASTEXITCODE -or $commit -notmatch '^[0-9a-f]{40}$') { throw 'git rev-parse HEAD failed: cannot tell which commit this is. Nothing was exported.' }
$unknown = @(& git -C $Root ls-files --others --exclude-standard -- .)
if ($unknown.Count) { Write-Warning "not in git, so NOT exported (git add them first if they belong to the source): $($unknown -join ', ')" }

if (Test-Path $To) {
    if (Get-ChildItem -LiteralPath $To -Force | Where-Object { $_.Name -ne '.git' }) { throw "$To is not empty: give a new or empty folder." }
} else { New-Item -ItemType Directory -Force $To | Out-Null }

$files = @(& git -C $Root ls-files -- . | Where-Object { $_ -and $skip -notcontains $_ })
if ($LASTEXITCODE -or $files.Count -eq 0) { throw 'git ls-files gave nothing.' }
foreach ($f in $files) {
    $dst = Join-Path $To $f
    New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
    Copy-Item -LiteralPath (Join-Path $Root $f) -Destination $dst -Force
}

$words = @()
foreach ($list in 'never-public.txt', 'never-in-setup.txt') {
    $p = Join-Path $Root ".dev-state\$list"
    if (Test-Path $p) { $words += @(Get-Content $p | ForEach-Object { $_.Trim() } | Where-Object { $_ -and -not $_.StartsWith('#') }) }
}
if ($words.Count -eq 0) { Remove-Item -LiteralPath $To -Recurse -Force; throw 'No .dev-state\never-public.txt: nothing to check against, nothing exported.' }
$found = @()
foreach ($f in $files) {
    $text = [IO.File]::ReadAllText((Join-Path $To $f))
    foreach ($w in $words) { if ($text.IndexOf($w, [StringComparison]::OrdinalIgnoreCase) -ge 0) { $found += "$f : $w" } }
}
if ($found.Count) {
    Remove-Item -LiteralPath $To -Recurse -Force
    throw "Private words in the source (nothing exported):`n$($found -join "`n")"
}
"exported $($files.Count) files to $To; none holds a word of the private lists ($($words.Count) words)"
"they are the files of commit $commit here, with no change of their own"
