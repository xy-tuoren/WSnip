cmake_minimum_required(VERSION 3.24)
project(WSnipHostedDesktopTests LANGUAGES CXX)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
add_executable(WSnipCleanDesktop clean_desktop.cpp)
target_compile_features(WSnipCleanDesktop PRIVATE cxx_std_20)
target_compile_definitions(WSnipCleanDesktop PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_link_libraries(WSnipCleanDesktop PRIVATE user32)

set(wsnip "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_executable(WSnipWindowCaptureTests
    ../window_capture.cpp
    ${wsnip}/src/win/capture_worker.cpp
    ${wsnip}/src/win/desktop_duplication.cpp
    ${wsnip}/src/win/graphics_capture.cpp
    ${wsnip}/src/win/hdr_screen.cpp
    ${wsnip}/src/win/screen.cpp
    ${wsnip}/src/win/window_capture.cpp
    ${wsnip}/src/win/worker_process.cpp
    ${wsnip}/src/core/hdr_tone_map.cpp
    ${wsnip}/src/core/image.cpp
    ${wsnip}/src/core/window_shadow.cpp)
target_include_directories(WSnipWindowCaptureTests PRIVATE ${wsnip}/src)
target_compile_features(WSnipWindowCaptureTests PRIVATE cxx_std_20)
target_compile_definitions(WSnipWindowCaptureTests PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(WSnipWindowCaptureTests PRIVATE d3d11 dxgi dwmapi gdi32 shcore runtimeobject ole32 uuid)
include(CTest)
add_test(NAME WSnipWindowCaptureTests COMMAND WSnipWindowCaptureTests)
add_test(NAME WSnipRegionWithoutPointerTests COMMAND WSnipWindowCaptureTests --without-pointer)
set_tests_properties(WSnipWindowCaptureTests PROPERTIES TIMEOUT 75 SKIP_RETURN_CODE 77)
set_tests_properties(WSnipRegionWithoutPointerTests PROPERTIES TIMEOUT 15 SKIP_RETURN_CODE 77)
