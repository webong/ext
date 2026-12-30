cmake_minimum_required(VERSION 3.20)
project(ext_linux_desktop_guest C ASM)

# The guest that serves the compositor beside it over ext.io.pc/v1. It builds from a checkout.
get_filename_component(REPOSITORY ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
include(CTest)
set(EXT_BUILD_HOST OFF)
set(testing ${BUILD_TESTING})
set(BUILD_TESTING OFF) # the engine's tests are its own
add_subdirectory(${REPOSITORY}/lib/pledge pledge EXCLUDE_FROM_ALL)
set(EXT_SURFACE_TESTS OFF)
add_subdirectory(${REPOSITORY}/lib/surface surface EXCLUDE_FROM_ALL)
set(BUILD_TESTING ${testing})
add_subdirectory(.. desktop)

set(CMAKE_C_STANDARD 11)
# Distributions disagree on libjpeg's soname, so a release links the image libraries in. The Wayland
# and X libraries stay the system's, which keeps them patched.
option(EXT_DESKTOP_RELEASE "Link the image libraries statically" OFF)
if(EXT_DESKTOP_RELEASE)
  find_library(JPEG_LIBRARY libjpeg.a REQUIRED)
  find_library(PNG_LIBRARY libpng16.a REQUIRED)
  find_library(ZLIB_LIBRARY libz.a REQUIRED)
endif()
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)

# The notices of what the program contains, which `desktop-linux licenses` prints.
set(licenses ${REPOSITORY}/pkg/ext-linux/act/desktop/wlroots/LICENSE ${REPOSITORY}/util/yyjson/LICENSE)
if(EXT_DESKTOP_RELEASE)
  foreach(package libjpeg-turbo8-dev libpng-dev zlib1g-dev)
    list(APPEND licenses /usr/share/doc/${package}/copyright)
  endforeach()
endif()
set(notices "")
foreach(license ${licenses})
  file(READ ${license} text)
  string(APPEND notices "== ${license}\n\n${text}\n")
endforeach()
string(REPLACE "${REPOSITORY}/" "" notices "${notices}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/licenses.txt CONTENT "@notices@" @ONLY)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/licenses.S ".section .rodata\n.global desktop_licenses\ndesktop_licenses:\n.incbin \"licenses.txt\"\n.byte 0\n.section .note.GNU-stack,\"\",%progbits\n")

add_executable(desktop-linux ${CMAKE_CURRENT_BINARY_DIR}/licenses.S main.c desktop.c wire.c isolate.c image.c frame.c
  ${REPOSITORY}/util/yyjson/yyjson.c ${REPOSITORY}/util/sha256/sha256.c)
target_include_directories(desktop-linux PRIVATE ${REPOSITORY}/util/yyjson ${REPOSITORY}/util/sha256)
target_compile_options(desktop-linux PRIVATE -Wall -Wextra -Werror)
target_link_libraries(desktop-linux PRIVATE ext_linux_desktop EXT::guest_static EXT::surface_static JPEG::JPEG PNG::PNG)
target_link_options(desktop-linux PRIVATE -Wl,--as-needed)
set_property(SOURCE ${CMAKE_CURRENT_BINARY_DIR}/licenses.S PROPERTY COMPILE_OPTIONS -I${CMAKE_CURRENT_BINARY_DIR})
set_property(SOURCE ${CMAKE_CURRENT_BINARY_DIR}/licenses.S PROPERTY OBJECT_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/licenses.txt)
if(EXT_DESKTOP_SANITIZE)
  target_compile_options(desktop-linux PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(desktop-linux PRIVATE -fsanitize=address,undefined)
endif()

if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME guest COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test.py
    $<TARGET_FILE:desktop-linux> $<TARGET_FILE:desktop_client> ${REPOSITORY}/tests/fixtures/system $<TARGET_FILE:desktop_x11>)
  set_tests_properties(guest PROPERTIES TIMEOUT 120)
endif()
