cmake_minimum_required(VERSION 3.20)
project(ext_linux_terminal_guest C ASM)

# The guest that serves the library beside it over ext.io.pc/v1. It builds from a checkout.
get_filename_component(REPOSITORY ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
option(EXT_TERMINAL_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(EXT_TERMINAL_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()
set(CMAKE_C_STANDARD 11)
include(CTest)
set(testing ${BUILD_TESTING})
set(BUILD_TESTING OFF) # the engine's tests are its own
set(EXT_GUEST_PNG OFF)
add_subdirectory(${REPOSITORY}/lib/pledge pledge EXCLUDE_FROM_ALL)
set(BUILD_TESTING ${testing})
add_subdirectory(.. terminal)
add_subdirectory(../../guest guest_io)

add_executable(terminal-linux main.c)
target_compile_options(terminal-linux PRIVATE -Wall -Wextra -Werror)
target_link_libraries(terminal-linux PRIVATE ext_linux_terminal ext_linux_guest_io)
ext_linux_licenses(terminal-linux)

if(BUILD_TESTING)
  # The host the cases run through is the engine as a shared library.
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME cases COMMAND ${Python3_EXECUTABLE} ${REPOSITORY}/scripts/terminal-cases.py $<TARGET_FILE:terminal-linux> run)
  set_tests_properties(cases PROPERTIES TIMEOUT 180)
endif()
