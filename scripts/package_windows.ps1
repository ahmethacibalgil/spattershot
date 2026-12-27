<#
.SYNOPSIS
    Packages SpatterShot for Windows as both a Portable ZIP and an Inno Setup Installer (.exe).
.DESCRIPTION
    Creates:
      - dist\SpatterShot-<version>-windows-x86_64.zip (+ .sha256)
      - dist\SpatterShot-<version>-windows-x86_64-setup.exe (+ .sha256) (requires Inno Setup ISCC.exe)
.EXAMPLE
    .\scripts\package_windows.ps1
    .\scripts\package_windows.ps1 -Version "1.0.0" -ExePath ".\target\windows\SpatterShot.exe"
#>
[CmdletBinding()]
param(
    [string]$Version = "1.0.0",
    [string]$ExePath = "",
    [switch]$SkipInstaller,
    [switch]$AllowMissingExe
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$RepoRoot = Split-Path -Parent $PSScriptRoot
$DistDir = Join-Path $RepoRoot "dist"
$StageDir = Join-Path $DistDir "windows-portable"
$ZipName = "SpatterShot-$Version-windows-x86_64.zip"
$ZipPath = Join-Path $DistDir $ZipName
$ZipSha = "$ZipPath.sha256"
$SetupName = "SpatterShot-$Version-windows-x86_64-setup.exe"
$SetupPath = Join-Path $DistDir $SetupName
$SetupSha = "$SetupPath.sha256"

function Write-Sha256File {
    param([string]$FilePath, [string]$OutPath)
    $Hash = (Get-FileHash -Path $FilePath -Algorithm SHA256).Hash.ToLowerInvariant()
    $Name = Split-Path -Leaf $FilePath
    "$Hash  $Name" | Out-File -FilePath $OutPath -Encoding ascii -NoNewline
    Write-Host "    SHA-256: $OutPath"
}

. (Join-Path $PSScriptRoot "win_pe_tools.ps1")

Push-Location $RepoRoot
try {
    Write-Host "==> Staging Portable package ($StageDir)" -ForegroundColor Cyan
    if (Test-Path $StageDir) {
        Remove-Item -Path $StageDir -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

    if (-not $ExePath) {
        $Candidates = @(
            (Join-Path $RepoRoot "target\release\SpatterShot.exe"),
            (Join-Path $RepoRoot "target\windows\SpatterShot.exe"),
            (Join-Path $RepoRoot "app\SpatterShot.exe"),
            (Join-Path $RepoRoot "app\app.exe")
        )
        foreach ($C in $Candidates) {
            if (Test-Path $C) {
                $ExePath = $C
                break
            }
        }
    }

    if ($ExePath -and (Test-Path $ExePath)) {
        $StagedExe = Join-Path $StageDir "SpatterShot.exe"
        Copy-Item -Path $ExePath -Destination $StagedExe -Force
        $IcoPath = Join-Path $RepoRoot "assets\AppIcon.ico"
        if (Test-Path $IcoPath) {
            Set-PeIconResource -ExePath $StagedExe -IcoPath $IcoPath
        }
        Set-PeGuiSubsystem -ExePath $StagedExe
        Write-Host "    Copied executable: $ExePath"
    } elseif ($AllowMissingExe) {
        Write-Warning "SpatterShot.exe not found; staging docs/assets only (-AllowMissingExe)."
    } else {
        throw "SpatterShot.exe not found. Build it first or pass -ExePath <path> (or -AllowMissingExe for dry-run packaging)."
    }

    Copy-Item -Path (Join-Path $RepoRoot "LICENSE") -Destination $StageDir -Force
    Copy-Item -Path (Join-Path $RepoRoot "README.md") -Destination $StageDir -Force
    if (Test-Path (Join-Path $RepoRoot "CHANGELOG.md")) {
        Copy-Item -Path (Join-Path $RepoRoot "CHANGELOG.md") -Destination $StageDir -Force
    }
    if (Test-Path (Join-Path $RepoRoot "assets")) {
        Copy-Item -Path (Join-Path $RepoRoot "assets") -Destination (Join-Path $StageDir "assets") -Recurse -Force
    }

    # Marker file documenting Portable mode
    "SpatterShot Portable v$Version`r`nRun SpatterShot.exe directly. Settings live in %APPDATA%\SpatterShot." |
        Out-File -FilePath (Join-Path $StageDir "PORTABLE.txt") -Encoding utf8

    # 1. Portable ZIP
    Write-Host "==> Creating Portable archive: $ZipName" -ForegroundColor Cyan
    if (Test-Path $ZipPath) { Remove-Item -Path $ZipPath -Force }
    Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal
    Write-Sha256File -FilePath $ZipPath -OutPath $ZipSha

    # 2. Inno Setup Installer
    if (-not $SkipInstaller) {
        $IssPath = Join-Path $RepoRoot "packaging\windows\spattershot.iss"
        $IsccCmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
        if (-not $IsccCmd) {
            $IsccCandidates = @(
                "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
                "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
                "${env:ProgramFiles}\Inno Setup 6\ISCC.exe"
            )
            foreach ($Cand in $IsccCandidates) {
                if ($Cand -and (Test-Path $Cand)) {
                    $IsccCmd = $Cand
                    break
                }
            }
        } else {
            $IsccCmd = $IsccCmd.Source
        }

        if (-not $IsccCmd) {
            throw "Inno Setup compiler (ISCC.exe) not found. Install Inno Setup 6 (e.g. 'winget install JRSoftware.InnoSetup') or pass -SkipInstaller."
        }

        Write-Host "==> Building Inno Setup installer: $SetupName" -ForegroundColor Cyan
        & $IsccCmd "/DMyAppVersion=$Version" "/DSourceDir=$StageDir" "/DOutputDir=$DistDir" $IssPath
        if ($LASTEXITCODE -ne 0) {
            throw "ISCC.exe failed (exit code $LASTEXITCODE)"
        }
        Write-Sha256File -FilePath $SetupPath -OutPath $SetupSha
    }

    Write-Host "==> Windows packaging complete." -ForegroundColor Green
} finally {
    Pop-Location
}
