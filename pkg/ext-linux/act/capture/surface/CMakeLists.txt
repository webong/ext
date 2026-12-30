cmake_minimum_required(VERSION 3.20)
project(ext_linux_surface C)

# Capture and input for a window of the X11 desktop in use. It builds from a checkout.
get_filename_component(repository ${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. ABSOLUTE)
find_package(X11 REQUIRED COMPONENTS Xtst Xcomposite)
add_library(ext_linux_surface STATIC src/window.c src/capture.c src/input.c)
target_include_directories(ext_linux_surface PUBLIC include PRIVATE src ${repository}/util/sha256)
set_target_properties(ext_linux_surface PROPERTIES C_STANDARD 11)
target_compile_options(ext_linux_surface PRIVATE -Wall -Wextra -Werror)
# The program that links it brings util/sha256/sha256.c, as the guest does.
target_link_libraries(ext_linux_surface PUBLIC X11::Xtst X11::Xcomposite X11::Xext X11::X11)
