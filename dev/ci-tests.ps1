<#
.SYNOPSIS
  Runs tests\run-tests.ps1 on GitHub's computers as an ordinary user.

  Everything there runs as administrator, and an elevated Hovercraft Audio
  refuses on purpose to update itself from an ordinary folder. People run it as
  themselves, so the tests do too: this makes a user without administrator
  rights on that throwaway computer, runs the tests as that user and gives back
  their output and exit code.

  Only for GitHub Actions (it makes a user account). On your own PC run
  tests\run-tests.ps1 itself.
#>
param([string]$AsUser)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Out  = Join-Path $Root '.dev-state\ci'

if ($AsUser) {
    # This part runs as the new user. The variables came from the administrator:
    # point the folders at this user's own.
    $code = 1
    try {
        $env:USERPROFILE  = [Environment]::GetFolderPath('UserProfile')
        $env:LOCALAPPDATA = [Environment]::GetFolderPath('LocalApplicationData')
        $env:APPDATA      = [Environment]::GetFolderPath('ApplicationData')
        $env:TEMP = $env:TMP = Join-Path $env:LOCALAPPDATA 'Temp'
        New-Item -ItemType Directory -Force $env:TEMP | Out-Null
        $me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
        "user: $env:USERPROFILE, administrator: $($me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator))"
        powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Root 'tests\run-tests.ps1')
        $code = $LASTEXITCODE
    } catch { "could not run the tests: $_" }
    [IO.File]::WriteAllText((Join-Path $Out 'exit.txt'), "$code")
    exit $code
}

if ($env:GITHUB_ACTIONS -ne 'true') { throw 'Only for GitHub Actions: on your own PC run tests\run-tests.ps1.' }

# A password nobody sees, for a user that is gone with this computer.
$bytes = New-Object byte[] 24
[Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
$pass = ConvertTo-SecureString ('aA1!' + [Convert]::ToBase64String($bytes)) -AsPlainText -Force
$user = New-LocalUser -Name 'hovercraft-test' -Password $pass -PasswordNeverExpires
Add-LocalGroupMember -SID 'S-1-5-32-545' -Member $user    # Users
New-Item -ItemType Directory -Force $Out | Out-Null
icacls.exe $Root /grant "*$($user.SID.Value):(OI)(CI)M" /Q | Out-Null
if ($LASTEXITCODE) { throw 'could not give the test user this folder' }

$log = Join-Path $Out 'tests.txt'; $err = Join-Path $Out 'errors.txt'; $exit = Join-Path $Out 'exit.txt'
$p = Start-Process powershell.exe -PassThru -LoadUserProfile -WorkingDirectory $Root `
    -Credential (New-Object Management.Automation.PSCredential("$env:COMPUTERNAME\hovercraft-test", $pass)) `
    -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -AsUser 1" `
    -RedirectStandardOutput $log -RedirectStandardError $err
$ended = $p.WaitForExit(20 * 60 * 1000)
if (Test-Path $log) { Get-Content $log }
if ((Test-Path $err) -and (Get-Item $err).Length) { '--- errors:'; Get-Content $err }
if (-not $ended) { throw 'the tests did not end within 20 minutes' }
if (-not (Test-Path $exit)) { throw 'the tests did not start' }
exit [int](Get-Content $exit -Raw)
