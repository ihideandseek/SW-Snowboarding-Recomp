cmake_minimum_required(VERSION 3.20)
project(SWSBRRecomp LANGUAGES C CXX)

if(NOT MSVC)
    message(FATAL_ERROR "This project currently targets MSVC on Windows (x64).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

set(SWSBR_GENERATED_DIR "${CMAKE_SOURCE_DIR}/build/generated" CACHE PATH "Output folder of tools/recomp/recomp.py")

add_compile_options(/utf-8 /EHsc /arch:AVX2 /MP /W3 /wd4100 /wd4505)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)

add_subdirectory(runtime)
add_subdirectory(launcher)
