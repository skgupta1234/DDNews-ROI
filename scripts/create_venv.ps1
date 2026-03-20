#!/usr/bin/env pwsh
<#
.SYNOPSIS
    Creates a Python virtual environment for the project
.DESCRIPTION
    This script creates a virtual environment and installs all dependencies
.NOTES
    Run this script before opening the project in VS Code
#>

param(
    [string]$PythonVersion = "python",
    [switch]$Force
)

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "Creating Python Virtual Environment" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan

$projectRoot = Split-Path $PSScriptRoot -Parent
$venvPath = Join-Path $projectRoot "venv"
$requirementsPath = Join-Path $projectRoot "requirements.txt"

# Check if venv already exists
if (Test-Path $venvPath) {
    if ($Force) {
        Write-Host "Removing existing virtual environment..." -ForegroundColor Yellow
        Remove-Item -Recurse -Force $venvPath
    } else {
        Write-Host "Virtual environment already exists at: $venvPath" -ForegroundColor Green
        Write-Host "Use -Force to recreate it" -ForegroundColor Yellow
        exit 0
    }
}

# Check Python installation
try {
    $pythonVersion = & $PythonVersion --version 2>&1
    Write-Host "Using Python: $pythonVersion" -ForegroundColor Green
} catch {
    Write-Host "Python not found! Please install Python 3.9 or later" -ForegroundColor Red
    exit 1
}

# Create virtual environment
Write-Host "`nCreating virtual environment..." -ForegroundColor Yellow
& $PythonVersion -m venv $venvPath

if ($LASTEXITCODE -ne 0) {
    Write-Host "Failed to create virtual environment!" -ForegroundColor Red
    exit $LASTEXITCODE
}

Write-Host "✓ Virtual environment created at: $venvPath" -ForegroundColor Green

# Activate venv and upgrade pip
Write-Host "`nUpgrading pip..." -ForegroundColor Yellow
& "$venvPath/Scripts/python.exe" -m pip install --upgrade pip

# Install requirements
if (Test-Path $requirementsPath) {
    Write-Host "`nInstalling dependencies from requirements.txt..." -ForegroundColor Yellow
    & "$venvPath/Scripts/python.exe" -m pip install -r $requirementsPath
    
    if ($LASTEXITCODE -ne 0) {
        Write-Host "Failed to install some dependencies!" -ForegroundColor Red
    } else {
        Write-Host "✓ All dependencies installed successfully" -ForegroundColor Green
    }
} else {
    Write-Host "⚠ requirements.txt not found at: $requirementsPath" -ForegroundColor Yellow
    
    # Install base requirements
    Write-Host "Installing base requirements..." -ForegroundColor Yellow
    & "$venvPath/Scripts/python.exe" -m pip install PyQt6 numpy opencv-python pyinstaller psutil
}

# Create activation script for manual use
$activateScript = @"
# This script activates the virtual environment
`$venvPath = "$venvPath"
& "`$venvPath/Scripts/Activate.ps1"
"@
$activateScript | Out-File -FilePath (Join-Path $projectRoot "activate.ps1") -Encoding UTF8

Write-Host "`n========================================" -ForegroundColor Cyan
Write-Host "Virtual Environment Setup Complete!" -ForegroundColor Green
Write-Host "========================================" -ForegroundColor Cyan
Write-Host "`nNext steps:" -ForegroundColor Yellow
Write-Host "1. Restart VS Code" -ForegroundColor White
Write-Host "2. VS Code will auto-detect the venv at: $venvPath" -ForegroundColor White
Write-Host "3. Select Python interpreter: Ctrl+Shift+P → Python: Select Interpreter" -ForegroundColor White
Write-Host "4. Choose the one with './venv/Scripts/python.exe'" -ForegroundColor White
Write-Host "`nOr manually activate:" -ForegroundColor Yellow
Write-Host "   .\activate.ps1" -ForegroundColor White
