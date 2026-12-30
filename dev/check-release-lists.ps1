<#
.SYNOPSIS
  Checks dev\release-lists.ps1 (what dev\release.ps1 does with the Update
  server's lists of setups) on a made-up list. Prints one line for each thing
  that is wrong; nothing when all is right. The suite runs it.

.DESCRIPTION
  The owner, 2026-12-29: the 1.2.2 test build was stored under the name its
  published file would get, so anyone who guessed that name could download a
  version that was not out. A test setup now gets a name nobody can guess; a
  published one its plain name; -Publish takes only the very file that was
  tested, and takes its test line out.
#>
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release-lists.ps1')

$wrong = @()
function Expect([string]$what, [bool]$ok, [string]$detail = '') { if (-not $ok) { $script:wrong += "$what $detail".Trim() } }
function Refused([scriptblock]$run, [string]$like) {
    try { & $run | Out-Null; return $false } catch { return "$_" -like "*$like*" }
}

$files = 'https://harmony-plus.samzpaul.workers.dev/files/'
$shaA = 'a' * 64; $shaB = 'b' * 64
$text = @"
export const DOWNLOAD_HOSTS = ["harmony-plus.samzpaul.workers.dev"] as const;
export const DOWNLOADS: Record<string, readonly Download[]> = {
  // Hovercraft Audio: free, open
  // source, Windows only.
  "hovercraft-audio": [
    { version: "1.0.0", url: "${files}hovercraft-audio/HovercraftAudio-Setup-1.0.0.exe", sha256: "$shaA", size: 100 },
  ],
};
export const TEST_DOWNLOADS: Record<string, readonly Download[]> = {
  "hovercraft-audio": [
  ],
};
"@ -replace "`r`n", "`n"

# The lists as they are.
$out = @(Get-SetupEntries $text 'DOWNLOADS')
Expect 'one published setup is read' ($out.Count -eq 1 -and $out[0].version -eq '1.0.0' -and $out[0].sha256 -eq $shaA -and $out[0].size -eq 100)
Expect 'an empty test list is read as empty' (@(Get-SetupEntries $text 'TEST_DOWNLOADS').Count -eq 0)

# -Test: a name nobody can guess, another one each time.
$plan = Get-ReleasePlan $text 'test' '1.1.0' $shaB 200 $files
$name = $plan.url.Substring("${files}hovercraft-audio/".Length)
Expect 'a test setup gets a name with 16 random hex digits' ($name -match '^HovercraftAudio-Setup-1\.1\.0-test-[0-9a-f]{16}\.exe$') $name
Expect 'a test setup does not get the plain name' ($name -ne 'HovercraftAudio-Setup-1.1.0.exe')
Expect 'the name is one the programs take (letters, digits, . _ + -, at most 100)' ($name -match '^[A-Za-z0-9][A-Za-z0-9._+-]{0,99}$') $name
Expect 'a new test is not listed and not tested yet' (-not $plan.listed -and -not $plan.tested)
$again = Get-ReleasePlan $text 'test' '1.1.0' $shaB 200 $files
Expect 'two test setups never get the same name' ($again.url -ne $plan.url)

# Its line goes into the test list only.
$withTest = Add-SetupLine $text 'TEST_DOWNLOADS' (Format-SetupLine '1.1.0' $plan.url $shaB 200)
$tests = @(Get-SetupEntries $withTest 'TEST_DOWNLOADS')
Expect 'the test line is in TEST_DOWNLOADS' ($tests.Count -eq 1 -and $tests[0].url -eq $plan.url -and $tests[0].size -eq 200)
Expect 'DOWNLOADS is as it was' (@(Get-SetupEntries $withTest 'DOWNLOADS').Count -eq 1)

# -Test again (a run that broke off): the same name, kept.
$kept = Get-ReleasePlan $withTest 'test' '1.1.0' $shaB 200 $files
Expect '-Test again keeps the name it has' ($kept.url -eq $plan.url -and $kept.listed -and $kept.tested)

# The same number with another file is refused, in both ways.
Expect '-Test of another file under a number in the test list is refused' (Refused { Get-ReleasePlan $withTest 'test' '1.1.0' $shaA 200 $files } 'another file')
Expect '-Publish of another file than the tested one is refused' (Refused { Get-ReleasePlan $withTest 'publish' '1.1.0' $shaA 200 $files } 'another file')
Expect '-Publish of a file of another size is refused' (Refused { Get-ReleasePlan $withTest 'publish' '1.1.0' $shaB 201 $files } 'another file')
Expect '-Publish of a setup never tested is refused' (Refused { Get-ReleasePlan $text 'publish' '1.1.0' $shaB 200 $files } 'not the one tested')
Expect '-Test of a published version is refused' (Refused { Get-ReleasePlan $text 'test' '1.0.0' $shaA 100 $files } 'published already')

# -Publish of the tested file: its plain name, the test line out.
$pub = Get-ReleasePlan $withTest 'publish' '1.1.0' $shaB 200 $files
Expect 'a published setup gets its plain name' ($pub.url -eq "${files}hovercraft-audio/HovercraftAudio-Setup-1.1.0.exe") $pub.url
Expect '-Publish knows the test address of the tested file' ($pub.tested -and -not $pub.listed -and $pub.testUrl -eq $plan.url)
$published = Remove-SetupLine (Add-SetupLine $withTest 'DOWNLOADS' (Format-SetupLine '1.1.0' $pub.url $shaB 200)) 'TEST_DOWNLOADS' '1.1.0'
$out = @(Get-SetupEntries $published 'DOWNLOADS')
Expect 'the published line is last in DOWNLOADS, the older one kept' ($out.Count -eq 2 -and $out[0].version -eq '1.0.0' -and $out[1].version -eq '1.1.0' -and $out[1].url -eq $pub.url)
Expect 'the test line is out after -Publish' (@(Get-SetupEntries $published 'TEST_DOWNLOADS').Count -eq 0)
Expect 'the test address is nowhere in the lists after -Publish' (-not $published.Contains($plan.url))
Expect 'the empty test list keeps its shape' ($published -match '"hovercraft-audio": \[\n  \],\n\};\s*$')

# -Publish again (a run that broke off after the line): kept, no test line needed.
$rerun = Get-ReleasePlan $published 'publish' '1.1.0' $shaB 200 $files
Expect '-Publish again keeps the line that is there' ($rerun.listed -and -not $rerun.tested -and $rerun.url -eq $pub.url)

# Taking a line out leaves the others.
$two = Add-SetupLine $withTest 'TEST_DOWNLOADS' (Format-SetupLine '1.2.0' "${files}hovercraft-audio/HovercraftAudio-Setup-1.2.0-test-0123456789abcdef.exe" $shaA 300)
$one = @(Get-SetupEntries (Remove-SetupLine $two 'TEST_DOWNLOADS' '1.1.0') 'TEST_DOWNLOADS')
Expect 'one line taken out leaves the other' ($one.Count -eq 1 -and $one[0].version -eq '1.2.0')
Expect 'taking out a version that is not there changes nothing' ((Remove-SetupLine $two 'TEST_DOWNLOADS' '9.9.9') -eq $two)

$wrong
