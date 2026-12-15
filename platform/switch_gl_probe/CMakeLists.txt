cmake_minimum_required(VERSION 3.16)
project(recomp_switch_gl_probe C CXX)

if(NOT NINTENDO_SWITCH AND NOT CMAKE_SYSTEM_NAME STREQUAL "NintendoSwitch")
  message(FATAL_ERROR "Configure this probe using devkitPro cmake/Switch.cmake")
endif()

set(DEVKITPRO "$ENV{DEVKITPRO}" CACHE PATH "devkitPro root")
if(NOT PKG_CONFIG_EXECUTABLE)
  find_program(PKG_CONFIG_EXECUTABLE NAMES aarch64-none-elf-pkg-config
    HINTS "${DEVKITPRO}/portlibs/switch/bin" "${DEVKITPRO}/tools/bin"
    NO_CMAKE_FIND_ROOT_PATH REQUIRED)
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_get_variable(SDL2_INCLUDEDIR sdl2 includedir)

function(configure_switch_gl target)
  set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES
    C_STANDARD 11 C_STANDARD_REQUIRED YES)
  target_compile_definitions(${target} PRIVATE SDL_MAIN_HANDLED)
  target_compile_options(${target} PRIVATE ${SDL2_STATIC_CFLAGS_OTHER} -O2 -Wall -Wextra -mtune=cortex-a57)
  target_include_directories(${target} PRIVATE "${SDL2_INCLUDEDIR}" ${SDL2_STATIC_INCLUDE_DIRS})
  target_link_directories(${target} PRIVATE ${SDL2_STATIC_LIBRARY_DIRS}
    "${DEVKITPRO}/portlibs/switch/lib" "${DEVKITPRO}/libnx/lib")
  target_link_libraries(${target} PRIVATE ${SDL2_STATIC_LIBRARIES})
  foreach(lib EGL glapi drm_nouveau)
    find_library(SW_${lib} ${lib} HINTS "${DEVKITPRO}/portlibs/switch/lib")
    if(SW_${lib})
      target_link_libraries(${target} PRIVATE "${SW_${lib}}")
    endif()
  endforeach()
  target_link_libraries(${target} PRIVATE nx m)
endfunction()

add_executable(recomp_switch_gl_probe main.cpp ../../graphics/d3d9-gl/gl_program_cache.cpp
  ../../graphics/d3d9-gl/render_target.cpp)
configure_switch_gl(recomp_switch_gl_probe)

# Compile the portable renderer device slice for devkitA64 without pulling an
# unused backend object into the user-facing graphics probe NRO.
add_library(recomp_switch_d3d9_gl_frame OBJECT ../../graphics/d3d9-gl/frame_device.cpp)
target_include_directories(recomp_switch_d3d9_gl_frame PRIVATE ../../graphics/d3d9-gl)
target_compile_features(recomp_switch_d3d9_gl_frame PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_frame PRIVATE -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_frame)

# Keep the shader bytecode decoder in the C++17 Switch compilation path.
add_library(recomp_switch_d3d9_gl_shader_ir OBJECT ../../graphics/d3d9-gl/shader_ir.cpp)
target_include_directories(recomp_switch_d3d9_gl_shader_ir PRIVATE ../../graphics/d3d9-gl)
target_compile_features(recomp_switch_d3d9_gl_shader_ir PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_shader_ir PRIVATE -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_shader_ir)

add_library(recomp_switch_d3d9_glsl_translator OBJECT ../../graphics/d3d9-gl/glsl_translator.cpp)
target_include_directories(recomp_switch_d3d9_glsl_translator PRIVATE ../../graphics/d3d9-gl)
target_compile_features(recomp_switch_d3d9_glsl_translator PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_glsl_translator PRIVATE -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_glsl_translator)

add_library(recomp_switch_d3d9_gl_native_state OBJECT ../../graphics/d3d9-gl/native_device.cpp
  ../../graphics/d3d9-gl/guest_buffer_shadow.cpp
  ../../graphics/d3d9-gl/guest_texture_shadow.cpp)
target_include_directories(recomp_switch_d3d9_gl_native_state PRIVATE ../../graphics/d3d9-gl)
target_compile_features(recomp_switch_d3d9_gl_native_state PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_native_state PRIVATE -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_native_state)

add_library(recomp_switch_d3d9_gl_native_program_cache OBJECT
  ../../graphics/d3d9-gl/d3d9_program_cache.cpp)
target_include_directories(recomp_switch_d3d9_gl_native_program_cache PRIVATE ../../graphics/d3d9-gl)
target_compile_features(recomp_switch_d3d9_gl_native_program_cache PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_native_program_cache PRIVATE -O2 -Wall -Wextra
  -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_native_program_cache)

# Compile the framebuffer-view cache with devkitA64 as well. It is not linked
# into the standalone probe, but remains part of the portable renderer slice.
add_library(recomp_switch_d3d9_gl_targets OBJECT
  ../../graphics/d3d9-gl/render_target_cache.cpp)
target_include_directories(recomp_switch_d3d9_gl_targets PRIVATE ../../graphics/d3d9-gl)
target_compile_features(recomp_switch_d3d9_gl_targets PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_targets PRIVATE -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_targets)

# Compile the live sampler and programmable session headers with devkitA64;
# they remain separate from the probe NRO until the game host owns a GL device.
add_library(recomp_switch_d3d9_gl_headers OBJECT renderer_header_compile.cpp)
target_compile_features(recomp_switch_d3d9_gl_headers PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_headers PRIVATE -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_headers)

add_library(recomp_switch_d3d9_gl_sdl_context OBJECT ../../graphics/d3d9-gl/sdl_gl_context.cpp)
target_include_directories(recomp_switch_d3d9_gl_sdl_context PRIVATE ../../graphics/d3d9-gl
  "${SDL2_INCLUDEDIR}" ${SDL2_STATIC_INCLUDE_DIRS})
target_compile_definitions(recomp_switch_d3d9_gl_sdl_context PRIVATE SDL_MAIN_HANDLED
  RECOMP_D3D9_GL_CONTEXT_AVAILABLE=1 RECOMP_D3D9_GL_SDL2_CONTEXT=1
  RECOMP_D3D9_GL_WITH_SDL2=1)
target_compile_features(recomp_switch_d3d9_gl_sdl_context PRIVATE cxx_std_17)
target_compile_options(recomp_switch_d3d9_gl_sdl_context PRIVATE ${SDL2_STATIC_CFLAGS_OTHER}
  -O2 -Wall -Wextra -mtune=cortex-a57)
add_dependencies(recomp_switch_gl_probe recomp_switch_d3d9_gl_sdl_context)

# Separate target; the original graphics-only NRO does not link the VM/OS
# implementation or inherit the large arena allocation.
add_executable(recomp_switch_host_probe ../switch_host_probe/main.cpp
  ../os_switch.cpp ../os_switch_io.c ../os_switch_paths.c ../os_switch_thread.c
  ../os_switch_host.c ../env.cpp ../profile_markers.cpp)
target_include_directories(recomp_switch_host_probe PRIVATE ../..)
configure_switch_gl(recomp_switch_host_probe)

find_program(NACPTOOL nacptool HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_program(ELF2NRO elf2nro HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(nro "${CMAKE_CURRENT_BINARY_DIR}/recomp-switch-gl-probe.nro")
set(nacp "${CMAKE_CURRENT_BINARY_DIR}/recomp-switch-gl-probe.nacp")
add_custom_command(OUTPUT "${nro}" "${nacp}"
  COMMAND "${NACPTOOL}" --create "Recomp OpenGL probe" "recomp-toolkit" "0.1.0" "${nacp}"
  COMMAND "${ELF2NRO}" "$<TARGET_FILE:recomp_switch_gl_probe>" "${nro}" "--nacp=${nacp}"
  DEPENDS recomp_switch_gl_probe VERBATIM)
add_custom_target(switch_gl_probe_nro DEPENDS "${nro}" "${nacp}")

set(host_nro "${CMAKE_CURRENT_BINARY_DIR}/recomp-switch-host-probe.nro")
set(host_nacp "${CMAKE_CURRENT_BINARY_DIR}/recomp-switch-host-probe.nacp")
add_custom_command(OUTPUT "${host_nro}" "${host_nacp}"
  COMMAND "${NACPTOOL}" --create "Recomp combined host probe" "recomp-toolkit" "0.1.0" "${host_nacp}"
  COMMAND "${ELF2NRO}" "$<TARGET_FILE:recomp_switch_host_probe>" "${host_nro}" "--nacp=${host_nacp}"
  DEPENDS recomp_switch_host_probe VERBATIM)
add_custom_target(switch_host_probe_nro DEPENDS "${host_nro}" "${host_nacp}")
