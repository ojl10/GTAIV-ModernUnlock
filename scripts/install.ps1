param(
    [string]$GameDir = "",

    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",

    [switch]$OverwriteConfig
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$AsiSrc = Join-Path $Root "build-x86\$Config\GTAIV.ModernUnlock.asi"
$IniSrc = Join-Path $Root "config\GTAIV.ModernUnlock.ini"

if (-not (Test-Path $AsiSrc)) {
    Write-Error "Compiled ASI not found at '$AsiSrc'. Run .\scripts\build.ps1 -Config $Config first."
}

function Find-GtaIvDirectory {
    $steamRoots = New-Object System.Collections.Generic.List[string]

    # 1. Steam Registry keys
    $regChecks = @(
        @{ Path = "HKCU:\Software\Valve\Steam"; Name = "SteamPath" },
        @{ Path = "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam"; Name = "InstallPath" },
        @{ Path = "HKLM:\SOFTWARE\Valve\Steam"; Name = "InstallPath" }
    )
    foreach ($reg in $regChecks) {
        try {
            if (Test-Path $reg.Path) {
                $val = (Get-ItemProperty -Path $reg.Path -Name $reg.Name -ErrorAction SilentlyContinue).($reg.Name)
                if ($val) {
                    $normalized = ($val -replace '/', '\').TrimEnd('\')
                    if ($normalized) { $steamRoots.Add($normalized) }
                }
            }
        } catch {
            # Ignore inaccessible registry keys
        }
    }

    # 2. Common Steam & library roots
    foreach ($fallback in @(
        "C:\Program Files (x86)\Steam",
        "C:\Program Files\Steam",
        "D:\Steam",
        "D:\SteamLibrary",
        "E:\SteamLibrary",
        "F:\SteamLibrary"
    )) {
        $steamRoots.Add($fallback)
    }

    # 3. Parse libraryfolders.vdf from discovered Steam roots
    $libraryFolders = New-Object System.Collections.Generic.List[string]
    foreach ($rootPath in ($steamRoots | Select-Object -Unique)) {
        if (-not $rootPath) { continue }
        if (-not (Test-Path -LiteralPath $rootPath)) { continue }
        $libraryFolders.Add($rootPath)
        $vdf = [System.IO.Path]::Combine($rootPath, "steamapps\libraryfolders.vdf")
        if (Test-Path -LiteralPath $vdf) {
            Select-String -Path $vdf -Pattern '"path"\s+"([^"]+)"' | ForEach-Object {
                $libPath = ($_.Matches[0].Groups[1].Value -replace '\\\\', '\').TrimEnd('\')
                if ($libPath) {
                    $libraryFolders.Add($libPath)
                }
            }
        }
    }

    # 4. Candidate GTA IV executable directories
    $candidates = New-Object System.Collections.Generic.List[string]
    foreach ($lib in ($libraryFolders | Select-Object -Unique)) {
        $candidates.Add([System.IO.Path]::Combine($lib, "steamapps\common\Grand Theft Auto IV\GTAIV"))
        $candidates.Add([System.IO.Path]::Combine($lib, "steamapps\common\Grand Theft Auto IV"))
    }
    foreach ($rockstar in @(
        "C:\Program Files\Rockstar Games\Grand Theft Auto IV\GTAIV",
        "C:\Program Files\Rockstar Games\Grand Theft Auto IV",
        "C:\Program Files (x86)\Rockstar Games\Grand Theft Auto IV\GTAIV",
        "C:\Program Files (x86)\Rockstar Games\Grand Theft Auto IV"
    )) {
        $candidates.Add($rockstar)
    }

    foreach ($cand in ($candidates | Select-Object -Unique)) {
        if ((Test-Path -LiteralPath $cand) -and (Test-Path -LiteralPath ([System.IO.Path]::Combine($cand, "GTAIV.exe")))) {
            return $cand
        }
    }
    return $null
}

if (-not $GameDir) {
    $GameDir = Find-GtaIvDirectory
} elseif (-not (Test-Path -LiteralPath ([System.IO.Path]::Combine($GameDir, "GTAIV.exe")))) {
    $sub = [System.IO.Path]::Combine($GameDir, "GTAIV")
    if (Test-Path -LiteralPath ([System.IO.Path]::Combine($sub, "GTAIV.exe"))) {
        $GameDir = $sub
    }
}

if (-not $GameDir -or -not (Test-Path -LiteralPath ([System.IO.Path]::Combine($GameDir, "GTAIV.exe")))) {
    Write-Error "Could not locate GTAIV.exe automatically. Re-run with -GameDir 'C:\Path\To\Grand Theft Auto IV\GTAIV'"
}

$PluginsDir = [System.IO.Path]::Combine($GameDir, "plugins")
New-Item -ItemType Directory -Force -Path $PluginsDir | Out-Null

$AsiDst = [System.IO.Path]::Combine($PluginsDir, "GTAIV.ModernUnlock.asi")
$IniDst = [System.IO.Path]::Combine($PluginsDir, "GTAIV.ModernUnlock.ini")

Copy-Item -Force $AsiSrc $AsiDst
Write-Host "Installed GTAIV.ModernUnlock.asi -> $AsiDst" -ForegroundColor Green

if ((-not (Test-Path -LiteralPath $IniDst)) -or $OverwriteConfig) {
    Copy-Item -Force $IniSrc $IniDst
    Write-Host "Installed GTAIV.ModernUnlock.ini -> $IniDst" -ForegroundColor Green
} else {
    Write-Host "Preserving existing GTAIV.ModernUnlock.ini in $PluginsDir (use -OverwriteConfig to replace)" -ForegroundColor Yellow
}

$hasDinput8 = Test-Path -LiteralPath ([System.IO.Path]::Combine($GameDir, "dinput8.dll"))
$hasXlive = Test-Path -LiteralPath ([System.IO.Path]::Combine($GameDir, "xlive.dll"))
if (-not $hasDinput8 -and -not $hasXlive) {
    Write-Warning ("Neither dinput8.dll nor xlive.dll (Ultimate ASI Loader 32-bit) was found in '$GameDir'. " +
        "Download the Win32 (x86) release of Ultimate ASI Loader (dinput8.dll) from " +
        "https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases and place it next to GTAIV.exe so .asi plugins load.")
}

if (-not (Test-Path -LiteralPath ([System.IO.Path]::Combine($GameDir, "d3d9.dll")))) {
    Write-Host "TIP: Pair with 32-bit DXVK (copy x32\d3d9.dll -> $GameDir) to eliminate DirectX 9 draw-call stutter on modern GPUs." -ForegroundColor Cyan
}
