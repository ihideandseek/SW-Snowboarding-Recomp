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

# XMA audio decoding uses FFmpeg's xma2 decoder (LGPL shared build, fetched by tools/fetch_ffmpeg.ps1 into
# build/ffmpeg). The DLLs are delay-loaded and copied next to the exe; without them XMA audio is silent.
set(SWSBR_FFMPEG_DIR "${CMAKE_SOURCE_DIR}/build/ffmpeg" CACHE PATH "FFmpeg shared build (include, lib, bin)")
if(EXISTS "${SWSBR_FFMPEG_DIR}/include/libavcodec/avcodec.h" AND EXISTS "${SWSBR_FFMPEG_DIR}/lib/avcodec.lib")
    message(STATUS "FFmpeg: ${SWSBR_FFMPEG_DIR}")
    target_compile_definitions(swsbr PRIVATE SWSBR_HAVE_FFMPEG)
    target_include_directories(swsbr PRIVATE "${SWSBR_FFMPEG_DIR}/include")
    target_link_libraries(swsbr PRIVATE "${SWSBR_FFMPEG_DIR}/lib/avcodec.lib" "${SWSBR_FFMPEG_DIR}/lib/avutil.lib" delayimp.lib)
    target_link_options(swsbr PRIVATE /DELAYLOAD:avcodec-62.dll /DELAYLOAD:avutil-60.dll)
    foreach(dll avcodec-62.dll avutil-60.dll swresample-6.dll)
        add_custom_command(TARGET swsbr POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                           "${SWSBR_FFMPEG_DIR}/bin/${dll}" "$<TARGET_FILE_DIR:swsbr>")
    endforeach()
    add_custom_command(TARGET swsbr POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                       "${SWSBR_FFMPEG_DIR}/LICENSE.txt" "$<TARGET_FILE_DIR:swsbr>/FFmpeg-LICENSE.txt")
else()
    message(WARNING "FFmpeg not found in ${SWSBR_FFMPEG_DIR}: XMA audio will be silent (run tools/fetch_ffmpeg.ps1)")
endif()
