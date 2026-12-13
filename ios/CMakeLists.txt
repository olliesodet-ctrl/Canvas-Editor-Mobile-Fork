# iOS build: cmake -S ios -B build-ios -G Ninja -DCMAKE_SYSTEM_NAME=iOS  (on a Mac with Xcode)
cmake_minimum_required(VERSION 3.22)
project(CanvasEditorIOS C CXX OBJC OBJCXX)

get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)	# no "..": source file paths must match
set(SRC_DIR "${ROOT}/MikuMikuWorld")
set(DEPS_DIR "${ROOT}/Depends")

set(CANVAS_BUILD_APP OFF CACHE BOOL "" FORCE)
set(CANVAS_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(CANVAS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_compile_definitions(CANVAS_MOBILE CANVAS_IOS)
include_directories(BEFORE "${ROOT}/mobile/compat")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
add_subdirectory("${ROOT}" canvas)

# miniaudio's iOS part is Objective-C
set_source_files_properties("${SRC_DIR}/Canvas/Core/AudioCodecs.cpp" TARGET_DIRECTORY canvas_core
    PROPERTIES COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc")

file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS "${SRC_DIR}/*.cpp")
get_target_property(CORE_SOURCES canvas_core SOURCES)
list(REMOVE_ITEM APP_SOURCES ${CORE_SOURCES} "${SRC_DIR}/ImGui/imgui_impl_glfw.cpp")

add_executable(CanvasEditor MACOSX_BUNDLE ${APP_SOURCES} ios_platform.mm ios_media.mm)
set_source_files_properties(ios_platform.mm ios_media.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
# the desktop entry point is called from ios_platform.mm
set_source_files_properties("${SRC_DIR}/main.cpp" PROPERTIES COMPILE_DEFINITIONS "main=canvas_main")

target_include_directories(CanvasEditor PRIVATE "${ROOT}/mobile" "${DEPS_DIR}/miniaudio" "${DEPS_DIR}/stb_vorbis")
target_compile_definitions(CanvasEditor PRIVATE IMGUI_IMPL_OPENGL_ES3 GLES_SILENCE_DEPRECATION)
target_link_libraries(CanvasEditor PRIVATE canvas_core
    "-framework UIKit" "-framework Foundation" "-framework OpenGLES" "-framework QuartzCore"
    "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework AudioToolbox"
    "-framework CoreAudio" "-framework UniformTypeIdentifiers")

set_target_properties(CanvasEditor PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist")

# the editor's files go inside the app; the tempo finder's model and runtime (~96 MB) are left out
add_custom_command(TARGET CanvasEditor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${SRC_DIR}/res" "$<TARGET_BUNDLE_DIR:CanvasEditor>/res"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "$<TARGET_BUNDLE_DIR:CanvasEditor>/res/models" "$<TARGET_BUNDLE_DIR:CanvasEditor>/res/ort"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${ROOT}/Licenses" "$<TARGET_BUNDLE_DIR:CanvasEditor>/Licenses"
    COMMAND ${CMAKE_COMMAND} -E copy "${ROOT}/LICENSE" "$<TARGET_BUNDLE_DIR:CanvasEditor>/LICENSE"
    VERBATIM)
