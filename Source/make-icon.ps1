# app.ico: the Fluent "PC on the internet" glyph (EC27) in dark brown on a Windows Gold-to-Orange rounded square, PNG frames 16..256 px.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$font = 'Segoe Fluent Icons'
if (-not ((New-Object System.Drawing.Text.InstalledFontCollection).Families.Name -contains $font)) { $font = 'Segoe MDL2 Assets' }
$sizes = 16, 20, 24, 32, 40, 48, 64, 256
$frames = foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap($s, $s, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'; $g.PixelOffsetMode = 'HighQuality'
    $g.Clear([System.Drawing.Color]::Transparent)
    $m = [math]::Max(0.5, $s * 0.03); $r = $s * 0.22; $w = $s - 2 * $m
    $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddArc($m, $m, 2 * $r, 2 * $r, 180, 90); $p.AddArc($m + $w - 2 * $r, $m, 2 * $r, 2 * $r, 270, 90)
    $p.AddArc($m + $w - 2 * $r, $m + $w - 2 * $r, 2 * $r, 2 * $r, 0, 90); $p.AddArc($m, $m + $w - 2 * $r, 2 * $r, 2 * $r, 90, 90)
    $p.CloseFigure()
    $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush((New-Object System.Drawing.PointF(0, 0)), (New-Object System.Drawing.PointF(0, $s)),
        [System.Drawing.Color]::FromArgb(255, 255, 185, 0), [System.Drawing.Color]::FromArgb(255, 247, 99, 12))
    $g.FillPath($br, $p)
    $f = New-Object System.Drawing.Font($font, [single]($s * 0.56), [System.Drawing.FontStyle]::Regular, [System.Drawing.GraphicsUnit]::Pixel)
    $sf = New-Object System.Drawing.StringFormat; $sf.Alignment = 'Center'; $sf.LineAlignment = 'Center'
    $gb = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 38, 26, 8))
    $g.DrawString([string][char]0xEC27, $f, $gb, (New-Object System.Drawing.RectangleF(0, ($s * 0.02), $s, $s)), $sf)
    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    , @($s, $ms.ToArray())
}
$out = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($out)
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$frames.Count)
$off = 6 + 16 * $frames.Count
foreach ($fr in $frames) {
    $s = $fr[0]; $d = $fr[1]
    $bw.Write([byte]($s % 256)); $bw.Write([byte]($s % 256)); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]$d.Length); $bw.Write([uint32]$off)
    $off += $d.Length
}
foreach ($fr in $frames) { $bw.Write([byte[]]$fr[1]) }
[System.IO.File]::WriteAllBytes("$PSScriptRoot\app.ico", $out.ToArray())
"app.ico: $($frames.Count) frames"
