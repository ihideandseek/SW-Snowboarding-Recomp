# Recompiled game code: one static library built from the generated translation units.
file(GLOB SWSBR_GENERATED_SOURCES CONFIGURE_DEPENDS "${SWSBR_GENERATED_DIR}/ppc_recomp.*.cpp")
if(NOT SWSBR_GENERATED_SOURCES)
    message(FATAL_ERROR "No generated sources in ${SWSBR_GENERATED_DIR}. Run build.ps1 (or tools/recomp/recomp.py) first.")
endif()

add_library(swsbr_recomp STATIC
    ${SWSBR_GENERATED_SOURCES}
    "${SWSBR_GENERATED_DIR}/ppc_func_mapping.cpp")
target_include_directories(swsbr_recomp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${SWSBR_GENERATED_DIR}")
# Generated code is huge and branchy: favour compile speed with solid optimisation.
target_compile_options(swsbr_recomp PRIVATE /bigobj /O2 /Ob1 /GS- /Gy /W0)

add_executable(swsbr WIN32
    src/main.cpp
    src/config.cpp
    src/log.cpp
    src/memory.cpp
    src/xex_loader.cpp
    src/cpu_runtime.cpp
    src/kernel/objects.cpp
    src/kernel/kernel_core.cpp
    src/kernel/kernel_io.cpp
    src/kernel/kernel_video.cpp
    src/kernel/kernel_audio.cpp
    src/kernel/xam.cpp
    src/gpu/command_processor.cpp
    src/gpu/renderer.cpp
    src/gpu/shader.cpp
    src/ui/ui.cpp
    src/debug.cpp
    src/swsbr.rc
    "${SWSBR_GENERATED_DIR}/kernel_stubs.cpp")
target_include_directories(swsbr PRIVATE src)
target_link_libraries(swsbr PRIVATE swsbr_recomp)
set_target_properties(swsbr PROPERTIES OUTPUT_NAME "SWSBR")
target_link_options(swsbr PRIVATE /STACK:16777216 /LARGEADDRESSAWARE "/MAP:$<TARGET_FILE_DIR:swsbr>/SWSBR.map")
