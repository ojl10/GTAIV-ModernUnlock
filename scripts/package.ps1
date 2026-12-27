param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",

    [string]$OutputZip = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildScript = Join-Path $PSScriptRoot "build.ps1"

if (-not $OutputZip) {
    $OutputZip = Join-Path $Root "dist\GTAIV.ModernUnlock-win32.zip"
}

Write-Host "=== Packaging GTAIV.ModernUnlock ($Config) ===" -ForegroundColor Cyan

# 1. Build the requested configuration
& $BuildScript -Config $Config
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$AsiPath = Join-Path $Root "build-x86\$Config\GTAIV.ModernUnlock.asi"
$IniPath = Join-Path $Root "config\GTAIV.ModernUnlock.ini"
$ReadmePath = Join-Path $Root "README.md"
$LicensePath = Join-Path $Root "LICENSE"
$InstallBat = Join-Path $Root "installer\Install.bat"
$UninstallBat = Join-Path $Root "installer\Uninstall.bat"
$InstallPs1 = Join-Path $Root "installer\Install-GTAIV-ModernUnlock.ps1"

foreach ($required in @($AsiPath, $IniPath, $ReadmePath, $LicensePath, $InstallBat, $UninstallBat, $InstallPs1)) {
    if (-not (Test-Path $required)) {
        Write-Error "Required release file missing: $required"
    }
}

# 2. Verify static runtime linkage via objdump when available
function Find-Objdump {
    $cmd = Get-Command objdump.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }

    if ($env:LOCALAPPDATA) {
        $wingetRoot = [System.IO.Path]::Combine($env:LOCALAPPDATA, "Microsoft\WinGet\Packages")
        if (Test-Path -LiteralPath $wingetRoot) {
            $found = Get-ChildItem -Path $wingetRoot -Directory -Filter "BrechtSanders.WinLibs*" -ErrorAction SilentlyContinue |
                Sort-Object Name -Descending |
                ForEach-Object { [System.IO.Path]::Combine($_.FullName, "mingw32\bin\objdump.exe") } |
                Where-Object { Test-Path -LiteralPath $_ } |
                Select-Object -First 1
            if ($found) { return $found }
        }
    }

    foreach ($cand in @("C:\mingw32\bin\objdump.exe", "C:\msys64\mingw32\bin\objdump.exe")) {
        if (Test-Path -LiteralPath $cand) { return $cand }
    }
    return $null
}

$objdump = Find-Objdump
if ($objdump) {
    Write-Host "Auditing PE imports/exports with: $objdump" -ForegroundColor Cyan
    $peDump = & $objdump -p $AsiPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Error "objdump failed on '$AsiPath'."
    }

    $dllLines = $peDump | Select-String "DLL Name:"
    foreach ($line in $dllLines) {
        Write-Host ("  " + $line.Line.Trim()) -ForegroundColor DarkGray
        if ($line.Line -match "(?i)(libgcc|libstdc\+\+|libwinpthread)") {
            Write-Error "Forbidden external MinGW runtime DLL import detected: $($line.Line.Trim())"
        }
    }

    $hasExport = $peDump | Select-String -SimpleMatch "InitializeASI"
    if (-not $hasExport) {
        Write-Error "Expected export 'InitializeASI' was not found in '$AsiPath'."
    }
    Write-Host "Static linkage & InitializeASI export verified." -ForegroundColor Green
} else {
    Write-Warning "objdump.exe not found; skipping automated PE import/export verification."
}

# 3. Stage clean release payload in a temporary directory
$DistDir = Split-Path -Parent $OutputZip
if ($DistDir) {
    New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
}

$StageDir = Join-Path ([System.IO.Path]::GetTempPath()) ("GTAIV.ModernUnlock_stage_" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

try {
    New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "plugins"), (Join-Path $StageDir "installer") | Out-Null
    Copy-Item -Force $InstallBat (Join-Path $StageDir "Install.bat")
    Copy-Item -Force $UninstallBat (Join-Path $StageDir "Uninstall.bat")
    Copy-Item -Force $InstallPs1 (Join-Path $StageDir "installer\Install-GTAIV-ModernUnlock.ps1")
    Copy-Item -Force $AsiPath (Join-Path $StageDir "plugins\GTAIV.ModernUnlock.asi")
    Copy-Item -Force $IniPath (Join-Path $StageDir "plugins\GTAIV.ModernUnlock.ini")
    Copy-Item -Force $ReadmePath (Join-Path $StageDir "README.md")
    Copy-Item -Force $LicensePath (Join-Path $StageDir "LICENSE")

    if (Test-Path -LiteralPath $OutputZip) {
        Remove-Item -Force -LiteralPath $OutputZip
    }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::CreateFromDirectory(
        $StageDir,
        $OutputZip,
        [System.IO.Compression.CompressionLevel]::Optimal,
        $false
    )
} finally {
    if (Test-Path $StageDir) {
        Remove-Item -Recurse -Force $StageDir -ErrorAction SilentlyContinue
    }
}

# 4. Verify archive contents
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead($OutputZip)
try {
    $entryNames = @($zip.Entries | ForEach-Object { ($_.FullName -replace '\\', '/') })
    Write-Host "Created archive: $OutputZip" -ForegroundColor Green
    foreach ($entry in $zip.Entries) {
        Write-Host ("  - {0} ({1:N0} bytes)" -f ($entry.FullName -replace '\\', '/'), $entry.Length)
    }

    $expected = @(
        "Install.bat",
        "Uninstall.bat",
        "installer/Install-GTAIV-ModernUnlock.ps1",
        "plugins/GTAIV.ModernUnlock.asi",
        "plugins/GTAIV.ModernUnlock.ini",
        "README.md",
        "LICENSE"
    )
    $missing = $expected | Where-Object { $_ -notin $entryNames }
    $extra = $entryNames | Where-Object { $_ -notin $expected }
    if ($missing -or $extra) {
        Write-Error "Archive contents mismatch. Missing: [$($missing -join ', ')] Extra: [$($extra -join ', ')]"
    }
} finally {
    $zip.Dispose()
}
