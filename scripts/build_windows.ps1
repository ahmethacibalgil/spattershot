<#
.SYNOPSIS
    SpatterShot Windows build, test, WinRT OCR wrapper DLL, and verification script.
.DESCRIPTION
    Checks for the Blood compiler and Windows C/C++ toolchain (auto-discovering MSVC via vswhere.exe
    when cl.exe is not on PATH), compiles the standalone C++/WinRT OCR wrapper `SpatterShotOcr.dll`,
    verifies Windows native bridge C sources, runs workspace tests, builds the release executable,
    embeds AppIcon.ico, switches PE subsystem to GUI, copies SpatterShotOcr.dll beside the executable,
    and checks PE imports for 0-Network compliance.
.EXAMPLE
    .\scripts\build_windows.ps1
    .\scripts\build_windows.ps1 -RequireOcrDll
    .\scripts\build_windows.ps1 -TestOnly
#>
[CmdletBinding()]
param(
    [switch]$TestOnly,
    [switch]$SkipNativeCheck,
    [switch]$DisableWinRtOcr,
    [switch]$RequireOcrDll,
    [switch]$ConsoleSubsystem
)

$UseWinRtOcr = -not $DisableWinRtOcr

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

. (Join-Path $PSScriptRoot "win_pe_tools.ps1")

function Import-MsvcEnvIfAvailable {
    if (Get-Command cl -ErrorAction SilentlyContinue) { return $true }
    $VsWhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not $VsWhere -or -not (Test-Path $VsWhere)) { return $false }
    $InstallPath = (& $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
    if (-not $InstallPath) { return $false }
    $VcVars = Join-Path $InstallPath "VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path $VcVars)) { return $false }

    Write-Host "    Loading MSVC x64 environment from $VcVars" -ForegroundColor DarkGray
    $EnvLines = & cmd.exe /c "`"$VcVars`" >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0 -or -not $EnvLines) { return $false }
    foreach ($Line in $EnvLines) {
        $Eq = $Line.IndexOf('=')
        if ($Eq -gt 0) {
            $Name = $Line.Substring(0, $Eq)
            $Val = $Line.Substring($Eq + 1)
            Set-Item -Path "Env:$Name" -Value $Val
        }
    }
    return [bool](Get-Command cl -ErrorAction SilentlyContinue)
}

function Test-ZeroNetworkPeImports {
    param(
        [Parameter(Mandatory = $true)][string]$BinaryPath,
        [switch]$AllowBloodRuntimeWs2
    )
    $ForbiddenNetDlls = @("winhttp.dll", "wininet.dll", "urlmon.dll", "dnsapi.dll", "mswsock.dll")
    if (-not $AllowBloodRuntimeWs2) {
        $ForbiddenNetDlls = @("ws2_32.dll") + $ForbiddenNetDlls
    }
    $Dumpbin = Get-Command dumpbin -ErrorAction SilentlyContinue
    $LlvmObjdump = Get-Command llvm-objdump -ErrorAction SilentlyContinue
    if (-not $Dumpbin -and -not $LlvmObjdump) {
        throw "dumpbin or llvm-objdump is needed to check $BinaryPath for network access."
    }
    $ImpOut = if ($Dumpbin) {
        (& $Dumpbin.Source /nologo /dependents $BinaryPath) -join "`n"
    } else {
        (& $LlvmObjdump.Source -p $BinaryPath) -join "`n"
    }
    if ($LASTEXITCODE -ne 0 -or $ImpOut -notmatch "(?i)kernel32\.dll") {
        throw "The imports of $BinaryPath could not be read."
    }
    foreach ($Dll in $ForbiddenNetDlls) {
        if ($ImpOut -match [regex]::Escape($Dll)) {
            throw "0-Network violation: $BinaryPath imports forbidden network library '$Dll'"
        }
    }
    if ($AllowBloodRuntimeWs2 -and ($ImpOut -match [regex]::Escape("ws2_32.dll"))) {
        Write-Host "    Note: $BinaryPath links ws2_32.dll via Blood's Windows std runtime (app/package.blood omits .Net capability; zero HTTP/WinINet/DNS DLLs imported)." -ForegroundColor DarkGray
    }
    Write-Host "    Verified 0-Network PE imports: $BinaryPath" -ForegroundColor Green
}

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
Install Blood v0.0.26 (experimental Windows x86-64 release) from:
  https://github.com/anomalyco/blood/releases/tag/v0.0.26
Extract blood-0.0.26-windows-x86_64.zip and add its bin\ directory to PATH,
or set `$env:BLOOD_BIN to the full path of blood.exe.
"@
        exit 1
    }

    Write-Host "    Blood: $BloodBin"
    & $BloodBin --version

    $OutDir = Join-Path $RepoRoot "target\windows-bridge"
    $OcrDllOut = Join-Path $OutDir "SpatterShotOcr.dll"
    $BuiltOcrDll = $false

    if (-not $SkipNativeCheck) {
        $HasMsvc = Import-MsvcEnvIfAvailable
        $MsvcCmd = if ($HasMsvc) { Get-Command cl -ErrorAction SilentlyContinue } else { $null }
        $ClangCmd = Get-Command clang -ErrorAction SilentlyContinue
        $ClangxxCmd = Get-Command clang++ -ErrorAction SilentlyContinue

        if (-not $ClangCmd -and -not $MsvcCmd) {
            if ($RequireOcrDll) {
                throw "Neither MSVC (cl.exe) nor clang was found. Install Visual Studio Build Tools with C++ and Windows 10/11 SDK."
            }
            Write-Warning "Neither clang nor MSVC (cl.exe) was found. Native C bridge check and SpatterShotOcr.dll build will be skipped."
        } else {
            Write-Host "==> Checking Windows native bridge sources (native/win/*.c, native/ocr_tiles.c)" -ForegroundColor Cyan
            New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
            $Sources = @(Get-ChildItem -Path (Join-Path $RepoRoot "native\win\*.c")) + @(Get-Item -Path (Join-Path $RepoRoot "native\ocr_tiles.c"))
            foreach ($Src in $Sources) {
                $Obj = Join-Path $OutDir ($Src.BaseName + ".obj")
                if ($ClangCmd) {
                    Write-Host "    clang -c $($Src.Name)"
                    & clang -c -std=c17 -O2 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -I (Join-Path $RepoRoot "native\win") $Src.FullName -o $Obj
                } else {
                    Write-Host "    cl /c $($Src.Name)"
                    & cl /nologo /c /std:c17 /O2 /MT /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /I (Join-Path $RepoRoot "native\win") $Src.FullName "/Fo:$Obj"
                }
                if ($LASTEXITCODE -ne 0) {
                    throw "Failed to compile $($Src.Name) (exit code $LASTEXITCODE)"
                }
            }

            if ($UseWinRtOcr) {
                Write-Host "==> Building standalone WinRT OCR wrapper (SpatterShotOcr.dll)" -ForegroundColor Cyan
                $WinRtSrc = Join-Path $RepoRoot "native\win\winrt_ocr.cpp"
                $WinRtObj = Join-Path $OutDir "winrt_ocr.obj"
                # Compiled as C by the loop above. The app does not link it, only this DLL does.
                $TilesObj = Join-Path $OutDir "ocr_tiles.obj"
                if ($MsvcCmd) {
                    Write-Host "    cl /LD winrt_ocr.cpp -> SpatterShotOcr.dll (C++/WinRT, static /MT CRT)"
                    & cl /nologo /LD /std:c++20 /EHsc /O2 /MT /DSPATTER_ENABLE_WINRT_OCR /DSPATTER_BUILD_OCR_DLL /DUNICODE /D_UNICODE /I (Join-Path $RepoRoot "native\win") $WinRtSrc $TilesObj "/Fo:$WinRtObj" "/Fe:$OcrDllOut" /link "/IMPLIB:$(Join-Path $OutDir 'SpatterShotOcr.lib')" windowsapp.lib ole32.lib
                    if ($LASTEXITCODE -ne 0) {
                        throw "Failed to build SpatterShotOcr.dll with MSVC (exit code $LASTEXITCODE)"
                    }
                    $BuiltOcrDll = Test-Path $OcrDllOut
                } elseif ($ClangxxCmd) {
                    Write-Host "    clang++ -shared winrt_ocr.cpp -> SpatterShotOcr.dll (C++/WinRT)"
                    & clang++ -std=c++20 -O2 -shared -DSPATTER_ENABLE_WINRT_OCR -DSPATTER_BUILD_OCR_DLL -DUNICODE -D_UNICODE -I (Join-Path $RepoRoot "native\win") $WinRtSrc $TilesObj -o $OcrDllOut -lwindowsapp -lole32
                    if ($LASTEXITCODE -ne 0) {
                        throw "Failed to build SpatterShotOcr.dll with clang++ (exit code $LASTEXITCODE)"
                    }
                    $BuiltOcrDll = Test-Path $OcrDllOut
                } elseif ($RequireOcrDll) {
                    throw "SpatterShotOcr.dll requires MSVC (cl.exe) or clang++ with Windows 10/11 SDK C++/WinRT headers."
                } else {
                    Write-Warning "No C++ compiler (cl.exe or clang++) found; SpatterShotOcr.dll was not built."
                }

                if ($BuiltOcrDll) {
                    Write-Host "    Built: $OcrDllOut" -ForegroundColor Green
                    Test-ZeroNetworkPeImports -BinaryPath $OcrDllOut
                }
            }
        }
    }

    if ($RequireOcrDll -and -not (Test-Path $OcrDllOut)) {
        throw "Required OCR wrapper DLL not found at $OcrDllOut"
    }

    Write-Host "==> Fetching verified Blood dependencies" -ForegroundColor Cyan
    & $BloodBin pkg fetch
    if ($LASTEXITCODE -ne 0) {
        throw "blood pkg fetch failed (exit code $LASTEXITCODE)"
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
        Write-Host "==> Checking native package manifest" -ForegroundColor Cyan
        Push-Location (Join-Path $RepoRoot "native")
        try {
            & $BloodBin check
            if ($LASTEXITCODE -ne 0) {
                throw "native package check failed (exit code $LASTEXITCODE)"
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
        $HasOcrDll = Test-Path $OcrDllOut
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
                if ($HasOcrDll) {
                    $ExeDir = Split-Path -Parent $Cand
                    Copy-Item -Path $OcrDllOut -Destination (Join-Path $ExeDir "SpatterShotOcr.dll") -Force
                    Write-Host "    Copied SpatterShotOcr.dll -> $ExeDir" -ForegroundColor Green
                }
                Test-ZeroNetworkPeImports -BinaryPath $Cand -AllowBloodRuntimeWs2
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
