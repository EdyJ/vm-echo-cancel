@echo off
rem Bootstraps the pinned build tools into .venv, then runs a workflow preset: smoke (configure,
rem build, test; the default) or package (smoke, then the release zip).
setlocal
cd /d "%~dp0"
set PRESET=%~1
if "%PRESET%"=="" set PRESET=smoke

if not exist .venv\Scripts\python.exe python -m venv .venv || exit /b 1
.venv\Scripts\python.exe -m pip install --disable-pip-version-check --quiet -r requirements.txt || exit /b 1
.venv\Scripts\cmake.exe --workflow --preset %PRESET%
