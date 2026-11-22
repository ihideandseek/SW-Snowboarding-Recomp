add_executable(swsbr_launcher WIN32
    src/launcher.cpp
    src/iso_extract.cpp
    ../runtime/src/config.cpp
    src/launcher.rc)
target_include_directories(swsbr_launcher PRIVATE ../runtime/src)
target_link_libraries(swsbr_launcher PRIVATE comctl32 shell32 ole32 uxtheme dwmapi)
set_target_properties(swsbr_launcher PROPERTIES OUTPUT_NAME "SWSBR Launcher")
target_link_options(swsbr_launcher PRIVATE /MANIFEST:NO)
