# Draws the application icon and the small interface images into resources\.
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot '..\resources'

function New-AppBitmap([int]$s) {
    $b = New-Object Drawing.Bitmap $s, $s
    $g = [Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = 'AntiAlias'
    $u = $s / 32.0
    # Four viewfinder corners around a record dot, on a dark rounded tile.
    $r = 7 * $u
    $p = New-Object Drawing.Drawing2D.GraphicsPath
    $p.AddArc(0, 0, 2 * $r, 2 * $r, 180, 90); $p.AddArc($s - 2 * $r - 0.5, 0, 2 * $r, 2 * $r, 270, 90)
    $p.AddArc($s - 2 * $r - 0.5, $s - 2 * $r - 0.5, 2 * $r, 2 * $r, 0, 90); $p.AddArc(0, $s - 2 * $r - 0.5, 2 * $r, 2 * $r, 90, 90)
    $p.CloseFigure()
    $g.FillPath((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(255, 29, 26, 40))), $p)
    $c = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(255, 155, 130, 246))
    $t = 2.6 * $u; $l = 7 * $u; $m = 6 * $u; $e = $s - $m
    foreach ($q in @(@($m, $m, $l, $t), @($m, $m, $t, $l), @(($e - $l), $m, $l, $t), @(($e - $t), $m, $t, $l),
                     @($m, ($e - $t), $l, $t), @($m, ($e - $l), $t, $l), @(($e - $l), ($e - $t), $l, $t), @(($e - $t), ($e - $l), $t, $l))) {
        $g.FillRectangle($c, [single]$q[0], [single]$q[1], [single]$q[2], [single]$q[3])
    }
    $d = 9 * $u
    $g.FillEllipse((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(255, 240, 72, 79))), [single](($s - $d) / 2), [single](($s - $d) / 2), [single]$d, [single]$d)
    $g.Dispose()
    $b
}

$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$images = foreach ($s in $sizes) {
    $ms = New-Object IO.MemoryStream
    (New-AppBitmap $s).Save($ms, [Drawing.Imaging.ImageFormat]::Png)
    , $ms.ToArray()
}
$file = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter $file
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $w.Write([byte]($sizes[$i] % 256)); $w.Write([byte]($sizes[$i] % 256)); $w.Write([uint16]0)
    $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$images[$i].Length); $w.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($i in $images) { $w.Write($i) }
[IO.File]::WriteAllBytes((Join-Path $out 'pixelcapture.ico'), $file.ToArray())
(New-AppBitmap 256).Save((Join-Path $out 'pixelcapture.png'), [Drawing.Imaging.ImageFormat]::Png)

foreach ($k in 1, 2) {
    $b = New-Object Drawing.Bitmap (12 * $k), (12 * $k)
    $g = [Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = 'AntiAlias'
    $pen = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(255, 156, 152, 171)), (1.4 * $k)
    $pen.StartCap = $pen.EndCap = 'Round'
    $g.DrawLines($pen, [Drawing.PointF[]]@((New-Object Drawing.PointF (2.5 * $k), (4.5 * $k)), (New-Object Drawing.PointF (6 * $k), (8 * $k)), (New-Object Drawing.PointF (9.5 * $k), (4.5 * $k))))
    $g.Dispose()
    $b.Save((Join-Path $out ("chevron-down" + $(if ($k -eq 2) { '@2x' }) + '.png')), [Drawing.Imaging.ImageFormat]::Png)
}
