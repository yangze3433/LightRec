# Vector artwork rasterized at build time. The EXE contains all icon sizes.
Add-Type -AssemblyName System.Drawing
function New-RecorderIcon([string] $Name, [string] $Color) {
    $sizes = @(16,20,24,32,40,48,64,128,256)
    $images = foreach ($n in $sizes) {
        $bmp = [Drawing.Bitmap]::new($n, $n)
        $g = [Drawing.Graphics]::FromImage($bmp)
        $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $g.ScaleTransform($n / 100.0, $n / 100.0)
        $dark = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#12171F'))
        $fg = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml($Color))
        $pen = [Drawing.Pen]::new($fg, 10.5)
        $pen.StartCap = $pen.EndCap = [Drawing.Drawing2D.LineCap]::Round
        $g.FillEllipse($dark, 1, 1, 98, 98)
        $g.DrawArc($pen, 13, 13, 74, 74, -47, 301)
        if ($Name -eq 'record') {
            $g.FillRectangle($fg, 33, 33, 34, 34)
        } else {
            $g.FillEllipse($fg, 31, 31, 38, 38)
        }
        $g.FillEllipse($fg, 48, 6, 13, 13)
        $out = [IO.MemoryStream]::new()
        $bmp.Save($out, [Drawing.Imaging.ImageFormat]::Png)
        [PSCustomObject]@{ Size = $n; Bytes = $out.ToArray() }
        $out.Dispose()
        $pen.Dispose()
        $fg.Dispose()
        $dark.Dispose()
        $g.Dispose()
        $bmp.Dispose()
    }
    $file = [IO.BinaryWriter]::new([IO.File]::Create((Join-Path $Build "$Name.ico")))
    try {
        $file.Write([uint16]0)
        $file.Write([uint16]1)
        $file.Write([uint16]$sizes.Count)
        $offset = 6 + 16 * $sizes.Count
        foreach ($image in $images) {
            $file.Write([byte]($image.Size % 256))
            $file.Write([byte]($image.Size % 256))
            $file.Write([uint16]0)
            $file.Write([uint16]1)
            $file.Write([uint16]32)
            $file.Write([uint32]$image.Bytes.Length)
            $file.Write([uint32]$offset)
            $offset += $image.Bytes.Length
        }
        foreach ($image in $images) { $file.Write([byte[]]$image.Bytes) }
    } finally {
        $file.Dispose()
    }
}

New-RecorderIcon 'normal' '#E6ECF3'
New-RecorderIcon 'record' '#FF606B'
New-RecorderIcon 'replay' '#5AE7BA'
