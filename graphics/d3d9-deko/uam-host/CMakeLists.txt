cmake_minimum_required(VERSION 3.20)
project(deko_uam_host LANGUAGES C CXX)

if(NOT EXISTS "${RECOMP_DEKO_UAM_SOURCE}/CMakeLists.txt")
  message(FATAL_ERROR "Set RECOMP_DEKO_UAM_SOURCE to the pinned runtime UAM source")
endif()

add_subdirectory("${RECOMP_DEKO_UAM_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/uam")
add_executable(deko_uam_host main.cpp)
target_link_libraries(deko_uam_host PRIVATE uamlib)
target_compile_features(deko_uam_host PRIVATE cxx_std_17)
if(MINGW)
  target_link_options(deko_uam_host PRIVATE -Wl,--stack,8388608)
endif()
