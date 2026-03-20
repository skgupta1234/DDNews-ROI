#!/usr/bin/env pwsh
<#
.SYNOPSIS
    Activates the Python virtual environment in the current shell
.DESCRIPTION
    This script activates the venv and shows which Python is being used
#>

$projectRoot = Split-Path $PSScriptRoot -Parent
$venvPath = Join-Path $projectRoot "venv"
$activateScript = Join-Path $venvPath "Scripts/Activate.ps1"

if (-not (Test-Path $venvPath)) {
    Write-Host "Virtual environment not found at: $venvPath" -ForegroundColor Red
    Write-Host "Run '.\scripts\create_venv.ps1' first" -ForegroundColor Yellow
    exit 1
}

if (-not (Test-Path $activateScript)) {
    Write-Host "Activation script not found!" -ForegroundColor Red
    exit 1
}

# Activate the virtual environment
& $activateScript

# Show activation result
Write-Host "`n========================================" -ForegroundColor Cyan
Write-Host "Virtual Environment Activated!" -ForegroundColor Green
Write-Host "========================================" -ForegroundColor Cyan
Write-Host "Python: $(Get-Command python)" -ForegroundColor Green
Write-Host "Pip:    $(Get-Command pip)" -ForegroundColor Green
Write-Host "`nTo deactivate, run: deactivate" -ForegroundColor Yellow