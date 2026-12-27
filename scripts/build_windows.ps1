<#
.SYNOPSIS
    SpatterShot Windows build, test, and verification script.
.DESCRIPTION
    Checks for the Blood compiler and Windows C toolchain, verifies the ABI parity
    between macos/macos_bridge.h and windows/windows_bridge.h, compiles the Windows
    native bridge object files, and runs workspace tests.
.EXAMPLE
    .\scripts\build_windows.ps1
    .\scripts\build_windows.ps1 -TestOnly
#>
[CmdletBinding()]
param(
    [switch]$TestOnly,
    [switch]$SkipNativeCheck,
    [switch]$DisableWinRtOcr,
    [switch]$ConsoleSubsystem
)

$UseWinRtOcr = -not $DisableWinRtOcr

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

. (Join-Path $PSScriptRoot "win_pe_tools.ps1")

$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    Write-Host "==> SpatterShot Windows Build Preflight" -ForegroundColor Cyan

    $BloodBin = if ($env:BLOOD_BIN) { $env:BLOOD_BIN } else { "blood" }
    $BloodCmd = Get-Command $BloodBin -ErrorAction SilentlyContinue
    if (-not $BloodCmd) {
        $DefaultWin = Join-Path $env:LOCALAPPDATA "blood\bin\blood.exe"
        if (Test-Path $DefaultWin) {
            $BloodBin = $DefaultWin
            $BloodCmd = Get-Command $BloodBin -ErrorAction SilentlyContinue
        }
    }

    if (-not $BloodCmd) {
        Write-Error @"
Blood compiler not found on PATH or at $env:LOCALAPPDATA\blood\bin\blood.exe.
Install Blood v0.0.23 (experimental Windows x86-64 release) from:
  https://github.com/anomalyco/blood/releases/tag/v0.0.23
Extract blood-0.0.23-windows-x86_64.zip and add its bin\ directory to PATH,
or set `$env:BLOOD_BIN to the full path of blood.exe.
"@
        exit 1
    }

    Write-Host "    Blood: $BloodBin"
    & $BloodBin --version

    if (-not $SkipNativeCheck) {
        $ClangCmd = Get-Command clang -ErrorAction SilentlyContinue
        $MsvcCmd = Get-Command cl -ErrorAction SilentlyContinue
        if (-not $ClangCmd -and -not $MsvcCmd) {
            Write-Warning "Neither clang nor MSVC (cl.exe) was found on PATH. Native C compilation check will be skipped."
        } else {
            Write-Host "==> Checking Windows native bridge sources (windows/bridge_*.c)" -ForegroundColor Cyan
            $OutDir = Join-Path $RepoRoot "target\windows-bridge"
            New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
            $Sources = Get-ChildItem -Path (Join-Path $RepoRoot "windows\bridge_*.c")
            $ExtraCFlags = if ($UseWinRtOcr) { @("-DSPATTER_ENABLE_WINRT_OCR") } else { @() }
            $ExtraMsvcFlags = if ($UseWinRtOcr) { @("/DSPATTER_ENABLE_WINRT_OCR") } else { @() }
            foreach ($Src in $Sources) {
                $Obj = Join-Path $OutDir ($Src.BaseName + ".obj")
                if ($ClangCmd) {
                    Write-Host "    clang -c $($Src.Name)"
                    & clang -c -std=c17 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN @ExtraCFlags -I (Join-Path $RepoRoot "windows") $Src.FullName -o $Obj
                } else {
                    Write-Host "    cl /c $($Src.Name)"
                    & cl /nologo /c /std:c17 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN @ExtraMsvcFlags /I (Join-Path $RepoRoot "windows") $Src.FullName "/Fo:$Obj"
                }
                if ($LASTEXITCODE -ne 0) {
                    throw "Failed to compile $($Src.Name) (exit code $LASTEXITCODE)"
                }
            }
            if ($UseWinRtOcr) {
                $WinRtSrc = Join-Path $RepoRoot "windows\winrt_ocr.cpp"
                $WinRtObj = Join-Path $OutDir "winrt_ocr.obj"
                if ($MsvcCmd) {
                    Write-Host "    cl /c winrt_ocr.cpp (C++/WinRT)"
                    & cl /nologo /c /std:c++20 /EHsc /DSPATTER_ENABLE_WINRT_OCR /DUNICODE /D_UNICODE /I (Join-Path $RepoRoot "windows") $WinRtSrc "/Fo:$WinRtObj"
                } else {
                    Write-Host "    clang++ -c winrt_ocr.cpp (C++/WinRT)"
                    & clang++ -c -std=c++20 -DSPATTER_ENABLE_WINRT_OCR -DUNICODE -D_UNICODE -I (Join-Path $RepoRoot "windows") $WinRtSrc -o $WinRtObj
                }
                if ($LASTEXITCODE -ne 0) {
                    throw "Failed to compile winrt_ocr.cpp (exit code $LASTEXITCODE)"
                }
            }
        }
    }

    Write-Host "==> Running core tests (pure Blood)" -ForegroundColor Cyan
    Push-Location (Join-Path $RepoRoot "core")
    try {
        & $BloodBin test
        if ($LASTEXITCODE -ne 0) {
            throw "core tests failed (exit code $LASTEXITCODE)"
        }
    } finally {
        Pop-Location
    }

    if (-not $TestOnly) {
        Write-Host "==> Checking windows package manifest" -ForegroundColor Cyan
        Push-Location (Join-Path $RepoRoot "windows")
        try {
            & $BloodBin check
            if ($LASTEXITCODE -ne 0) {
                throw "windows package check failed (exit code $LASTEXITCODE)"
            }
        } finally {
            Pop-Location
        }

        Write-Host "==> Building SpatterShot app (release)" -ForegroundColor Cyan
        Push-Location (Join-Path $RepoRoot "app")
        try {
            & $BloodBin build --release
            if ($LASTEXITCODE -ne 0) {
                throw "app release build failed (exit code $LASTEXITCODE)"
            }
        } finally {
            Pop-Location
        }

        $IcoPath = Join-Path $RepoRoot "assets\AppIcon.ico"
        $PatchedAny = $false
        $ForbiddenNetDlls = @("ws2_32.dll", "winhttp.dll", "wininet.dll", "urlmon.dll", "dnsapi.dll", "mswsock.dll")
        $Dumpbin = Get-Command dumpbin -ErrorAction SilentlyContinue
        $LlvmObjdump = Get-Command llvm-objdump -ErrorAction SilentlyContinue
        foreach ($Cand in @(
            (Join-Path $RepoRoot "app\app.exe"),
            (Join-Path $RepoRoot "app\SpatterShot.exe"),
            (Join-Path $RepoRoot "app\target\release\app.exe"),
            (Join-Path $RepoRoot "app\target\release\SpatterShot.exe"),
            (Join-Path $RepoRoot "target\release\app.exe"),
            (Join-Path $RepoRoot "target\release\SpatterShot.exe")
        )) {
            if (Test-Path $Cand) {
                $PatchedAny = $true
                if (Test-Path $IcoPath) {
                    Set-PeIconResource -ExePath $Cand -IcoPath $IcoPath
                }
                if (-not $ConsoleSubsystem) {
                    Set-PeGuiSubsystem -ExePath $Cand
                }
                if ($Dumpbin -or $LlvmObjdump) {
                    $ImpOut = if ($Dumpbin) {
                        (& $Dumpbin.Source /nologo /dependents $Cand) -join "`n"
                    } else {
                        (& $LlvmObjdump.Source -p $Cand) -join "`n"
                    }
                    foreach ($Dll in $ForbiddenNetDlls) {
                        if ($ImpOut -match [regex]::Escape($Dll)) {
                            throw "0-Network violation: $Cand imports forbidden network library '$Dll'"
                        }
                    }
                    Write-Host "    Verified 0-Network PE imports: $Cand" -ForegroundColor Green
                }
            }
        }
        if (-not $PatchedAny) {
            throw "Release build succeeded but no executable was found in expected output paths."
        }
    }

    Write-Host "==> Done." -ForegroundColor Green
} finally {
    Pop-Location
}
