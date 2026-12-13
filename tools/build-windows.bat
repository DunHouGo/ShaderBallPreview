@echo off
rem SPDX-License-Identifier: MIT
setlocal
if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" if defined INCLUDE if defined LIB goto build

set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" goto missing_tools
set "vsroot="
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vsroot=%%i"
if not defined vsroot goto missing_tools
call "%vsroot%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=x64 -host_arch=x64 || exit /b 1

:build
pushd "%~dp0.." || exit /b 1
cmake --workflow --preset windows-msvc-release
set "result=%errorlevel%"
popd
exit /b %result%

:missing_tools
echo Install Visual Studio 2022 or Build Tools with Desktop development with C++ and a Windows SDK. 1>&2
exit /b 1
