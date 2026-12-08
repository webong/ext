cmake_minimum_required(VERSION 3.18)
project(ext_agenda_release_smoke LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
find_package(ext_agenda CONFIG REQUIRED)
enable_testing()
foreach(linkage IN ITEMS static shared)
  set(probe agenda_${linkage}_smoke)
  add_executable(${probe} smoke.c)
  target_link_libraries(${probe} PRIVATE EXT::agenda_${linkage})
  add_test(NAME ${probe} COMMAND ${probe})
endforeach()

if(WIN32)
  add_custom_command(TARGET agenda_shared_smoke POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "$<TARGET_FILE:EXT::agenda_shared>" "$<TARGET_FILE_DIR:agenda_shared_smoke>"
    VERBATIM)
endif()
