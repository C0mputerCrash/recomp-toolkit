# The warning sets the shell scripts used, named so a target says which one it
# wants instead of repeating the flags.
set(RECOMP_WARN_HOST -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-parameter)
set(RECOMP_WARN_STRICT -Wall -Wextra -Wno-unused-parameter)
set(RECOMP_WARN_WERROR -Wall -Wextra -Werror)
set(RECOMP_WARN_GEN -Wall -Wextra -Wno-unused)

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
