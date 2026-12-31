cmake_minimum_required(VERSION 3.20)
project(ext_linux_desktop_guest C ASM)

# The guest that serves the compositor beside it over ext.io.pc/v1. It builds from a checkout.
get_filename_component(REPOSITORY ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
include(CTest)
set(testing ${BUILD_TESTING})
set(BUILD_TESTING OFF) # the engine's tests are its own
add_subdirectory(${REPOSITORY}/lib/pledge pledge EXCLUDE_FROM_ALL)
set(BUILD_TESTING ${testing})
add_subdirectory(.. desktop)
add_subdirectory(../../guest guest_io)

set(CMAKE_C_STANDARD 11)
# Distributions disagree on libjpeg's soname, so a release links the image libraries in. The Wayland
# and X libraries stay the system's, which keeps them patched.
if(EXT_GUEST_RELEASE)
  find_library(JPEG_LIBRARY libjpeg.a REQUIRED)
endif()
find_package(JPEG REQUIRED)

add_executable(desktop-linux main.c desktop.c wire.c isolate.c image.c frame.c)
target_compile_options(desktop-linux PRIVATE -Wall -Wextra -Werror)
target_link_libraries(desktop-linux PRIVATE ext_linux_desktop ext_linux_guest_io JPEG::JPEG)
target_link_options(desktop-linux PRIVATE -Wl,--as-needed)
set(licenses ${REPOSITORY}/pkg/ext-linux/act/desktop/wlroots/LICENSE)
if(EXT_GUEST_RELEASE)
  list(APPEND licenses /usr/share/doc/libjpeg-turbo8-dev/copyright)
endif()
ext_linux_licenses(desktop-linux ${licenses})
if(EXT_DESKTOP_SANITIZE)
  target_compile_options(ext_linux_guest_io PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_compile_options(desktop-linux PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(desktop-linux PRIVATE -fsanitize=address,undefined)
endif()

if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME guest COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test.py
    $<TARGET_FILE:desktop-linux> $<TARGET_FILE:desktop_client> ${REPOSITORY}/tests/fixtures/system $<TARGET_FILE:desktop_x11>)
  set_tests_properties(guest PROPERTIES TIMEOUT 120)
endif()
