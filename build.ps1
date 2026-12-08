$ErrorActionPreference = "Stop"

$ProjectDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$IdfPath = $env:IDF_PATH

if (-not $IdfPath) {
    Write-Host " Please check your ESP-IDF path >_>"
    exit 1
}

Write-Host "========================================"
Write-Host " ESP-IDF Build for Windows"
Write-Host "========================================"
Write-Host "IDF_PATH     : $IdfPath"
Write-Host "PROJECT_DIR  : $ProjectDir"
Write-Host "========================================"

if (-not (Test-Path "$IdfPath\export.ps1")) {
    Write-Error "ESP-IDF not found at: $IdfPath"
    Write-Host "Set environment variable IDF_PATH or update the default path in this script."
    exit 1
}

. "$IdfPath\install.ps1"
. "$IdfPath\export.ps1"
Set-Location $ProjectDir

Write-Host "[INFO] Building project..."
idf.py fullclean
# idf.py set-target esp32c3
idf.py build

if ($LASTEXITCODE -ne 0) {
    Write-Error "Build failed."
    exit $LASTEXITCODE
}

Write-Host "========================================"
Write-Host " Build completed successfully!"
Write-Host "========================================"
