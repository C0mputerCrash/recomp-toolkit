# The warning sets the shell scripts used, named so a target says which one it
# wants instead of repeating the flags.
set(RECOMP_WARN_HOST -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-parameter)
set(RECOMP_WARN_STRICT -Wall -Wextra -Wno-unused-parameter)
set(RECOMP_WARN_WERROR -Wall -Wextra -Werror)
set(RECOMP_WARN_GEN -Wall -Wextra -Wno-unused)
if(NINTENDO_SWITCH OR CMAKE_SYSTEM_NAME STREQUAL "NintendoSwitch")
  # Generated x86 expressions deliberately retain unsigned comparisons to
  # zero. devkitA64 GCC diagnoses each instance, often thousands per build.
  list(APPEND RECOMP_WARN_GEN -Wno-type-limits)
endif()

# Keep historical defaults, but permit isolated release-code experiments.
# These options never change the Debug configuration or FP contraction rules.
set(RECOMP_GUEST_OPT_LEVEL 2 CACHE STRING "Optimization of generated guest C")
set_property(CACHE RECOMP_GUEST_OPT_LEVEL PROPERTY STRINGS 2 3)
set(RECOMP_HEADLESS_OPT_LEVEL 1 CACHE STRING "Optimization of headless host sources")
set_property(CACHE RECOMP_HEADLESS_OPT_LEVEL PROPERTY STRINGS 1 2 3)
set(RECOMP_HOST_COMMON_OPT_LEVEL 1 CACHE STRING "Optimization of shared host sources")
set_property(CACHE RECOMP_HOST_COMMON_OPT_LEVEL PROPERTY STRINGS 1 2 3)
if(NOT RECOMP_GUEST_OPT_LEVEL MATCHES "^[23]$")
  message(FATAL_ERROR "RECOMP_GUEST_OPT_LEVEL must be 2 or 3")
endif()
foreach(option RECOMP_HEADLESS_OPT_LEVEL RECOMP_HOST_COMMON_OPT_LEVEL)
  if(NOT "${${option}}" MATCHES "^[123]$")
    message(FATAL_ERROR "${option} must be 1, 2 or 3")
  endif()
endforeach()

# PGO is deliberately restricted to native desktop Clang C guest archives.
set(RECOMP_GUEST_PGO_MODE OFF CACHE STRING "Guest profile-guided optimization: OFF, GENERATE or USE")
set_property(CACHE RECOMP_GUEST_PGO_MODE PROPERTY STRINGS OFF GENERATE USE)
set(RECOMP_GUEST_PGO_PROFILE "" CACHE FILEPATH "Merged LLVM profile for USE mode")
if(NOT RECOMP_GUEST_PGO_MODE MATCHES "^(OFF|GENERATE|USE)$")
  message(FATAL_ERROR "RECOMP_GUEST_PGO_MODE must be OFF, GENERATE or USE")
endif()
if(NOT RECOMP_GUEST_PGO_MODE STREQUAL "OFF")
  if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR
     NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR
     NOT CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "GNU" OR
     NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU" OR
     CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux)$" OR
     NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "Guest PGO requires native Windows/Linux Release with Clang's GNU driver")
  endif()
endif()
if(RECOMP_GUEST_PGO_MODE STREQUAL "USE")
  if(NOT IS_ABSOLUTE "${RECOMP_GUEST_PGO_PROFILE}" OR
     NOT EXISTS "${RECOMP_GUEST_PGO_PROFILE}" OR IS_DIRECTORY "${RECOMP_GUEST_PGO_PROFILE}")
    message(FATAL_ERROR "RECOMP_GUEST_PGO_PROFILE must be an existing absolute .profdata file")
  endif()
elseif(RECOMP_GUEST_PGO_PROFILE)
  message(FATAL_ERROR "RECOMP_GUEST_PGO_PROFILE is only valid in USE mode")
endif()

function(recomp_guest_pgo target)
  if(RECOMP_GUEST_PGO_MODE STREQUAL "GENERATE")
    target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C>:-fprofile-instr-generate>")
    target_link_options(${target} INTERFACE -fprofile-instr-generate)
    target_compile_definitions(${target} INTERFACE RECOMP_GUEST_PGO_GENERATE=1)
  elseif(RECOMP_GUEST_PGO_MODE STREQUAL "USE")
    target_compile_options(${target} PRIVATE
      "$<$<COMPILE_LANGUAGE:C>:-fprofile-instr-use=${RECOMP_GUEST_PGO_PROFILE}>"
      "$<$<COMPILE_LANGUAGE:C>:-Werror=profile-instr-out-of-date>")
    # Ninja must recompile even when the profile's filename is unchanged.
    get_target_property(sources ${target} SOURCES)
    set_property(SOURCE ${sources} APPEND PROPERTY OBJECT_DEPENDS "${RECOMP_GUEST_PGO_PROFILE}")
  endif()
endfunction()

# Optimization is per target, as the scripts had it: -O2 for what players run,
# -O1 for hosts and tests. A Debug configuration leaves this out and gets -O0.
function(recomp_optimize target level)
  target_compile_options(${target} PRIVATE $<$<NOT:$<CONFIG:Debug>>:-O${level}>)
endfunction()

# Every test executable registers here so `check_binaries` builds exactly the
# suite this platform has; tools/test.py --compile-only builds that target.
function(recomp_test_binary target)
  add_dependencies(check_binaries ${target})
endfunction()
