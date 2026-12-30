<#
.SYNOPSIS
  Hovercraft Audio's automated tests. Starts its own router on the silent test
  clock (no sound, no registry, no admin), runs test hosts against the driver
  DLL, checks every sample, then stops everything it started.

  The driver and the routers here use the tests' own state folder (the driver
  through AUDIO_ROUTER_STATE, the routers through --state). Its device.txt
  names the silent test clock with loopback, so an app that plays straight to
  the device (no router running) plays on it too. VirtualDJ's real folder is
  never touched (test 11 uses a folder of its own).
#>
param([switch]$KeepLogs)
$ErrorActionPreference = 'Stop'
$Root  = Split-Path -Parent $PSScriptRoot
$Bin   = Join-Path $Root 'build\bin'
$Dll   = Join-Path $Bin 'hovercraft_audio_driver.dll'
$Host_ = Join-Path $Bin 'ar_test_host.exe'
$Ctl   = Join-Path $Bin 'hovercraft_audio_ctl.exe'
$RouterExe = Join-Path $Bin 'hovercraft_audio.exe'
$Work  = Join-Path $Root '.dev-state\tests'
$State = Join-Path $Work 'router'
if (Test-Path $Work) { Remove-Item $Work -Recurse -Force }
New-Item -ItemType Directory -Force $Work, $State | Out-Null

# The routers started here never ask any Update server unless a test names its
# own (on this computer); the caller's own setting comes back at the end.
$callerUpdateServer = $env:AR_UPDATE_SERVER
$env:AR_UPDATE_SERVER = 'off'
# The driver reads device.txt from the tests' state folder, never the PC's own
# (dev builds only take this). The caller's own setting comes back at the end.
$callerState = $env:AUDIO_ROUTER_STATE
$env:AUDIO_ROUTER_STATE = $State

# Straight to the device (no router running) means the silent test clock with
# loopback: what an app sends comes back to it one buffer later.
$DeviceDefault = "kind=null`nrate=48000`nframes=128`nloopback=1`n"
function Set-DeviceFile([string]$text = $DeviceDefault) {
    [IO.File]::WriteAllText((Join-Path $State 'device.txt'), $text)
}

$script:pass = 0; $script:fail = 0
function Check([string]$what, [bool]$ok, [string]$detail = '') {
    if ($ok) { $script:pass++; "  ok    $what" } else { $script:fail++; "  FAIL  $what  $detail" }
}

function Ctl([string]$req) { (& $Ctl $req.Split(' ')) -join "`n" }
function Set-Routes([string]$text) { $text | & $Ctl routes set | Out-Null }

# Only this build's programs: an installed Hovercraft Audio (other names) keeps running.
function Get-DevRouter { Get-Process -Name 'hovercraft_audio' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $RouterExe } }
function Stop-DevHosts { Get-Process -Name 'ar_test_host' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $Host_ } | Stop-Process -Force }

$script:n = 0
function Start-TestHost([string[]]$argList) {
    $script:n++
    $out = Join-Path $Work "host$($script:n).txt"
    $p = Start-Process -FilePath $Host_ -ArgumentList (@('--dll', "`"$Dll`"") + $argList) -PassThru `
        -NoNewWindow -RedirectStandardOutput $out
    [pscustomobject]@{ Process = $p; Out = $out }
}
function Result($h) {
    $h.Process.WaitForExit()
    $r = @{}
    Get-Content $h.Out | ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { $r[$matches[1]] = $matches[2] } }
    $r
}

# The router on the silent test clock as named here; with -FromFile on the
# device that device.txt names (as the window starts it). Waits until it streams.
function Start-Router([string[]]$extra = @(), [switch]$FromFile, [int]$WaitSeconds = 10) {
    Get-DevRouter | Stop-Process -Force
    Start-Sleep -Milliseconds 200
    $dev = @()
    if (-not $FromFile) { $dev = @('--device', 'null', '--rate', '48000', '--frames', '128') }
    $script:routerStartedAt = Get-Date
    $script:router = Start-Process -FilePath $RouterExe `
        -ArgumentList ($dev + @('--state', "`"$State`"") + $extra) `
        -PassThru -WindowStyle Hidden
    for ($i = 0; $i -lt $WaitSeconds * 10; $i++) {
        Start-Sleep -Milliseconds 100
        $s = try { & $Ctl status 2>$null } catch { '' }
        if ($s -match 'streaming=1') { return }
    }
    throw 'router did not start'
}

function Stop-Router {
    try { & $Ctl quit 2>$null | Out-Null } catch { }
    if ($script:router -and -not $script:router.WaitForExit(3000)) { $script:router | Stop-Process -Force }
    # Any other router of this build too: the tests after this need none running.
    Get-DevRouter | Stop-Process -Force
}

# A test host's main results on one line, for the failure details.
function Brief($r) {
    ('restarts', 'reset_asked', 'first_clock_source', 'clock_source', 'callbacks', 'expected_callbacks', 'max_gap_ms',
     'silent_at_end_ms', 'recv_locked', 'recv_errors', 'recv_bad', 'delay_min', 'delay_max', 'error', 'init_error' |
        Where-Object { $r.ContainsKey($_) } | ForEach-Object { "$_=$($r[$_])" }) -join ' '
}
# Ran about every cycle it should have (share: how far off it may be).
function Test-Near($r, [double]$share) {
    $e = [double]$r.expected_callbacks
    $e -gt 0 -and [math]::Abs([double]$r.callbacks - $e) -le $e * $share
}
# Played, and was never silent for more than 3 s (a restart included).
function Test-Gap($r) { $null -ne $r.max_gap_ms -and [double]$r.callbacks -gt 0 -and [double]$r.max_gap_ms -le 3000 }

# A busy machine is not a fault (2026-12-22, GitHub's shared runner, Build #7 on
# the v1.2.0 tag: one late wake made 'round trip sample-exact' fail with
# errors=129, while the same commit passed on main in the same minute). A try
# that is not sample-exact runs again, up to 3 tries, only when the machine fell
# behind during it: the router counted a late cycle (its glitches went up) or the
# app's callbacks stopped for more than 20 ms. Not exact with nothing late seen
# fails at once, and so does never exact in 3 tries: those are real faults.
# $run returns the receiving test host's result; $locked: the channels it must lock on.
function Get-Glitches { $s = Ctl 'status'; if ($s -match ' glitches=(\d+)') { [int64]$matches[1] } else { [int64]0 } }
function Test-Exact([scriptblock]$run, [string]$locked = '1', [scriptblock]$glitches = { Get-Glitches }) {
    $notes = @()
    for ($try = 1; $try -le 3; $try++) {
        $g0 = & $glitches
        $r = & $run
        $g1 = & $glitches
        if ($r.recv_errors -eq '0' -and $r.recv_locked -eq $locked) {
            if ($try -gt 1) { Write-Host "  note  exact on try $try ($($notes -join '; '))" }
            return [pscustomobject]@{ R = $r; Ok = $true; Tries = $try; Note = '' }
        }
        $gap = if ($r.max_gap_ms) { [double]$r.max_gap_ms } else { 0 }
        $behind = ($g1 - $g0) -gt 0 -or $gap -gt 20
        $notes += "try $($try): errors=$($r.recv_errors) locked=$($r.recv_locked) glitches+$($g1 - $g0) gap=$gap ms"
        if (-not $behind) { break }
    }
    [pscustomobject]@{ R = $r; Ok = $false; Tries = $try; Note = $notes -join '; ' }
}

# One part of a section: a failure inside it (say, a router that does not
# start) is counted and the next part still runs. Every part ends with no
# router, no test host, and device.txt back to the test clock.
function Step([string]$name, [scriptblock]$body) {
    try { & $body }
    catch { Check "$name stopped: $($_.Exception.Message)" $false }
    finally {
        Stop-DevHosts
        Stop-Router
        Set-DeviceFile
        Remove-Item -LiteralPath (Join-Path $State 'autostart.txt') -Force -ErrorAction SilentlyContinue
    }
}

# dev\switch.ps1 in a PowerShell of its own: what it printed and its exit code.
function Invoke-Switch([string]$what) {
    $o = powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Root 'dev\switch.ps1') $what | Out-String
    [pscustomobject]@{ Out = $o; Code = $LASTEXITCODE }
}

try {
    "Hovercraft Audio tests"
    if (([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        '  note: run as administrator. Part 12 (Update) needs an ordinary user: an elevated router refuses to update from this folder.'
    }
    "0. A busy machine is not a fault, a real one is (Test-Exact)"
    $script:k = 0
    $plan = @(@{ recv_errors = '129'; recv_locked = '1'; max_gap_ms = '35' }, @{ recv_errors = '0'; recv_locked = '1'; max_gap_ms = '3' })
    $x = Test-Exact { $script:k++; $plan[$script:k - 1] } '1' { 0 }
    Check '0) wrong while the app was held up, then exact: passes on try 2' ($x.Ok -and $script:k -eq 2) "tries=$($script:k) $($x.Note)"
    $script:k = 0
    $x = Test-Exact { $script:k++; @{ recv_errors = '5'; recv_locked = '1'; max_gap_ms = '3' } } '1' { 0 }
    Check '0) wrong with nothing late: fails at once, one try' (-not $x.Ok -and $script:k -eq 1) "tries=$($script:k)"
    $script:k = 0; $script:g = 0
    $x = Test-Exact { $script:k++; $script:g++; @{ recv_errors = '7'; recv_locked = '1'; max_gap_ms = '3' } } '1' { $script:g }
    Check '0) wrong every time, the router late every time: fails after 3 tries' (-not $x.Ok -and $script:k -eq 3) "tries=$($script:k)"
    $script:k = 0
    $x = Test-Exact { $script:k++; @{ recv_errors = '0'; recv_locked = '31'; max_gap_ms = '3' } } '32' { 0 }
    Check '0) a channel not locked counts as not exact' (-not $x.Ok -and $script:k -eq 1) "tries=$($script:k)"

    Set-DeviceFile
    Start-Router @()

    "1. The driver as an app sees it"
    $r = Result (Start-TestHost @('--name', 'TestInfo', '--info', '--seconds', '0'))
    $old = @(& (Join-Path $Root 'dev\check-icon.ps1') -Programs $RouterExe, (Join-Path $Bin 'hovercraft_audio_gui.exe'))
    Check 'the programs carry the icon as it is now' ($old.Count -eq 0) ($old -join ', ')
    # (2026-12-29: the 1.2.2 test build could be downloaded by guessing its name.)
    $bad = @(& (Join-Path $Root 'dev\check-release-lists.ps1'))
    Check 'a test setup gets a name nobody can guess, and only the tested file is published' ($bad.Count -eq 0) ($bad -join '; ')
    Check 'driver name' ($r.driver_name -eq 'Hovercraft (dev)') $r.driver_name
    Check '32 inputs and 32 outputs' ($r.inputs -eq '32' -and $r.outputs -eq '32') "$($r.inputs)/$($r.outputs)"
    Check 'buffer is the router''s 128' ($r.buffer_pref -eq '128' -and $r.buffer_min -eq '128' -and $r.buffer_max -eq '128')
    Check 'rate 48000' ($r.rate -eq '48000')
    Check 'float32 samples' ($r.sample_type -eq '19')
    Check 'channel names' ($r.in1_name -eq 'In 1' -and $r.out_last_name -eq 'Out 32') "$($r.in1_name) / $($r.out_last_name)"
    # The version (owner, 2026-12-12): the driver and the command line had none in
    # their Properties up to 0.3.7, and the driver told apps "2".
    $want = (Select-String -Path (Join-Path $Root 'res\version.h') -Pattern 'AR_VERSION_TEXT "([^"]+)"').Matches[0].Groups[1].Value
    $wp = $want.Split('.') | ForEach-Object { [int]$_ }
    Check "the driver gives apps its version as a number ($want -> $($wp[0] * 10000 + $wp[1] * 100 + $wp[2]))" ($r.driver_version -eq "$($wp[0] * 10000 + $wp[1] * 100 + $wp[2])") $r.driver_version
    $stamps = foreach ($f in 'hovercraft_audio.exe', 'hovercraft_audio_driver.dll', 'hovercraft_audio_gui.exe', 'hovercraft_audio_ctl.exe') {
        $v = (Get-Item (Join-Path $Bin $f)).VersionInfo
        [pscustomobject]@{ f = $f; ok = ($v.ProductVersion -eq $want -and $v.FileVersion -eq $want -and $v.ProductName -eq 'Hovercraft Audio' -and $v.FileDescription); text = "$f=$($v.ProductVersion)" }
    }
    Check "every program carries the version $want in its Properties" (-not ($stamps | Where-Object { -not $_.ok })) (($stamps | ForEach-Object text) -join ', ')

    "2. One channel from app A to app B, sample-exact"
    Set-Routes 'TestA/out/1 -> TestB/in/1'
    $x = Test-Exact {
        $a = Start-TestHost @('--name', 'TestA', '--send', '1', '--seconds', '6')
        Start-Sleep -Milliseconds 700
        $b = Start-TestHost @('--name', 'TestB', '--recv', '1', '--seconds', '4')
        $rb = Result $b; $script:ra = Result $a
        $rb
    }
    $rb = $x.R; $ra = $script:ra
    Check 'B locked on A''s signal' ($rb.recv_locked -eq '1')
    Check 'no sample lost or changed' $x.Ok "errors=$($rb.recv_errors) $($x.Note)"
    Check 'delay is exactly one buffer (128)' ($rb.delay_min -eq '128' -and $rb.delay_max -eq '128') "$($rb.delay_min)-$($rb.delay_max)"
    $exp = [double]$rb.expected_callbacks
    Check 'B ran every cycle' ([math]::Abs([double]$rb.callbacks - $exp) -le $exp * 0.02) "$($rb.callbacks) of $exp"
    Check 'A ran every cycle' ([math]::Abs([double]$ra.callbacks - [double]$ra.expected_callbacks) -le [double]$ra.expected_callbacks * 0.02)

    "3. All 32 channels"
    Set-Routes 'TestA/out/1-32 -> TestB/in/1-32'
    $x = Test-Exact {
        $a = Start-TestHost @('--name', 'TestA', '--send', '1-32', '--seconds', '6')
        Start-Sleep -Milliseconds 700
        $b = Start-TestHost @('--name', 'TestB', '--recv', '1-32', '--seconds', '4')
        $r = Result $b; $null = Result $a
        $r
    } '32'
    $rb = $x.R
    Check '32 of 32 channels arrive' ($rb.recv_locked -eq '32') "locked=$($rb.recv_locked)"
    Check 'no sample lost on any channel' $x.Ok "errors=$($rb.recv_errors) $($x.Note)"

    "4. A slow app does not hurt the others"
    Set-Routes 'TestA/out/1-2 -> TestB/in/1-2'
    $a = Start-TestHost @('--name', 'TestA', '--send', '1-2', '--seconds', '7')
    $c = Start-TestHost @('--name', 'TestSlow', '--send', '1-2', '--slow-ms', '8', '--seconds', '6')
    Start-Sleep -Milliseconds 700
    $b = Start-TestHost @('--name', 'TestB', '--recv', '1-2', '--seconds', '4')
    Start-Sleep -Milliseconds 1500
    $st = Ctl 'status'
    $rb = Result $b; $null = Result $c; $null = Result $a
    Check 'B still sample-exact' ($rb.recv_errors -eq '0' -and $rb.recv_locked -eq '2') "errors=$($rb.recv_errors) locked=$($rb.recv_locked)"
    $slowLate = if ($st -match 'name="TestSlow"[^\n]*late=(\d+)') { [int]$matches[1] } else { 0 }
    Check 'the slow app is counted late' ($slowLate -gt 0) "late=$slowLate"

    "5. An app that crashes is cleaned up, the others play on"
    Set-Routes 'TestA/out/1 -> TestB/in/1'
    $a = Start-TestHost @('--name', 'TestA', '--send', '1', '--seconds', '7')
    $x = Start-TestHost @('--name', 'TestCrash', '--send', '1', '--crash-after', '1.5', '--seconds', '6')
    Start-Sleep -Milliseconds 700
    $b = Start-TestHost @('--name', 'TestB', '--recv', '1', '--seconds', '4')
    $rx = Result $x
    Start-Sleep -Milliseconds 400
    $st = Ctl 'status'
    $rb = Result $b; $null = Result $a
    Check 'the crash happened' ($rx.crashing_now -eq '1')
    Check 'its slot was freed' (-not ($st -match 'TestCrash'))
    Check 'B unharmed' ($rb.recv_errors -eq '0' -and $rb.recv_locked -eq '1') "errors=$($rb.recv_errors)"

    "6. Open and close 40 times"
    $r = Result (Start-TestHost @('--name', 'TestOC', '--open-close', '40'))
    Check '40 of 40' ($r.open_close_ok -eq '40') "$($r.open_close_ok)"
    Start-Sleep -Milliseconds 300
    $st = Ctl 'status'
    Check 'no slot left behind' (-not ($st -match 'app slot='))

    "7. A host without time info (uses getSamplePosition)"
    Set-Routes 'TestA/out/1 -> TestB/in/1'
    $x = Test-Exact {
        $a = Start-TestHost @('--name', 'TestA', '--send', '1', '--no-timeinfo', '--seconds', '6')
        Start-Sleep -Milliseconds 700
        $b = Start-TestHost @('--name', 'TestB', '--recv', '1', '--seconds', '4')
        $r = Result $b; $null = Result $a
        $r
    }
    $rb = $x.R
    Check 'sample-exact' $x.Ok "errors=$($rb.recv_errors) $($x.Note)"
    Check 'delay one buffer' ($rb.delay_min -eq '128')  "$($rb.delay_min)"

    "8. Through the device and back (loopback test clock)"
    Stop-Router
    Start-Router @('--loopback')
    Set-Routes "TestA/out/1 -> dev/out/1`ndev/in/1 -> TestA/in/1"
    $x = Test-Exact { Result (Start-TestHost @('--name', 'TestA', '--send', '1', '--recv', '1', '--seconds', '3')) }
    $r = $x.R
    Check 'round trip sample-exact' $x.Ok "errors=$($r.recv_errors) $($x.Note)"
    Check 'round trip one buffer' ($r.delay_min -eq '128') "$($r.delay_min)"

    "9. Buffer size change asks the app to restart"
    $b = Start-TestHost @('--name', 'TestB', '--seconds', '3')
    Start-Sleep -Milliseconds 800
    Ctl 'config frames=256' | Out-Null
    Start-Sleep -Milliseconds 1200
    $st = Ctl 'status'
    $rb = Result $b
    Check 'reset request sent' ($rb.reset_asked -eq '1')
    $waitLate = if ($st -match 'name="TestB"[^\n]*late=(\d+)') { [int]$matches[1] } else { -1 }
    Check 'an app waiting to restart is not counted late' ($waitLate -ge 0 -and $waitLate -le 2) "late=$waitLate"
    Start-Sleep -Milliseconds 500
    $r = Result (Start-TestHost @('--name', 'TestInfo', '--info', '--seconds', '0'))
    Check 'new buffer size seen' ($r.buffer_pref -eq '256') "$($r.buffer_pref)"
    # What was chosen leaves a line in the Log, and so does an app that leaves (audit
    # of 1.2.0, DOC-4 / DOC-5: a new buffer restarted every app and nothing said who
    # had asked for it; an app's arrival was told, its leaving never).
    $lg = Ctl 'log 0'
    $said = (@($lg -split "`n" | Where-Object { $_ -match 'settings chosen|the driver' }) -join ' | ')
    Check 'the Log says the buffer was chosen ("settings chosen in the window or by a command")' ($lg -match 'settings chosen in the window or by a command: [^\r\n]*buffer 256 frames') $said
    Check 'the Log says the app that ended closed the driver' ($lg -match 'slot \d+: TestB \(pid \d+\) closed the driver') $said

    # The Settings tab (owner, 2026-12-13): the router says what is chosen, and
    # refuses a rate or buffer that cannot be, changing nothing then.
    $st = Ctl 'status'
    Check '9 b) the status has a settings line for the Settings tab' ($st -match '(?m)^settings rate=\d+ frames=\d+ capture=[01] rates="[^"]*" note="') $st
    $bad = try { Ctl 'config rate=7' } catch { "$_" }
    Check '9 b) ...a rate that cannot be is refused' ($bad -match '^error no such rate') $bad
    $bad = try { Ctl 'config frames=128 frames=8' } catch { "$_" }
    $st2 = Ctl 'status'
    Check '9 b) ...a buffer that cannot be is refused, and nothing of that request is changed' ($bad -match '^error a buffer is 16 to' -and $st2 -match ' frames=256 ') "$bad | $st2"
    # 1.2.2 (owner, 2026-12-28): Windows sound for Hovercraft Audio alone. The
    # status says it for the window (here, on the test clock: never alone), and
    # "config mode=" takes its three ways only, changing nothing otherwise.
    Check '9 c) the status says whether the device is for Hovercraft Audio alone (alone, smin, smax, alonenow, alonenote)' ($st2 -match '(?m)^settings [^\r\n]* note="[^"]*" alone=0 smin=\d+ smax=\d+ amin=\d+ alonenow=0 alonenote="" alonelost=0\r?$') $st2
    $bad = try { Ctl 'config frames=128 mode=sideways' } catch { "$_" }
    $st3 = Ctl 'status'
    Check '9 c) ...a way that does not exist is refused, and nothing of that request is changed' ($bad -match '^error mode is shared, auto or exclusive' -and $st3 -match ' frames=256 ') "$bad | $st3"
    $ok = Ctl 'config mode=auto'
    Start-Sleep -Milliseconds 500
    $st3 = Ctl 'status'
    Check '9 c) ...and "alone" is Windows sound''s only: the test clock stays as it is' ($ok -match '^ok' -and $st3 -match ' alone=0 ' -and $st3 -match 'streaming=1') "$ok | $st3"
    Ctl 'config mode=shared' | Out-Null
    Start-Sleep -Milliseconds 500

    "10. Two apps sending to the same input are summed, levels apply"
    Ctl 'config frames=128' | Out-Null
    Start-Sleep -Milliseconds 500
    Set-Routes "TestA/out/1 -> TestB/in/1  -6"
    $rt = Ctl 'routes'
    Check 'level kept in the route' ($rt -match '-> TestB/in/1  -6')
    $dup = try { Ctl 'add TestA/out/1 -> TestB/in/1' } catch { "$_" }
    Check 'the same route twice is refused (it would play twice as loud)' ($dup -match 'already') "$dup"

    "11b. Many callers at once all get an answer (the window polls while you type)"
    $jobs = 1..5 | ForEach-Object {
        $o = Join-Path $Work "hammer$_.txt"
        $p = Start-Process -FilePath $Ctl -ArgumentList '--repeat', '150', 'status' -PassThru -NoNewWindow -RedirectStandardOutput $o
        [pscustomobject]@{ P = $p; Out = $o }
    }
    $failed = 0
    foreach ($j in $jobs) { $j.P.WaitForExit(); if ((Get-Content $j.Out) -match 'failed=(\d+)') { $failed += [int]$matches[1] } else { $failed += 150 } }
    Check '750 of 750 requests answered' ($failed -eq 0) "failed=$failed"

    "12. The Update button: a look, a download, its fingerprint, the setup started"
    $upd = Ctl 'update'
    Check 'a dev build has no Update server unless one is named (tests never reach the real one)' ($upd -match 'available=0') $upd
    $node = Get-Command node -ErrorAction SilentlyContinue
    if (-not $node) {
        Check 'skipped: the Update test needs Node.js' $true
    } else {
        $fake = Join-Path $Work 'update-server'
        New-Item -ItemType Directory -Force $fake | Out-Null
        Copy-Item (Join-Path $Bin 'ar_fake_setup.exe') (Join-Path $fake 'setup.exe')
        $sha = (Get-FileHash (Join-Path $fake 'setup.exe') -Algorithm SHA256).Hash.ToLower()
        $size = (Get-Item (Join-Path $fake 'setup.exe')).Length
        '{"versions":[]}' | Set-Content (Join-Path $fake 'answer.json') -Encoding ascii
        $srv = Start-Process -FilePath $node.Source -ArgumentList "`"$(Join-Path $Root 'tests\fake-update-server.mjs')`"", "`"$fake`"" -PassThru -WindowStyle Hidden
        try {
            # (Up to 30 s: on a busy machine Node took longer than the 5 s waited
            # before, port.txt was not there yet and the whole run stopped on a
            # "cannot find path": GitHub's build of v1.2.1, 2026-12-24.)
            for ($i = 0; $i -lt 300 -and -not (Test-Path (Join-Path $fake 'port.txt')); $i++) { Start-Sleep -Milliseconds 100 }
            if (-not (Test-Path (Join-Path $fake 'port.txt'))) {
                throw "the tests' own stand-in for the Update server (Node, tests\fake-update-server.mjs) did not start within 30 s: " +
                      $(if ($srv.HasExited) { "it ended with code $($srv.ExitCode)" } else { 'it is still starting' })
            }
            $port = (Get-Content (Join-Path $fake 'port.txt') -Raw).Trim()
            $base = "http://127.0.0.1:$port"
            function Set-Answer([string]$url, [string]$hash = $sha) {
                "{`"versions`":[`"0.1.0`",`"9.0.0`"],`"download`":{`"version`":`"9.0.0`",`"url`":`"$url`",`"sha256`":`"$hash`",`"size`":$size}}" |
                    Set-Content (Join-Path $fake 'answer.json') -Encoding ascii
            }
            function Wait-Update([scriptblock]$until) {
                for ($i = 0; $i -lt 100; $i++) { $u = Ctl 'update'; if (& $until $u) { return $u }; Start-Sleep -Milliseconds 100 }
                return $u
            }
            Set-Answer "$base/redirect/setup.exe"
            Stop-Router
            $env:AR_UPDATE_SERVER = $base
            Start-Router @()
            $env:AR_UPDATE_SERVER = 'off'
            Ctl 'update check' | Out-Null
            $u = Wait-Update { param($x) $x -match 'last=[1-9]' }
            Check 'the look got its answer: 9.0.0 is out and can be installed' ($u -match 'latest=9\.0\.0' -and $u -match 'behind=1' -and $u -match 'install=1') $u
            $sent = @(Get-Content (Join-Path $fake 'checks.txt'))
            $body = $sent[-1] | ConvertFrom-Json
            $keys = ($body.PSObject.Properties.Name | Sort-Object) -join ','
            Check 'a look sends the five things and nothing else' ($keys -eq 'app,id,os,product,version' -and $body.app -eq 'hovercraft-audio' -and $body.product -eq 'program' -and $body.os -eq 'windows') $sent[-1]
            Check 'the install number is a random UUID' ($body.id -match '^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$') $body.id

            # A file whose fingerprint does not match is never started.
            Set-Answer "$base/files/setup.exe" ('0' * 64)
            Ctl 'update check' | Out-Null
            $null = Wait-Update { param($x) $x -match 'checking=0' }
            Start-Sleep -Milliseconds 300
            Ctl 'update install' | Out-Null
            $u = Wait-Update { param($x) $x -match 'job=(error|none)' }
            $ran = Join-Path $State 'updates\HovercraftAudio-Setup-9.0.0.exe.ran.txt'
            Check 'a file with the wrong fingerprint is refused and not started' ($u -match 'job=error' -and $u -match 'not the right one' -and -not (Test-Path $ran)) $u
            Check '...and it is not kept' (-not (Test-Path (Join-Path $State 'updates\HovercraftAudio-Setup-9.0.0.exe')))

            # A redirect to a host not trusted is not followed.
            Set-Answer "$base/away/setup.exe"
            Ctl 'update check' | Out-Null
            Start-Sleep -Milliseconds 800
            Ctl 'update install' | Out-Null
            $u = Wait-Update { param($x) $x -match 'job=(error|none)' }
            Check 'a redirect to a host not trusted is refused' ($u -match 'job=error' -and $u -match 'not trusted' -and -not (Test-Path $ran)) $u
            Check 'each failure is counted (the tray tells of every one)' ($u -match 'fails=2') $u

            # A newer version than the one that failed: the old failure is no longer shown (review, 2026-12-10).
            "{`"versions`":[`"0.1.0`",`"9.1.0`"]}" | Set-Content (Join-Path $fake 'answer.json') -Encoding ascii
            Ctl 'update check' | Out-Null
            $u = Wait-Update { param($x) $x -match 'latest=9\.1\.0' }
            Check 'a newer version found clears the old failure' ($u -match 'latest=9\.1\.0' -and $u -match 'job=none') $u

            # The right file, by way of a redirect: downloaded, checked, started with /update.
            Set-Answer "$base/redirect/setup.exe"
            Ctl 'update check' | Out-Null
            Start-Sleep -Milliseconds 800
            $reply = Ctl 'update install'
            $u = Wait-Update { param($x) $x -match 'job=(error|none)' }
            Check 'Update downloads the setup, checks it and starts it with /update' ((Test-Path $ran) -and ((Get-Content $ran) -contains '/update')) "$reply / $u"
            Check 'a setup that ends without installing is told as not finished' ($u -match 'job=error' -and $u -match 'did not finish') $u
            Check 'pressing Update counts as seen (the button stops blinking)' ($u -match 'seen=1') $u

            # A download cut off is tried ONCE more by itself (2026-12-11, the studio PC:
            # the first try stalled, the next took 1.6 s); then it stops (the owner: once only).
            $dlLog = Join-Path $fake 'downloads.txt'
            foreach ($kind in 'flaky', 'broken') {
                Remove-Item (Join-Path $State 'updates\HovercraftAudio-Setup-9.0.0.exe'), $ran, $dlLog -Force -ErrorAction SilentlyContinue
                Set-Answer "$base/$kind/setup.exe"
                Ctl 'update check' | Out-Null
                $null = Wait-Update { param($x) $x -match 'latest=9\.0\.0' -and $x -match 'install=1' -and $x -match 'checking=0' }
                Ctl 'update install' | Out-Null
                $u = Wait-Update { param($x) $x -match 'job=(error|none)' }
                $tries = @(Get-Content $dlLog -ErrorAction SilentlyContinue).Count
                if ($kind -eq 'flaky') {
                    Check 'a download cut off once is tried again by itself, and then the setup starts' ((Test-Path $ran) -and $tries -eq 2) "tries=$tries / $u"
                } else {
                    Check '...but only once: cut off again, it stops and says to press Update' (-not (Test-Path $ran) -and $tries -eq 2 -and $u -match 'job=error' -and $u -match 'press Update to try again') "tries=$tries / $u"
                }
            }

            # The setup an earlier look named is gone from the server by the time Update is
            # pressed (a newer version came out since; the server answers 404). Every press
            # used that same answer again, "press Update to try again", until the next
            # weekly look (audit of 1.2.0, UPD-2). Now the server is asked once more and
            # what it names now is downloaded and started. Once only: gone again, it stops.
            function Wait-Look {  # a look, and its answer taken in (its time, "last=", is a new one)
                $was = if ((Ctl 'update') -match ' last=(\d+)') { $matches[1] } else { '' }
                Ctl 'update check' | Out-Null
                Wait-Update { param($x) $x -match ' last=(\d+)' -and $matches[1] -ne $was -and $x -match 'checking=0' }
            }
            Remove-Item (Join-Path $State 'updates\HovercraftAudio-Setup-9.0.0.exe'), $ran -Force -ErrorAction SilentlyContinue
            Set-Answer "$base/gone/setup.exe"
            $u0 = Wait-Look
            Set-Answer "$base/redirect/setup.exe"  # (the server's answer now; the router has not looked again)
            Ctl 'update install' | Out-Null
            $u = Wait-Update { param($x) $x -match 'job=(error|none)' }
            $asked = @((Ctl 'log 0') -split "`n" | Where-Object { $_ -match 'could not be had \(the download server answered 404\): asking the server again' }).Count
            Check 'a setup the server no longer has (404): the server is asked again, and the setup it names now is started' ($u0 -match 'install=1' -and (Test-Path $ran) -and ((Get-Content $ran) -contains '/update') -and $asked -eq 1) "asked again: $asked / $u"
            Remove-Item (Join-Path $State 'updates\HovercraftAudio-Setup-9.0.0.exe'), $ran -Force -ErrorAction SilentlyContinue
            Set-Answer "$base/gone/setup.exe"
            $null = Wait-Look
            Ctl 'update install' | Out-Null
            $u = Wait-Update { param($x) $x -match 'job=(error|none)' }
            $asked = @((Ctl 'log 0') -split "`n" | Where-Object { $_ -match 'could not be had \(the download server answered 404\): asking the server again' }).Count - $asked
            Check '...asked once only: gone again, it stops and says the server does not have it' ($asked -eq 1 -and -not (Test-Path $ran) -and $u -match 'job=error' -and $u -match 'does not have the setup it names \(the download server answered 404\)') "asked again: $asked / $u"

            # A download that hangs: Off is refused while it runs, and quitting ends it at once
            # (review, 2026-12-10: Off hid it while it went on; quitting waited up to 30 s).
            Set-Answer "$base/stall/setup.exe"
            # (The setup downloaded above would be used again: it goes, so there is a download to stop.)
            Remove-Item (Join-Path $State 'updates\HovercraftAudio-Setup-9.0.0.exe') -Force -ErrorAction SilentlyContinue
            Ctl 'update check' | Out-Null
            $null = Wait-Update { param($x) $x -match 'latest=9\.0\.0' -and $x -match 'install=1' }
            Ctl 'update install' | Out-Null
            $null = Wait-Update { param($x) $x -match 'job=downloading' }
            Start-Sleep -Milliseconds 500
            $during = Ctl 'update'
            $offReply = Ctl 'update off'
            Check 'Off is refused while an update is under way' ($during -match 'job=downloading' -and $offReply -match '^error' -and (Ctl 'update') -match 'on=1') "$offReply / $during"
            $sw = [Diagnostics.Stopwatch]::StartNew()
            try { & $Ctl quit 2>$null | Out-Null } catch { }
            $quick = $script:router.WaitForExit(5000)
            Check 'quitting during a download that hangs takes under 5 s' $quick "$([int]$sw.Elapsed.TotalSeconds) s"
            if (-not $quick) { $script:router | Stop-Process -Force }
            $env:AR_UPDATE_SERVER = $base
            Start-Router @()
            $env:AR_UPDATE_SERVER = 'off'

            # A choice that cannot be saved is not answered "ok" (review, 2026-12-10).
            $blocker = Join-Path $State 'update.txt.new'
            New-Item -ItemType Directory -Force $blocker | Out-Null
            $r = Ctl 'update off'
            Remove-Item $blocker -Recurse -Force
            Check 'Off that cannot be saved says so, and stays on' ($r -match '^error' -and (Ctl 'update') -match 'on=1') $r

            # Off: nothing kept, nothing sent.
            $before = @(Get-Content (Join-Path $fake 'checks.txt')).Count
            Ctl 'update off' | Out-Null
            $file = Get-Content (Join-Path $State 'update.txt') -Raw
            Check 'off forgets the install number and every answer' ($file.Trim() -eq 'on=0') $file
            $r = Ctl 'update check'
            Start-Sleep -Milliseconds 500
            Check 'off sends nothing' ($r -match '^error' -and @(Get-Content (Join-Path $fake 'checks.txt')).Count -eq $before) $r
        } finally {
            if ($srv -and -not $srv.HasExited) { $srv | Stop-Process -Force }
            $env:AR_UPDATE_SERVER = 'off'
            Stop-Router
            Start-Router @()
        }
    }
    "11. The dev switch: off clears a half-on state and says so; VirtualDJ's plugins are never touched"
    # Only the switch's own old sign-in entry (HKCU, no admin) is set here.
    $runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
    $listed = (Test-Path -LiteralPath 'HKLM:\SOFTWARE\ASIO\Hovercraft (dev)') -or
              (Test-Path -LiteralPath 'HKLM:\SOFTWARE\Classes\CLSID\{5B3855B1-DA6A-417C-8579-7B3EAFA9A15E}')
    if ($listed) {
        Check 'skipped: the driver is switched on (needs admin to test)' $true
    } else {
        Stop-Router
        # A freshly made Windows (or a new user) has no Run key yet (GitHub's computers, 2026-12-19).
        if (-not (Test-Path -LiteralPath $runKey)) { New-Item -Path $runKey -Force | Out-Null }
        Set-ItemProperty -LiteralPath $runKey -Name 'AudioRouterDev' -Value 'test'
        $sw = Invoke-Switch 'off'
        Check 'off reports OFF' ($sw.Out -match 'OFF \(normal sound\)') $sw.Out
        Check 'off exits 0 when all is off' ($sw.Code -eq 0) "exit=$($sw.Code)"
        Check 'the old sign-in entry is gone' (-not (Get-ItemProperty -LiteralPath $runKey -Name 'AudioRouterDev' -ErrorAction SilentlyContinue))
        $s = Invoke-Switch 'status'
        # (Names of other programs that never belong to Hovercraft Audio: .dev-state\never-in-setup.txt, not in git.)
        $neverFile = Join-Path $Root '.dev-state\never-in-setup.txt'
        $named = @(if (Test-Path $neverFile) { Get-Content $neverFile | Where-Object { $_.Trim() -and $s.Out.IndexOf($_.Trim(), [StringComparison]::OrdinalIgnoreCase) -ge 0 } })
        Check 'status says nothing of VirtualDJ plugins (owner, 2026-12-12)' ($s.Code -eq 0 -and $named.Count -eq 0) $s.Out
    }

    "13. Straight to the device while no router runs"
    # While no router runs, an app on Hovercraft Audio plays straight to the device in
    # device.txt (here the test clock, with loopback). A router that starts takes
    # the apps over; one that quits or crashes gives them back (owner, 2026-12-10).
    Stop-Router
    Set-DeviceFile

    Step 'a)' {
        $h = Start-TestHost @('--name', 'TestDirect', '--send', '1', '--recv', '1', '--seconds', '3')
        Start-Sleep -Milliseconds 1500
        $during = @(Get-DevRouter).Count
        $r = Result $h
        Start-Sleep -Milliseconds 500
        $after = @(Get-DevRouter).Count
        Check 'a) with no router, an app plays straight to the device ("Direct: ...")' ($r.first_clock_source -like 'Direct:*') (Brief $r)
        Check 'a) ...every cycle' (Test-Near $r 0.03) (Brief $r)
        Check 'a) ...sample-exact through the device and back' ($r.recv_locked -eq '1' -and $r.recv_errors -eq '0') (Brief $r)
        Check 'a) ...delay one buffer (128)' ($r.delay_min -eq '128' -and $r.delay_max -eq '128') (Brief $r)
        Check 'a) the driver did not start a router' ($during -eq 0 -and $after -eq 0) "routers running: during=$during after=$after"
    }

    Step 'a2)' {
        # SynthMaster (GitHub issue #1, 2026-12-22): "Unsupported ASIO channel type!"
        # with 32-bit float. An app that takes whole numbers only gets them (ASIO
        # type 18, Int32LSB); any other app floats as before (19, Float32LSB).
        $i = Result (Start-TestHost @('--name', 'SynthMaster3', '--info'))
        $j = Result (Start-TestHost @('--name', 'TestFloat', '--info'))
        Check 'a2) ...16 channels a side named to sort in order (In 01 ... Out 16); others 32 (Out 32)' ($i.in1_name -eq 'In 01' -and $i.out_last_name -eq 'Out 16' -and $j.in1_name -eq 'In 1' -and $j.out_last_name -eq 'Out 32') "SynthMaster3: $($i.in1_name) .. $($i.out_last_name); TestFloat: $($j.in1_name) .. $($j.out_last_name)"
        $w = Result (Start-TestHost @('--name', 'SynthMaster3', '--send', '1', '--recv', '1', '--seconds', '3'))
        $f = Result (Start-TestHost @('--name', 'TestFloat', '--seconds', '1'))
        Check 'a2) SynthMaster gets whole-number samples (ASIO type 18), another app floats (19)' ($w.sample_type -eq '18' -and $f.sample_type -eq '19') "SynthMaster3: $($w.sample_type), TestFloat: $($f.sample_type)"
        Check 'a2) ...straight to the device and back: sample-exact, one buffer' ($w.recv_locked -eq '1' -and $w.recv_errors -eq '0' -and $w.recv_bad -eq '0' -and $w.delay_min -eq '128') (Brief $w)
        Start-Router @('--loopback')
        Set-Routes "SynthMaster3/out/1 -> dev/out/1`ndev/in/1 -> SynthMaster3/in/1"
        $r = Result (Start-TestHost @('--name', 'SynthMaster3', '--send', '1', '--recv', '1', '--seconds', '3'))
        Check 'a2) ...through the router to the device and back: sample-exact, one buffer' ($r.clock_source -eq 'Hovercraft Audio cables' -and $r.recv_locked -eq '1' -and $r.recv_errors -eq '0' -and $r.recv_bad -eq '0' -and $r.delay_min -eq '128') (Brief $r)
        Check 'a2) ...every cycle' (Test-Near $r 0.03) (Brief $r)
        # Between it and an app that floats, both ways (the one sending plays the
        # longer: the one listening hears it from its first sample to its last).
        Set-Routes "SynthMaster3/out/1 -> TestFloat/in/1"
        $a = Start-TestHost @('--name', 'SynthMaster3', '--send', '1', '--seconds', '5')
        Start-Sleep -Milliseconds 700
        $rb = Result (Start-TestHost @('--name', 'TestFloat', '--recv', '1', '--seconds', '3')); $null = Result $a
        Check 'a2) ...into an app that floats: sample-exact, one buffer' ($rb.recv_locked -eq '1' -and $rb.recv_errors -eq '0' -and $rb.recv_bad -eq '0' -and $rb.delay_min -eq '128') (Brief $rb)
        Set-Routes "TestFloat/out/2 -> SynthMaster3/in/2"
        $b = Start-TestHost @('--name', 'TestFloat', '--send', '2', '--seconds', '5')
        Start-Sleep -Milliseconds 700
        $ra = Result (Start-TestHost @('--name', 'SynthMaster3', '--recv', '2', '--seconds', '3')); $null = Result $b
        Check 'a2) ...and from it: sample-exact, one buffer' ($ra.recv_locked -eq '1' -and $ra.recv_errors -eq '0' -and $ra.recv_bad -eq '0' -and $ra.delay_min -eq '128') (Brief $ra)
    }

    Step 'b)' {
        $h = Start-TestHost @('--name', 'TestMove', '--restart-on-reset', 'full', '--seconds', '8')
        Start-Sleep -Milliseconds 2000
        Start-Router @()
        Start-Sleep -Milliseconds 1500
        $st = Ctl 'status'
        $r = Result $h
        Check 'b) a router that starts takes over an app that plays straight: it restarted' ($r.first_clock_source -like 'Direct:*' -and [int]$r.restarts -ge 1) (Brief $r)
        Check 'b) ...and plays through the router ("Hovercraft Audio cables")' ($r.clock_source -eq 'Hovercraft Audio cables') (Brief $r)
        Check 'b) ...silent for 3 s at most' (Test-Gap $r) (Brief $r)
        Check 'b) ...the router lists it' ($st -match 'name="TestMove"') $st
    }

    Step 'c)' {
        Start-Router @()
        $h = Start-TestHost @('--name', 'TestQuit', '--restart-on-reset', 'full', '--seconds', '6')
        Start-Sleep -Milliseconds 2000
        try { & $Ctl quit 2>$null | Out-Null } catch { }
        $ended = $script:router.WaitForExit(5000)
        $r = Result $h
        Check 'c) the router quits while an app plays through it: it ended' $ended
        Check 'c) ...the app restarted' ($r.first_clock_source -eq 'Hovercraft Audio cables' -and [int]$r.restarts -ge 1) (Brief $r)
        Check 'c) ...and plays straight to the device again' ($r.clock_source -like 'Direct:*') (Brief $r)
        Check 'c) ...silent for 3 s at most' (Test-Gap $r) (Brief $r)
        # Why it stopped is among the run's last lines in router.log, and "stopped" is
        # its last (audit of 1.2.0, RTR-7 / DOC-5: a Quit and the window turning it off
        # ended a run alike, and Windows shutting down left no line, like a crash).
        $run = @(Get-Content -LiteralPath (Join-Path $State 'router.log') | Where-Object { $_ })
        $why = -1
        for ($i = 0; $i -lt $run.Count; $i++) {
            if ($run[$i] -match ' ---- Hovercraft Audio ') { $why = -1 }  # (a new run begins)
            elseif ($run[$i] -match ' stopping: it was turned off by the window, the setup or a command$') { $why = $i }
        }
        Check 'c) ...router.log says why it stopped (turned off by a command), then "stopped"' ($why -ge 0 -and $why -lt $run.Count - 1 -and $run[-1] -match '^\S+ \S+ stopped$') ((@($run | Select-Object -Last 4)) -join ' | ')
    }

    Step 'd)' {
        Start-Router @()
        $h = Start-TestHost @('--name', 'TestKill', '--restart-on-reset', 'full', '--seconds', '6')
        Start-Sleep -Milliseconds 2000
        $script:router | Stop-Process -Force
        $r = Result $h
        Check 'd) the router crashes (killed) while an app plays through it: the app restarted' ($r.first_clock_source -eq 'Hovercraft Audio cables' -and [int]$r.restarts -ge 1) (Brief $r)
        Check 'd) ...and plays straight to the device again' ($r.clock_source -like 'Direct:*') (Brief $r)
        Check 'd) ...silent for 3 s at most' (Test-Gap $r) (Brief $r)
    }

    Step 'e)' {
        # A device for one program at a time, as most ASIO drivers are.
        Set-DeviceFile ($DeviceDefault + "exclusive=1`n")
        $a = Start-TestHost @('--name', 'TestFirst', '--seconds', '5')
        Start-Sleep -Milliseconds 1200
        $b = Start-TestHost @('--name', 'TestSecond', '--seconds', '3')
        $rb = Result $b; $ra = Result $a
        Check 'e) a device for one program at a time: the first app has it' ($ra.first_clock_source -match '^Direct: Test clock( \(loopback\))?$') (Brief $ra)
        Check 'e) ...the second plays on the stand-in' ($rb.first_clock_source -like 'Direct:*stand-in*') (Brief $rb)
        Check 'e) ...both play' ((Test-Near $ra 0.2) -and (Test-Near $rb 0.2)) "first: $(Brief $ra) / second: $(Brief $rb)"
    }

    Step 'f)' {
        # The router waits for an app that holds a device for one program at a time.
        Set-DeviceFile ($DeviceDefault + "exclusive=1`n")
        $log = Join-Path $State 'router.log'
        if (Test-Path -LiteralPath $log) { Move-Item -LiteralPath $log -Destination (Join-Path $State 'router-before-f.log') -Force }
        $h = Start-TestHost @('--name', 'TestHold', '--restart-on-reset', 'full', '--seconds', '10')
        Start-Sleep -Milliseconds 1500
        Start-Router @() -FromFile
        Start-Sleep -Milliseconds 1000
        $st = Ctl 'status'
        $r = Result $h
        $text = if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Raw } else { '' }
        $tail = (@($text -split "`r?`n" | Where-Object { $_ }) | Select-Object -Last 8) -join ' | '
        Check 'f) a router started while an app holds the device waits for it ("waiting for" in router.log)' ($text -match 'waiting for') $tail
        Check 'f) ...then plays on the device in device.txt (the test clock), no error' ($st -match 'streaming=1' -and $st -match 'name="Test clock' -and $st -match 'error=""') $st
        Check 'f) ...and the app now plays through the router' ($r.first_clock_source -like 'Direct:*' -and [int]$r.restarts -ge 1 -and $r.clock_source -eq 'Hovercraft Audio cables') (Brief $r)
        # The file carries the date on every line, and a run begins with the version and
        # the day (audit of 1.2.0, DOC-3: time only, so nobody could tell which day or
        # which version had written a log). What the window and "log" show keeps the time only.
        $lines = @($text -split "`r?`n" | Where-Object { $_ })
        $undated = @($lines | Where-Object { $_ -notmatch '^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} ' })
        Check 'f) every line of router.log begins with the date and the time' ($lines.Count -gt 0 -and $undated.Count -eq 0) "$($lines.Count) lines; without: $((@($undated | Select-Object -First 3)) -join ' | ')"
        Check 'f) ...and the run''s first line says the version and the day' ($lines.Count -gt 0 -and $lines[0] -match '^\S+ \S+ ---- Hovercraft Audio \(dev\) \d+\.\d+\.\d+ starting on \d{4}-\d\d-\d\d \(pid \d+') "$(if ($lines.Count) { $lines[0] })"
    }

    Step 'g)' {
        # "quit restart" (an update): apps wait for the new router instead of restarting.
        Start-Router @()
        $h = Start-TestHost @('--name', 'TestStay', '--restart-on-reset', 'full', '--seconds', '8')
        Start-Sleep -Milliseconds 2000
        $quitAt = Get-Date
        try { & $Ctl quit restart 2>$null | Out-Null } catch { }
        $ended = $script:router.WaitForExit(3000)
        Start-Router @()
        $back = ($script:routerStartedAt - $quitAt).TotalSeconds
        Start-Sleep -Milliseconds 1500
        $st = Ctl 'status'
        $r = Result $h
        Check 'g) "quit restart": the router ended, a new one started within 2 s' ($ended -and $back -le 2) ("ended=$ended, new one after {0:N1} s" -f $back)
        Check 'g) ...the app was not asked to restart' ($r.restarts -eq '0') (Brief $r)
        Check 'g) ...and stays on "Hovercraft Audio cables"' ($r.first_clock_source -eq 'Hovercraft Audio cables' -and $r.clock_source -eq 'Hovercraft Audio cables') (Brief $r)
        Check 'g) ...the new router plays it' ($st -match 'name="TestStay"') $st
    }

    Step 'h)' {
        # "Start with Windows" off: a router started at sign-in ends at once.
        [IO.File]::WriteAllText((Join-Path $State 'autostart.txt'), "0`n")
        $h = Start-TestHost @('--name', 'TestSignIn', '--restart-on-reset', 'full', '--seconds', '4')
        Start-Sleep -Milliseconds 1200
        $p = Start-Process -FilePath $RouterExe -ArgumentList @('--autostart', '--state', "`"$State`"") -PassThru -WindowStyle Hidden
        $null = $p.Handle   # keeps its exit code readable after it ends
        $ended = $p.WaitForExit(2000)
        if (-not $ended) { $p | Stop-Process -Force }
        $r = Result $h
        Check 'h) "Start with Windows" off: the router started at sign-in ends within 2 s, exit 0' ($ended -and $p.ExitCode -eq 0) "ended=$ended exit=$($p.ExitCode)"
        Check 'h) ...and the app that plays straight is left alone' ($r.first_clock_source -like 'Direct:*' -and $r.clock_source -like 'Direct:*' -and $r.restarts -eq '0') (Brief $r)
    }

    Step 'i)' {
        # The sample rate is the device's own: never changed by an app (owner, 2026-12-10).
        Start-Router @()
        $r = Result (Start-TestHost @('--name', 'TestRate', '--set-rate', '44100', '--seconds', '0'))
        $same = Result (Start-TestHost @('--name', 'TestRate', '--set-rate', '48000', '--seconds', '0'))
        $st = Ctl 'status'
        Check 'i) an app cannot change the sample rate through the router' ($null -ne $r.set_rate_result -and $r.set_rate_result -ne '0' -and $r.rate_after -eq '48000') "set_rate_result=$($r.set_rate_result) rate_after=$($r.rate_after) $(Brief $r)"
        Check 'i) ...the rate it runs at is accepted' ($same.set_rate_result -eq '0' -and $same.rate_after -eq '48000') "set_rate_result=$($same.set_rate_result) rate_after=$($same.rate_after)"
        Check 'i) ...the router stays at 48000' ($st -match ' rate=48000 ') $st
        Stop-Router
        $r = Result (Start-TestHost @('--name', 'TestRate', '--set-rate', '44100', '--seconds', '0'))
        Check 'i) ...nor straight to the device' ($r.first_clock_source -like 'Direct:*' -and $null -ne $r.set_rate_result -and $r.set_rate_result -ne '0' -and $r.rate_after -eq '48000') "set_rate_result=$($r.set_rate_result) rate_after=$($r.rate_after) $(Brief $r)"
    }

    Step 'i2)' {
        # An app that tries rate after rate, opening the driver once for each, and then
        # plays at the router's (butt, through PortAudio): no warning and no line in the
        # window. One that asks for one rate and gives up (FL Studio): told, after the
        # wait (laptop test of 1.2.0, 2026-12-22: butt left ten warnings and a line).
        Start-Router @()
        foreach ($hz in 8000, 44100, 96000) { $null = Result (Start-TestHost @('--name', 'TestProbe', '--only-ask', "$hz")) }
        $play = Start-TestHost @('--name', 'TestProbe', '--seconds', '3')
        $null = Result (Start-TestHost @('--name', 'TestGiveUp', '--only-ask', '44100'))
        $null = Result $play
        Start-Sleep -Milliseconds 4000
        $log = Ctl 'log 0'
        $st = Ctl 'status'
        Check 'i2) an app that tries several rates, then plays: no warning in the Log' ($log -notmatch 'TestProbe asks for') ((@($log -split "`n" | Where-Object { $_ -match 'asks for' }) -join ' | '))
        Check 'i2) ...and no line about it in the window' ($st -notmatch 'ask app="TestProbe"') $st
        Check 'i2) one that asks for one rate and gives up: told in the Log and the window' ($log -match 'TestGiveUp asks for 44100 Hz' -and $st -match 'ask app="TestGiveUp" rate=44100') ((@($log -split "`n" | Where-Object { $_ -match 'asks for' }) -join ' | ') + ' || ' + $st)
        Stop-Router
    }

    Step 'j)' {
        # NaN (not a number) from a broken app never reaches the device.
        Start-Router @('--loopback')
        Set-Routes "TestA/out/1 -> dev/out/1`ndev/in/1 -> TestA/in/1"
        $h = Start-TestHost @('--name', 'TestA', '--send-nan', '1', '--recv', '1', '--seconds', '3')
        Start-Sleep -Milliseconds 1500
        $pk = Ctl 'peaks'
        $r = Result $h
        $line = "$(@($pk -split "`n" | Where-Object { $_ -like 'dev out*' })[0])"
        $vals = @($line -split ' ' | Select-Object -Skip 2 | Where-Object { $_ -ne '' })
        $loud = @($vals | Where-Object {
            $v = 0.0
            -not [double]::TryParse($_, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$v) -or [math]::Abs($v) -gt 4
        })
        Check 'j) NaN from an app: no "nan" or "inf" in the meters' ($pk -match 'app \d+ out' -and $pk -notmatch 'nan|inf') $pk
        Check 'j) ...the device gets nothing beyond 4' ($vals.Count -gt 0 -and $loud.Count -eq 0) $line
        Check 'j) ...and nothing broken comes back from it' ([double]$r.callbacks -gt 0 -and $r.recv_bad -eq '0') (Brief $r)
        Stop-Router
        $r = Result (Start-TestHost @('--name', 'TestA', '--send-nan', '1', '--recv', '1', '--seconds', '2'))
        Check 'j) ...nor straight to the device' ($r.first_clock_source -like 'Direct:*' -and [double]$r.callbacks -gt 0 -and $r.recv_bad -eq '0') (Brief $r)
    }

    Step 'k)' {
        # An app that does not restart when asked (butt, through PortAudio, which ignores
        # the request: 2026-12-11): the driver moves it onto the router by itself, and back
        # onto the device when the router goes. It plays on all along.
        Stop-Router
        Set-DeviceFile
        $dlog = Join-Path $State 'driver.log'
        $skip = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog).Count } else { 0 }
        $h = Start-TestHost @('--name', 'TestDeaf', '--seconds', '9')
        Start-Sleep -Milliseconds 1500
        Start-Router @()
        Start-Sleep -Milliseconds 3500
        $st = Ctl 'status'
        try { & $Ctl quit 2>$null | Out-Null } catch { }
        $null = $script:router.WaitForExit(5000)
        $r = Result $h
        $new = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip) -join ' | ' } else { '' }
        Check 'k) an app that ignores the restart request is moved onto the router by the driver itself' ($new -match 'TestDeaf: the app did not restart when asked: moved onto Hovercraft Audio by itself') $new
        Check 'k) ...the router plays it' ($st -match 'name="TestDeaf"[^\r\n]*state=running') $st
        Check 'k) ...and back on the device by itself when the router quits' ($new -match 'TestDeaf: Hovercraft Audio went or changed its rate or buffer, and the app did not restart: back straight on') $new
        Check 'k) ...it never restarted and played on all along (silent 1 s at most)' ($r.restarts -eq '0' -and $r.first_clock_source -like 'Direct:*' -and $r.clock_source -like 'Direct:*' -and $null -ne $r.max_gap_ms -and [double]$r.max_gap_ms -le 1000) (Brief $r)
    }

    Step 'k2)' {
        # The same when that app plays on a stand-in (the owner's laptop, 2026-12-11:
        # Focusrite chosen but not plugged in, butt on Windows sound). It left the router
        # no rate and buffer to start from; the router waited for it to let go; the driver
        # found no device to join, gave up for good, and butt stayed outside the router.
        # Here the test clock, one program at a time, is held by this script: the app
        # plays on the stand-in clock; the buffer (96) is one no other part uses.
        Stop-Router
        Set-DeviceFile "kind=null`nrate=48000`nframes=96`nloopback=1`nexclusive=1`n"
        $dlog = Join-Path $State 'driver.log'
        $skip = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog).Count } else { 0 }
        $taken = New-Object System.Threading.Mutex($true, 'Local\AudioRouterTestClockOwner')
        try {
            $h = Start-TestHost @('--name', 'TestDeafStandIn', '--seconds', '12')
            Start-Sleep -Milliseconds 1500
        } finally {
            $taken.ReleaseMutex()
            $taken.Dispose()
        }
        $t0 = Get-Date
        Start-Router @() -FromFile -WaitSeconds 12
        $joined = $false
        for ($i = 0; $i -lt 40 -and -not $joined; $i++) {
            $st = Ctl 'status'
            $joined = $st -match 'name="TestDeafStandIn"[^\r\n]*state=running'
            if (-not $joined) { Start-Sleep -Milliseconds 100 }
        }
        $took = ((Get-Date) - $t0).TotalSeconds
        Start-Sleep -Milliseconds 1000
        try { & $Ctl quit 2>$null | Out-Null } catch { }
        $null = $script:router.WaitForExit(5000)
        $r = Result $h
        Set-DeviceFile
        $new = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip) -join ' | ' } else { '' }
        Check 'k2) ...on a stand-in too (the chosen device not usable), it is moved onto the router' ($new -match 'TestDeafStandIn: the app did not restart when asked: moved onto Hovercraft Audio by itself' -and $joined) "$new $st"
        Check 'k2) ...soon: the router did not wait 8 s for it' ($joined -and $took -lt 5) ("{0:N1} s" -f $took)
        Check 'k2) ...it never restarted and played on all along (silent 1 s at most)' ($r.restarts -eq '0' -and $null -ne $r.max_gap_ms -and [double]$r.max_gap_ms -le 1000) (Brief $r)
        # The log said "the chosen device is taken" also for an interface simply not
        # plugged in (laptop, 2026-12-11).
        Check 'k2) ...the log says the chosen device cannot be used now, not that it is taken' ($new -match 'TestDeafStandIn: straight to [^|]*: the chosen device cannot be used now \(taken, or not plugged in\), this stands in' -and $new -notmatch 'is taken, this stands in') $new
    }

    Step 'k3)' {
        # ...and when the router changes its buffer while that app is on it (review,
        # 2026-12-12: it was asked to restart, did not, and got no more calls: silent
        # for good). Back onto its device, still open, at once.
        Stop-Router
        Set-DeviceFile
        $dlog = Join-Path $State 'driver.log'
        $skip = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog).Count } else { 0 }
        $h = Start-TestHost @('--name', 'TestDeafFrames', '--seconds', '10')
        Start-Sleep -Milliseconds 1500
        Start-Router @()
        $moved = $false
        for ($i = 0; $i -lt 50 -and -not $moved; $i++) {
            $st = Ctl 'status'
            $moved = $st -match 'name="TestDeafFrames"[^\r\n]*state=running'
            if (-not $moved) { Start-Sleep -Milliseconds 100 }
        }
        $cfg = Ctl 'config frames=256'
        Start-Sleep -Milliseconds 2500
        $r = Result $h
        Stop-Router
        $new = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip) -join ' | ' } else { '' }
        Check 'k3) the router changes its buffer under an app the driver moved onto it' ($moved -and $cfg -match '^ok') "$cfg $st"
        Check 'k3) ...that app goes back onto its device by itself' ($new -match 'TestDeafFrames: Hovercraft Audio went or changed its rate or buffer, and the app did not restart: back straight on') $new
        Check 'k3) ...and plays on all along, never restarted (silent 1 s at most)' ($r.restarts -eq '0' -and $null -ne $r.max_gap_ms -and [double]$r.max_gap_ms -le 1000) (Brief $r)
    }

    Step 'k4)' {
        # An app that ignores restart requests and JOINED the router (it started while
        # the router ran): when the router quit it got no more calls, silent until its
        # stream was restarted (review, 2026-12-12). Now the driver puts it straight
        # onto the device by itself, and back into its own place on the router when
        # the router runs again. It never restarts.
        Stop-Router
        Set-DeviceFile
        $dlog = Join-Path $State 'driver.log'
        $skip = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog).Count } else { 0 }
        Start-Router @()
        $h = Start-TestHost @('--name', 'TestDeafJoined', '--seconds', '16')
        $on = $false
        for ($i = 0; $i -lt 50 -and -not $on; $i++) {
            $st = Ctl 'status'
            $on = $st -match 'name="TestDeafJoined"[^\r\n]*state=running'
            if (-not $on) { Start-Sleep -Milliseconds 100 }
        }
        Start-Sleep -Milliseconds 500
        try { & $Ctl quit 2>$null | Out-Null } catch { }
        $null = $script:router.WaitForExit(5000)
        Start-Sleep -Milliseconds 5000
        Start-Router @() -WaitSeconds 12
        $back = $false
        for ($i = 0; $i -lt 60 -and -not $back; $i++) {
            $st2 = Ctl 'status'
            $back = $st2 -match 'name="TestDeafJoined"[^\r\n]*state=running'
            if (-not $back) { Start-Sleep -Milliseconds 100 }
        }
        $places = ([regex]::Matches($st2, 'name="TestDeafJoined"[^\r\n]*state=(running|open)')).Count
        $r = Result $h
        Stop-Router
        $new = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip) -join ' | ' } else { '' }
        Check 'k4) an app that joined the router and ignores restart requests is on it' $on $st
        Check 'k4) ...the router quits: the driver puts it straight onto the device by itself' ($new -match 'TestDeafJoined: Hovercraft Audio went, and the app did not restart: straight on') $new
        Check 'k4) ...the router runs again: back into its own place (one place, not two)' ($back -and $places -eq 1 -and $new -match 'TestDeafJoined: Hovercraft Audio is back, and the app did not restart: back into its place') "places=$places $st2"
        Check 'k4) ...it never restarted and played on (silent 3.5 s at most, the router away 5 s)' ($r.restarts -eq '0' -and [double]$r.callbacks -gt 0 -and $null -ne $r.max_gap_ms -and [double]$r.max_gap_ms -le 3500) (Brief $r)
    }

    Step 'k5)' {
        # ...and when the router goes to another buffer and comes back to the app's own
        # while that app is on it (audit of 1.2.0, DRV-1; the owner's stream, 2026-12-22:
        # Windows sound stood in for the interface for a minute, and butt stayed silent
        # for good, although the router ran at butt's own rate and buffer again).
        # As there, the driver cannot put the app straight onto the device meanwhile:
        # device.txt names an interface, which the router has. (The router here plays
        # on the test clock it was started with, and reads device.txt no more; it
        # writes it at each "config", so it is written again after each.)
        Stop-Router
        Set-DeviceFile
        $dlog = Join-Path $State 'driver.log'
        $skip = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog).Count } else { 0 }
        $held = "kind=asio`nname=Test interface`n"
        # The driver's lines since this part began that match $Pattern: as soon as there
        # are $Count of them, or after $Seconds at the latest (0, 0: as they are now).
        function Get-Lines([string]$Pattern, [int]$Count = 0, [int]$Seconds = 0) {
            for ($i = 0; ; $i++) {
                $all = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip) } else { @() }
                $hit = @($all | Where-Object { $_ -match $Pattern })
                if ($hit.Count -ge $Count -or $i -ge $Seconds * 10) { return $hit }
                Start-Sleep -Milliseconds 100
            }
        }
        $askLine = 'TestDeafBack: asking the app to restart its audio: Hovercraft Audio''s rate or buffer changed'
        $backLine = 'TestDeafBack: Hovercraft Audio runs at this app''s rate and buffer again \(48000 Hz, 128 frames\): it plays on'
        Start-Router @()
        Set-Routes 'TestDeafBack/out/1 -> TestB/in/1'
        $h = Start-TestHost @('--name', 'TestDeafBack', '--send', '1', '--seconds', '17')
        $on = $false
        for ($i = 0; $i -lt 50 -and -not $on; $i++) {
            $st = Ctl 'status'
            $on = $st -match 'name="TestDeafBack"[^\r\n]*state=running'
            if (-not $on) { Start-Sleep -Milliseconds 100 }
        }
        Start-Sleep -Milliseconds 500
        # 128 -> 256: asked to restart, it does not. 2.5 s later the driver looks whether
        # it can put the app onto the device itself, and cannot. Silent, as it must be.
        $t0 = Get-Date
        $cfg1 = Ctl 'config frames=256'
        Set-DeviceFile $held
        $refused = @(Get-Lines 'TestDeafBack: the app did not restart when asked; Hovercraft Audio has the interface' 1 8).Count -ge 1
        # 256 -> 128, the app's own buffer again: it plays on, without a restart.
        $cfg2 = Ctl 'config frames=128'
        Set-DeviceFile $held
        $away = ((Get-Date) - $t0).TotalMilliseconds
        $back = @(Get-Lines $backLine 1 5).Count -ge 1
        Start-Sleep -Milliseconds 500
        $st2 = Ctl 'status'
        $x = Test-Exact { Result (Start-TestHost @('--name', 'TestB', '--recv', '1', '--seconds', '2')) }
        # Another real change asks it again (nothing left over from the first), and the
        # way back lets it play on once more.
        $cfg3 = Ctl 'config frames=256'
        Set-DeviceFile $held
        $null = Get-Lines $askLine 2 5
        $cfg4 = Ctl 'config frames=128'
        Set-DeviceFile $held
        $null = Get-Lines $backLine 2 5
        $r = Result $h
        Stop-Router
        $asks = @(Get-Lines $askLine).Count
        $backs = @(Get-Lines $backLine).Count
        $new = (Get-Lines 'TestDeafBack') -join ' | '
        Check 'k5) an app that joined the router and ignores restart requests is on it' $on $st
        Check 'k5) ...the router goes to another buffer: the app does not restart, and the driver cannot put it onto the device (Hovercraft Audio has the interface)' ($cfg1 -match '^ok' -and $refused) "$cfg1 $new"
        Check 'k5) ...the router is back at the app''s buffer: the driver lets it play on, in its place' ($cfg2 -match '^ok' -and $back -and $st2 -match 'name="TestDeafBack"[^\r\n]*state=running') "$cfg2 $st2 | $new"
        Check 'k5) ...and its sound arrives again, sample-exact, one buffer' ($x.Ok -and $x.R.delay_min -eq '128' -and $x.R.delay_max -eq '128') "$(Brief $x.R) $($x.Note)"
        Check 'k5) ...a later change asks it to restart again: once for each real change, never for the way back' ($cfg3 -match '^ok' -and $asks -eq 2) "asked $asks times | $new"
        Check 'k5) ...and back again, it plays on again' ($cfg4 -match '^ok' -and $backs -eq 2) "played on $backs times | $new"
        Check 'k5) ...it never restarted, was silent only while the buffer was not its own, and plays at the end' ($r.restarts -eq '0' -and $r.reset_asked -eq '1' -and $r.clock_source -eq 'Hovercraft Audio cables' -and $null -ne $r.max_gap_ms -and [double]$r.max_gap_ms -le $away + 1500 -and $null -ne $r.silent_at_end_ms -and [double]$r.silent_at_end_ms -le 1000) ("the other buffer for {0:N0} ms; {1}" -f $away, (Brief $r))
    }

    Step 'l)' {
        # An app that only looks, many times in a row (butt's settings: about 14 times in
        # 2 s): the device is opened for the first look only, the others answer from it.
        Stop-Router
        Set-DeviceFile
        $dlog = Join-Path $State 'driver.log'
        $skip = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog).Count } else { 0 }
        $r = Result (Start-TestHost @('--name', 'TestLooks', '--looks', '14'))
        $lines = if (Test-Path -LiteralPath $dlog) { @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip | Where-Object { $_ -match 'TestLooks: straight to' }) } else { @() }
        $opened = @($lines | Where-Object { $_ -notmatch 'as looked at' }).Count
        $remembered = @($lines | Where-Object { $_ -match 'as looked at' }).Count
        Check 'l) 14 looks in a row: all answered' ($r.looks_ok -eq '14') "looks_ok=$($r.looks_ok) looks_ms=$($r.looks_ms)"
        Check 'l) ...the device opened for the first only, the other 13 from that look' ($opened -eq 1 -and $remembered -eq 13) "opened=$opened remembered=$remembered"
        $skip = @(Get-Content -LiteralPath $dlog).Count
        $null = Result (Start-TestHost @('--name', 'TestLooks', '--looks', '1'))
        $again = @(Get-Content -LiteralPath $dlog | Select-Object -Skip $skip | Where-Object { $_ -match 'TestLooks: straight to' -and $_ -notmatch 'as looked at' }).Count
        Check 'l) ...another app (its own look) opens the device afresh' ($again -eq 1) "afresh=$again"
    }

    Step 'm)' {
        # A createBuffers that refuses (the app asks for another buffer than the driver
        # runs at) sends the app a restart request 300 ms later, from a thread of the
        # driver's. It came whatever the app had done meanwhile: also after the app had
        # let go of the driver, or of buffers made since, through callbacks it need not
        # keep any longer (audit of 1.2.0, DRV-3). An app that only tidies up and waits
        # (disposeBuffers with no buffers, as JUCE does) must still get it.
        Start-Router @()
        $rel = Result (Start-TestHost @('--name', 'TestRefused', '--after-refusal', 'release'))
        $dis = Result (Start-TestHost @('--name', 'TestRefused', '--after-refusal', 'dispose'))
        $tidy = Result (Start-TestHost @('--name', 'TestRefused', '--after-refusal', 'tidy'))
        $all = "release: refusal_result=$($rel.refusal_result) late_reset=$($rel.late_reset); dispose: refusal_result=$($dis.refusal_result) second_result=$($dis.second_result) late_reset=$($dis.late_reset); tidy: refusal_result=$($tidy.refusal_result) late_reset=$($tidy.late_reset)"
        Check 'm) buffers of another size than the driver''s are refused (ASE_InvalidMode)' ($rel.refusal_result -eq '-997' -and $dis.refusal_result -eq '-997' -and $tidy.refusal_result -eq '-997') $all
        Check 'm) ...the app lets go of the driver at once: no restart request reaches it afterwards' ($rel.late_reset -eq '0') $all
        Check 'm) ...it makes buffers after all and lets go of them: none either' ($dis.second_result -eq '0' -and $dis.late_reset -eq '0') $all
        Check 'm) ...it only tidies up and waits: the request comes, as before' ($tidy.late_reset -eq '1') $all
    }

    "14. Fixes from the review"
    # Each part failed on the code before its fix (review, 2026-12-11). The kernel
    # objects named here are the dev build's (AudioRouterDev), never the release's.
    Stop-Router
    Set-DeviceFile
    Add-Type -AssemblyName System.Core

    Step '14 a)' {
        # A router that is listed but cannot be joined: its pid in the direct table
        # and its single-instance mutex there, but no shared memory (it is still
        # starting, or hangs). This script stands in for it. Before the fix the
        # driver's init failed ("Hovercraft Audio is starting").
        $other = $null
        try { $other = [IO.MemoryMappedFiles.MemoryMappedFile]::OpenExisting('Local\AudioRouterDev.Direct1') } catch { }
        if ($other) {
            # Another program has the dev driver open: a listed router would disturb it.
            $other.Dispose()
            Check 'skipped 14 a): another program has the dev driver open' $true
            return
        }
        $mutex = $null; $map = $null; $view = $null
        try {
            $mutex = New-Object System.Threading.Mutex($false, 'Local\AudioRouterDev.Router')
            # DirectTable.routerPid is its first 4 bytes (protocol.h).
            $map = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateOrOpen('Local\AudioRouterDev.Direct1', 4096)
            $view = $map.CreateViewAccessor(0, 4)
            $view.Write(0, [uint32]$PID)
            $shm = $null
            try { $shm = [IO.MemoryMappedFiles.MemoryMappedFile]::OpenExisting('Local\AudioRouterDev.Shm') } catch { }
            if ($shm) { $shm.Dispose() }
            $h = Start-TestHost @('--name', 'TestListed', '--restart-on-reset', 'full', '--seconds', '4')
            $r = Result $h
            $dlog = Join-Path $State 'driver.log'
            $tail = if (Test-Path -LiteralPath $dlog) {
                (@(Get-Content -LiteralPath $dlog | Where-Object { $_ -match 'TestListed' }) | Select-Object -Last 6) -join ' | '
            } else { '' }
            Check '14 a) a router listed but not joinable (its pid and mutex there, no shared memory): the app plays straight to the device' ($null -eq $shm -and $r.first_clock_source -like 'Direct:*' -and $r.clock_source -like 'Direct:*' -and -not $r.ContainsKey('init_error')) "$(Brief $r) | driver.log: $tail"
            Check '14 a) ...every cycle' (Test-Near $r 0.1) (Brief $r)
            Check '14 a) ...and is not asked to restart again and again' ($r.restarts -eq '0' -and $r.reset_asked -eq '0' -and -not $r.first_start_error) "first_start_error=$($r.first_start_error) $(Brief $r) | driver.log: $tail"
        } finally {
            if ($view) { $view.Write(0, [uint32]0); $view.Dispose() }
            if ($map) { $map.Dispose() }
            if ($mutex) { $mutex.Dispose() }
        }
    }

    Step '14 b)' {
        # Stopped and closed from inside the app's own callback, straight to the
        # device (on the device's audio thread), then started again from the app's
        # thread. Before the fix stop() waited on its own thread (about 3 s) and
        # disposeBuffers() freed the buffers that callback was still using.
        $h = Start-TestHost @('--name', 'TestDispose', '--send', '1', '--recv', '1', '--restart-on-reset', 'full',
                              '--dispose-in-callback', '200', '--seconds', '4')
        $null = $h.Process.Handle   # keeps its exit code readable after it ends
        $r = Result $h
        $exit = $h.Process.ExitCode
        $more = "disposed_in_callback=$($r.disposed_in_callback) dispose_call_ms=$($r.dispose_call_ms) dispose_restarted=$($r.dispose_restarted) callbacks_after_dispose=$($r.callbacks_after_dispose) exit=$exit"
        Check '14 b) stop + disposeBuffers inside the callback (straight to the device) return at once' ($r.disposed_in_callback -eq '1' -and $r.first_clock_source -like 'Direct:*' -and $null -ne $r.dispose_call_ms -and [double]$r.dispose_call_ms -lt 500) "$more $(Brief $r)"
        Check '14 b) ...the app starts again from its own thread and plays on' ($r.dispose_restarted -eq '1' -and [double]$r.callbacks_after_dispose -ge 0.6 * ([double]$r.expected_callbacks - 200) -and $r.clock_source -like 'Direct:*') "$more $(Brief $r)"
        Check '14 b) ...no crash, no hang: exit 0, silent 1.5 s at most' ($exit -eq 0 -and $null -ne $r.max_gap_ms -and [double]$r.max_gap_ms -lt 1500) "$more $(Brief $r)"
        Check '14 b) ...and nothing broken comes back from the device' ($r.recv_locked -eq '1' -and $r.recv_bad -eq '0') (Brief $r)
    }

    Step '14 c)' {
        # After "quit restart" (an update) and the new router, the app pauses (stop,
        # 600 ms, start). Before the fix the driver still watched the old router's
        # pid, took the quiet of the pause for the router having quit, and asked
        # the app to restart.
        Start-Router @()
        $hostStart = Get-Date
        $h = Start-TestHost @('--name', 'TestPause', '--restart-on-reset', 'full', '--pause-at', '5.5:600', '--seconds', '8')
        Start-Sleep -Milliseconds 2000
        $quitAt = Get-Date
        try { & $Ctl quit restart 2>$null | Out-Null } catch { }
        $ended = $script:router.WaitForExit(3000)
        Start-Router @()
        $back = ($script:routerStartedAt - $quitAt).TotalSeconds
        $ready = ((Get-Date) - $hostStart).TotalSeconds
        $r = Result $h
        $more = "paused=$($r.paused) clock_before_pause=$($r.clock_before_pause) pause_callbacks=$($r.pause_callbacks) pause_start_result=$($r.pause_start_result)"
        Check '14 c) "quit restart": a new router within 2 s, playing before the pause' ($ended -and $back -le 2 -and $ready -lt 5) ("ended=$ended, new one after {0:N1} s, playing {1:N1} s into the run (the pause at 5.5 s)" -f $back, $ready)
        Check '14 c) ...the app paused on the new router (stop, 600 ms, start)' ($r.paused -eq '1' -and $r.clock_before_pause -eq 'Hovercraft Audio cables' -and $r.pause_callbacks -eq '0' -and $r.pause_start_result -eq '0') "$more $(Brief $r)"
        Check '14 c) ...a pause after it is not taken for the router quitting: no restart' ($r.restarts -eq '0' -and $r.reset_asked -eq '0') "$more $(Brief $r)"
        Check '14 c) ...and it plays on through the router' ($r.first_clock_source -eq 'Hovercraft Audio cables' -and $r.clock_source -eq 'Hovercraft Audio cables' -and (Test-Gap $r)) (Brief $r)
    }

    Step '14 d)' {
        # The window opened by an app's ASIO settings button (the driver passes
        # --from-driver) never starts Hovercraft Audio; opened from its icon, it does.
        # The window, and the router it starts, inherit AUDIO_ROUTER_STATE and
        # AR_UPDATE_SERVER=off: the tests' device.txt (the silent test clock), no
        # sound device, no Update server.
        $GuiExe = Join-Path $Bin 'hovercraft_audio_gui.exe'
        if (@(Get-Process -Name 'hovercraft_audio_gui' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $GuiExe }).Count) {
            Check 'skipped 14 d): the dev window is open' $true
            return
        }
        Set-DeviceFile
        $g = Start-Process -FilePath $GuiExe -ArgumentList '--from-driver' -PassThru -WindowStyle Hidden
        try {
            Start-Sleep -Seconds 4
            $routers = @(Get-DevRouter).Count
            $open = -not $g.HasExited
        } finally {
            if (-not $g.HasExited) { $g | Stop-Process -Force }
        }
        Check '14 d) the window opened by an app''s ASIO settings button (--from-driver) does not start Hovercraft Audio' ($open -and $routers -eq 0) "window open=$open, routers running=$routers"
        Stop-Router

        $g = Start-Process -FilePath $GuiExe -PassThru -WindowStyle Hidden
        try {
            $st = ''
            for ($i = 0; $i -lt 80 -and $st -notmatch 'streaming=1'; $i++) {
                Start-Sleep -Milliseconds 100
                $st = try { (& $Ctl status 2>$null) -join "`n" } catch { '' }
            }
            $started = @(Get-DevRouter)
        } finally {
            if (-not $g.HasExited) { $g | Stop-Process -Force }
        }
        Check '14 d) opened from its icon (no flag), the window starts Hovercraft Audio' ($st -match 'streaming=1' -and $started.Count -eq 1) "routers running=$($started.Count) $st"
        Check '14 d) ...on the tests'' state and the silent test clock' ($st -match [regex]::Escape("state=`"$State`"") -and $st -match ' kind=null ') $st
        try { & $Ctl quit 2>$null | Out-Null } catch { }
        $quit = $true
        foreach ($p in $started) { if (-not $p.WaitForExit(5000)) { $quit = $false } }
        Check '14 d) ...and it quits on "quit"' $quit
    }

    Step '14 e)' {
        # The chosen ASIO interface cannot start (the owner's laptop without its
        # Focusrite, 2026-12-11): the warning sat inside the device row and pushed
        # Buffer and Rate out of the window. The window, drawn hidden from a
        # made-up state (no router asked), says where things landed.
        $GuiExe = Join-Path $Bin 'hovercraft_audio_gui.exe'
        $file = Join-Path $Work 'layout.txt'
        $g = Start-Process -FilePath $GuiExe -ArgumentList @('--layout-check', "`"$file`"") -PassThru -WindowStyle Hidden
        if (-not $g.WaitForExit(15000)) { $g | Stop-Process -Force }
        $l = @{}
        if (Test-Path $file) { Get-Content $file | ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { $l[$matches[1]] = $matches[2] } } }
        $d = ($l.GetEnumerator() | Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" }) -join ' '
        $n = { param($k) if ($l.ContainsKey($k)) { [double]::Parse($l[$k], [Globalization.CultureInfo]::InvariantCulture) } else { [double]::NaN } }
        # (Buffer, Rate and Start with Windows moved to the Settings tab, owner
        # 2026-12-13: the row's "Hz, frames" text stands for it now.)
        Check '14 e) the ASIO interface cannot start: the device row stays inside the window' ((& $n 'rate_r') -gt 0 -and (& $n 'rate_r') -le (& $n 'win_r')) $d
        Check '14 e) ...the warning on its own line under that row' ((& $n 'warn_y') -ge (& $n 'row_b')) $d
        Check '14 e) ...short, without the driver''s error code' ("$($l.warn)" -match 'not available' -and "$($l.warn)" -notmatch '0x|Error code' -and "$($l.warn)".Length -le 90) $d
    }

    Step '14 f)' {
        # ...and the router's Log tells it as a warning (amber), not a problem: the
        # interface stays chosen and comes back by itself (owner, 2026-12-11).
        Get-DevRouter | Stop-Process -Force
        $script:router = Start-Process -FilePath $RouterExe -PassThru -WindowStyle Hidden `
            -ArgumentList @('--device', 'asio', '--asio', 'NoSuchInterface', '--state', "`"$State`"")
        $log = ''
        for ($i = 0; $i -lt 60 -and $log -notmatch 'NoSuchInterface'; $i++) {
            Start-Sleep -Milliseconds 100
            $log = try { Ctl 'log 0' } catch { '' }
        }
        Stop-Router
        Set-DeviceFile
        $line = "$(@($log -split "`n" | Where-Object { $_ -match 'NoSuchInterface' })[0])"
        Check '14 f) ...in the Log a warning, not a problem' ($line -match '^\d+ 1 .*NoSuchInterface is not available \(' -and $line -notmatch 'ERROR') $line
    }

    Step '15 a)' {
        # The control pipe: clients that connect and never write (or never read)
        # held its listening ends for good; four of them locked the window out
        # (review, 2026-12-12). Each wait is bounded now. The pipe is this
        # session's own (its number after the name).
        Start-Router @()
        $name = "AudioRouterDev.$((Get-Process -Id $PID).SessionId)"
        $silent = @()
        try {
            for ($i = 0; $i -lt 6; $i++) {
                $c = New-Object System.IO.Pipes.NamedPipeClientStream('.', $name, [System.IO.Pipes.PipeDirection]::InOut)
                try { $c.Connect(1000); $silent += $c } catch { $c.Dispose() }
            }
            $t0 = Get-Date
            $st = try { (& $Ctl status 2>&1) -join "`n" } catch { "$_" }
            $took = ((Get-Date) - $t0).TotalSeconds
        } finally {
            foreach ($c in $silent) { $c.Dispose() }
        }
        Check '15 a) six silent clients on the control pipe: the router still answers' ($silent.Count -ge 4 -and $st -match 'streaming=') ("clients=$($silent.Count) {0:N1} s $st" -f $took)
        $old = New-Object System.IO.Pipes.NamedPipeClientStream('.', 'AudioRouterDev', [System.IO.Pipes.PipeDirection]::InOut)
        $oldThere = try { $old.Connect(200); $true } catch { $false } finally { $old.Dispose() }
        Check '15 a) ...the pipe has this session''s number in its name (the old name is not served)' (-not $oldThere)
    }

    Step '15 b)' {
        # "routes set routes.txt" sent the file's NAME as the list: every cable gone,
        # and the answer was ok (review, 2026-12-12). ctl reads the file now; the
        # router takes "routes set" only with the list on the lines after it.
        Start-Router @()
        $file = Join-Path $Work 'routes-test.txt'
        Set-Content -LiteralPath $file -Value "TestA/out/1-2 -> dev/out/1-2`nTestB/out/1 -> dev/out/2" -Encoding ascii
        $a = (& $Ctl routes set $file 2>&1) -join ' '
        $rt = Ctl 'routes'
        Check '15 b) ctl routes set <file> sets the routes in that file' ($a -match '^ok 2 routes' -and $rt -match 'TestB/out/1 -> dev/out/2') "$a | $rt"
        $b = (& $Ctl routes settings 2>&1) -join ' '
        $rt2 = Ctl 'routes'
        Check '15 b) ..."routes settings" is refused and changes nothing' ($b -match '^error' -and $rt2 -match 'TestB/out/1 -> dev/out/2') "$b | $rt2"
        $c = (& $Ctl add 'TestA/out/1' '->' 'dev/out/1' 'nan' 2>&1) -join ' '
        Check '15 b) ...a level of "nan" is refused' ($c -match '^error') $c
        & $Ctl 2>&1 | Out-Null
        Check '15 b) ...ctl alone shows how to use it (exit 64)' ($LASTEXITCODE -eq 64) "exit $LASTEXITCODE"
        Check '15 b) ...routes.txt is written whole, nothing left beside it' ((Test-Path -LiteralPath (Join-Path $State 'routes.txt')) -and -not (Test-Path -LiteralPath (Join-Path $State 'routes.txt.new')))
    }

    Step '15 c)' {
        # Quitting while the window keeps asking: the pipe threads used freed memory
        # and the router could crash at its end (review, 2026-12-12). It ends with 0.
        Start-Router @()
        $job = Start-Job -ScriptBlock { param($c) & $c --repeat 400 status 2>$null } -ArgumentList $Ctl
        Start-Sleep -Milliseconds 400
        $p = $script:router
        $null = $p.Handle  # (kept, so its exit code can be read afterwards)
        try { & $Ctl quit 2>$null | Out-Null } catch { }
        $ended = $p.WaitForExit(8000)
        Stop-Job $job -ErrorAction SilentlyContinue
        Remove-Job $job -Force -ErrorAction SilentlyContinue
        Check '15 c) quitting while asked over and over: the router ends cleanly (exit 0)' ($ended -and $p.ExitCode -eq 0) "ended=$ended exit=$(if ($ended) { $p.ExitCode })"
    }

    Step '15 d)' {
        # Old setups are cleaned from the updates folder, never through a link: a
        # junction there would lead a router run as administrator anywhere (review,
        # 2026-12-12). Here the updates folder is a junction to another folder with
        # an old setup in it: that file stays.
        Stop-Router
        $updates = Join-Path $State 'updates'
        if (Test-Path -LiteralPath $updates) { cmd /c rmdir /s /q "`"$updates`"" | Out-Null }
        $elsewhere = Join-Path $Work 'elsewhere'
        New-Item -ItemType Directory -Force $elsewhere | Out-Null
        $old = Join-Path $elsewhere 'HovercraftAudio-Setup-0.0.1.exe'
        [IO.File]::WriteAllText($old, 'an old setup, behind a link')
        New-Item -ItemType Junction -Path $updates -Target $elsewhere | Out-Null
        try {
            Start-Router @()
            Start-Sleep -Milliseconds 1500
            Check '15 d) the updates folder is a link: nothing behind it is deleted' (Test-Path -LiteralPath $old)
        } finally {
            Stop-Router
            cmd /c rmdir "`"$updates`"" | Out-Null   # (the link only)
        }
        # ...and a real updates folder is still cleaned.
        New-Item -ItemType Directory -Force $updates | Out-Null
        $old2 = Join-Path $updates 'HovercraftAudio-Setup-0.0.1.exe'
        [IO.File]::WriteAllText($old2, 'an old setup')
        Start-Router @()
        Start-Sleep -Milliseconds 1500
        Check '15 d) ...a real updates folder is still cleaned' (-not (Test-Path -LiteralPath $old2))
    }

    Step '16)' {
        # 16 apps at once (owner, 2026-12-12; 8 up to 0.3.5). Places 9-16 are in a
        # second shared memory; one there plays sample-exact to one of the first 8.
        Start-Router @()
        Set-Routes "TestS16/out/1 -> TestS01/in/1"
        $hosts = @()
        # (The receiver comes first, so it is in place 1; the sender, last, plays on
        # past the receiver's end: a signal that stops would count as errors.)
        $hosts += Start-TestHost @('--name', 'TestS01', '--recv', '1', '--seconds', '8')
        Start-Sleep -Milliseconds 400
        for ($i = 2; $i -le 15; $i++) {
            $hosts += Start-TestHost @('--name', ('TestS{0:D2}' -f $i), '--seconds', '10')
            Start-Sleep -Milliseconds 150
        }
        $hosts += Start-TestHost @('--name', 'TestS16', '--send', '1', '--seconds', '10')
        $st = ''
        $running = 0
        for ($i = 0; $i -lt 40 -and $running -lt 16; $i++) {
            Start-Sleep -Milliseconds 100
            $st = Ctl 'status'
            $running = ([regex]::Matches($st, 'app slot=\d+ name="TestS\d+"[^\r\n]*state=running')).Count
        }
        Start-Sleep -Milliseconds 2000
        $r = Result $hosts[0]
        foreach ($h in $hosts[1..15]) { $null = Result $h }
        Check '16) sixteen apps on the router at once' ($running -eq 16) "running=$running"
        Check '16) ...one of them in place 16 (the second shared memory)' ($st -match 'app slot=15 name="TestS\d+"[^\r\n]*state=running') $st
        Check '16) ...the 16th plays sample-exact to the first' ($r.recv_errors -eq '0' -and $r.recv_locked -eq '1') (Brief $r)
    }

    Step '17)' {
        # An app's own sound from Windows as a box (owner, 2026-12-12): Windows'
        # per-app capture (Windows 10 2004 and later). The app here is the probe
        # playing a 440 Hz tone at -60 dB on Windows sound (not heard).
        $probe = Join-Path $Bin 'loopback_probe.exe'
        Start-Router @()
        Set-Routes ''
        $tone = Start-Process -FilePath $probe -ArgumentList 'tone', '20', '0.001' -PassThru -WindowStyle Hidden
        try {
            $list = ''
            for ($i = 0; $i -lt 30 -and $list -notmatch 'app="?loopback_probe'; $i++) {
                Start-Sleep -Milliseconds 200
                $list = Ctl 'sounds'
            }
            if ($list -notmatch 'app="?loopback_probe') {
                Check 'skipped: 17) no Windows playback device here (or Windows older than 10 2004)' $true
                return
            }
            Check '17) "sounds" lists an app that plays on Windows sound' ($list -match 'sound app="?loopback_probe"? pid=\d+') $list
            Check '17) ...never Hovercraft Audio itself (its sound would feed back)' ($list -notmatch 'app=hovercraft_audio|app=audio_router') $list
            $own = (& $Ctl capture add hovercraft_audio 2>&1) -join ' '
            Check '17) ...and refuses to take it in' ($own -match '^error') $own
            $add = (& $Ctl capture add loopback_probe 2>&1) -join ' '
            Set-Routes "sound:loopback_probe/out/1-2 -> dev/out/1-2`nsound:loopback_probe/out/1 -> TestSnd/in/1"
            $h = Start-TestHost @('--name', 'TestSnd', '--seconds', '6')
            $st = ''
            for ($i = 0; $i -lt 40 -and $st -notmatch 'name="loopback_probe"[^\r\n]*state="plays"'; $i++) {
                Start-Sleep -Milliseconds 200
                $st = Ctl 'status'
            }
            Start-Sleep -Milliseconds 1500
            $pk = Ctl 'peaks'
            $null = Result $h
            $num = { param($line, $i) $v = 0.0; [void][double]::TryParse((@($line -split ' ' | Where-Object { $_ -ne '' }))[$i], [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$v); $v }
            $snd = "$(@($pk -split "`n" | Where-Object { $_ -like 'sound 0 out*' })[0])"
            $dev = "$(@($pk -split "`n" | Where-Object { $_ -like 'dev out*' })[0])"
            $appIn = "$(@($pk -split "`n" | Where-Object { $_ -match '^app \d+ in' })[0])"
            Check '17) capture add: the box plays' ($add -match '^ok' -and $st -match 'sound slot=0 name="loopback_probe" pid=\d+ state="plays"') "$add | $st"
            Check '17) ...its sound reaches the device by a cable (sound:<app>/out/1-2 -> dev/out/1-2)' ((& $num $snd 3) -gt 0.0004 -and (& $num $dev 2) -gt 0.0004 -and (& $num $dev 3) -gt 0.0004) "$snd | $dev"
            Check '17) ...and an app on the driver' ((& $num $appIn 3) -gt 0.0004) "$appIn"
            # Kept in sounds.txt: back after a restart.
            Stop-Router
            Start-Router @()
            $st2 = ''
            for ($i = 0; $i -lt 30 -and $st2 -notmatch 'name="loopback_probe"[^\r\n]*state="plays"'; $i++) {
                Start-Sleep -Milliseconds 200
                $st2 = Ctl 'status'
            }
            Check '17) ...the box is back after a restart (sounds.txt)' ($st2 -match 'sound slot=0 name="loopback_probe"[^\r\n]*state="plays"') $st2
            $del = (& $Ctl capture del loopback_probe 2>&1) -join ' '
            $st3 = Ctl 'status'
            Check '17) ...capture del takes it away' ($del -match '^ok' -and $st3 -notmatch 'sound slot=') "$del | $st3"
        } finally {
            if (-not $tone.HasExited) { $tone | Stop-Process -Force }
            Remove-Item -LiteralPath (Join-Path $State 'sounds.txt') -Force -ErrorAction SilentlyContinue
        }
    }

    Step '17b)' {
        # Two copies of one program, the older one silent, the newer one playing:
        # the box listens to the one playing (laptop test of 1.2.0, 2026-12-22: with
        # several PowerShell windows it listened to the oldest).
        $probe = Join-Path $Bin 'loopback_probe.exe'
        Start-Router @()
        Set-Routes ''
        $quiet = Start-Process -FilePath $probe -ArgumentList 'wait', '20' -PassThru -WindowStyle Hidden
        Start-Sleep -Milliseconds 400
        $tone = Start-Process -FilePath $probe -ArgumentList 'tone', '20', '0.001' -PassThru -WindowStyle Hidden
        try {
            $list = ''
            for ($i = 0; $i -lt 30 -and $list -notmatch 'app="?loopback_probe'; $i++) {
                Start-Sleep -Milliseconds 200
                $list = Ctl 'sounds'
            }
            if ($list -notmatch 'app="?loopback_probe') {
                Check 'skipped: 17b) no Windows playback device here (or Windows older than 10 2004)' $true
                return
            }
            $add = (& $Ctl capture add loopback_probe 2>&1) -join ' '
            $st = ''
            for ($i = 0; $i -lt 40 -and $st -notmatch 'name="loopback_probe"[^\r\n]*state="plays"'; $i++) {
                Start-Sleep -Milliseconds 200
                $st = Ctl 'status'
            }
            Check '17b) two copies of one program: the box listens to the one playing' ($add -match '^ok' -and $st -match "sound slot=0 name=`"loopback_probe`" pid=$($tone.Id) state=`"plays`"") "quiet=$($quiet.Id) tone=$($tone.Id) | $st"
            $null = (& $Ctl capture del loopback_probe 2>&1)
        } finally {
            foreach ($p in $quiet, $tone) { if (-not $p.HasExited) { $p | Stop-Process -Force } }
            Remove-Item -LiteralPath (Join-Path $State 'sounds.txt') -Force -ErrorAction SilentlyContinue
        }
    }

    Step '18)' {
        # 1.2.2 (owner, 2026-12-28, after a review: "the lowest buffer was 480"): a
        # buffer smaller than Windows shares takes Windows' sound device for
        # Hovercraft Audio alone. The way was a hidden "config mode=", lost at the
        # next start, and nothing said what came of it. On the real device here:
        # it is kept in device.txt, the status says whether the device is alone
        # now or why not (it plays shared then, never silent), and a size Windows
        # shares gives the device back to the other programs.
        Stop-Router
        $devFile = Join-Path $State 'device.txt'
        Set-Content -LiteralPath $devFile -Value "kind=wasapi`nname=`ncapture=0`n" -Encoding ascii
        function Wait-Streams { for ($i = 0; $i -lt 60; $i++) { Start-Sleep -Milliseconds 100; if ((Ctl 'status') -match 'streaming=1') { return } } }
        $started = $true
        try { Start-Router -FromFile -WaitSeconds 6 } catch { $started = $false }
        try {
            if (-not $started) {
                Check 'skipped: 18) no Windows playback device here' $true
                return
            }
            $st = Ctl 'status'
            $smin = if ($st -match ' smin=(\d+)') { [int]$matches[1] } else { 0 }
            Check '18) the status says the buffers Windows shares on the device, and that it is not alone' ($smin -gt 0 -and $st -match '(?m)^settings [^\r\n]* alone=0 smin=\d+ smax=\d+ amin=\d+ alonenow=0 alonenote=""') $st
            if ($smin -le 64) {
                Check 'skipped: 18) Windows shares this device down to 64 frames: nothing smaller to ask for' $true
                return
            }
            $want = if ($smin -gt 128) { 128 } else { 64 }
            Ctl "config frames=$want mode=auto" | Out-Null
            Start-Sleep -Milliseconds 600
            Wait-Streams
            $st = Ctl 'status'
            $frames = if ($st -match '(?m)^device [^\r\n]* frames=(\d+)') { [int]$matches[1] } else { -1 }
            $alone = $st -match ' alone=1 ' -and $st -match ' alonenow=1 ' -and $frames -gt 0 -and $frames -lt $smin
            $shared = $st -match ' alone=1 ' -and $st -match ' alonenow=0 alonenote="[^"]+"' -and $frames -ge $smin
            Check "18) a buffer of $want frames: the device alone at a smaller buffer, or shared with the reason said" ($alone -or $shared) $st
            Check '18) ...and the status counts the periods lost while it has the device alone (alonelost)' ($st -match ' alonenote="[^"]*" alonelost=\d+\r?(\n|$)') $st
            $file = Get-Content -LiteralPath $devFile -Raw
            Check '18) ...kept in device.txt (exclusive=1 beside the buffer)' ($file -match '(?m)^exclusive=1' -and $file -match "(?m)^frames=$want") $file
            if ($alone) {
                # 2026-12-29, the studio: its interface, through its Windows driver
                # and held alone, lost hundreds of periods every 10 seconds at every
                # small buffer, and only the Log said so. The status now counts them
                # (the window's Settings say it from that count). Here the router is
                # stopped for 40 ms again and again: each stop is a wake that comes
                # late, as on such a device. And what was lost and not yet told is
                # not told as lost at the next buffer (it was: "186 periods lost at
                # 480 frames" right after going back from 384).
                Add-Type -Namespace ArTest -Name Stopper -MemberDefinition @'
[DllImport("ntdll.dll")] public static extern int NtSuspendProcess(IntPtr process);
[DllImport("ntdll.dll")] public static extern int NtResumeProcess(IntPtr process);
'@ -ErrorAction SilentlyContinue
                $pr = Get-DevRouter | Select-Object -First 1
                Start-Sleep -Milliseconds 3500   # (the first 3 s after the sound starts are not counted)
                $until = (Get-Date).AddSeconds(6)
                while ((Get-Date) -lt $until) {
                    [void][ArTest.Stopper]::NtSuspendProcess($pr.Handle)
                    Start-Sleep -Milliseconds 40
                    [void][ArTest.Stopper]::NtResumeProcess($pr.Handle)
                    Start-Sleep -Milliseconds 200
                }
                Start-Sleep -Milliseconds 1200
                $st = Ctl 'status'
                $lost = if ($st -match ' alonelost=(\d+)') { [int]$matches[1] } else { -1 }
                Check '18) held alone and losing periods all the time: the status counts them (alonelost, the last 10 s)' ($lost -ge 10) "alonelost=$lost"
                Ctl 'config frames=0 mode=shared' | Out-Null
                Start-Sleep -Milliseconds 600
                Wait-Streams
                Start-Sleep -Seconds 12   # (a report comes at most every 10 s)
                $st = Ctl 'status'
                $sharedFrames = if ($st -match '(?m)^device [^\r\n]* frames=(\d+)') { [int]$matches[1] } else { -1 }
                $told = @(Get-Content -LiteralPath (Join-Path $State 'router.log') -ErrorAction SilentlyContinue |
                    Where-Object { $_ -match "(\d+) periods? lost on '[^']*' at $sharedFrames frames" -and [int]$matches[1] -ge 5 })
                Check '18) ...shared again: nothing lost is counted, and the old buffer''s losses are not told as lost at this one' ($st -match ' alonenow=0 [^\r\n]* alonelost=0' -and $told.Count -eq 0) "$(($st -split "`n" | Where-Object { $_ -match '^settings ' })) | $($told -join ' | ')"
                Ctl "config frames=$want mode=auto" | Out-Null
                Start-Sleep -Milliseconds 600
                Wait-Streams
            }
            Stop-Router
            Start-Router -FromFile -WaitSeconds 8
            $st = Ctl 'status'
            Check '18) ...and still chosen after Hovercraft Audio is started again' ($st -match "(?m)^settings [^\r\n]* frames=$want [^\r\n]* alone=1 ") $st
            Ctl 'config frames=0 mode=shared' | Out-Null
            Start-Sleep -Milliseconds 600
            Wait-Streams
            $st = Ctl 'status'
            $file = Get-Content -LiteralPath $devFile -Raw
            $frames = if ($st -match '(?m)^device [^\r\n]* frames=(\d+)') { [int]$matches[1] } else { -1 }
            Check '18) a size Windows shares: the device is shared again, and the line is gone from device.txt' ($st -match ' alone=0 [^\r\n]*alonenow=0 alonenote=""' -and $frames -ge $smin -and $file -notmatch 'exclusive=') "$st | $file"
        } finally {
            Stop-Router
            Remove-Item -LiteralPath $devFile -Force -ErrorAction SilentlyContinue
        }
    }
}
finally {
    Stop-Router
    Get-Process -Name 'ar_test_host' -ErrorAction SilentlyContinue | Stop-Process -Force
    if ($null -eq $callerUpdateServer) { Remove-Item Env:\AR_UPDATE_SERVER -ErrorAction SilentlyContinue }
    else { $env:AR_UPDATE_SERVER = $callerUpdateServer }
    if ($null -eq $callerState) { Remove-Item Env:\AUDIO_ROUTER_STATE -ErrorAction SilentlyContinue }
    else { $env:AUDIO_ROUTER_STATE = $callerState }
    if (-not $KeepLogs) { Remove-Item $Work -Recurse -Force -ErrorAction SilentlyContinue }
}
""
"$($script:pass) passed, $($script:fail) failed"
if ($script:fail) { exit 1 } else { exit 0 }
