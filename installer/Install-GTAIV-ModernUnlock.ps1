param(
    [string]$GameDir = "",
    [switch]$Uninstall,
    [switch]$SkipDownloads,
    [switch]$Unattended,
    [switch]$WhatIf
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue" # the progress bar makes downloads many times slower in Windows PowerShell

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

# Fixed versions, checked against the SHA-256 that GitHub lists for them. A file that was changed on the way, or
# replaced later, is never installed. To move to a newer version, change Version, Url and Sha256 together.
$Downloads = @{
    AsiLoader = @{
        Name    = "Ultimate ASI Loader (32-bit)"
        Version = "10.1.4"
        Url     = "https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/download/v10.1.4/Ultimate-ASI-Loader-NoPDB.zip"
        Sha256  = "3b4b3a491ae0a55cb9c2a4ad0106dc4126368a7efb2e02d39d4f7119fd129a0a"
    }
    Dxvk = @{
        Name    = "DXVK"
        Version = "3.2.1"
        Url     = "https://github.com/doitsujin/dxvk/releases/download/v3.2.1/dxvk-3.2.1.tar.gz"
        Sha256  = "18798917339c189a6b310f7f72a52fb85bbffc3b2c947b7934b5d271e522405c"
    }
}

function Assert-Sha256([string]$FilePath, [string]$Expected) {
    $actual = (Get-FileHash -LiteralPath $FilePath -Algorithm SHA256).Hash
    if ($actual -ne $Expected) {
        throw "The downloaded file is not the expected one, so it was not installed (SHA-256 is $actual, should be $Expected)."
    }
}

function New-TempFolder {
    $path = Join-Path ([System.IO.Path]::GetTempPath()) ("GTAIV_MU_" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $path | Out-Null
    return $path
}

# Downloads into $Folder and returns the path of the verified file.
function Get-VerifiedDownload($Item, [string]$Folder) {
    $file = Join-Path $Folder ([System.IO.Path]::GetFileName($Item.Url))
    Write-Host "  Downloading $($Item.Name) $($Item.Version)..."
    Invoke-WebRequest -Uri $Item.Url -OutFile $file -UserAgent "GTAIV.ModernUnlock-Installer" -UseBasicParsing
    Assert-Sha256 $file $Item.Sha256
    Write-Host "  Checksum is correct." -ForegroundColor Gray
    return $file
}

function Install-UltimateAsiLoader([string]$TargetGameDir) {
    $item = $Downloads.AsiLoader
    if ($WhatIf) {
        Write-Host "  Would download and install $($item.Name) $($item.Version) as dinput8.dll"
        return
    }
    $tmp = New-TempFolder
    try {
        $zip = Get-VerifiedDownload $item $tmp
        $out = Join-Path $tmp "files"
        Expand-Archive -LiteralPath $zip -DestinationPath $out
        $dll = Get-ChildItem -Path $out -Recurse -Filter "dinput8.dll" | Select-Object -First 1
        if (-not $dll) { throw "dinput8.dll not found inside the downloaded archive." }
        if (-not (Test-IsPe32 $dll.FullName)) { throw "The downloaded dinput8.dll is not 32-bit (x86)." }
        Copy-Item -Force -LiteralPath $dll.FullName -Destination (Join-Path $TargetGameDir "dinput8.dll")
        Write-Host "  Installed $($item.Name) $($item.Version) -> dinput8.dll" -ForegroundColor Green
    } finally {
        Remove-Item -Recurse -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
    }
}

function Install-Dxvk32([string]$TargetGameDir) {
    $item = $Downloads.Dxvk
    if ($WhatIf) {
        Write-Host "  Would download and install $($item.Name) $($item.Version) as d3d9.dll, with a dxvk.conf"
        return
    }
    $tarCmd = Get-Command tar.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $tarCmd) { throw "Windows' own 'tar' tool was not found; please install DXVK by hand." }

    $tmp = New-TempFolder
    try {
        $tgz = Get-VerifiedDownload $item $tmp
        $out = Join-Path $tmp "files"
        New-Item -ItemType Directory -Path $out | Out-Null
        & $tarCmd.Source -xzf $tgz -C $out
        if ($LASTEXITCODE -ne 0) { throw "The archive could not be unpacked." }
        $dll = Get-ChildItem -Path $out -Recurse -Filter "d3d9.dll" | Where-Object { $_.Directory.Name -eq "x32" } | Select-Object -First 1
        if (-not $dll) { throw "x32\d3d9.dll not found inside the DXVK archive." }
        if (-not (Test-IsPe32 $dll.FullName)) { throw "The downloaded d3d9.dll is not 32-bit (x86)." }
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
            Set-Content -LiteralPath $confPath -Value $dxvkConf -Encoding ASCII
        }
        Write-Host "  Installed $($item.Name) $($item.Version) -> d3d9.dll + dxvk.conf" -ForegroundColor Green
    } finally {
        Remove-Item -Recurse -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
    }
}

function Read-IniValues([string[]]$Lines) {
    $values = [ordered]@{}
    $section = ""
    foreach ($line in $Lines) {
        if ($line -match '^\s*\[([^\]]+)\]') {
            $section = $Matches[1].Trim()
            if (-not $values.Contains($section)) { $values[$section] = [ordered]@{} }
        } elseif ($section -and $line -match '^\s*([^;#=\s][^=]*?)\s*=\s*(.*)$') {
            $values[$section][$Matches[1]] = $Matches[2].TrimEnd()
        }
    }
    return $values
}

# The new settings file with the player's own values filled in. Returns $null if the old file already has every setting.
function Merge-Settings([string[]]$NewLines, [string[]]$OldLines) {
    $new = Read-IniValues $NewLines
    $old = Read-IniValues $OldLines
    $complete = $true
    foreach ($section in $new.Keys) {
        if (-not $old.Contains($section)) { $complete = $false; break }
        if ($section -eq "MissionCaps") { continue } # the player's own list
        foreach ($key in $new[$section].Keys) {
            if (-not $old[$section].Contains($key)) { $complete = $false }
        }
    }
    if ($complete) { return $null }

    $result = New-Object System.Collections.Generic.List[string]
    $section = ""
    $addOwnEntries = {
        # Entries only the player has, such as their own mission caps
        if ($section -and $old.Contains($section)) {
            $own = @($old[$section].Keys | Where-Object { -not $new[$section].Contains($_) })
            if ($own.Count) {
                while ($result.Count -and -not $result[$result.Count - 1].Trim()) { $result.RemoveAt($result.Count - 1) }
                foreach ($key in $own) { $result.Add("$key=$($old[$section][$key])") }
                $result.Add("")
            }
        }
    }
    foreach ($line in $NewLines) {
        if ($line -match '^\s*\[([^\]]+)\]') {
            . $addOwnEntries
            $section = $Matches[1].Trim()
        } elseif ($section -and $line -match '^\s*([^;#=\s][^=]*?)\s*=' -and $old.Contains($section)) {
            $key = $Matches[1]
            if ($old[$section].Contains($key)) {
                $result.Add("$key=$($old[$section][$key])")
                continue
            }
            if ($section -eq "MissionCaps") { continue } # removed by the player
        }
        $result.Add($line)
    }
    . $addOwnEntries
    return ,$result.ToArray()
}

function Find-FusionFix([string]$TargetGameDir) {
    foreach ($folder in @("plugins", "scripts", "update", ".")) {
        $path = Join-Path (Join-Path $TargetGameDir $folder) "GTAIV.EFLC.FusionFix.asi"
        if (Test-Path -LiteralPath $path) { return $path }
    }
    return ""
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

if (Get-Process -Name "GTAIV" -ErrorAction SilentlyContinue) {
    Write-Host "GTA IV is running. Please close it first, then start this again." -ForegroundColor Red
    exit 1
}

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

    $dataDir = Join-Path $pluginsDir "GTAIV.ModernUnlock"
    if ((Test-Path -LiteralPath $dataDir) -and (Ask-YesNo "Also remove its session reports, old logs and crash dumps (plugins\GTAIV.ModernUnlock\)?" $false)) {
        if (-not $WhatIf) { Remove-Item -Recurse -Force -LiteralPath $dataDir }
        Write-Host "  Removed: $dataDir" -ForegroundColor Green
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
$fusionFixPath = Find-FusionFix $GameDir
if ($fusionFixPath) {
    Write-Host ""
    Write-Host "FusionFix is installed. GTAIV.ModernUnlock will run in companion mode next to it:" -ForegroundColor Cyan
    Write-Host "  FusionFix keeps doing the game fixes; this mod adds session reports, crash reports, the overlay and smart FPS caps."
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
        $merged = Merge-Settings (Get-Content -LiteralPath $iniSrc) (Get-Content -LiteralPath $iniDst)
        if ($merged) {
            if (-not $WhatIf) {
                Copy-Item -Force -LiteralPath $iniDst -Destination "$iniDst.old"
                [System.IO.File]::WriteAllLines($iniDst, [string[]]$merged) # UTF-8 without a byte order mark
            }
            Write-Host "      Added the new settings to your GTAIV.ModernUnlock.ini and kept your values (old file: GTAIV.ModernUnlock.ini.old)" -ForegroundColor Green
        } else {
            Write-Host "      Kept your existing GTAIV.ModernUnlock.ini" -ForegroundColor Green
        }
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
            Install-UltimateAsiLoader $GameDir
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
            Install-Dxvk32 $GameDir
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
Write-Host "  4. Press F11 in-game to show FPS, frame times and free memory."
Write-Host "  5. After each session, or a crash, start the game again and open"
Write-Host "     plugins\GTAIV.ModernUnlock\Last session report.html"
