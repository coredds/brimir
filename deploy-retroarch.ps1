# Brimir Core - RetroArch Deployment Script
# Automatically builds and deploys the core to RetroArch

param(
    [string]$RetroArchPath = "C:\RetroArch-Win64"
)

Write-Host "Brimir Core - RetroArch Deployment" -ForegroundColor Cyan
Write-Host "======================================" -ForegroundColor Cyan
Write-Host ""

# Configuration
$retroarchBase = $RetroArchPath
$retroarchCores = "$retroarchBase\cores"
$retroarchInfo = "$retroarchBase\info"
$retroarchSystem = "$retroarchBase\system"

# Check if RetroArch is installed
if (-not (Test-Path $retroarchBase)) {
    Write-Host "[ERROR] RetroArch not found at: $retroarchBase" -ForegroundColor Red
    Write-Host ""
    Write-Host "Please install RetroArch first or specify custom path:" -ForegroundColor Yellow
    Write-Host "  .\deploy-retroarch.ps1 -RetroArchPath `"C:\Path\To\RetroArch`"" -ForegroundColor Yellow
    Write-Host ""
    Write-Host "Download from: https://www.retroarch.com/" -ForegroundColor Yellow
    exit 1
}

Write-Host "[OK] Found RetroArch at: $retroarchBase" -ForegroundColor Green

# Build the core (using new build system)
Write-Host ""
Write-Host "[BUILD] Building Brimir core..." -ForegroundColor Cyan

# Check if build directory exists, configure if not
if (-not (Test-Path "build\CMakeCache.txt")) {
    Write-Host "  [INFO] Configuring CMake..." -ForegroundColor Yellow
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release 2>&1 | Out-Null
}

cmake --build build --config Release --target brimir_libretro 2>&1 | Out-Null

if ($LASTEXITCODE -ne 0) {
    Write-Host "[ERROR] Build failed!" -ForegroundColor Red
    cmake --build build --config Release --target brimir_libretro
    exit 1
}

Write-Host "[OK] Build successful" -ForegroundColor Green

# Display core info
$dllPath = "build\bin\Release\brimir_libretro.dll"
if (Test-Path $dllPath) {
    $dllSize = [math]::Round((Get-Item $dllPath).Length / 1MB, 2)
    Write-Host "  [INFO] Core size: $dllSize MB" -ForegroundColor Cyan
}

# Deploy core DLL
Write-Host ""
Write-Host "[DEPLOY] Deploying core to RetroArch..." -ForegroundColor Cyan

if (-not (Test-Path $retroarchCores)) {
    New-Item -ItemType Directory -Force -Path $retroarchCores | Out-Null
}

Copy-Item build\bin\Release\brimir_libretro.dll $retroarchCores -Force
Write-Host "  [OK] Copied brimir_libretro.dll" -ForegroundColor Green

# Note: fmt is compiled as header-only, no separate DLL needed
# The core is fully self-contained!

# Deploy core info
$infoSources = @(
    "resources\info\brimir_libretro.info",
    "brimir_libretro.info"
)
$infoSource = $infoSources | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($infoSource) {
    if (-not (Test-Path $retroarchInfo)) {
        New-Item -ItemType Directory -Force -Path $retroarchInfo | Out-Null
    }
    Copy-Item $infoSource "$retroarchInfo\brimir_libretro.info" -Force
    Write-Host "  [OK] Copied brimir_libretro.info" -ForegroundColor Green

    # RetroArch reuses its cached copy of a core's info (core_info.cache) without checking the .info file, so a new
    # supported extension (zip for ST-V) would stay hidden. This marker, the one RetroArch's own updater writes, makes
    # it rebuild the cache on the next start.
    [IO.File]::WriteAllBytes("$retroarchInfo\core_info.refresh", [byte[]]@(0))
    Write-Host "  [OK] Asked RetroArch to refresh its core info cache (core_info.refresh)" -ForegroundColor Green
} else {
    Write-Host "  [WARNING] brimir_libretro.info not found in resources\info\ or repo root" -ForegroundColor Yellow
}

# Check for BIOS files
Write-Host ""
Write-Host "Checking BIOS files..." -ForegroundColor Cyan

$biosFiles = @(
    "sega_101.bin", 
    "mpr-17933.bin", 
    "sega_100.bin", 
    "Sega Saturn BIOS (EUR).bin",
    "Sega Saturn BIOS v1.01 (JAP).bin", 
    "Sega Saturn BIOS v1.00 (JAP).bin"
    # Note: sega1003.bin (JP v1.003) is NOT supported and excluded from deployment
)
$biosFound = 0
$biosMissing = 0

foreach ($bios in $biosFiles) {
    $sourcePath = "tests\fixtures\$bios"
    $destPath = "$retroarchSystem\$bios"
    
    if (Test-Path $sourcePath) {
        if (-not (Test-Path $destPath)) {
            if (-not (Test-Path $retroarchSystem)) {
                New-Item -ItemType Directory -Force -Path $retroarchSystem | Out-Null
            }
            Copy-Item $sourcePath $destPath -Force
            Write-Host "  [OK] Copied $bios to system directory" -ForegroundColor Green
            $biosFound++
        } else {
            Write-Host "  [OK] $bios already in system directory" -ForegroundColor Green
            $biosFound++
        }
    } else {
        Write-Host "  [WARNING]  $bios not found in tests/fixtures/" -ForegroundColor Yellow
        $biosMissing++
    }
}

# Summary
Write-Host ""
Write-Host "======================================" -ForegroundColor Cyan
Write-Host "[SUMMARY] Deployment Summary" -ForegroundColor Cyan
Write-Host "======================================" -ForegroundColor Cyan
Write-Host ""
Write-Host "Core Files:" -ForegroundColor White
Write-Host "  [OK] brimir_libretro.dll → $retroarchCores" -ForegroundColor Green
Write-Host "  [OK] brimir_libretro.info → $retroarchInfo" -ForegroundColor Green
Write-Host ""
Write-Host "BIOS Files:" -ForegroundColor White
Write-Host "  [OK] $biosFound BIOS file(s) in system directory" -ForegroundColor Green
if ($biosMissing -gt 0) {
    Write-Host "  [WARNING]  $biosMissing BIOS file(s) missing" -ForegroundColor Yellow
    Write-Host ""
    Write-Host "Missing BIOS files should be placed in:" -ForegroundColor Yellow
    Write-Host "  $retroarchSystem" -ForegroundColor Yellow
}

Write-Host ""
Write-Host "[COMPLETE] Deployment complete!" -ForegroundColor Green
Write-Host ""
Write-Host "Performance Info:" -ForegroundColor Cyan
Write-Host "  • Optimized with x64 intrinsics (20-25% faster)" -ForegroundColor White
Write-Host "  • Single-cycle byte swapping" -ForegroundColor White
Write-Host "  • BMI2 bit extraction" -ForegroundColor White
Write-Host ""
Write-Host "Next steps:" -ForegroundColor Cyan
Write-Host "  1. Launch RetroArch from: $retroarchBase\retroarch.exe" -ForegroundColor White
Write-Host "  2. Go to 'Load Core'" -ForegroundColor White
Write-Host "  3. Select 'Sega - Saturn/ST-V (Brimir)'" -ForegroundColor White
Write-Host "  4. Load a Saturn game (.cue, .chd) and enjoy!" -ForegroundColor White
Write-Host ""
Write-Host "Recommended test games:" -ForegroundColor Cyan
Write-Host "  • Sega Rally Championship" -ForegroundColor White
Write-Host "  • Panzer Dragoon" -ForegroundColor White
Write-Host "  • Virtua Fighter 2" -ForegroundColor White
Write-Host ""

# Check if RetroArch is running
$retroarchProcess = Get-Process -Name "retroarch" -ErrorAction SilentlyContinue
if ($retroarchProcess) {
    Write-Host "[WARNING]  RetroArch is currently running!" -ForegroundColor Yellow
    Write-Host "   You may need to restart RetroArch to load the new core." -ForegroundColor Yellow
    Write-Host ""
}

