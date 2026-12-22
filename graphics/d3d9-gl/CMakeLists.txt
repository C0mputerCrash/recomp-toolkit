if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.16)
  project(d3d9_gl_cpu_tests CXX)
  enable_testing()
  set(RECOMP_D3D9_GL_BUILD_TESTS ON)
endif()

option(RECOMP_D3D9_GL_NATIVE_ONLY
       "Build the native C++ D3D9-GL renderer without Rust or the CXX bridge" OFF)

add_library(recomp_d3d9_gl STATIC frame_device.cpp gl_program_cache.cpp gl_shader_diagnostics.cpp
                                   shader_ir.cpp glsl_translator.cpp native_device.cpp
                                   guest_buffer_shadow.cpp guest_texture_shadow.cpp
                                   d3d9_program_cache.cpp
                                   render_target.cpp render_target_cache.cpp sdl_gl_context.cpp)
target_include_directories(recomp_d3d9_gl PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(recomp_d3d9_gl PUBLIC cxx_std_20)
add_library(recomp_d3d9_gl_native_only INTERFACE)
target_link_libraries(recomp_d3d9_gl_native_only INTERFACE recomp_d3d9_gl)
if(RECOMP_D3D9_GL_NATIVE_ONLY)
  target_compile_definitions(recomp_d3d9_gl PUBLIC RECOMP_D3D9_GL_NATIVE_ONLY=1)
endif()
set(RECOMP_D3D9_GL_SDL2_CONTEXT_DEFAULT OFF)
if(NINTENDO_SWITCH OR CMAKE_SYSTEM_NAME STREQUAL "NintendoSwitch")
  set(RECOMP_D3D9_GL_SDL2_CONTEXT_DEFAULT ON)
endif()
option(RECOMP_D3D9_GL_SDL2_CONTEXT "Use SDL2 to create the D3D9 GL context"
       ${RECOMP_D3D9_GL_SDL2_CONTEXT_DEFAULT})
if(RECOMP_D3D9_GL_SDL2_CONTEXT)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SDL2 REQUIRED sdl2)
  target_include_directories(recomp_d3d9_gl PUBLIC ${SDL2_INCLUDE_DIRS})
  target_link_directories(recomp_d3d9_gl PUBLIC ${SDL2_LIBRARY_DIRS})
  target_link_libraries(recomp_d3d9_gl PUBLIC ${SDL2_LINK_LIBRARIES})
  target_compile_options(recomp_d3d9_gl PRIVATE ${SDL2_CFLAGS_OTHER})
  target_compile_definitions(recomp_d3d9_gl PUBLIC RECOMP_D3D9_GL_CONTEXT_AVAILABLE=1
                                                   RECOMP_D3D9_GL_SDL2_CONTEXT=1
                                                   RECOMP_D3D9_GL_WITH_SDL2=1)
elseif(WIN32)
  target_sources(recomp_d3d9_gl PRIVATE wgl_context_win32.cpp)
  target_link_libraries(recomp_d3d9_gl PUBLIC opengl32 gdi32 user32)
  target_compile_definitions(recomp_d3d9_gl PUBLIC RECOMP_D3D9_GL_CONTEXT_AVAILABLE=1)
endif()

option(RECOMP_D3D9_GL_BUILD_TESTS "Build D3D9 OpenGL CPU tests" OFF)
if(RECOMP_D3D9_GL_BUILD_TESTS)
  add_subdirectory(tests)
  if(NOT CMAKE_CROSSCOMPILING)
    add_executable(d3d9_deko_shader_report ../d3d9-deko/shader_report.cpp
                                          ../d3d9-deko/shader_program.cpp
                                          ../d3d9-deko/shader_specialize.cpp)
    target_link_libraries(d3d9_deko_shader_report PRIVATE recomp_d3d9_gl)
  endif()
endif()
