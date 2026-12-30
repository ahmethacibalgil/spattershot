<#
.SYNOPSIS
    Reads a drawn e-mail address with SpatterShotOcr.dll, so a build that cannot find secrets fails.
#>
param([string]$DllPath = "")
$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $DllPath) { $DllPath = Join-Path $RepoRoot "target\windows-bridge\SpatterShotOcr.dll" }
$DllPath = (Resolve-Path $DllPath).Path

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class SpatterOcr {
    [DllImport(@"$DllPath", CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr spatter_winrt_ocr_rgba(byte[] rgba, ulong len, ulong w, ulong h);
    [DllImport(@"$DllPath", CallingConvention = CallingConvention.Cdecl)]
    public static extern void spatter_winrt_ocr_free(IntPtr p);
}
"@

# The pixels of black text on white, so the order of red and blue does not matter.
function Get-TextPixels([string]$Text, [int]$Width, [int]$Height, [int]$Left, [int]$Top) {
    $bmp = New-Object System.Drawing.Bitmap($Width, $Height, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.Clear([System.Drawing.Color]::White)
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $font = New-Object System.Drawing.Font("Arial", 30, [System.Drawing.GraphicsUnit]::Pixel)
    $g.DrawString($Text, $font, [System.Drawing.Brushes]::Black, $Left, $Top)
    $font.Dispose()
    $g.Dispose()
    $area = New-Object System.Drawing.Rectangle(0, 0, $Width, $Height)
    $bits = $bmp.LockBits($area, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, $bmp.PixelFormat)
    $px = New-Object byte[] ($Width * $Height * 4)
    [System.Runtime.InteropServices.Marshal]::Copy($bits.Scan0, $px, 0, $px.Length)
    $bmp.UnlockBits($bits)
    $bmp.Dispose()
    # The comma keeps the array whole; without it every byte is returned as an object of its own.
    return ,$px
}

# Fails unless one line that was read matches the pattern. Text split over two lines does not count.
function Assert-LineRead([byte[]]$Pixels, [int]$Width, [int]$Height, [string]$Pattern) {
    $res = [SpatterOcr]::spatter_winrt_ocr_rgba($Pixels, [uint64]$Pixels.Length, [uint64]$Width, [uint64]$Height)
    if ($res -eq [IntPtr]::Zero) { throw "Windows text recognition failed or has no language installed (${Width}x${Height})" }
    $json = [System.Runtime.InteropServices.Marshal]::PtrToStringUTF8($res)
    [SpatterOcr]::spatter_winrt_ocr_free($res)
    Write-Host "    Read ${Width}x${Height}: $json"
    $lines = ConvertFrom-Json $json
    foreach ($line in $lines) {
        if ($line.text -match $Pattern) { return }
    }
    throw "Windows text recognition did not read the e-mail address in one line (${Width}x${Height})"
}

$w = 900; $h = 160
$px = Get-TextPixels "Contact jane.roe@example.com today" $w $h 40 50
Assert-LineRead $px $w $h "example\.com"

$bad = [SpatterOcr]::spatter_winrt_ocr_rgba($px, [uint64]4, [uint64]$w, [uint64]$h)
if ($bad -ne [IntPtr]::Zero) { throw "A failed scan must not look like an image without text" }

# Wider than the largest known limit of Windows (10000), so the image is read in parts. The address
# lies where parts of 3200 pixels with a small overlap would cut it.
$wide = Get-TextPixels "jane.roe@example.com" 10400 200 3050 80
Assert-LineRead $wide 10400 200 "jane\.roe@example\.com"
Write-Host "    Windows text recognition works" -ForegroundColor Green
