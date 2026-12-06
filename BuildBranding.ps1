param(
    [Parameter(Mandatory)]
    [string] $OutputDirectory
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

# Crop the blue mark out of the horizontal logo. A light tile keeps the dark
# portion of the mark visible in both light and dark Windows taskbars.
$colorLogo = [Drawing.Bitmap]::new((Join-Path $PSScriptRoot 'DexAura Geometric Tech Logo-1.png'))
$icon = [IO.BinaryWriter]::new([IO.File]::Create((Join-Path $OutputDirectory 'DexAura.ico')))
try {
    $sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
    $frames = foreach ($size in $sizes) {
        $bitmap = [Drawing.Bitmap]::new($size, $size)
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        $tile = [Drawing.Drawing2D.GraphicsPath]::new()
        $background = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(244, 248, 255))
        $png = [IO.MemoryStream]::new()
        try {
            $graphics.SmoothingMode = 'AntiAlias'
            $graphics.InterpolationMode = 'HighQualityBicubic'
            $graphics.PixelOffsetMode = 'HighQuality'
            $corner = [single]($size * 0.40)
            $far = $size - $corner
            $tile.AddArc(0, 0, $corner, $corner, 180, 90)
            $tile.AddArc($far, 0, $corner, $corner, 270, 90)
            $tile.AddArc($far, $far, $corner, $corner, 0, 90)
            $tile.AddArc(0, $far, $corner, $corner, 90, 90)
            $tile.CloseFigure()
            $graphics.FillPath($background, $tile)
            $graphics.DrawImage($colorLogo, [Drawing.Rectangle]::new(0, 0, $size, $size),
                177, 350, 337, 337, [Drawing.GraphicsUnit]::Pixel)
            $bitmap.Save($png, [Drawing.Imaging.ImageFormat]::Png)
            ,$png.ToArray()
        } finally {
            $png.Dispose()
            $background.Dispose()
            $tile.Dispose()
            $graphics.Dispose()
            $bitmap.Dispose()
        }
    }

    $icon.Write([uint16]0)
    $icon.Write([uint16]1)
    $icon.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $dimension = [byte]($sizes[$i] % 256)
        $icon.Write($dimension)
        $icon.Write($dimension)
        $icon.Write([uint16]0)
        $icon.Write([uint16]1)
        $icon.Write([uint16]32)
        $icon.Write([uint32]$frames[$i].Length)
        $icon.Write([uint32]$offset)
        $offset += $frames[$i].Length
    }
    foreach ($frame in $frames) {
        $icon.Write($frame)
    }
} finally {
    $icon.Dispose()
    $colorLogo.Dispose()
}

# Convert the monochrome wordmark's near-white paper background to an alpha
# mask so the dashboard can use its normal foreground color in every theme.
$width = 384
$height = 75
$monochrome = [Drawing.Bitmap]::new((Join-Path $PSScriptRoot 'DexAura Minimalist Monochrome Logo-2.png'))
$wordmark = [Drawing.Bitmap]::new($width, $height)
$graphics = [Drawing.Graphics]::FromImage($wordmark)
try {
    $graphics.InterpolationMode = 'HighQualityBicubic'
    $graphics.PixelOffsetMode = 'HighQuality'
    $graphics.DrawImage($monochrome, [Drawing.Rectangle]::new(0, 0, $width, $height),
        248, 204, 1668, 326, [Drawing.GraphicsUnit]::Pixel)
    $mask = [byte[]]::new($width * $height)
    for ($y = 0; $y -lt $height; $y++) {
        for ($x = 0; $x -lt $width; $x++) {
            $level = $wordmark.GetPixel($x, $y).G
            $alpha = (248.0 - $level) * 255 / (248 - 22)
            $mask[$y * $width + $x] = [byte][Math]::Max(0, [Math]::Min(255, $alpha))
        }
    }
    [IO.File]::WriteAllBytes((Join-Path $OutputDirectory 'DexAuraWordmark.a8'), $mask)
} finally {
    $graphics.Dispose()
    $wordmark.Dispose()
    $monochrome.Dispose()
}
