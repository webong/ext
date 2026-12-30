cmake_minimum_required(VERSION 3.20)
project(ext_linux_surface_guest C ASM)

# The guest that serves the library beside it over ext.io.pc/v1. It builds from a checkout.
get_filename_component(REPOSITORY ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../.. ABSOLUTE)
option(EXT_SURFACE_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(EXT_SURFACE_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()
set(CMAKE_C_STANDARD 11)
include(CTest)
set(testing ${BUILD_TESTING})
set(BUILD_TESTING OFF) # the engine's tests are its own
set(EXT_LEDGER_TESTS OFF)
set(EXT_LEDGER_COMMAND OFF)
add_subdirectory(${REPOSITORY}/lib/pledge pledge EXCLUDE_FROM_ALL)
add_subdirectory(${REPOSITORY}/lib/ledger ledger EXCLUDE_FROM_ALL)
set(BUILD_TESTING ${testing})
find_package(X11 REQUIRED COMPONENTS Xtst Xcomposite) # its targets are for one directory
add_subdirectory(.. surface)
add_subdirectory(../../../guest guest_io)

add_executable(surface-linux main.c)
target_compile_options(surface-linux PRIVATE -Wall -Wextra -Werror)
target_link_libraries(surface-linux PRIVATE ext_linux_surface ext_linux_guest_io EXT::ledger_static)
target_link_options(surface-linux PRIVATE -Wl,--as-needed)
ext_linux_licenses(surface-linux)

if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_executable(surface_window ../tests/window.c)
  target_link_libraries(surface_window PRIVATE X11::Xtst X11::X11)
  foreach(manager openbox compositor none)
    add_test(NAME ${manager} COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test.py ${manager}
      $<TARGET_FILE:surface-linux> $<TARGET_FILE:surface_window> ${REPOSITORY}/tests/fixtures/system)
    set_tests_properties(${manager} PROPERTIES TIMEOUT 120)
  endforeach()
endif()
