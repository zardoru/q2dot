cmake_minimum_required(VERSION 3.22)
project(q2dot CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(GODOTCPP_TARGET template_debug CACHE STRING "")
set(GODOTCPP_API_VERSION "4.8" CACHE STRING "")
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../tools/godot-cpp ${CMAKE_BINARY_DIR}/godot-cpp)

file(GLOB_RECURSE Q2DOT_SOURCES CONFIGURE_DEPENDS src/*.cpp src/shared_c/*.c)
add_library(q2dot SHARED ${Q2DOT_SOURCES})
target_include_directories(q2dot PRIVATE src src/q2)
# vendored q2repro headers (src/q2/shared) are configured through these
target_compile_definitions(q2dot PRIVATE USE_LITTLE_ENDIAN=1 USE_NEW_GAME_API=1 USE_PROTOCOL_EXTENSIONS=0 BASEGAME="baseq2")

target_link_libraries(q2dot PRIVATE godot::cpp dl)
target_link_options(q2dot PRIVATE -Wl,--no-undefined)
target_compile_options(q2dot PRIVATE -Wall -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -fno-strict-aliasing)
set_target_properties(q2dot PROPERTIES
  OUTPUT_NAME q2dot
  PREFIX "lib"
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../project/bin
  LIBRARY_OUTPUT_DIRECTORY_DEBUG ${CMAKE_CURRENT_SOURCE_DIR}/../project/bin
  LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO ${CMAKE_CURRENT_SOURCE_DIR}/../project/bin
  LIBRARY_OUTPUT_DIRECTORY_RELEASE ${CMAKE_CURRENT_SOURCE_DIR}/../project/bin)
