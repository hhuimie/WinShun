cmake_minimum_required(VERSION 3.21)
project(WinShunImeProbe LANGUAGES CXX)
if(NOT WIN32)
    message(FATAL_ERROR "This probe requires Windows.")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Qt6 6.12.1 EXACT REQUIRED COMPONENTS Core Gui Qml Quick)
qt_standard_project_setup(REQUIRES 6.8)
qt_add_executable(WinShunImeProbe WIN32 main.cpp)
qt_add_resources(WinShunImeProbe probe_qml PREFIX "/" FILES Probe.qml)
target_link_libraries(WinShunImeProbe PRIVATE Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick
    imm32 comctl32 ole32 advapi32 uuid user32 gdi32)
target_compile_definitions(WinShunImeProbe PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING)
if(MSVC)
    target_compile_options(WinShunImeProbe PRIVATE /utf-8 /W4 /permissive- /Zc:__cplusplus)
    target_link_options(WinShunImeProbe PRIVATE "/MANIFEST:EMBED"
        "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/probe.manifest")
endif()
enable_testing()
add_test(NAME ime_probe_default COMMAND WinShunImeProbe --self-test
    --output "${CMAKE_BINARY_DIR}/evidence/default")
add_test(NAME ime_probe_tsf_prewarm COMMAND WinShunImeProbe --self-test --tsf-prewarm
    --output "${CMAKE_BINARY_DIR}/evidence/tsf-prewarm")
set_tests_properties(ime_probe_default ime_probe_tsf_prewarm PROPERTIES
    TIMEOUT 30 ENVIRONMENT "QT_QUICK_BACKEND=software")
