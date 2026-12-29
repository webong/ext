cmake_minimum_required(VERSION 3.20)
project(ext_linux_desktop_guest C)

# The guest that serves the compositor beside it over ext.io.pc/v1. It builds from a checkout.
get_filename_component(REPOSITORY ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
include(CTest)
set(EXT_BUILD_HOST OFF)
set(testing ${BUILD_TESTING})
set(BUILD_TESTING OFF) # the engine's tests are its own
add_subdirectory(${REPOSITORY}/lib/pledge pledge EXCLUDE_FROM_ALL)
set(BUILD_TESTING ${testing})
add_subdirectory(.. desktop)

set(CMAKE_C_STANDARD 11)
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)
add_executable(desktop-linux main.c desktop.c wire.c isolate.c image.c frame.c
  ${REPOSITORY}/util/yyjson/yyjson.c ${REPOSITORY}/util/sha256/sha256.c)
target_include_directories(desktop-linux PRIVATE ${REPOSITORY}/util/yyjson ${REPOSITORY}/util/sha256)
target_compile_options(desktop-linux PRIVATE -Wall -Wextra -Werror)
target_link_libraries(desktop-linux PRIVATE ext_linux_desktop EXT::guest_static JPEG::JPEG PNG::PNG)
if(EXT_DESKTOP_SANITIZE)
  target_compile_options(desktop-linux PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(desktop-linux PRIVATE -fsanitize=address,undefined)
endif()

if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME guest COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test.py
    $<TARGET_FILE:desktop-linux> $<TARGET_FILE:desktop_client> ${REPOSITORY}/tests/fixtures/system)
  set_tests_properties(guest PROPERTIES TIMEOUT 120)
endif()
