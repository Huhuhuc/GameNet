@echo off
cd /d "%~dp0"
python tools\spectator.py
if errorlevel 1 pause
