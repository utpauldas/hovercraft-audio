<#
.SYNOPSIS
  One switch for everything the Hovercraft Audio dev build puts on this PC.

.DESCRIPTION
  While Hovercraft Audio is being built, nothing of it is installed the normal
  way. This script is the only thing that puts it on the PC or takes it off:

    .\switch.ps1 status   what is on now (reads only, changes nothing)
    .\switch.ps1 off      back to the PC's normal sound
    .\switch.ps1 on       our driver on again
    .\switch.ps1 remove   off, then delete everything the build made or
                          downloaded: build\, .tools\, third_party\downloads\,
                          .dev-state\. Add -Source to delete this whole
                          hovercraft-audio folder too (git still has it).

  What "on" touches, and nothing else:
    - HKLM\SOFTWARE\ASIO\<DriverName>            (the name apps list)
    - HKLM\SOFTWARE\Classes\CLSID\<DriverClsid>  (where the driver DLL is)
  "on" does not start the router and sets nothing at sign-in (owner,
  2026-12-10): Hovercraft Audio starts from its window, build\bin\hovercraft_audio_gui.exe.
  Until then, apps on the driver play straight to the device chosen in
  .dev-state\router\device.txt.

  "off" removes the two keys, stops the dev router and removes an old sign-in
  entry (HKCU\...\Run\AudioRouterDev, which older "on"s set). It never
  touches VirtualDJ's plugin folder.
  Other ASIO drivers (ASIO4ALL, Focusrite, JackRouter, ...) are never touched.

  Writing under HKLM needs admin rights: Windows asks "Yes" once per on/off.

  The first "on" also keeps copies of Live's and VirtualDJ's settings files
  in .dev-state\ (copies only; they are never written back automatically).

  Exit code 0 means the PC ended in the state that was asked for.
#>
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [ValidateSet('on', 'off', 'status', 'remove', 'register', 'unregister')]
    [string]$Action,
    [switch]$Source
)

$ErrorActionPreference = 'Stop'

# --- The one place where names and paths live -------------------------------
$Root          = Split-Path -Parent $PSScriptRoot
$StateDir      = Join-Path $Root '.dev-state'
$DriverName    = 'Hovercraft (dev)'
$OldAsioKey    = 'HKLM:\SOFTWARE\ASIO\Audio Router (dev)'   # its name up to 0.2.8
$DriverClsid   = '{5B3855B1-DA6A-417C-8579-7B3EAFA9A15E}'
$Bin           = Join-Path $Root 'build\bin'
$DriverDll     = Join-Path $Bin 'hovercraft_audio_driver.dll'
$RouterExe     = Join-Path $Bin 'hovercraft_audio.exe'
$GuiExe        = Join-Path $Bin 'hovercraft_audio_gui.exe'
$RouterProcess = 'hovercraft_audio'
$AsioKey       = "HKLM:\SOFTWARE\ASIO\$DriverName"
$ClsidKey      = "HKLM:\SOFTWARE\Classes\CLSID\$DriverClsid"
$RunKey        = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$RunValue      = 'AudioRouterDev'
$VdjHome       = if (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA 'VirtualDJ')) { Join-Path $env:LOCALAPPDATA 'VirtualDJ' }
                 else { Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'VirtualDJ' }
# --- Reading the state --------------------------------------------------------
function Get-SwitchState {
    $run = Get-ItemProperty -LiteralPath $RunKey -Name $RunValue -ErrorAction SilentlyContinue
    $others = @()
    if (Test-Path -LiteralPath 'HKLM:\SOFTWARE\ASIO') {
        $others = Get-ChildItem -LiteralPath 'HKLM:\SOFTWARE\ASIO' |
            Where-Object { $_.PSChildName -ne $DriverName } |
            ForEach-Object { $_.PSChildName }
    }
    $apps = Get-Process -ErrorAction SilentlyContinue |
        Where-Object { $_.ProcessName -match '^(Ableton Live|virtualdj)' } |
        ForEach-Object { $_.ProcessName } | Sort-Object -Unique
    [pscustomobject]@{
        DriverListed   = Test-Path -LiteralPath $AsioKey
        DriverClass    = Test-Path -LiteralPath $ClsidKey
        RouterRunning  = [bool](Get-DevProcess $RouterProcess)
        OldSignInEntry = [bool]$run
        DriverBuilt    = Test-Path -LiteralPath $DriverDll
        RouterBuilt    = Test-Path -LiteralPath $RouterExe
        OtherAsio      = ($others -join ', ')
        AppsOpen       = ($apps -join ', ')
        Snapshot       = Test-Path -LiteralPath (Join-Path $StateDir 'before-on.json')
    }
}

function Test-AllOff($s) {
    -not ($s.DriverListed -or $s.DriverClass -or $s.RouterRunning -or $s.OldSignInEntry)
}
function Test-AllOn($s) {
    $s.DriverListed -and $s.DriverClass
}

function Show-State($s) {
    $word = if (Test-AllOff $s) { 'OFF (normal sound)' } elseif (Test-AllOn $s) { 'ON' } else { 'PARTLY ON' }
    "Hovercraft Audio dev switch: $word"
    $s | Format-List | Out-String -Width 200
}

# --- Admin-only steps, run in an elevated copy of this script ----------------
function Invoke-Elevated([string]$what) {
    $argLine = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" $what"
    $p = Start-Process -FilePath 'powershell.exe' -ArgumentList $argLine -Verb RunAs -Wait -PassThru -WindowStyle Hidden
    if ($p.ExitCode -ne 0) { throw "The admin step '$what' failed (exit $($p.ExitCode))." }
}

function Register-Driver {
    # (New-Item has no -LiteralPath; it takes no wildcards in -Path.)
    New-Item -Path $ClsidKey -Force | Out-Null
    Set-Item -LiteralPath $ClsidKey -Value $DriverName
    $inproc = Join-Path $ClsidKey 'InprocServer32'
    New-Item -Path $inproc -Force | Out-Null
    Set-Item -LiteralPath $inproc -Value $DriverDll
    New-ItemProperty -LiteralPath $inproc -Name 'ThreadingModel' -Value 'Apartment' -PropertyType String -Force | Out-Null
    New-Item -Path $AsioKey -Force | Out-Null
    New-ItemProperty -LiteralPath $AsioKey -Name 'CLSID' -Value $DriverClsid -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $AsioKey -Name 'Description' -Value $DriverName -PropertyType String -Force | Out-Null
}

function Unregister-Driver {
    # Only our own two keys, by their exact names.
    if (Test-Path -LiteralPath $AsioKey)  { Remove-Item -LiteralPath $AsioKey -Recurse -Force }
    if (Test-Path -LiteralPath $OldAsioKey) { Remove-Item -LiteralPath $OldAsioKey -Recurse -Force }
    if (Test-Path -LiteralPath $ClsidKey) { Remove-Item -LiteralPath $ClsidKey -Recurse -Force }
}

# --- Copies of the apps' settings, taken once before the first "on" ----------
function Save-Snapshot {
    $file = Join-Path $StateDir 'before-on.json'
    if (Test-Path -LiteralPath $file) { return }
    New-Item -ItemType Directory -Path $StateDir -Force | Out-Null
    $copies = Join-Path $StateDir 'settings-copies'
    New-Item -ItemType Directory -Path $copies -Force | Out-Null
    $kept = @()
    Get-ChildItem -LiteralPath (Join-Path $env:APPDATA 'Ableton') -Directory -Filter 'Live *' -ErrorAction SilentlyContinue | ForEach-Object {
        $cfg = Join-Path $_.FullName 'Preferences\Preferences.cfg'
        if (Test-Path -LiteralPath $cfg) {
            Copy-Item -LiteralPath $cfg -Destination (Join-Path $copies ("{0} Preferences.cfg" -f $_.Name)) -Force
            $kept += $cfg
        }
    }

    $vdj = Join-Path $VdjHome 'settings.xml'
    if (Test-Path -LiteralPath $vdj) {
        Copy-Item -LiteralPath $vdj -Destination (Join-Path $copies 'VirtualDJ settings.xml') -Force
        $kept += $vdj
    }
    $before = Get-SwitchState
    [pscustomobject]@{
        taken      = (Get-Date).ToString('s')
        otherAsio  = $before.OtherAsio
        copiedFrom = $kept
    } | ConvertTo-Json | Set-Content -LiteralPath $file -Encoding UTF8
}

# Only the dev build's own processes: an installed Hovercraft Audio (same exe
# names, in Program Files) is never touched.
function Get-DevProcess([string[]]$names) {
    Get-Process -Name $names -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Bin, [StringComparison]::OrdinalIgnoreCase) }
}

function Switch-Off {
    Get-DevProcess $RouterProcess | Stop-Process -Force
    # Older "on"s started the router at sign-in; the router now starts only from its window.
    if (Get-ItemProperty -LiteralPath $RunKey -Name $RunValue -ErrorAction SilentlyContinue) {
        Remove-ItemProperty -LiteralPath $RunKey -Name $RunValue
    }
    $s = Get-SwitchState
    if ($s.DriverListed -or $s.DriverClass) { Invoke-Elevated 'unregister' }
    $s = Get-SwitchState
    # Printed to the screen, not returned: the caller tests only the true/false.
    Show-State $s | Out-Host
    if ($s.AppsOpen) {
        "Open now: $($s.AppsOpen). If one of them was on '$DriverName', pick its old driver in its audio settings." | Out-Host
    }
    return [bool](Test-AllOff $s)
}

# --- The actions ----------------------------------------------------------------
switch ($Action) {
    'register'    { Register-Driver; exit 0 }
    'unregister'  { Unregister-Driver; exit 0 }

    'status' {
        Show-State (Get-SwitchState)
        exit 0
    }

    'off' {
        if (Switch-Off) { exit 0 } else { exit 1 }
    }

    'on' {
        if (-not (Test-Path -LiteralPath $DriverDll) -or -not (Test-Path -LiteralPath $RouterExe)) {
            "Not built yet: need $DriverDll and $RouterExe. Nothing was changed."
            exit 1
        }
        Save-Snapshot
        $s = Get-SwitchState
        if (-not ($s.DriverListed -and $s.DriverClass)) { Invoke-Elevated 'register' }
        $s = Get-SwitchState
        Show-State $s
        "Hovercraft Audio starts from its window: $GuiExe (it puts the router by the clock)."
        "Until then, apps on '$DriverName' play straight to the device in $(Join-Path $StateDir 'router\device.txt')."
        if (Test-AllOn $s) { exit 0 } else { exit 1 }
    }

    'remove' {
        if (-not (Switch-Off)) { 'Could not switch off fully; nothing was deleted.'; exit 1 }
        Get-DevProcess 'ar_test_host', 'hovercraft_audio_gui' | Stop-Process -Force
        foreach ($d in 'build', '.tools', 'third_party\downloads', '.dev-state') {
            $p = Join-Path $Root $d
            if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force; "deleted $p" }
        }
        if ($Source) {
            Set-Location -LiteralPath (Split-Path -Parent $Root)
            Remove-Item -LiteralPath $Root -Recurse -Force
            "deleted $Root"
        }
        'Nothing of Hovercraft Audio is left on this PC' + $(if ($Source) { '.' } else { ' but its source files.' })
        exit 0
    }
}
