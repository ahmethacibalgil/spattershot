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

$w = 900; $h = 160
$bmp = New-Object System.Drawing.Bitmap($w, $h, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.Color]::White)
$g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
$font = New-Object System.Drawing.Font("Arial", 30, [System.Drawing.GraphicsUnit]::Pixel)
$g.DrawString("Contact jane.roe@example.com today", $font, [System.Drawing.Brushes]::Black, 40, 50)
$g.Dispose()
$area = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
$bits = $bmp.LockBits($area, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, $bmp.PixelFormat)
$px = New-Object byte[] ($w * $h * 4)
[System.Runtime.InteropServices.Marshal]::Copy($bits.Scan0, $px, 0, $px.Length)
$bmp.UnlockBits($bits)
# Black on white, so the order of red and blue does not matter.

$res = [SpatterOcr]::spatter_winrt_ocr_rgba($px, [uint64]$px.Length, [uint64]$w, [uint64]$h)
if ($res -eq [IntPtr]::Zero) { throw "Windows text recognition failed or has no language installed" }
$json = [System.Runtime.InteropServices.Marshal]::PtrToStringUTF8($res)
[SpatterOcr]::spatter_winrt_ocr_free($res)
Write-Host "    Read: $json"
if ($json -notmatch "example\.com") { throw "Windows text recognition did not read the e-mail address" }

$bad = [SpatterOcr]::spatter_winrt_ocr_rgba($px, [uint64]4, [uint64]$w, [uint64]$h)
if ($bad -ne [IntPtr]::Zero) { throw "A failed scan must not look like an image without text" }
Write-Host "    Windows text recognition works" -ForegroundColor Green
