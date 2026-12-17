# A shared library that links Ext's static ledger, Agenda and pledge in and exports only its own
# API, loaded beside Ext's own shared libraries (issue #321). scripts/embed-test.sh builds and runs it.
cmake_minimum_required(VERSION 3.20)
project(ext_embed_test C)

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(EXT_BUILD_SHARED ON CACHE BOOL "" FORCE)
set(EXT_LEDGER_SHARED ON CACHE BOOL "" FORCE)
set(EXT_LEDGER_TESTS OFF CACHE BOOL "" FORCE)
set(EXT_LEDGER_COMMAND OFF CACHE BOOL "" FORCE)
set(EXT_AGENDA_SHARED ON CACHE BOOL "" FORCE)
set(EXT_AGENDA_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${root}/lib/pledge" pledge EXCLUDE_FROM_ALL)
add_subdirectory("${root}/lib/ledger" ledger EXCLUDE_FROM_ALL)
add_subdirectory("${root}/lib/agenda" agenda EXCLUDE_FROM_ALL)

# The consumer: like libworkload or libworkflow, it carries Ext inside and exports ext_embed_check only.
add_library(ext_embed_consumer SHARED consumer.c)
target_link_libraries(ext_embed_consumer PRIVATE EXT::host_static EXT::ledger_static EXT::agenda_static)
set_target_properties(ext_embed_consumer PROPERTIES C_VISIBILITY_PRESET hidden)

add_executable(ext_embed_test main.c)
target_link_libraries(ext_embed_test PRIVATE ${CMAKE_DL_LIBS})
target_compile_definitions(ext_embed_test PRIVATE
  EXT_EMBED_CONSUMER="$<TARGET_FILE:ext_embed_consumer>"
  EXT_EMBED_LEDGER="$<TARGET_FILE:ext_ledger_shared>"
  EXT_EMBED_AGENDA="$<TARGET_FILE:ext_agenda_shared>"
  EXT_EMBED_PLEDGE="$<TARGET_FILE:ext_pledge_host_shared>")
add_dependencies(ext_embed_test ext_embed_consumer ext_ledger_shared ext_agenda_shared ext_pledge_host_shared)
