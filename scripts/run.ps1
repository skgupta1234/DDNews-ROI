param(
    [switch]$Debug
)

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "Running Broadcast Application" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan

$projectRoot = Split-Path $PSScriptRoot -Parent
$pythonBindings = Join-Path $projectRoot "python_bindings"

Set-Location $pythonBindings

# Check if DLL exists
if (-not (Test-Path "video_engine.dll")) {
    Write-Host "Warning: video_engine.dll not found!" -ForegroundColor Yellow
    Write-Host "Running in mock mode..." -ForegroundColor Yellow
}

# Set Python path
$env:PYTHONPATH = $projectRoot

if ($Debug) {
    Write-Host "Starting with debug output..." -ForegroundColor Cyan
    python -m trace --trace main_window.py
} else {
    python main_window.py
}

if ($LASTEXITCODE -ne 0) {
    Write-Host "Application exited with error code: $LASTEXITCODE" -ForegroundColor Red
    pause
}
