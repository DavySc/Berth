# Renders the two SVGs into berth.ico, with nothing but what Windows has:
#   powershell -ExecutionPolicy Bypass -File res\make.ps1
# Understands only what those files use: rect with rx, and path with M, C, L, Z.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$here = $PSScriptRoot

function ConvertTo-Color($hex) { [Drawing.ColorTranslator]::FromHtml($hex) }

function New-Fill($svg, $fill) {
  if ($fill -notmatch '^url\(#(.+)\)$') { return New-Object Drawing.SolidBrush (ConvertTo-Color $fill) }
  $g = $svg.svg.linearGradient | Where-Object id -eq $Matches[1]
  $a = New-Object Drawing.PointF ([float]$g.x1), ([float]$g.y1)
  $b = New-Object Drawing.PointF ([float]$g.x2), ([float]$g.y2)
  $brush = New-Object Drawing.Drawing2D.LinearGradientBrush $a, $b, (ConvertTo-Color $g.stop[0].'stop-color'), (ConvertTo-Color $g.stop[1].'stop-color')
  $brush.WrapMode = 'TileFlipXY'
  $brush
}

function New-RoundRect([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
  $p = New-Object Drawing.Drawing2D.GraphicsPath
  $d = 2 * $r
  $p.AddArc($x, $y, $d, $d, 180, 90)
  $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
  $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
  $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
  $p.CloseFigure()
  $p
}

function New-PathFrom($d) {
  $p = New-Object Drawing.Drawing2D.GraphicsPath
  $t = [regex]::Matches($d, '[MCLZ]|-?\d+(\.\d+)?') | ForEach-Object Value
  $i = 0; $x = 0.0; $y = 0.0
  while ($i -lt $t.Count) {
    switch ($t[$i]) {
      'M' { $x = [float]$t[$i+1]; $y = [float]$t[$i+2]; $p.StartFigure(); $i += 3 }
      'C' {
        $p.AddBezier($x, $y, [float]$t[$i+1], [float]$t[$i+2], [float]$t[$i+3], [float]$t[$i+4], [float]$t[$i+5], [float]$t[$i+6])
        $x = [float]$t[$i+5]; $y = [float]$t[$i+6]; $i += 7
      }
      'L' { $p.AddLine($x, $y, [float]$t[$i+1], [float]$t[$i+2]); $x = [float]$t[$i+1]; $y = [float]$t[$i+2]; $i += 3 }
      'Z' { $p.CloseFigure(); $i++ }
      default { throw "unsupported path data: $($t[$i])" }
    }
  }
  $p
}

function New-Picture($file, [int]$size) {
  [xml]$svg = Get-Content -Raw (Join-Path $here $file)
  # drawn four times too large, then scaled down: smoother than GDI+ alone
  $big = New-Object Drawing.Bitmap (4 * $size), (4 * $size)
  $g = [Drawing.Graphics]::FromImage($big)
  $g.SmoothingMode = 'AntiAlias'
  $g.PixelOffsetMode = 'HighQuality'
  $g.ScaleTransform(4 * $size / 256, 4 * $size / 256)
  $r = $svg.svg.rect
  $g.FillPath((New-Fill $svg $r.fill), (New-RoundRect $r.x $r.y $r.width $r.height $r.rx))
  $group = $svg.svg.g
  foreach ($path in $group.path) { $g.FillPath((New-Fill $svg $path.fill), (New-PathFrom $path.d)) }
  $g.Dispose()
  $small = New-Object Drawing.Bitmap $size, $size
  $g = [Drawing.Graphics]::FromImage($small)
  $g.InterpolationMode = 'HighQualityBicubic'
  $g.PixelOffsetMode = 'HighQuality'
  $g.DrawImage($big, 0, 0, $size, $size)
  $g.Dispose(); $big.Dispose()
  $small
}

# An .ico image the way every tool can read it: below 256 pixels a plain bitmap
# (header, BGRA rows bottom up, then an empty 1-bit mask), at 256 a PNG.
function Get-IconImage($bmp) {
  $stream = New-Object IO.MemoryStream
  if ($bmp.Width -ge 256) { $bmp.Save($stream, [Drawing.Imaging.ImageFormat]::Png); return , $stream.ToArray() }
  $n = $bmp.Width
  $w = New-Object IO.BinaryWriter $stream
  $w.Write([uint32]40); $w.Write([int32]$n); $w.Write([int32](2 * $n)) # colors and mask
  $w.Write([uint16]1); $w.Write([uint16]32)
  foreach ($zero in 1..6) { $w.Write([uint32]0) }
  for ($y = $n - 1; $y -ge 0; $y--) { for ($x = 0; $x -lt $n; $x++) { $w.Write([int32]$bmp.GetPixel($x, $y).ToArgb()) } }
  $w.Write((New-Object byte[] ($n * 4 * [Math]::Ceiling($n / 32))))
  , $stream.ToArray()
}

# the small sizes have their own drawing: fewer, bolder shapes
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$images = foreach ($size in $sizes) {
  $file = if ($size -le 32) { 'berth-small.svg' } else { 'berth.svg' }
  $bmp = New-Picture $file $size
  $data = Get-IconImage $bmp
  $bmp.Dispose()
  , $data
}

# .ico: a header, one 16 byte entry per image, then the images
$out = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter $out
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
  $w.Write([byte]($sizes[$i] % 256)); $w.Write([byte]($sizes[$i] % 256))
  $w.Write([byte]0); $w.Write([byte]0); $w.Write([uint16]1); $w.Write([uint16]32)
  $w.Write([uint32]$images[$i].Length); $w.Write([uint32]$offset)
  $offset += $images[$i].Length
}
foreach ($image in $images) { $w.Write($image) }
[IO.File]::WriteAllBytes((Join-Path $here 'berth.ico'), $out.ToArray())
"wrote berth.ico ($($sizes -join ', '))"
