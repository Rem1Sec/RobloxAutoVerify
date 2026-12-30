cmake_minimum_required(VERSION 3.20)
project(RobloxAutoVerify LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "RobloxAutoVerify is a Windows-only Win32 application.")
endif()

add_executable(RobloxAutoVerify WIN32
    src/main.cpp
    src/watcher.cpp
    src/window_watch.cpp
    src/button_finder.cpp
    src/input_sender.cpp
    src/app_state.hpp
    src/watcher.hpp
    src/window_watch.hpp
    src/button_finder.hpp
    src/input_sender.hpp
    src/app.manifest
)

target_compile_features(RobloxAutoVerify PRIVATE cxx_std_20)
target_include_directories(RobloxAutoVerify PRIVATE src)
target_compile_definitions(RobloxAutoVerify PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
)
target_link_libraries(RobloxAutoVerify PRIVATE user32 gdi32 dwmapi msimg32)

if(MSVC)
    target_compile_options(RobloxAutoVerify PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
endif()
