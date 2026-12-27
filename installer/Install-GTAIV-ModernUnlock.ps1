param(
    [string]$GameDir = "",
    [switch]$Uninstall,
    [switch]$SkipDownloads,
    [switch]$Unattended,
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"

# Ensure TLS 1.2+ for GitHub downloads on Windows PowerShell 5.1
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
} catch {}

$ScriptDir = $PSScriptRoot
$PackageRoot = Split-Path -Parent $ScriptDir

function Write-Banner([string]$Title) {
    Write-Host ""
    Write-Host "======================================================================" -ForegroundColor Cyan
    Write-Host "  $Title" -ForegroundColor Cyan
    Write-Host "======================================================================" -ForegroundColor Cyan
    Write-Host ""
}

function Ask-YesNo([string]$Prompt, [bool]$DefaultYes = $true) {
    if ($Unattended) { return $DefaultYes }
    $hint = if ($DefaultYes) { "[Y/n]" } else { "[y/N]" }
    while ($true) {
        $ans = (Read-Host "$Prompt $hint").Trim()
        if ($ans -eq "") { return $DefaultYes }
        if ($ans -match "^[Yy]") { return $true }
        if ($ans -match "^[Nn]") { return $false }
    }
}

function Find-GtaIvDirectory {
    $steamRoots = New-Object System.Collections.Generic.List[string]

    foreach ($regPath in @(
        "HKCU:\Software\Valve\Steam",
        "HKLM:\SOFTWARE\WOW6432Node\Valve\Steam",
        "HKLM:\SOFTWARE\Valve\Steam"
    )) {
        try {
            $item = Get-ItemProperty -Path $regPath -ErrorAction Stop
            foreach ($prop in @("SteamPath", "InstallPath")) {
                if ($item.$prop) {
                    $steamRoots.Add(($item.$prop -replace '/', '\'))
                }
            }
        } catch {}
    }

    foreach ($drive in @("C", "D", "E", "F", "G", "H")) {
        foreach ($sub in @("Program Files (x86)\Steam", "Program Files\Steam", "Steam", "SteamLibrary")) {
            $cand = "${drive}:\$sub"
            if (Test-Path -LiteralPath $cand) {
                $steamRoots.Add($cand)
            }
        }
    }

    $libraries = New-Object System.Collections.Generic.List[string]
    foreach ($root in ($steamRoots | Select-Object -Unique)) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        $libraries.Add($root)
        $vdf = Join-Path $root "steamapps\libraryfolders.vdf"
        if (Test-Path -LiteralPath $vdf) {
            try {
                Select-String -Path $vdf -Pattern '"path"\s+"([^"]+)"' | ForEach-Object {
                    $p = ($_.Matches[0].Groups[1].Value -replace '\\\\', '\')
                    if ($p) { $libraries.Add($p) }
                }
            } catch {}
        }
    }

    foreach ($lib in ($libraries | Select-Object -Unique)) {
        foreach ($rel in @(
            "steamapps\common\Grand Theft Auto IV\GTAIV",
            "steamapps\common\Grand Theft Auto IV"
        )) {
            $cand = Join-Path $lib $rel
            if (Test-Path -LiteralPath (Join-Path $cand "GTAIV.exe")) {
                return $cand
            }
        }
    }
    return ""
}

function Test-IsPe32([string]$FilePath) {
    try {
        $bytes = [System.IO.File]::ReadAllBytes($FilePath)
        if ($bytes.Length -lt 0x100) { return $false }
        if ($bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { return $false } # MZ
        $lfanew = [BitConverter]::ToInt32($bytes, 0x3C)
        if ($lfanew -lt 0 -or ($lfanew + 6) -ge $bytes.Length) { return $false }
        $machine = [BitConverter]::ToUInt16($bytes, $lfanew + 4)
        return ($machine -eq 0x014C) # IMAGE_FILE_MACHINE_I386
    } catch {
        return $false
    }
}

function Resolve-PackageFile([string]$Name) {
    foreach ($cand in @(
        (Join-Path $PackageRoot "plugins\$Name"),
        (Join-Path $PackageRoot $Name),
        (Join-Path $PackageRoot "build-x86\Release\$Name"),
        (Join-Path $PackageRoot "config\$Name")
    )) {
        if (Test-Path -LiteralPath $cand) { return $cand }
    }
    return ""
}

function Download-UltimateAsiLoader([string]$TargetGameDir) {
    Write-Host "Fetching latest 32-bit Ultimate ASI Loader release from GitHub..." -ForegroundColor Cyan
    $hdr = @{ "User-Agent" = "GTAIV.ModernUnlock-Installer" }
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/ThirteenAG/Ultimate-ASI-Loader/releases/latest" -Headers $hdr
    $asset = $rel.assets | Where-Object { $_.name -eq "Ultimate-ASI-Loader-NoPDB.zip" } | Select-Object -First 1
    if (-not $asset) {
        $asset = $rel.assets | Where-Object { $_.name -eq "Ultimate-ASI-Loader.zip" } | Select-Object -First 1
    }
    if (-not $asset) {
        throw "Could not find Win32 asset in Ultimate ASI Loader release $($rel.tag_name)."
    }

    $tmp = Join-Path $env:TEMP ("GTAIV_MU_UAL_" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    try {
        $zip = Join-Path $tmp $asset.name
        Write-Host "  Downloading $($asset.name) ($($rel.tag_name))..."
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip -Headers $hdr -UseBasicParsing
        Expand-Archive -Path $zip -DestinationPath $tmp -Force
        $dll = Get-ChildItem -Path $tmp -Recurse -Filter "dinput8.dll" | Select-Object -First 1
        if (-not $dll) { throw "dinput8.dll not found inside downloaded archive." }
        if (-not (Test-IsPe32 $dll.FullName)) { throw "Downloaded dinput8.dll is not 32-bit (x86)." }
        if (-not $WhatIf) {
            Copy-Item -Force -LiteralPath $dll.FullName -Destination (Join-Path $TargetGameDir "dinput8.dll")
        }
        Write-Host "  Installed 32-bit Ultimate ASI Loader ($($rel.tag_name)) -> dinput8.dll" -ForegroundColor Green
    } finally {
        Remove-Item -Recurse -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
    }
}

function Download-Dxvk32([string]$TargetGameDir) {
    Write-Host "Fetching latest 32-bit DXVK release from GitHub..." -ForegroundColor Cyan
    $hdr = @{ "User-Agent" = "GTAIV.ModernUnlock-Installer" }
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/doitsujin/dxvk/releases/latest" -Headers $hdr
    $asset = $rel.assets | Where-Object { $_.name -match "^dxvk-.*\.tar\.gz$" } | Select-Object -First 1
    if (-not $asset) {
        throw "Could not find .tar.gz asset in DXVK release $($rel.tag_name)."
    }

    $tarCmd = Get-Command tar -ErrorAction SilentlyContinue
    if (-not $tarCmd) {
        throw "Windows built-in 'tar' utility not found; please install 32-bit DXVK manually from https://github.com/doitsujin/dxvk/releases"
    }

    $tmp = Join-Path $env:TEMP ("GTAIV_MU_DXVK_" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    try {
        $tgz = Join-Path $tmp $asset.name
        Write-Host "  Downloading $($asset.name) ($($rel.tag_name))..."
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $tgz -Headers $hdr -UseBasicParsing
        & $tarCmd.Source -xzf $tgz -C $tmp
        if ($LASTEXITCODE -ne 0) { throw "Failed to extract $($asset.name)." }

        $dll = Get-ChildItem -Path $tmp -Recurse -Filter "d3d9.dll" | Where-Object { $_.Directory.Name -eq "x32" } | Select-Object -First 1
        if (-not $dll) { throw "x32\d3d9.dll not found inside DXVK archive." }
        if (-not (Test-IsPe32 $dll.FullName)) { throw "Downloaded d3d9.dll is not 32-bit (x86)." }

        if (-not $WhatIf) {
            Copy-Item -Force -LiteralPath $dll.FullName -Destination (Join-Path $TargetGameDir "d3d9.dll")
            $confPath = Join-Path $TargetGameDir "dxvk.conf"
            if (-not (Test-Path -LiteralPath $confPath)) {
                $dxvkConf = @"
# DXVK configuration for GTA IV: The Complete Edition (32-bit D3D9 -> Vulkan)
# Low input latency for unlocked/high-FPS gameplay
d3d9.maxFrameLatency = 1
# Uncomment below to force VSync off regardless of in-game setting:
# d3d9.presentInterval = 0
"@
                Set-Content -Path $confPath -Value $dxvkConf -Encoding ASCII
            }
        }
        Write-Host "  Installed 32-bit DXVK ($($rel.tag_name)) -> d3d9.dll + dxvk.conf" -ForegroundColor Green
    } finally {
        Remove-Item -Recurse -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
    }
}

# ============================================================================
# Main Entry
# ============================================================================
if ($Uninstall) {
    Write-Banner "GTAIV.ModernUnlock - Uninstaller"
} else {
    Write-Banner "GTAIV.ModernUnlock - One-Click Installer (Steam Complete Edition)"
}

if ($WhatIf) {
    Write-Host "[DRY-RUN MODE] No files will be modified." -ForegroundColor Yellow
}

if (-not $GameDir) {
    $GameDir = Find-GtaIvDirectory
}

if ($GameDir) {
    Write-Host "Detected GTA IV folder:" -ForegroundColor Green
    Write-Host "  $GameDir"
    if (-not (Ask-YesNo "Use this folder?" $true)) {
        $GameDir = ""
    }
}

while (-not $GameDir -or -not (Test-Path -LiteralPath (Join-Path $GameDir "GTAIV.exe"))) {
    if ($Unattended) {
        Write-Error "Could not locate GTAIV.exe. Pass -GameDir 'C:\Path\To\Grand Theft Auto IV\GTAIV'."
    }
    Write-Host ""
    Write-Host "Enter the path to your GTAIV folder (the folder containing GTAIV.exe)," -ForegroundColor Yellow
    Write-Host "for example: C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
    $entered = (Read-Host "GTAIV folder path").Trim().Trim('"')
    if (Test-Path -LiteralPath (Join-Path $entered "GTAIV\GTAIV.exe")) {
        $entered = Join-Path $entered "GTAIV"
    }
    if (Test-Path -LiteralPath (Join-Path $entered "GTAIV.exe")) {
        $GameDir = $entered
    } else {
        Write-Host "GTAIV.exe was not found in '$entered'. Please check the path and try again." -ForegroundColor Red
    }
}

$exePath = Join-Path $GameDir "GTAIV.exe"
$exeVer = (Get-Item -LiteralPath $exePath).VersionInfo.FileVersion
Write-Host "Target executable: $exePath (v$exeVer)" -ForegroundColor Gray
if ($exeVer -and ($exeVer -notmatch "^1\.2\.0\.")) {
    Write-Host "WARNING: GTAIV.ModernUnlock targets Steam Complete Edition (1.2.0.32 / 1.2.0.43 / 1.2.0.59)." -ForegroundColor Yellow
    Write-Host "         Detected version is '$exeVer'. Some hooks may not match on downgraded builds." -ForegroundColor Yellow
}

$pluginsDir = Join-Path $GameDir "plugins"

# --- UNINSTALL FLOW ---
if ($Uninstall) {
    $removed = 0
    foreach ($f in @(
        (Join-Path $pluginsDir "GTAIV.ModernUnlock.asi"),
        (Join-Path $pluginsDir "GTAIV.ModernUnlock.log")
    )) {
        if (Test-Path -LiteralPath $f) {
            if (-not $WhatIf) { Remove-Item -Force -LiteralPath $f }
            Write-Host "  Removed: $f" -ForegroundColor Green
            $removed++
        }
    }

    $iniTarget = Join-Path $pluginsDir "GTAIV.ModernUnlock.ini"
    if ((Test-Path -LiteralPath $iniTarget) -and (Ask-YesNo "Also remove your GTAIV.ModernUnlock.ini settings file?" $false)) {
        if (-not $WhatIf) { Remove-Item -Force -LiteralPath $iniTarget }
        Write-Host "  Removed: $iniTarget" -ForegroundColor Green
        $removed++
    }

    $dxvkTarget = Join-Path $GameDir "d3d9.dll"
    if ((Test-Path -LiteralPath $dxvkTarget) -and (Ask-YesNo "Also remove DXVK (d3d9.dll and dxvk.conf)?" $false)) {
        if (-not $WhatIf) {
            Remove-Item -Force -LiteralPath $dxvkTarget -ErrorAction SilentlyContinue
            Remove-Item -Force -LiteralPath (Join-Path $GameDir "dxvk.conf") -ErrorAction SilentlyContinue
        }
        Write-Host "  Removed DXVK files." -ForegroundColor Green
        $removed++
    }

    $ualTarget = Join-Path $GameDir "dinput8.dll"
    if ((Test-Path -LiteralPath $ualTarget) -and (Ask-YesNo "Also remove Ultimate ASI Loader (dinput8.dll)?" $false)) {
        if (-not $WhatIf) { Remove-Item -Force -LiteralPath $ualTarget -ErrorAction SilentlyContinue }
        Write-Host "  Removed: $ualTarget" -ForegroundColor Green
        $removed++
    }

    Write-Host ""
    Write-Host "Uninstall complete ($removed item(s) processed)." -ForegroundColor Cyan
    exit 0
}

# --- INSTALL FLOW ---
$asiSrc = Resolve-PackageFile "GTAIV.ModernUnlock.asi"
$iniSrc = Resolve-PackageFile "GTAIV.ModernUnlock.ini"
if (-not $asiSrc) {
    Write-Error "GTAIV.ModernUnlock.asi was not found in the release package."
}
if (-not (Test-IsPe32 $asiSrc)) {
    Write-Error "GTAIV.ModernUnlock.asi failed 32-bit PE verification."
}

# Check for known conflicting mods / stale legacy loaders
$fusionFixPath = Join-Path $pluginsDir "GTAIV.EFLC.FusionFix.asi"
if (Test-Path -LiteralPath $fusionFixPath) {
    Write-Host ""
    Write-Host "WARNING: FusionFix (GTAIV.EFLC.FusionFix.asi) is already installed in plugins\." -ForegroundColor Yellow
    Write-Host "         Running both mods together with overlapping hooks can cause crashes." -ForegroundColor Yellow
    if (-not (Ask-YesNo "Continue installing GTAIV.ModernUnlock anyway?" $false)) {
        Write-Host "Installation cancelled." -ForegroundColor Yellow
        exit 0
    }
}

foreach ($legacy in @("dsound.dll", "xlive.dll")) {
    $legacyPath = Join-Path $GameDir $legacy
    if (Test-Path -LiteralPath $legacyPath) {
        Write-Host "WARNING: Legacy '$legacy' found in GTAIV folder. On Steam Complete Edition this often causes boot crashes." -ForegroundColor Yellow
    }
}

# 1. Install GTAIV.ModernUnlock.asi & .ini
if (-not $WhatIf) {
    New-Item -ItemType Directory -Force -Path $pluginsDir | Out-Null
    Copy-Item -Force -LiteralPath $asiSrc -Destination (Join-Path $pluginsDir "GTAIV.ModernUnlock.asi")
}
Write-Host ""
Write-Host "[1/3] Installed GTAIV.ModernUnlock.asi -> $pluginsDir" -ForegroundColor Green

$iniDst = Join-Path $pluginsDir "GTAIV.ModernUnlock.ini"
if ($iniSrc) {
    if (-not (Test-Path -LiteralPath $iniDst)) {
        if (-not $WhatIf) { Copy-Item -Force -LiteralPath $iniSrc -Destination $iniDst }
        Write-Host "      Installed default GTAIV.ModernUnlock.ini" -ForegroundColor Green
    } else {
        Write-Host "      Kept your existing GTAIV.ModernUnlock.ini (settings preserved)" -ForegroundColor Yellow
    }
}

# 2. Check / Download 32-bit Ultimate ASI Loader (dinput8.dll)
$ualDst = Join-Path $GameDir "dinput8.dll"
if (Test-Path -LiteralPath $ualDst) {
    Write-Host "[2/3] Ultimate ASI Loader (dinput8.dll) already present." -ForegroundColor Green
} elseif ($SkipDownloads) {
    Write-Host "[2/3] Skipped downloading Ultimate ASI Loader (-SkipDownloads). Place Win32 dinput8.dll next to GTAIV.exe." -ForegroundColor Yellow
} else {
    Write-Host ""
    if (Ask-YesNo "[2/3] dinput8.dll (32-bit Ultimate ASI Loader) is required to load .asi mods. Download it from GitHub now?" $true) {
        try {
            Download-UltimateAsiLoader $GameDir
        } catch {
            Write-Host "  Could not auto-download Ultimate ASI Loader: $($_.Exception.Message)" -ForegroundColor Red
            Write-Host "  Manual link: https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases (download Win32, not x64)" -ForegroundColor Yellow
        }
    } else {
        Write-Host "      Skipped. Download Win32 dinput8.dll from https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases" -ForegroundColor Yellow
    }
}

# 3. Check / Download 32-bit DXVK (x32/d3d9.dll)
$dxvkDst = Join-Path $GameDir "d3d9.dll"
if (Test-Path -LiteralPath $dxvkDst) {
    Write-Host "[3/3] Local d3d9.dll (DXVK / wrapper) already present." -ForegroundColor Green
} elseif ($SkipDownloads) {
    Write-Host "[3/3] Skipped downloading DXVK (-SkipDownloads)." -ForegroundColor Yellow
} else {
    Write-Host ""
    Write-Host "DXVK translates GTA IV's old DirectX 9 renderer to Vulkan (recommended for modern AMD, NVIDIA & Intel GPUs with Vulkan 1.3)." -ForegroundColor Gray
    if (Ask-YesNo "[3/3] Download and install 32-bit DXVK (d3d9.dll + dxvk.conf) from GitHub now?" $true) {
        try {
            Download-Dxvk32 $GameDir
        } catch {
            Write-Host "  Could not auto-download DXVK: $($_.Exception.Message)" -ForegroundColor Red
            Write-Host "  Manual link: https://github.com/doitsujin/dxvk/releases (copy x32\d3d9.dll next to GTAIV.exe)" -ForegroundColor Yellow
        }
    } else {
        Write-Host "      Skipped DXVK (game will run on native DirectX 9)." -ForegroundColor Yellow
    }
}

Write-Host ""
Write-Host "======================================================================" -ForegroundColor Green
Write-Host "  Installation Complete!" -ForegroundColor Green
Write-Host "======================================================================" -ForegroundColor Green
Write-Host "Next steps:"
Write-Host "  1. Launch Grand Theft Auto IV from Steam."
Write-Host "  2. In Options -> Graphics, turn VSync OFF for unlocked FPS (or set TargetFPS in plugins\GTAIV.ModernUnlock.ini)."
Write-Host "  3. Press F10 in-game anytime to toggle a temporary 30 FPS cap for QTEs (e.g. final helicopter climb)."
Write-Host "  4. Check plugins\GTAIV.ModernUnlock.log after launch to verify all patches loaded cleanly."
