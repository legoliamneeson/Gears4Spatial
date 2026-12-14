@echo off
setlocal
cd /d "%~dp0"
if exist "runtime\python.exe" (
    "runtime\python.exe" -B "audio_report.py"
) else (
    py -3.13 -B "audio_report.py"
)
pause
