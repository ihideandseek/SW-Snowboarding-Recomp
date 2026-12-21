# sws - ReXGlue Recompiled Project
#
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
project(sws LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(generated/rexglue.cmake)

# Sources
set(SWS_SOURCES
    src/main.cpp
)

if(WIN32)
    add_executable(sws WIN32 ${SWS_SOURCES})
else()
    add_executable(sws ${SWS_SOURCES})
endif()

rexglue_setup_target(sws GPU_PLUGINS xenos)

# --- sws additions (tools\Setup-SWSRecomp.ps1) ---
target_sources(sws PRIVATE src/crash_trace.cpp src/sws_cheats.cpp src/sws_auto.cpp)
# x86-64-v3 for the recompiled guest code; -ffp-contract=off keeps a*b+c as two roundings like the guest's fmul/fadd.
# Must be set on the recompiled object library as well as the app (TFU1 lesson).
target_compile_options(sws PRIVATE -march=x86-64-v3 -ffp-contract=off)
if(TARGET sws_recomp)
    target_compile_options(sws_recomp PRIVATE -march=x86-64-v3 -ffp-contract=off)
endif()
if(WIN32)
    target_link_libraries(sws PRIVATE dbghelp)
endif()

# Icon for the game's window and taskbar: SDL takes the window icon from the exe's first icon resource. Only when a
# resource compiler works here, so a toolchain without one still builds the game (just without the icon).
if(WIN32)
    include(CheckLanguage)
    check_language(RC)
    if(CMAKE_RC_COMPILER)
        enable_language(RC)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sws_icon.rc" "1 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/src/sws.ico\"\n")
        target_sources(sws PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sws_icon.rc")
    endif()
endif()
