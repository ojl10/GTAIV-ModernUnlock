param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",

    [Alias("Test")]
    [switch]$WithTests,

    [ValidateSet("Auto", "MSVC", "MinGW")]
    [string]$Toolchain = "Auto",

    # GTAIV.exe 1.2.0.59: with -WithTests, also checks the patches against the real game code
    [string]$GameExe = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $Root "build-x86"
$OutDir = Join-Path $BuildDir $Config

function Find-Executable {
    param(
        [string[]]$Names,
        [string[]]$ExtraDirs = @()
    )

    foreach ($name in $Names) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cmd) {
            return $cmd.Source
        }
    }

    foreach ($dir in $ExtraDirs) {
        if (-not $dir -or -not (Test-Path -LiteralPath $dir)) { continue }
        foreach ($name in $Names) {
            $cand = [System.IO.Path]::Combine($dir, $name)
            if (Test-Path -LiteralPath $cand) {
                return $cand
            }
        }
    }

    return $null
}

function Get-WinLibsBinDirs {
    $dirs = New-Object System.Collections.Generic.List[string]
    if ($env:LOCALAPPDATA) {
        $wingetRoot = [System.IO.Path]::Combine($env:LOCALAPPDATA, "Microsoft\WinGet\Packages")
        if (Test-Path -LiteralPath $wingetRoot) {
            Get-ChildItem -Path $wingetRoot -Directory -Filter "BrechtSanders.WinLibs*" -ErrorAction SilentlyContinue |
                Sort-Object Name -Descending |
                ForEach-Object {
                    $bin = [System.IO.Path]::Combine($_.FullName, "mingw32\bin")
                    if (Test-Path -LiteralPath $bin) {
                        $dirs.Add($bin)
                    }
                }
        }
    }
    foreach ($fallback in @("C:\mingw32\bin", "C:\msys64\mingw32\bin")) {
        if (Test-Path -LiteralPath $fallback) {
            $dirs.Add($fallback)
        }
    }
    return $dirs.ToArray()
}

$winLibsDirs = Get-WinLibsBinDirs

Write-Host "=== Building GTAIV.ModernUnlock (32-bit x86 / $Config) ===" -ForegroundColor Cyan

# Option 1: MSVC + CMake
if ($Toolchain -in @("Auto", "MSVC")) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $cmakeMsvc = Find-Executable -Names @("cmake.exe") -ExtraDirs $winLibsDirs
    if ((Test-Path $vswhere) -and $cmakeMsvc) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vsPath) {
            Write-Host "Using Visual Studio at: $vsPath" -ForegroundColor Green
            $msvcBuildDir = Join-Path $BuildDir "msvc"
            $buildTestsFlag = if ($WithTests) { "ON" } else { "OFF" }

            & $cmakeMsvc -S $Root -B $msvcBuildDir -A Win32 `
                "-DBUILD_TESTS=$buildTestsFlag" "-DGTAIV_EXE=$($GameExe -replace '\\', '/')" `
                "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$BuildDir" `
                "-DCMAKE_LIBRARY_OUTPUT_DIRECTORY=$BuildDir"
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

            & $cmakeMsvc --build $msvcBuildDir --config $Config --parallel
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

            New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
            Copy-Item -Force (Join-Path $Root "config\GTAIV.ModernUnlock.ini") (Join-Path $OutDir "GTAIV.ModernUnlock.ini")

            if ($WithTests) {
                Write-Host "Running offline unit tests..." -ForegroundColor Cyan
                $ctestMsvc = Join-Path (Split-Path -Parent $cmakeMsvc) "ctest.exe"
                & $ctestMsvc --test-dir $msvcBuildDir -C $Config --output-on-failure
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            }

            Write-Host "Output: $(Join-Path $OutDir 'GTAIV.ModernUnlock.asi')" -ForegroundColor Green
            exit 0
        }
    }
    if ($Toolchain -eq "MSVC") {
        Write-Error "MSVC Build Tools (x86/x64) or CMake not found."
    }
}

# Option 2: MinGW-w64 32-bit (i686-w64-mingw32-g++ or 32-bit g++)
$gxxPath = Find-Executable -Names @("i686-w64-mingw32-g++.exe") -ExtraDirs $winLibsDirs
if (-not $gxxPath) {
    $candGxx = Find-Executable -Names @("g++.exe") -ExtraDirs $winLibsDirs
    if ($candGxx) {
        $dumpmachine = & $candGxx -dumpmachine 2>$null
        if ($dumpmachine -match "^i[3-6]86") {
            $gxxPath = $candGxx
        }
    }
}

if ($gxxPath) {
    $gxxDir = Split-Path -Parent $gxxPath
    $env:PATH = "$gxxDir;$env:PATH"
    Write-Host "Using 32-bit MinGW compiler: $gxxPath" -ForegroundColor Green

    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

    $cmakeExe = Find-Executable -Names @("cmake.exe") -ExtraDirs @($gxxDir)
    $ninjaExe = Find-Executable -Names @("ninja.exe") -ExtraDirs @($gxxDir)

    if ($cmakeExe -and $ninjaExe) {
        Write-Host "Configuring with CMake + Ninja..." -ForegroundColor Cyan
        $mingwCmakeDir = Join-Path $BuildDir ("mingw-" + $Config.ToLowerInvariant())
        $buildTestsFlag = if ($WithTests) { "ON" } else { "OFF" }

        & $cmakeExe -S $Root -B $mingwCmakeDir -G Ninja `
            "-DCMAKE_BUILD_TYPE=$Config" `
            "-DCMAKE_CXX_COMPILER=$gxxPath" `
            "-DCMAKE_MAKE_PROGRAM=$ninjaExe" `
            "-DBUILD_TESTS=$buildTestsFlag" "-DGTAIV_EXE=$($GameExe -replace '\\', '/')" `
            "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$OutDir" `
            "-DCMAKE_LIBRARY_OUTPUT_DIRECTORY=$OutDir"
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        & $cmakeExe --build $mingwCmakeDir --parallel
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        Copy-Item -Force (Join-Path $Root "config\GTAIV.ModernUnlock.ini") (Join-Path $OutDir "GTAIV.ModernUnlock.ini")

        if ($WithTests) {
            Write-Host "Running offline unit tests via CTest..." -ForegroundColor Cyan
            $ctestExe = Find-Executable -Names @("ctest.exe") -ExtraDirs @((Split-Path -Parent $cmakeExe), $gxxDir)
            if ($ctestExe) {
                & $ctestExe --test-dir $mingwCmakeDir --output-on-failure --parallel 3
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            } else {
                & (Join-Path $OutDir "GTAIV.ModernUnlock.Tests.exe")
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            }
        }
    } else {
        Write-Host "Building directly with g++ (CMake/Ninja not both available)..." -ForegroundColor Cyan
        $optFlags = if ($Config -eq "Release") { @("-O2", "-DNDEBUG", "-s") } else { @("-g", "-O0") }

        $commonDefines = @(
            "-DWIN32_LEAN_AND_MEAN",
            "-DNOMINMAX",
            "-D_CRT_SECURE_NO_WARNINGS",
            "-D_WIN32_WINNT=0x0A00",
            "-DWINVER=0x0A00"
        )
        $commonWarnings = @("-Wall", "-Wextra", "-Wno-missing-field-initializers")
        $staticLink = @("-static-libgcc", "-static-libstdc++", "-static")

        # What CMake's configure_file does: build the default settings file into the mod
        $generated = Join-Path $OutDir "generated"
        New-Item -ItemType Directory -Force -Path $generated | Out-Null
        $ini = [System.IO.File]::ReadAllText((Join-Path $Root "config\GTAIV.ModernUnlock.ini"))
        $template = [System.IO.File]::ReadAllText((Join-Path $Root "src\core\default_ini.hpp.in"))
        [System.IO.File]::WriteAllText((Join-Path $generated "default_ini.hpp"), $template.Replace("@MODERNUNLOCK_DEFAULT_INI@", $ini))

        $includes = @("-I", (Join-Path $Root "src"), "-I", $generated)
        $libs = @("-ld3d9", "-ldxgi", "-lversion", "-lpsapi", "-luser32", "-lgdi32", "-lkernel32", "-ladvapi32")
        $dllMain = Join-Path $Root "src\dllmain.cpp"
        $CoreSources = @(Get-ChildItem -Path (Join-Path $Root "src") -Recurse -Filter "*.cpp" |
            ForEach-Object { $_.FullName } | Where-Object { $_ -ne $dllMain })

        $OutAsi = Join-Path $OutDir "GTAIV.ModernUnlock.asi"
        & $gxxPath -m32 -std=c++20 @optFlags -shared @commonWarnings @commonDefines @includes `
            $dllMain @CoreSources -o $OutAsi @libs @staticLink
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        Copy-Item -Force (Join-Path $Root "config\GTAIV.ModernUnlock.ini") (Join-Path $OutDir "GTAIV.ModernUnlock.ini")

        if ($WithTests) {
            Write-Host "Building offline unit tests..." -ForegroundColor Cyan
            foreach ($test in @(@("unit_tests.cpp", "Tests"), @("feature_tests.cpp", "FeatureTests"))) {
                $OutTest = Join-Path $OutDir "GTAIV.ModernUnlock.$($test[1]).exe"
                & $gxxPath -m32 -std=c++20 @optFlags @commonWarnings @commonDefines @includes `
                    (Join-Path $Root "tests\$($test[0])") @CoreSources -o $OutTest @libs @staticLink
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
                & $OutTest
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            }
        }
    }

    Write-Host "Built successfully: $(Join-Path $OutDir 'GTAIV.ModernUnlock.asi')" -ForegroundColor Green
    exit 0
}

Write-Host "ERROR: No 32-bit C++ compiler found on PATH or in WinGet WinLibs packages." -ForegroundColor Red
Write-Host "Install one of the following:" -ForegroundColor Yellow
Write-Host "  1) Lightweight 32-bit MinGW-w64 (WinLibs x86):"
Write-Host "     winget install --id BrechtSanders.WinLibs.POSIX.UCRT --architecture x86"
Write-Host "  2) Visual Studio 2022 Build Tools (Desktop C++ workload) + CMake:"
Write-Host "     winget install Microsoft.VisualStudio.2022.BuildTools Kitware.CMake"
exit 1
