<#
.SYNOPSIS
  Draws Hovercraft Audio's icon (res\hovercraft_audio.ico): the smiling hovercraft
  on the sea of hovercraftaudio.com, light on a dark tile, the same shapes and
  colours as the website's (the owner, 2026-12-20: the site's logo is the logo).
  Small sizes are drawn with fewer details, so they stay clear by the clock.
  Run again only to change the icon; the .ico is kept in git.

  -Png <file> -Size <n>: writes one picture instead (for web pages that ask for a logo).
#>
param([string]$Png, [int]$Size = 512)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$Root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $Root 'res\hovercraft_audio.ico'

# The website's drawing lives in a box of 150 x 112 (hull x 20..132, y 46..76; dome up to
# y 22; sea around y 92). Drawn large here, then made small, for smooth edges.
function Draw([int]$s) {
    $k = if ($s -ge 256) { 2 } else { 8 }          # times larger while drawing
    $n = $s * $k
    $big = New-Object System.Drawing.Bitmap $n, $n, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($big)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)
    $tile = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 0x1d, 0x1d, 0x22))
    $ink = [System.Drawing.Color]::FromArgb(255, 0xf1, 0xf1, 0xf3)
    $r = [single]($n * 14 / 64)
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc(0, 0, $r * 2, $r * 2, 180, 90); $path.AddArc($n - $r * 2, 0, $r * 2, $r * 2, 270, 90)
    $path.AddArc($n - $r * 2, $n - $r * 2, $r * 2, $r * 2, 0, 90); $path.AddArc(0, $n - $r * 2, $r * 2, $r * 2, 90, 90)
    $path.CloseFigure(); $g.FillPath($tile, $path)

    $tiny = $s -le 24
    $wide = if ($tiny) { 0.90 } else { 0.8125 }    # how much of the tile the craft takes
    $line = if ($s -le 16) { 9.5 } elseif ($tiny) { 11 } elseif ($s -le 40) { 9.5 } else { 9 }
    $z = $n * $wide / 132                          # one unit of the drawing, in points
    $g.TranslateTransform([single]($n / 2 - 76 * $z), [single]($n / 2 - 59 * $z)); $g.ScaleTransform([single]$z, [single]$z)
    $pen = New-Object System.Drawing.Pen $ink, ([single]$line); $pen.StartCap = 'Round'; $pen.EndCap = 'Round'; $pen.LineJoin = 'Round'
    $brush = New-Object System.Drawing.SolidBrush $ink
    function Pt($x, $y) { New-Object System.Drawing.PointF ([single]$x), ([single]$y) }
    function Curve($p) {   # SVG's Q (one handle) as a Bezier with two; $p: x y, then pairs of handle and end
        $c = New-Object System.Drawing.Drawing2D.GraphicsPath; $x0 = $p[0]; $y0 = $p[1]
        for ($i = 2; $i -lt $p.Count; $i += 4) {
            $hx = $p[$i]; $hy = $p[$i + 1]; $x = $p[$i + 2]; $y = $p[$i + 3]
            $c.AddBezier((Pt $x0 $y0), (Pt ($x0 + 2 / 3 * ($hx - $x0)) ($y0 + 2 / 3 * ($hy - $y0))), (Pt ($x + 2 / 3 * ($hx - $x)) ($y + 2 / 3 * ($hy - $y))), (Pt $x $y))
            $x0 = $x; $y0 = $y
        }
        $c
    }
    $g.DrawPath($pen, (Curve @(48, 46, 52, 22, 76, 22, 100, 22, 104, 46)))   # dome
    $hull = New-Object System.Drawing.Drawing2D.GraphicsPath
    $hull.AddArc(20, 46, 30, 30, 90, 180); $hull.AddArc(102, 46, 30, 30, 270, 180); $hull.CloseFigure()
    if ($tiny) { $g.FillPath($brush, $hull) }                                # no room for the smile: a solid hull
    $g.DrawPath($pen, $hull)
    if (-not $tiny) {
        foreach ($x in 66, 86) { $g.FillEllipse($brush, [single]($x - 5.5), [single](35 - 5.5), [single]11, [single]11) }
        $g.DrawPath($pen, (Curve @(64, 58, 76, 66, 88, 58)))                 # smile
    }
    # The sea: a sine with a wavelength of 40 (the website's favicon at rest).
    $amp = if ($tiny) { 5.5 } else { 4.2 }; $base = if ($s -le 16) { 99 } elseif ($tiny) { 97 } else { 92 }
    $sea = for ($x = 16; $x -le 134; $x += 2) { Pt $x ($base - $amp * [Math]::Sin(2 * [Math]::PI * ($x + 10) / 40)) }
    $g.DrawLines($pen, [System.Drawing.PointF[]]$sea)
    $g.Dispose()

    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.InterpolationMode = 'HighQualityBicubic'; $g.PixelOffsetMode = 'HighQuality'; $g.CompositingMode = 'SourceCopy'
    $edge = New-Object System.Drawing.Imaging.ImageAttributes; $edge.SetWrapMode('TileFlipXY')
    $g.DrawImage($big, (New-Object System.Drawing.Rectangle 0, 0, $s, $s), 0, 0, $n, $n, 'Pixel', $edge)
    $g.Dispose(); $big.Dispose()
    if ($Png) { $bmp.Save($Png, [System.Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose(); return }
    $ms = New-Object System.IO.MemoryStream
    if ($s -ge 256) {
        # The big size as PNG, as Windows expects.
        $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    } else {
        # Small sizes as plain 32-bit bitmaps (every reader knows these):
        # header, BGRA rows bottom-up, then an all-clear 1-bit mask.
        $bw = New-Object System.IO.BinaryWriter $ms
        $bw.Write([uint32]40); $bw.Write([int32]$s); $bw.Write([int32]($s * 2))
        $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]0)
        $bw.Write([uint32]0); $bw.Write([int32]0); $bw.Write([int32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        for ($y = $s - 1; $y -ge 0; $y--) {
            for ($x = 0; $x -lt $s; $x++) {
                $p = $bmp.GetPixel($x, $y)
                $bw.Write([byte]$p.B); $bw.Write([byte]$p.G); $bw.Write([byte]$p.R); $bw.Write([byte]$p.A)
            }
        }
        $maskRow = [int]([Math]::Ceiling($s / 32.0) * 4)
        $bw.Write((New-Object byte[] ($maskRow * $s)))
        $bw.Flush()
    }
    $bmp.Dispose()
    , $ms.ToArray()
}

if ($Png) { $Png = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Png); Draw $Size; "wrote $Png"; return }
$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$pngs = foreach ($s in $sizes) { , (Draw $s) }
$f = New-Object System.IO.MemoryStream
$w = New-Object System.IO.BinaryWriter $f
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]
    $w.Write([byte]($s % 256)); $w.Write([byte]($s % 256)); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32)
    $w.Write([uint32]$pngs[$i].Length); $w.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($p in $pngs) { $w.Write($p) }
$w.Flush()
[IO.File]::WriteAllBytes($out, $f.ToArray())
"wrote $out ($($f.Length) bytes)"
