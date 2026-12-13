cmake_minimum_required(VERSION 3.22.1)
project(CanvasEditorAndroid C CXX)

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
set(SRC_DIR "${ROOT}/MikuMikuWorld")
set(DEPS_DIR "${ROOT}/Depends")

# the same core library the desktop app, CLI and tests use
set(CANVAS_BUILD_APP OFF CACHE BOOL "" FORCE)
set(CANVAS_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(CANVAS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
# ours first, so <glad/glad.h> and <GLFW/glfw3.h> are the Android stand-ins everywhere
# the NDK makes this warning an error; the editor's ImGui::Text(variable) calls are how upstream builds
add_compile_options(-Wno-format-security)
add_compile_definitions(CANVAS_MOBILE)
include_directories(BEFORE "${ROOT}/mobile/compat")
add_subdirectory("${ROOT}" canvas)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS "${SRC_DIR}/*.cpp")
get_target_property(CORE_SOURCES canvas_core SOURCES)
list(REMOVE_ITEM APP_SOURCES ${CORE_SOURCES} "${SRC_DIR}/ImGui/imgui_impl_glfw.cpp")

set(GLUE "${ANDROID_NDK}/sources/android/native_app_glue")
add_library(canvaseditor SHARED
    ${APP_SOURCES}
    android_platform.cpp
    android_media.cpp
    "${GLUE}/android_native_app_glue.c"
)
# the desktop entry point is called from android_platform.cpp
set_source_files_properties("${SRC_DIR}/main.cpp" PROPERTIES COMPILE_DEFINITIONS "main=canvas_main")

target_include_directories(canvaseditor PRIVATE "${ROOT}/mobile" "${CMAKE_CURRENT_SOURCE_DIR}" "${GLUE}" "${DEPS_DIR}/miniaudio" "${DEPS_DIR}/stb_vorbis")
target_compile_definitions(canvaseditor PRIVATE IMGUI_IMPL_OPENGL_ES3)
target_link_libraries(canvaseditor PRIVATE canvas_core android log EGL GLESv3 mediandk)
target_link_options(canvaseditor PRIVATE -u ANativeActivity_onCreate)
