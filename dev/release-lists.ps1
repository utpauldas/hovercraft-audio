<#
.SYNOPSIS
  The Update server's lists of Hovercraft Audio's setups (harmony-update-server\
  src\versions.ts: DOWNLOADS and TEST_DOWNLOADS), read and changed as text.
  Used by dev\release.ps1 (dot-sourced); checked by dev\check-release-lists.ps1,
  which the suite runs.

.DESCRIPTION
  A published setup is stored and listed under its plain name,
  HovercraftAudio-Setup-<version>.exe. A test setup, offered to the owner's
  test computers only, is stored under a name nobody can guess:
  HovercraftAudio-Setup-<version>-test-<16 random hex digits>.exe (the owner,
  2026-12-29: "a version that is not published must not be downloadable"; the
  1.2.2 test build had the plain name, and anyone who guessed it got the file).
  The programs do not mind the name: they keep the download under a name of
  their own, made of the version.
#>

# One line of a list, as release.ps1 writes it.
$script:SetupEntryPattern = '\{ version: "(?<version>[^"]+)", url: "(?<url>[^"]+)", sha256: "(?<sha256>[0-9a-f]{64})", size: (?<size>\d+) \},'

function Format-SetupLine([string]$version, [string]$url, [string]$sha256, [int64]$size) {
    return "    { version: `"$version`", url: `"$url`", sha256: `"$sha256`", size: $size },"
}

# What stands between the [ and the ] of Hovercraft Audio's list (a regex group:
# .Value, .Index and .Length in the text).
function Get-SetupList([string]$text, [string]$list) {
    $m = [regex]::Match($text, "export const $list[^=]*=\s*\{(?:\s*//[^\n]*)*\s*`"hovercraft-audio`": \[(?<inside>[^\]]*)\]")
    if (-not $m.Success) { throw "versions.ts has no `"hovercraft-audio`" list in $list." }
    return $m.Groups['inside']
}

# The setups in a list: version, url, sha256, size.
function Get-SetupEntries([string]$text, [string]$list) {
    $inside = (Get-SetupList $text $list).Value
    foreach ($m in [regex]::Matches($inside, $script:SetupEntryPattern)) {
        [pscustomobject]@{
            version = $m.Groups['version'].Value
            url     = $m.Groups['url'].Value
            sha256  = $m.Groups['sha256'].Value
            size    = [int64]$m.Groups['size'].Value
        }
    }
}

# The text with the line added at the end of the list.
function Add-SetupLine([string]$text, [string]$list, [string]$line) {
    $g = Get-SetupList $text $list
    $inside = $g.Value.TrimEnd()
    $newInside = if ($inside.Trim()) { "$inside`n$line`n  " } else { "`n$line`n  " }
    return $text.Substring(0, $g.Index) + $newInside + $text.Substring($g.Index + $g.Length)
}

# The text without that version's line in the list (the same text when it has none).
function Remove-SetupLine([string]$text, [string]$list, [string]$version) {
    $g = Get-SetupList $text $list
    $newInside = [regex]::Replace($g.Value, "[ \t]*\{ version: `"$([regex]::Escape($version))`",[^\n]*\},[ \t]*\r?\n?", '')
    if (-not $newInside.Trim()) { $newInside = "`n  " }
    return $text.Substring(0, $g.Index) + $newInside + $text.Substring($g.Index + $g.Length)
}

# A test setup's file name: the version, then 16 hex digits nobody can guess.
function New-TestSetupName([string]$version) {
    $bytes = New-Object byte[] 8
    $rng = [Security.Cryptography.RandomNumberGenerator]::Create()
    try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
    return "HovercraftAudio-Setup-$version-test-$(-join ($bytes | ForEach-Object { $_.ToString('x2') })).exe"
}

# The plan of a -Test or -Publish for this file: what its address is, whether its
# line is in its list already, and whether it was tested. Throws with the reason
# when it may not go out.
#   mode: 'test' or 'publish'. filesUrl: https://.../files/ .
#   Returns: url, listed (its line is there already), tested (its test line is
#   there), testUrl (the address the test computers got it from, or '').
function Get-ReleasePlan([string]$text, [string]$mode, [string]$version, [string]$sha256, [int64]$size, [string]$filesUrl) {
    $plain = "${filesUrl}hovercraft-audio/HovercraftAudio-Setup-$version.exe"
    $inTests = @(Get-SetupEntries $text 'TEST_DOWNLOADS' | Where-Object { $_.version -eq $version })
    $inOut = @(Get-SetupEntries $text 'DOWNLOADS' | Where-Object { $_.version -eq $version })
    # A version is one file: the same number with another file is refused.
    foreach ($e in $inTests + $inOut) {
        if ($e.sha256 -ne $sha256 -or $e.size -ne $size) {
            throw "$version is in the Update server's lists already, with another file: nothing was sent. (For a test build made again under the same number: take its line out of TEST_DOWNLOADS, publish the server, delete its file from the store, then run this again.)"
        }
    }
    $tested = $inTests.Count -gt 0
    $testUrl = if ($tested) { $inTests[0].url } else { '' }
    if ($mode -eq 'test') {
        if ($inOut.Count) { throw "$version is published already: nothing was sent." }
        $url = if ($tested) { $testUrl } else { "${filesUrl}hovercraft-audio/$(New-TestSetupName $version)" }
        return [pscustomobject]@{ url = $url; listed = $tested; tested = $tested; testUrl = $testUrl }
    }
    $listed = $inOut.Count -gt 0
    if ($listed -and $inOut[0].url -ne $plain) { throw "$version is in DOWNLOADS under another address than $plain`: nothing was sent." }
    # -Publish sends only the very file that was tested on the test computers
    # (1.0.0 bug round, 2026-12-13): its version, fingerprint and size are in
    # TEST_DOWNLOADS, or (this run again) in DOWNLOADS already.
    if (-not $listed -and -not $tested) {
        throw "This setup is not the one tested: no line of $version with its fingerprint is in TEST_DOWNLOADS (try it first with -Test, on the very same file). Nothing was sent."
    }
    return [pscustomobject]@{ url = $plain; listed = $listed; tested = $tested; testUrl = $testUrl }
}
