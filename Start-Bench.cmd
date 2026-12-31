@echo off
setlocal
cd /d "%~dp0" || exit /b 1
set "BENCH_PY=%USERPROFILE%\CANFilter-Private\bench\app-env\Scripts\python.exe"
if exist "%BENCH_PY%" (
    "%BENCH_PY%" -B -m bench gui
) else (
    python -B -m bench gui
)
if errorlevel 1 pause
