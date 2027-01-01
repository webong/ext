cmake_minimum_required(VERSION 3.20)
project(ext_linux_terminal C)

# A program in a pseudo-terminal. The program that links it adds lib/pledge first.
add_library(ext_linux_terminal STATIC src/terminal.c)
target_include_directories(ext_linux_terminal PUBLIC include)
set_target_properties(ext_linux_terminal PROPERTIES C_STANDARD 11)
target_compile_options(ext_linux_terminal PRIVATE -Wall -Wextra -Werror)
target_link_libraries(ext_linux_terminal PUBLIC EXT::host_static)
