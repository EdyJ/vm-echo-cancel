@echo off
rem Bootstraps the pinned build tools into .venv, then configures, builds and tests.
setlocal
cd /d "%~dp0"

if not exist .venv\Scripts\python.exe python -m venv .venv || exit /b 1
.venv\Scripts\python.exe -m pip install --disable-pip-version-check --quiet -r requirements.txt || exit /b 1
.venv\Scripts\cmake.exe --workflow --preset smoke
