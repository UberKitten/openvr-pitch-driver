@echo off
REM Friendly wrapper for install.ps1. Double-click or right-click "Run as administrator".
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1"
