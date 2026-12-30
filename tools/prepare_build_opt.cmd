@echo off
setlocal DisableDelayedExpansion

rem Keep the destination timestamp if it is already empty. Hook 5 handles sketch options.
if exist "%~1" exit /b 0
if not exist "%~2" goto create_empty
if "%~z2"=="0" exit /b 0

:create_empty
type nul > "%~2"
exit /b %errorlevel%
