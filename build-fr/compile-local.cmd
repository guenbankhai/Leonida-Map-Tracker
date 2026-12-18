@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
set "SRC=..\native-overlay\src"
set "LEONIDA_FLAGS=/nologo /std:c++20 /utf-8 /EHsc /MT /O2 /W4 /wd4100 /wd4244 /wd4267 /wd4996 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /I..\native-overlay\third_party\vise"
set "LEONIDA_LIBS=user32.lib gdi32.lib d3d11.lib dxgi.lib d2d1.lib dwrite.lib dcomp.lib windowscodecs.lib winmm.lib shell32.lib ole32.lib"
cl %LEONIDA_FLAGS% /LD "%SRC%\dllmain.cpp" "%SRC%\vicehook_dyn.cpp" "%SRC%\native_map_cam.cpp" "%SRC%\config.cpp" "%SRC%\map_data.cpp" "%SRC%\game_sync.cpp" "%SRC%\ui_strings.cpp" "%SRC%\tile_manager.cpp" "%SRC%\input_controller.cpp" "%SRC%\ui_renderer.cpp" "%SRC%\overlay_window.cpp" /link /OUT:LeonidaNativeMap.asi %LEONIDA_LIBS%
if errorlevel 1 exit /b 1
cl %LEONIDA_FLAGS% "..\native-overlay\tests\test_verify.cpp" vicehook_dyn.obj native_map_cam.obj config.obj map_data.obj game_sync.obj ui_strings.obj tile_manager.obj ui_renderer.obj input_controller.obj /Fe:leonida_native_verify.exe /link %LEONIDA_LIBS%
if errorlevel 1 exit /b 1
cl %LEONIDA_FLAGS% "..\native-overlay\tests\test_no_graphics.cpp" vicehook_dyn.obj native_map_cam.obj config.obj map_data.obj game_sync.obj ui_strings.obj tile_manager.obj ui_renderer.obj input_controller.obj overlay_window.obj /Fe:leonida_no_graphics_verify.exe /link %LEONIDA_LIBS%
if errorlevel 1 exit /b 1
