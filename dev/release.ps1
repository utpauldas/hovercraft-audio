<#
.SYNOPSIS
  Makes a new version of Hovercraft Audio ready to send as an update; with -Test
  offers it to the owner's test computers only, with -Publish (only on the
  owner's word) to every installed copy.

.DESCRIPTION
  Without -Test or -Publish (safe, changes nothing outside this folder):
    0. refuses to start while the source that goes into the programs and the
       setup has changes that are not committed (see "The stamp" below),
    1. sets the version in res\version.h,
    2. builds, runs the unit tests and the suite,
    3. makes dist\HovercraftAudio-Setup-<version>.exe and prints its size and
       SHA-256 fingerprint, and the line the Update server gets; writes the
       setup's stamp beside it.

  The stamp (audit of 1.2.0, BLD-1 and BLD-8: 1.2.0 was built from source
  that was committed only afterwards, and nothing said that the tests had
  passed for the file that went out). A build starts only when git has every
  change of src\, res\, CMakeLists.txt, README.md, GUIDE.md, LICENSE,
  THIRD-PARTY.md and RELEASE-NOTES.md (res\version.h and res\setup.manifest
  aside: this script writes them, and commits them in step 7). Beside the
  setup it then writes dist\HovercraftAudio-Setup-<version>.exe.stamp.txt:
  the commit it was built from, when, the setup's SHA-256 and size, and
  whether the unit tests and the suite passed or were skipped. -Test and
  -Publish send only a setup whose stamp is there, is of that very file and
  says that both passed; so -SkipTests cannot go with them, and a setup built
  with -SkipTests, by dev\package.ps1 alone or by an older script cannot be
  sent. -Test -NoBuild also refuses when what goes into the setup has changed
  since the commit in the stamp (-Publish does not look at that: it sends the
  very file that was tested).

  The setup files are kept on Cloudflare (the owner, 2026-12-10: updates from
  our own Update server, not GitHub), in the server's FILES store, and served
  at https://harmony-plus.samzpaul.workers.dev/files/hovercraft-audio/<file>.

  Every run, with -NoBuild too, checks the setup that is to go out: the names
  that must never be in it (.dev-state\never-in-setup.txt, required here) and
  Windows Defender (dev\package.ps1 -CheckOnly; 1.0.0 bug round, 2026-12-13).

  -Test (the owner, 2026-12-11: an update is tried from Cloudflare on the
  laptop and the studio PC before anything is published) and -Publish check
  everything first: the Update server's folder is the same as main on GitHub
  with no changes of its own, its packages are installed, wrangler is signed
  in (and, for -Test, the AR_TEST_IDS secret holds the test computers'
  install numbers). -Publish sends only the very file that was tested: its
  line (version, address, fingerprint, size) must be in TEST_DOWNLOADS
  already. Then:
    4. puts the setup into the FILES store (kept when it is there already
       with this very file),
    5. -Publish: publishes the server as it is and downloads the setup back
       from its public address, checking its fingerprint (the server serves
       only files listed in its lists, and the tested file is in
       TEST_DOWNLOADS),
    6. adds the line: -Test to TEST_DOWNLOADS (seen only by the install
       numbers in AR_TEST_IDS, never counted), -Publish to DOWNLOADS (offered
       to every installed copy at its next weekly look); runs the server's
       tests and publishes the server. -Test then downloads the setup back
       from its public address; a wrong file takes the line out again,
    7. commits res\version.h, the manifest and versions.ts (push it after).

  If a step after 4 fails, run the same command again with -NoBuild: the
  setup already built and stored is used, a line that is already there with
  the same fingerprint is kept, and it goes on from there.

.EXAMPLE
  .\dev\release.ps1 -Version 0.2.3
  .\dev\release.ps1 -Version 0.2.3 -Test -NoBuild
  .\dev\release.ps1 -Version 0.2.3 -Publish -NoBuild
#>
param(
    [Parameter(Mandatory)][string]$Version,
    [switch]$Test,
    [switch]$Publish,
    [switch]$SkipTests,
    [switch]$NoBuild
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Server = Join-Path (Split-Path -Parent $Root) 'harmony-update-server'
$versionH = Join-Path $Root 'res\version.h'
$manifest = Join-Path $Root 'res\setup.manifest'
$setupName = "HovercraftAudio-Setup-$Version.exe"
$setup = Join-Path $Root "dist\$setupName"
$stamp = "$setup.stamp.txt"   # (dev\package.ps1 knows this name too: it takes an old one away)
$filesUrl = 'https://harmony-plus.samzpaul.workers.dev/files/'
$fileKey = "hovercraft-audio/$setupName"
$url = "$filesUrl$fileKey"

if ($Test -and $Publish) { throw 'Either -Test (the test computers only) or -Publish (everyone), not both.' }
# A setup that goes out is built with its tests run (audit of 1.2.0, BLD-1).
if ($SkipTests -and ($Test -or $Publish)) { throw '-SkipTests cannot go with -Test or -Publish: a setup is sent only when the unit tests and the suite passed for it.' }
# The second and the third number up to 99: res\version.h makes one number of
# the three (a*10000 + b*100 + c, what ASIO apps are given), so 1.100.0 would
# be the same as 2.0.0 (audit of 1.2.0, BLD-8).
if ($Version -notmatch '^\d{1,4}\.\d{1,2}\.\d{1,2}$') { throw "A version is three numbers, as 0.2.0 (not '$Version'). The second and the third go up to 99." }
$current = (Select-String -Path $versionH -Pattern 'AR_VERSION_TEXT "([^"]+)"').Matches[0].Groups[1].Value
function Parts([string]$v) { $v.Split('.') | ForEach-Object { [int]$_ } }
$a = Parts $Version; $b = Parts $current
$newer = ($a[0] -gt $b[0]) -or ($a[0] -eq $b[0] -and ($a[1] -gt $b[1] -or ($a[1] -eq $b[1] -and $a[2] -ge $b[2])))
if (-not $newer) { throw "$Version is older than the version in res\version.h ($current)." }
if ($NoBuild -and -not (Test-Path $setup)) { throw "-NoBuild: there is no $setup to use." }
# The owner's releases always check the names that must never be in the setup,
# built now or before (package.ps1 alone only warns without the list, for
# people building from the public source).
if (-not (Test-Path (Join-Path $Root '.dev-state\never-in-setup.txt'))) { throw 'No .dev-state\never-in-setup.txt (names that must never be in the setup): not released.' }

# What the programs and the setup are made of, as git is asked for it (audit of
# 1.2.0, BLD-8: the source of 1.2.0 was committed 11 minutes after it was
# built). res\version.h and res\setup.manifest are left out: step 1 writes
# them and step 7 commits them. RELEASE-NOTES.md is not in the setup: a build
# waits for it to be committed, but a change to it afterwards does not make
# the setup another one.
$versionFiles = @(':(exclude)res/version.h', ':(exclude)res/setup.manifest')
$setupPaths = @('src', 'res', 'CMakeLists.txt', 'README.md', 'GUIDE.md', 'LICENSE', 'THIRD-PARTY.md') + $versionFiles
$sourcePaths = @('RELEASE-NOTES.md') + $setupPaths
# (git's own words stay on the screen: its stderr is not taken here, Windows
# PowerShell would stop on a mere warning.)
function Get-SourceChanges([string[]]$paths) {
    # Changed, staged or new files there that git has no commit of.
    $out = @(& git -C $Root status --porcelain -- $paths)
    if ($LASTEXITCODE) { throw 'git status failed: cannot tell whether the source is committed.' }
    return $out
}
function Get-Head {
    $h = "$(& git -C $Root rev-parse HEAD)".Trim()
    if ($LASTEXITCODE -or $h -notmatch '^[0-9a-f]{40}$') { throw 'git rev-parse HEAD failed: cannot tell which commit this is built from.' }
    return $h
}
function Show-Files([string[]]$lines) {
    $shown = @($lines | Select-Object -First 20)
    if ($lines.Count -gt $shown.Count) { $shown += "  ... and $($lines.Count - $shown.Count) more" }
    return $shown -join "`n"
}
function Read-Stamp {
    $s = @{}
    if (Test-Path -LiteralPath $stamp) {
        foreach ($l in Get-Content -LiteralPath $stamp) {
            $i = $l.IndexOf('=')
            if ($i -gt 0) { $s[$l.Substring(0, $i).Trim()] = $l.Substring($i + 1).Trim() }
        }
    }
    return $s
}
# Why the setup with this fingerprint may not be sent; '' when it may.
function Test-Stamp([string]$fileSha) {
    if (-not (Test-Path -LiteralPath $stamp)) { return "it has no stamp ($stamp): it was built by dev\package.ps1 alone, or before this script wrote stamps" }
    $s = Read-Stamp
    if ("$($s['sha256'])" -ne $fileSha) { return "its stamp is of another file (the stamp says $($s['sha256']), the file is $fileSha): the setup was built again without this script, or changed" }
    if ("$($s['version'])" -ne $Version) { return "its stamp is of version '$($s['version'])', not $Version" }
    if ("$($s['commit'])" -notmatch '^[0-9a-f]{40}$') { return 'its stamp names no commit' }
    if ("$($s['unit-tests'])" -ne 'passed' -or "$($s['suite'])" -ne 'passed') {
        return "its stamp does not say that the tests passed (unit tests: $($s['unit-tests']), suite: $($s['suite'])): it was built with -SkipTests"
    }
    return ''
}
$rebuild = "Build it again, with the tests: .\dev\release.ps1 -Version $Version"

$builtFrom = ''
if (-not $NoBuild) {
    # 0. Built only from what git has.
    $dirty = @(Get-SourceChanges $sourcePaths)
    if ($dirty.Count) {
        throw "The source has changes that are not committed: a setup is built only from what git has (res\version.h and res\setup.manifest aside, which this script writes). Commit or undo them, then run this again:`n$(Show-Files $dirty)"
    }
    $builtFrom = Get-Head
} elseif ($Test -or $Publish) {
    # Before anything is touched: the setup that is there has its stamp, and
    # (-Test) is still what the source makes.
    $why = Test-Stamp ((Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLower())
    if ($why) { throw "$setupName is not sent: $why. $rebuild" }
    if ($Test) {
        $from = (Read-Stamp)['commit']
        $since = @(& git -C $Root diff --name-only $from HEAD -- $setupPaths)
        if ($LASTEXITCODE) { throw "git cannot compare with commit $from, which $setupName was built from (its stamp): is that commit in this repository? $rebuild" }
        $since += @(Get-SourceChanges $setupPaths)
        if ($since.Count) {
            throw "What goes into the setup has changed since $setupName was built (from commit $($from.Substring(0, 10))): it is not what the source makes now. $rebuild`n$(Show-Files $since)"
        }
    }
}

function Invoke-Server([string[]]$wranglerArgs) {
    Push-Location $Server
    # (Its output to the screen only: the caller gets the exit code alone.)
    try { & npx.cmd wrangler @wranglerArgs | Out-Host; return $LASTEXITCODE } finally { Pop-Location }
}

if ($Test -or $Publish) {
    # The server that goes out must be the one on main, with nothing else in it.
    & git -C $Server fetch -q origin main
    if ($LASTEXITCODE) { throw 'git fetch failed: cannot check that the Update server is up to date.' }
    & git -C $Server diff --quiet origin/main -- .
    if ($LASTEXITCODE) { throw 'harmony-update-server here differs from main on GitHub: bring it up to date (and push your own changes) first.' }
    if (& git -C $Server status --porcelain -- .) { throw 'harmony-update-server has changes that are not committed: commit or undo them first.' }
    if (-not (Test-Path (Join-Path $Server 'node_modules'))) { throw 'The Update server has no packages: npm.cmd install in harmony-update-server first.' }
    Push-Location $Server
    try { & npx.cmd wrangler whoami 2>&1 | Out-Null; $who = $LASTEXITCODE } finally { Pop-Location }
    if ($who) { throw 'wrangler is not signed in: run npx.cmd wrangler login in the Update server folder.' }
    if ($Test) {
        Push-Location $Server
        try { $secrets = (& npx.cmd wrangler secret list 2>$null) -join "`n" } finally { Pop-Location }
        if ($secrets -notmatch 'AR_TEST_IDS') {
            throw "The server has no AR_TEST_IDS secret: no computer would see the test. Turn updates on in the test computers' Hovercraft Audio, read their id= from update.txt, then in harmony-update-server: npx.cmd wrangler secret put AR_TEST_IDS (the ids, comma-separated)."
        }
    }
}

# 1. The version, in the one place the programs, the setup and the Apps list take it from.
$h = Get-Content $versionH -Raw
$h = $h -replace '#define AR_VERSION_RC \d+,\d+,\d+,\d+', "#define AR_VERSION_RC $($a[0]),$($a[1]),$($a[2]),0"
$h = $h -replace '#define AR_VERSION_TEXT "[^"]+"', "#define AR_VERSION_TEXT `"$Version`""
[IO.File]::WriteAllText($versionH, $h, (New-Object System.Text.UTF8Encoding $false))
# The setup's manifest carries it too (four numbers there).
$m = Get-Content $manifest -Raw
$m = $m -replace 'name="(?:AudioRouter|HovercraftAudio).Setup" version="[\d.]+"', "name=`"HovercraftAudio.Setup`" version=`"$Version.0`""
[IO.File]::WriteAllText($manifest, $m, (New-Object System.Text.UTF8Encoding $false))
"version: $current -> $Version"

# 2. Build and test (the tests never reach the real Update server).
$env:AR_UPDATE_SERVER = 'off'
$env:HARMONY_UPDATE_SERVER = 'off'
if (-not $NoBuild) {
    if (-not $SkipTests) {
        & (Join-Path $Root 'dev\build.ps1')
        if ($LASTEXITCODE) { throw 'build failed' }
        & (Join-Path $Root 'build\bin\ar_unit_tests.exe')
        if ($LASTEXITCODE) { throw 'unit tests failed' }
        & (Join-Path $Root 'tests\run-tests.ps1')
        if ($LASTEXITCODE) { throw 'the suite failed' }
    }
    # 3. The setup. (An old stamp goes first: it is of the file this replaces.)
    Remove-Item -LiteralPath $stamp -Force -ErrorAction SilentlyContinue
    & (Join-Path $Root 'dev\package.ps1')
    if (-not (Test-Path $setup)) { throw "no $setup" }
    # Still the commit it started from, with nothing changed meanwhile? (A file
    # saved, or a commit made, while it built and tested: the setup would not
    # be what the commit in its stamp makes.)
    $dirty = @(Get-SourceChanges $sourcePaths)
    $headNow = Get-Head
    if ($dirty.Count -or $headNow -ne $builtFrom) {
        throw "The source changed while this was built and tested (it started from commit $($builtFrom.Substring(0, 10)), now $($headNow.Substring(0, 10))): $setupName got no stamp and cannot be sent. Run this again.`n$(Show-Files $dirty)"
    }
}
# The checks, on the very file that is to go out, built now or before with
# -NoBuild: the names that must never be in it and Windows Defender (1.0.0 bug
# round, 2026-12-13: -NoBuild skipped them).
& (Join-Path $Root 'dev\package.ps1') -CheckOnly $setup
if (-not (Test-Path $setup)) { throw "no $setup" }

# Its size and fingerprint.
$sha = (Get-FileHash $setup -Algorithm SHA256).Hash.ToLower()
$size = (Get-Item $setup).Length
"$sha  $setupName" | Set-Content "$setup.sha256" -Encoding ascii
# Its stamp, when it was built here just now: what it was built from, and
# whether its tests passed (they ran, or the script would have stopped).
if (-not $NoBuild) {
    $ran = if ($SkipTests) { 'skipped' } else { 'passed' }
    @("setup=$setupName", "version=$Version", "sha256=$sha", "size=$size", "commit=$builtFrom",
      "built=$((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'))", "unit-tests=$ran", "suite=$ran") |
        Set-Content -LiteralPath $stamp -Encoding ascii
}
$line = "    { version: `"$Version`", url: `"$url`", sha256: `"$sha`", size: $size },"
$why = Test-Stamp $sha
$st = Read-Stamp
""
"setup:   $setup"
"size:    $size bytes"
"sha256:  $sha"
if ($why) { "stamp:   NOT good for sending: $why" }
else { "stamp:   built from commit $($st['commit']) at $($st['built']); unit tests $($st['unit-tests']), suite $($st['suite'])" }
"server:  $line"

if (-not ($Test -or $Publish)) {
    ""
    if ($why) {
        "Ready, but this setup cannot be sent with -Test or -Publish (see stamp above). Nothing was sent. $rebuild"
        return
    }
    "Ready. Nothing was sent. To try it on the test computers, or (only on the owner's word) to send it to every installed copy:"
    "  .\dev\release.ps1 -Version $Version -Test -NoBuild"
    "  .\dev\release.ps1 -Version $Version -Publish -NoBuild"
    return
}
# Sent only with a good stamp: this very file, built from a commit, its tests
# passed (checked before anything was touched too, for -NoBuild).
if ($why) { throw "$setupName is not sent: $why. $rebuild" }

$list = if ($Test) { 'TEST_DOWNLOADS' } else { 'DOWNLOADS' }
$vt = Join-Path $Server 'src\versions.ts'
$text = [IO.File]::ReadAllText($vt)
# Already in THIS list? (The same line in TEST_DOWNLOADS must not stop -Publish
# of the tested file: review 2026-12-12, it never published then.)
$listMatch = [regex]::Match($text, "export const $list[^=]*=\s*\{(?:\s*//[^\n]*)*\s*`"hovercraft-audio`": \[(?<inside>[^\]]*)\]")
if (-not $listMatch.Success) { throw "versions.ts has no `"hovercraft-audio`" list in $list." }
$listed = $listMatch.Groups['inside'].Value.Contains($line.Trim())
if (-not $listed -and -not $text.Contains($line.Trim()) -and $text -match "version: `"$([regex]::Escape($Version))`"") {
    throw "$Version is in the Update server's lists already, with another file: nothing was sent."
}
# -Publish sends only the very file that was tested on the test computers: its
# exact line (version, address, fingerprint, size) is in TEST_DOWNLOADS already
# (1.0.0 bug round, 2026-12-13).
$testMatch = [regex]::Match($text, "export const TEST_DOWNLOADS[^=]*=\s*\{(?:\s*//[^\n]*)*\s*`"hovercraft-audio`": \[(?<inside>[^\]]*)\]")
$tested = $testMatch.Success -and $testMatch.Groups['inside'].Value.Contains($line.Trim())
if ($Publish -and -not $tested) {
    throw "This setup is not the one tested: its line is not in TEST_DOWNLOADS (try it first with -Test, on the very same file). Nothing was sent."
}
# Whether the server serves this file now: it serves only files named in its
# lists (1.0.0 bug round, 2026-12-13), and a line already there is live.
$served = $text.Contains($line.Trim())

function Get-Public([string]$from) {
    $back = Join-Path ([IO.Path]::GetTempPath()) "HovercraftAudio-check-$Version.exe"
    try {
        Invoke-WebRequest -Uri $from -OutFile $back -UseBasicParsing -Headers @{ 'User-Agent' = 'HovercraftAudio-release' }
        return (Get-FileHash $back -Algorithm SHA256).Hash.ToLower()
    } catch {
        return ''
    } finally {
        Remove-Item $back -Force -ErrorAction SilentlyContinue
    }
}

# The public file, waited for: a file just stored (or just asked for while it
# was not there yet) can take a minute or more to reach every place
# (2026-12-11, 0.2.4: a "not there" asked first was remembered for a minute).
function Wait-Public([string]$want) {
    $got = ''
    for ($i = 0; $i -lt 30 -and $got -ne $want; $i++) {
        if ($i) { Start-Sleep -Seconds 5 }
        $got = Get-Public $url
    }
    return $got
}

# 4. Into the FILES store (kept when it is there already with this very file).
# Whether it is there is asked of the store's list, not of the address: a
# "not there" asked at the address would be remembered there for a minute.
Push-Location $Server
try { $keys = (& npx.cmd wrangler kv key list --binding FILES --remote --prefix $fileKey 2>$null) -join "`n" } finally { Pop-Location }
if ($LASTEXITCODE) { throw 'wrangler kv key list failed: nothing was sent.' }
if ($keys.Contains("`"$fileKey`"") -and $served) {
    $have = Wait-Public $sha
    if ($have -ne $sha) { throw "$url is in the store already with another file ('$have'): nothing more was sent. Use a new version." }
    "$setupName is in the store already with this file: kept"
} else {
    # (Stored before but in no list: never served to anyone, so it is put again
    # with this file; a run that broke off before its line leaves it so.)
    if (Invoke-Server @('kv', 'key', 'put', $fileKey, '--path', $setup, '--binding', 'FILES', '--remote')) {
        throw 'wrangler kv key put failed: nothing was sent to the Update server.'
    }
    "stored: $fileKey"
}

# 5. -Publish: the server as it is (it serves the tested file, listed in
# TEST_DOWNLOADS), then the file from its public address, as an installed copy
# gets it, before every copy is offered it.
if ($Publish) {
    if (Invoke-Server @('deploy')) { throw 'wrangler deploy failed: the list was NOT changed.' }
    $backSha = Wait-Public $sha
    if ($backSha -ne $sha) { throw "The file at $url is not the one built here ('$backSha'). The server list was NOT changed." }
    "public download checked: $url"
}

# 6. The Update server: the line, its tests, and publish.
$before = $text
function Publish-Server([string]$failed) {
    Push-Location $Server
    try {
        & npm.cmd test
        if ($LASTEXITCODE) { throw "the server tests failed: $failed Fix it, then in harmony-update-server: npm.cmd test, npx.cmd wrangler deploy (or run this again with -NoBuild)." }
    } finally { Pop-Location }
    if (Invoke-Server @('deploy')) { throw "wrangler deploy failed: $failed In harmony-update-server run npx.cmd wrangler deploy (or this again with -NoBuild)." }
}
if (-not $listed) {
    $m = [regex]::Match($text, "export const $list[^=]*=\s*\{(?:\s*//[^\n]*)*\s*`"hovercraft-audio`": \[(?<inside>[^\]]*)\]")
    if (-not $m.Success) { throw "versions.ts has no `"hovercraft-audio`" list in $list." }
    $inside = $m.Groups['inside'].Value.TrimEnd()
    $newInside = if ($inside.Trim()) { "$inside`n$line`n  " } else { "`n$line`n  " }
    $text = $text.Substring(0, $m.Groups['inside'].Index) + $newInside + $text.Substring($m.Groups['inside'].Index + $m.Groups['inside'].Length)
    [IO.File]::WriteAllText($vt, $text, (New-Object System.Text.UTF8Encoding $false))
}
Publish-Server 'NOT published.'
if ($Test) {
    # Served only now that it is listed: the file from its public address, as
    # the test computers get it. A wrong one takes the line out again.
    $backSha = Wait-Public $sha
    if ($backSha -ne $sha) {
        if (-not $listed) {
            [IO.File]::WriteAllText($vt, $before, (New-Object System.Text.UTF8Encoding $false))
            Publish-Server 'the line of a wrong file may still be live (the test computers would refuse that file).'
        }
        throw "The file at $url is not the one built here ('$backSha'). Its line was taken out again: nothing is offered."
    }
    "public download checked: $url"
}

# 7. The version and the list, committed: the live server must match main.
$what = if ($Test) { "test build: offered to the owner's test computers only" } else { 'released: offered by the Update server to every copy' }
# (git's warnings, such as about line endings, come on stderr; Windows PowerShell
# would stop on them here, after everything was sent: 2026-12-11, 0.2.3.)
$eap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try {
    & git -C $Root add -- $versionH $manifest $vt 2>&1 | Out-Null
    & git -C $Root commit -q -m "Hovercraft Audio $Version $what" -- $versionH $manifest $vt 2>&1 | Out-Host
    $committed = $LASTEXITCODE -eq 0
} finally { $ErrorActionPreference = $eap }
if (-not $committed) { throw "Sent, but the commit failed: commit res\version.h, res\setup.manifest and versions.ts yourself, then push." }
""
if ($Test) { "Sent to the test computers only: their Hovercraft Audio sees $Version at its next look (or at once: Update panel, Look now)." }
else { "Sent: Hovercraft Audio $Version is offered to every installed copy at its next look." }
if ($Publish) {
    # A running copy keeps the server's last answer: one that still names the
    # previous setup gets a 404 until its next weekly look if that file is gone
    # (audit of 1.2.0, UPD-2; the owner, 2026-12-23).
    "!! Keep the PREVIOUS setup in the FILES store until $((Get-Date).AddDays(8).ToString('yyyy-MM-dd')) (8 days); delete it only after that. Test builds may go at once."
}
"!! Push this commit now (git push origin HEAD:main): the live Update server lists $Version, main must too."
