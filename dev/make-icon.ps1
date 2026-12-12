<#
.SYNOPSIS
  Draws Hovercraft Audio's icon (res\hovercraft_audio.ico): a dark tile with a pink
  cable between two cyan ports, in Harmony+'s Slate . Pink colours.
  Run again only to change the icon; the .ico is kept in git.
#>
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$Root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $Root 'res\hovercraft_audio.ico'
New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null

function Draw([int]$s) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([System.Drawing.Color]::Transparent)
    $r = [single]($s * 0.22)
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $w = [single]($s - 1)
    $path.AddArc(0, 0, $r * 2, $r * 2, 180, 90)
    $path.AddArc($w - $r * 2, 0, $r * 2, $r * 2, 270, 90)
    $path.AddArc($w - $r * 2, $w - $r * 2, $r * 2, $r * 2, 0, 90)
    $path.AddArc(0, $w - $r * 2, $r * 2, $r * 2, 90, 90)
    $path.CloseFigure()
    $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 0x23, 0x23, 0x23))), $path)
    $edge = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 0x4a, 0x4a, 0x56)), ([Math]::Max(1, $s / 32))
    $g.DrawPath($edge, $path)
    # The cable: from the left port (upper) to the right port (lower).
    $a = New-Object System.Drawing.PointF ([single]($s * 0.27)), ([single]($s * 0.36))
    $b = New-Object System.Drawing.PointF ([single]($s * 0.73)), ([single]($s * 0.64))
    $c1 = New-Object System.Drawing.PointF ([single]($s * 0.62)), ([single]($s * 0.36))
    $c2 = New-Object System.Drawing.PointF ([single]($s * 0.38)), ([single]($s * 0.64))
    $pink = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(255, 0xf8, 0xb6, 0xd3)), ([single][Math]::Max(1.6, $s * 0.10))
    $pink.StartCap = 'Round'; $pink.EndCap = 'Round'
    $g.DrawBezier($pink, $a, $c1, $c2, $b)
    $d = [single]($s * 0.2)
    $cyan = New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 0x48, 0xe4, 0xf6))
    $g.FillEllipse($cyan, $a.X - $d / 2, $a.Y - $d / 2, $d, $d)
    $g.FillEllipse($cyan, $b.X - $d / 2, $b.Y - $d / 2, $d, $d)
    $g.Dispose()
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
