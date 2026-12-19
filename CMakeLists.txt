cmake_minimum_required(VERSION 3.20)
project(QuickShot VERSION 1.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "QuickShot targets Windows 11 only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(QuickShot WIN32
    src/main.cpp
    src/AppConfig.cpp
    src/ScreenCapture.cpp
    src/ImageExport.cpp
    src/Annotation.cpp
    src/CaptureOverlay.cpp
    src/PinWindow.cpp
    src/SettingsDialog.cpp
    res/QuickShot.rc
)

target_compile_definitions(QuickShot PRIVATE UNICODE _UNICODE)

if(MSVC)
    target_compile_options(QuickShot PRIVATE /utf-8 /W4 /EHsc)
    set_property(TARGET QuickShot PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_link_options(QuickShot PRIVATE /SUBSYSTEM:WINDOWS)
    # Disable default manifest generation since QuickShot.rc embeds QuickShot.manifest
    target_link_options(QuickShot PRIVATE /MANIFEST:NO)
endif()

# Strictly Windows built-in UI/Graphics libraries only — ZERO network libraries
target_link_libraries(QuickShot PRIVATE
    user32
    gdi32
    gdiplus
    dwmapi
    shell32
    comdlg32
    ole32
    shlwapi
    advapi32
)
