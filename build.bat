@echo off
setlocal enabledelayedexpansion

set "SCRIPT_DIR=%~dp0"
set "BUILD_MODE=Release"
if /I "%~1"=="debug" set "BUILD_MODE=Debug"

REM Locate Visual Studio 2022 Build Tools / Community / Pro / Enterprise via vswhere
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [ERROR] vswhere.exe not found. Please install Visual Studio 2022 Build Tools.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VS_PATH=%%i"
)

if not defined VS_PATH (
    echo [ERROR] MSVC x64 toolset not found in Visual Studio installation.
    exit /b 1
)

call "%VS_PATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize vcvars64 environment.
    exit /b 1
)

set "OUT_DIR=%SCRIPT_DIR%build\%BUILD_MODE%"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"

echo [QuickShot] Compiling resources (%BUILD_MODE%)...
rc /nologo /c65001 /fo "%OUT_DIR%\QuickShot.res" "%SCRIPT_DIR%res\QuickShot.rc"
if errorlevel 1 exit /b 1

if /I "%BUILD_MODE%"=="Debug" (
    set "CFLAGS=/nologo /std:c++20 /utf-8 /EHsc /W4 /WX- /Zi /Od /MTd /DUNICODE /D_UNICODE /D_DEBUG"
    set "LFLAGS=/nologo /SUBSYSTEM:WINDOWS /MANIFEST:NO /DEBUG"
) else (
    set "CFLAGS=/nologo /std:c++20 /utf-8 /EHsc /W4 /O2 /GL /Gy /MT /DNDEBUG /DUNICODE /D_UNICODE"
    set "LFLAGS=/nologo /SUBSYSTEM:WINDOWS /MANIFEST:NO /LTCG /OPT:REF /OPT:ICF"
)

echo [QuickShot] Compiling C++20 sources (%BUILD_MODE%)...
cl %CFLAGS% /Fo"%OUT_DIR%\\" ^
    "%SCRIPT_DIR%src\main.cpp" ^
    "%SCRIPT_DIR%src\AppConfig.cpp" ^
    "%SCRIPT_DIR%src\ScreenCapture.cpp" ^
    "%SCRIPT_DIR%src\ImageExport.cpp" ^
    "%SCRIPT_DIR%src\Annotation.cpp" ^
    "%SCRIPT_DIR%src\CaptureOverlay.cpp" ^
    "%SCRIPT_DIR%src\PinWindow.cpp" ^
    "%SCRIPT_DIR%src\SettingsDialog.cpp" ^
    "%OUT_DIR%\QuickShot.res" ^
    /Fe"%OUT_DIR%\QuickShot.exe" ^
    /link %LFLAGS% ^
    user32.lib gdi32.lib gdiplus.lib dwmapi.lib shell32.lib comdlg32.lib ole32.lib shlwapi.lib advapi32.lib

if errorlevel 1 (
    echo [ERROR] Build failed!
    exit /b 1
)

echo.
echo [SUCCESS] Built: %OUT_DIR%\QuickShot.exe
for %%A in ("%OUT_DIR%\QuickShot.exe") do echo [SIZE] %%~zA bytes
endlocal
