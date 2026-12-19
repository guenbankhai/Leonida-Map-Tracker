cmake_minimum_required(VERSION 3.20)
project(BlipMap LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include_directories(native-overlay/third_party/vise)  # VISE's game UI C ABI (MIT, licenses/VISE-LICENSE.txt)

if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ==============================================================================
# Edition 1: Native Game Map Direct Overlay (BlipMap.asi)
# ==============================================================================
add_library(BlipMap SHARED
    native-overlay/src/dllmain.cpp
    native-overlay/src/vicehook_dyn.cpp
    native-overlay/src/native_map_cam.cpp
    native-overlay/src/config.cpp
    native-overlay/src/map_data.cpp
    native-overlay/src/game_sync.cpp
    native-overlay/src/ui_strings.cpp
    native-overlay/src/tile_manager.cpp
    native-overlay/src/input_controller.cpp
    native-overlay/src/ui_renderer.cpp
    native-overlay/src/overlay_window.cpp
)
set_target_properties(BlipMap PROPERTIES
    PREFIX ""
    OUTPUT_NAME "BlipMap"
    SUFFIX ".asi"
)
target_compile_definitions(BlipMap PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
if (MSVC)
    target_compile_options(BlipMap PRIVATE
        /utf-8 /W4 /wd4100 /wd4244 /wd4267 /wd4996 /EHsc
        "$<$<CONFIG:Release>:/O2;/GL>"
    )
    target_link_options(BlipMap PRIVATE
        "$<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF>"
    )
endif()
target_link_libraries(BlipMap PRIVATE
    user32 gdi32 d3d11 dxgi d2d1 dwrite dcomp windowscodecs winmm shell32 ole32
)

add_executable(leonida_native_verify
    native-overlay/tests/test_verify.cpp
    native-overlay/src/vicehook_dyn.cpp
    native-overlay/src/native_map_cam.cpp
    native-overlay/src/config.cpp
    native-overlay/src/map_data.cpp
    native-overlay/src/game_sync.cpp
    native-overlay/src/ui_strings.cpp
    native-overlay/src/tile_manager.cpp
    native-overlay/src/input_controller.cpp
    native-overlay/src/ui_renderer.cpp
)
target_compile_definitions(leonida_native_verify PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
    LEONIDA_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
)
if (MSVC)
    target_compile_options(leonida_native_verify PRIVATE /utf-8 /W4 /wd4100 /wd4244 /wd4267 /wd4996 /EHsc)
endif()
target_link_libraries(leonida_native_verify PRIVATE
    user32 gdi32 d3d11 dxgi d2d1 dwrite windowscodecs winmm shell32 ole32
)
