@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Visual Studio Installer ^(vswhere.exe^) was not found.
    exit /b 1
)

set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
    echo Visual Studio 2022 with the C++ x64 tools was not found.
    exit /b 1
)

set "CMAKE_BIN=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"

"%CMAKE_BIN%\cmake.exe" --preset debug-o1
if errorlevel 1 exit /b %errorlevel%

"%CMAKE_BIN%\cmake.exe" --build --preset debug-o1 --parallel
if errorlevel 1 exit /b %errorlevel%

"%CMAKE_BIN%\ctest.exe" --preset debug-o1
exit /b %errorlevel%

