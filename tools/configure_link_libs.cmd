@echo off
REM SPDX-License-Identifier: Apache-2.0
REM Arduino IDE only (Windows): write {build.path}\link_libs.txt for the final link.
REM Matter sketch + lib\libbt.matter.a: replace -lbt with -lbt.matter in flags\ld_libs.

setlocal EnableExtensions EnableDelayedExpansion

if "%~2"=="" (
	echo usage: configure_link_libs.cmd ^<build.path^> ^<compiler.sdk.path^> >&2
	exit /b 2
)

set "BUILD_PATH=%~1"
set "SDK_PATH=%~2"
set "FLAGS_DIR=%SDK_PATH%\flags"
set "OUT=%BUILD_PATH%\link_libs.txt"
set "LD_LIBS=%FLAGS_DIR%\ld_libs"

if not exist "%LD_LIBS%" (
	echo configure_link_libs: missing %LD_LIBS% >&2
	exit /b 1
)

set "SWAP_MATTER_BT=0"
if exist "%BUILD_PATH%\libraries\Matter" if exist "%SDK_PATH%\lib\libbt.matter.a" set "SWAP_MATTER_BT=1"

REM Use normal archive extraction for Hosted. Raw Wi-Fi callers initialize it on demand.
set "LAZY_HOSTED=0"
for %%I in ("%SDK_PATH%") do (
	if /i "%%~nxI"=="esp32p4" set "LAZY_HOSTED=1"
	if /i "%%~nxI"=="esp32p4_es" set "LAZY_HOSTED=1"
)

if "!SWAP_MATTER_BT!!LAZY_HOSTED!" neq "00" (
	REM Pass paths via env vars so PowerShell never single-quotes user/profile paths (e.g. O'Brien).
	set "CONFIGURE_LD_LIBS=!LD_LIBS!"
	set "CONFIGURE_OUT=!OUT!"
	powershell -NoProfile -ExecutionPolicy Bypass -Command ^
		"$t=[IO.File]::ReadAllText($env:CONFIGURE_LD_LIBS);" ^
		"if ($env:SWAP_MATTER_BT -eq '1') { $t=[regex]::Replace($t,'(^| )-lbt( |$)','$1-lbt.matter$2') };" ^
		"if ($env:LAZY_HOSTED -eq '1') { $t=[regex]::Replace($t,'(^|[ \t])-Wl,--whole-archive[ \t]+-lespressif__esp_hosted[ \t]+-Wl,--no-whole-archive([ \t]|$)','$1-lespressif__esp_hosted -Wl,--wrap=esp_wifi_remote_init$2') };" ^
		"[IO.File]::WriteAllText($env:CONFIGURE_OUT, $t)"
	if errorlevel 1 (
		echo configure_link_libs: failed to write %OUT% >&2
		exit /b 1
	)
) else (
	copy /y "%LD_LIBS%" "%OUT%" >nul
)

exit /b 0
