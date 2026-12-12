cmake_minimum_required(VERSION 3.16)
project(recomp_switch_gl_probe CXX)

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

add_executable(recomp_switch_gl_probe main.cpp)
set_target_properties(recomp_switch_gl_probe PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES)
target_compile_definitions(recomp_switch_gl_probe PRIVATE SDL_MAIN_HANDLED)
target_compile_options(recomp_switch_gl_probe PRIVATE ${SDL2_STATIC_CFLAGS_OTHER} -O2 -Wall -Wextra -mtune=cortex-a57)
target_include_directories(recomp_switch_gl_probe PRIVATE "${SDL2_INCLUDEDIR}" ${SDL2_STATIC_INCLUDE_DIRS})
target_link_directories(recomp_switch_gl_probe PRIVATE ${SDL2_STATIC_LIBRARY_DIRS}
  "${DEVKITPRO}/portlibs/switch/lib" "${DEVKITPRO}/libnx/lib")
target_link_libraries(recomp_switch_gl_probe PRIVATE ${SDL2_STATIC_LIBRARIES})
foreach(lib EGL glapi drm_nouveau)
  find_library(SW_${lib} ${lib} HINTS "${DEVKITPRO}/portlibs/switch/lib")
  if(SW_${lib})
    target_link_libraries(recomp_switch_gl_probe PRIVATE "${SW_${lib}}")
  endif()
endforeach()
target_link_libraries(recomp_switch_gl_probe PRIVATE nx m)

find_program(NACPTOOL nacptool HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_program(ELF2NRO elf2nro HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(nro "${CMAKE_CURRENT_BINARY_DIR}/recomp-switch-gl-probe.nro")
set(nacp "${CMAKE_CURRENT_BINARY_DIR}/recomp-switch-gl-probe.nacp")
add_custom_command(OUTPUT "${nro}" "${nacp}"
  COMMAND "${NACPTOOL}" --create "Recomp OpenGL probe" "recomp-toolkit" "0.1.0" "${nacp}"
  COMMAND "${ELF2NRO}" "$<TARGET_FILE:recomp_switch_gl_probe>" "${nro}" "--nacp=${nacp}"
  DEPENDS recomp_switch_gl_probe VERBATIM)
add_custom_target(switch_gl_probe_nro DEPENDS "${nro}" "${nacp}")
