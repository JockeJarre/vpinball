# license:GPLv3+
#
# b2sview: a standalone .directb2s backglass viewer. This project statically compiles the B2S
# plugin sources (plugins/b2s) together with the viewer host (a minimal VPX core stand in: CPU
# blitter, CPU textures, console logging, script class registry) into a single executable.
#
# Standalone build (any folder):
#   cmake -S apps/b2sview -B build-b2sview && cmake --build build-b2sview
#
# Cross compiled Windows build (when a mingw-w64 toolchain is installed):
#   cmake -S apps/b2sview -B build-b2sview-win -DCMAKE_TOOLCHAIN_FILE=make/mingw-w64-x86_64.toolchain.cmake
#
# The top level build does not embed it yet; build it standalone.

cmake_minimum_required(VERSION 3.20)
project(b2sview LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(VPINBALL_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

set(B2S_PLUGIN_DIR "${VPINBALL_ROOT}/plugins/b2s")
set(PLUGINS_DIR "${VPINBALL_ROOT}/plugins")
set(THIRD_PARTY_DIR "${VPINBALL_ROOT}/third-party/include")

set(B2S_PLUGIN_SOURCES
   "${B2S_PLUGIN_DIR}/common.cpp"
   "${B2S_PLUGIN_DIR}/B2SPlugin.cpp"
   "${B2S_PLUGIN_DIR}/B2SDataModel.cpp"
   "${B2S_PLUGIN_DIR}/B2SRenderer.cpp"
   "${B2S_PLUGIN_DIR}/B2SServer.cpp"
   "${B2S_PLUGIN_DIR}/DMDOverlay/DMDOverlay.cpp"
   "${B2S_PLUGIN_DIR}/seg/Dream7Display.cpp"
   "${B2S_PLUGIN_DIR}/seg/GraphicsPath.cpp"
   "${B2S_PLUGIN_DIR}/seg/LEDBox.cpp"
   "${B2S_PLUGIN_DIR}/seg/Matrix.cpp"
   "${B2S_PLUGIN_DIR}/seg/SegGraphics.cpp"
   "${B2S_PLUGIN_DIR}/seg/Segment.cpp"
   "${B2S_PLUGIN_DIR}/seg/SegmentNumber.cpp"
   "${VPINBALL_ROOT}/plugins/nixie/NixieLayoutFile.cpp"
   "${PLUGINS_DIR}/plugins/ResURIResolver.cpp"
   "${THIRD_PARTY_DIR}/tinyxml2/tinyxml2.cpp"
)

set(B2SVIEW_SOURCES
   "${CMAKE_CURRENT_LIST_DIR}/src/main.cpp"
   "${CMAKE_CURRENT_LIST_DIR}/src/Host.cpp"
   "${CMAKE_CURRENT_LIST_DIR}/src/TextureHost.cpp"
   "${CMAKE_CURRENT_LIST_DIR}/src/Blitter.cpp"
   "${CMAKE_CURRENT_LIST_DIR}/src/Demo.cpp"
)

if(WIN32)
   list(APPEND B2SVIEW_SOURCES "${CMAKE_CURRENT_LIST_DIR}/src/Window_win32.cpp")
else()
   list(APPEND B2SVIEW_SOURCES "${CMAKE_CURRENT_LIST_DIR}/src/Window_none.cpp")
endif()

add_executable(b2sview
   ${B2SVIEW_SOURCES}
   "${PLUGINS_DIR}/plugins/MsgPluginManager.cpp"
   ${B2S_PLUGIN_SOURCES}
)

target_include_directories(b2sview PRIVATE
   "${VPINBALL_ROOT}"
   "${THIRD_PARTY_DIR}"
   "${PLUGINS_DIR}"
   "${PLUGINS_DIR}/plugins"
   "${PLUGINS_DIR}/b2s"
   "${PLUGINS_DIR}/nixie"
   "${CMAKE_CURRENT_LIST_DIR}/src"
)

if(WIN32)
   target_link_libraries(b2sview PRIVATE user32 gdi32)
   # The Win32 window loop needs a recent enough Vista+ API level
   target_compile_definitions(b2sview PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00 UNICODE _UNICODE)
endif()

find_package(Threads REQUIRED)
target_link_libraries(b2sview PRIVATE Threads::Threads)

if(MSVC)
   target_compile_options(b2sview PRIVATE /Zc:__cplusplus /utf-8)
else()
   target_compile_options(b2sview PRIVATE -fno-strict-aliasing)
endif()
