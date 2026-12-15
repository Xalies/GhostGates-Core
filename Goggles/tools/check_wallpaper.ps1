# The 38460 decoder showed a blank screen with FFmpeg's 1x2 blocks even though
# the JPEG was baseline 4:4:4. Check the tested block layout, not just the size.
param([Parameter(Mandatory)][string]$Path)
$b = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Path).ProviderPath)
if ($b.Length -gt 4 -and $b[0] -eq 255 -and $b[1] -eq 216 -and $b[-2] -eq 255 -and $b[-1] -eq 217) {
    $i = 2
    while ($i + 4 -lt $b.Length -and $b[$i] -eq 255) {
        $mark = $b[$i+1]
        $len = 256 * $b[$i+2] + $b[$i+3]
        if ($len -lt 2 -or $i + 2 + $len -gt $b.Length -or $mark -eq 218) { break }
        if ($mark -eq 192) {
            # 8-bit, height 1080, width 1920, three 1x1 components.
            if ($len -eq 17 -and [BitConverter]::ToString($b, $i+4, 15) -eq '08-04-38-07-80-03-01-11-00-02-11-01-03-11-01') { return }
            break
        }
        $i += $len + 2
    }
}
throw 'Incompatible goggles wallpaper. Use a 1920x1080 baseline JPEG with 1x1 sampling and separate luma/chroma tables.'
