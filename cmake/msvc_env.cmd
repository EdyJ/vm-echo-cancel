@echo off
rem Runs the command given as arguments inside an x64 MSVC environment.
rem Inputs (environment): VCVARSALL, WINSDK_VERSION, VCTOOLS_VERSION.
call "%VCVARSALL%" x64 %WINSDK_VERSION% -vcvars_ver=%VCTOOLS_VERSION% >nul || exit /b 1
%*
exit /b %ERRORLEVEL%
