<#
.SYNOPSIS
    Tests the quick menu and the built editor with real keyboard and mouse input.
.DESCRIPTION
    Run after build_windows.ps1. It moves the pointer and types, so use CI or an idle desktop.
    Screenshots go to target\smoke.
#>
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$Out = Join-Path $Root "target\smoke"
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Exe = @("app\app.exe", "app\SpatterShot.exe", "app\target\release\app.exe", "target\release\app.exe") |
    ForEach-Object { Join-Path $Root $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $Exe) { throw "No built executable found; run build_windows.ps1 first." }

$Sources = @(Get-ChildItem (Join-Path $Root "windows\bridge_*.c") | ForEach-Object { $_.FullName })
$Libs = "user32", "gdi32", "shell32", "ole32", "oleaut32", "uuid", "windowscodecs", "dwmapi", "advapi32", "comdlg32", "shcore", "shlwapi", "msimg32" | ForEach-Object { "-l$_" }
$Bin = Join-Path $Out "smoke_windows.exe"
& clang -std=c17 -O1 -w -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS -I (Join-Path $Root "windows") (Join-Path $PSScriptRoot "smoke_windows.c") @Sources -o $Bin @Libs
if ($LASTEXITCODE -ne 0) { throw "Could not build the smoke test" }

Push-Location $Out
try {
    $Failed = @()
    & $Bin menu $Exe
    if ($LASTEXITCODE -ne 0) { $Failed += "quick menu" }
    & $Bin app $Exe
    if ($LASTEXITCODE -ne 0) { $Failed += "editor" }
    if ($Failed.Count) { throw "Failed: $($Failed -join ', ')" }
} finally {
    Pop-Location
}
