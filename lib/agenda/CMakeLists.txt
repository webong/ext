cmake_minimum_required(VERSION 3.18)
project(ext_agenda VERSION 0.3.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
option(EXT_AGENDA_SHARED "Also build the shared library" OFF)
option(EXT_AGENDA_TESTS "Build the fixture runner" ON)

include(GNUInstallDirs)

if(MSVC)
  set(agenda_warnings /W3 /utf-8)
  set(agenda_force_include /FI)
else()
  set(agenda_warnings -Wall -Wextra -Werror)
  set(agenda_force_include -include)
endif()

# Build the existing pinned parser and hash as private implementation details.
set(util_sources "${CMAKE_CURRENT_SOURCE_DIR}/../../util")
set(parser_header "${util_sources}/yyjson/yyjson.h")
set(parser_namespace_header "${CMAKE_CURRENT_BINARY_DIR}/parser_namespace.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${parser_header}")
file(STRINGS "${parser_header}" parser_declarations REGEX "^yyjson_api ")
set(parser_namespace "/* Generated private parser namespace. */\n#define yyjson_api\n")
foreach(declaration IN LISTS parser_declarations)
  string(REGEX MATCH "[A-Za-z_][A-Za-z_0-9]*\\(" symbol "${declaration}")
  if(NOT symbol)
    message(FATAL_ERROR "Unrecognized yyjson declaration: ${declaration}")
  endif()
  string(REPLACE "(" "" symbol "${symbol}")
  string(APPEND parser_namespace "#define ${symbol} ext_agenda_private_${symbol}\n")
endforeach()
file(CONFIGURE OUTPUT "${parser_namespace_header}" CONTENT "${parser_namespace}" @ONLY)

function(agenda_json_source path symbol output)
  set(input "${CMAKE_CURRENT_SOURCE_DIR}/${path}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
  file(READ "${input}" json_hex HEX)
  string(REGEX REPLACE "(................)" "\\1\n" json_lines "${json_hex}")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," json_bytes "${json_lines}")
  set(generated "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.c")
  file(CONFIGURE OUTPUT "${generated}" CONTENT
    "/* Generated from ${path}. */\n#include <stddef.h>\nconst char ${symbol}[] = {\n${json_bytes}0};\nconst size_t ${symbol}_len = sizeof ${symbol} - 1;\n" @ONLY)
  set(${output} "${generated}" PARENT_SCOPE)
endfunction()

agenda_json_source(interface.json ext_agenda_description description_source)
agenda_json_source(testdata/v1/schema.json ext_agenda_schema schema_source)

function(agenda_private_parser target)
  target_include_directories(${target} PRIVATE "${util_sources}/yyjson")
  target_compile_options(${target} PRIVATE ${agenda_warnings} ${agenda_force_include} "${parser_namespace_header}")
  if(MSVC)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()
endfunction()

function(agenda_target target kind)
  add_library(${target} ${kind} src/agenda.c src/action.c src/condition.c src/dataflow.c "${description_source}" "${schema_source}"
    "${util_sources}/yyjson/yyjson.c" "${util_sources}/sha256/sha256.c")
  target_include_directories(${target} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
  target_include_directories(${target} PRIVATE "${util_sources}/sha256")
  target_compile_definitions(${target} PRIVATE EXT_AGENDA_BUILD
    ext_hash_init=ext_agenda_private_hash_init ext_hash_update=ext_agenda_private_hash_update
    ext_hash_finish=ext_agenda_private_hash_finish ext_hash_hex=ext_agenda_private_hash_hex)
  set_target_properties(${target} PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
  agenda_private_parser(${target})
  if(NOT WIN32 AND NOT APPLE)
    target_link_libraries(${target} PRIVATE m)
  endif()
endfunction()

agenda_target(ext_agenda_static STATIC)
target_compile_definitions(ext_agenda_static PUBLIC EXT_AGENDA_STATIC)
set_target_properties(ext_agenda_static PROPERTIES EXPORT_NAME agenda_static OUTPUT_NAME ext_agenda)
if(WIN32)
  set_target_properties(ext_agenda_static PROPERTIES OUTPUT_NAME ext_agenda_static)
endif()
add_library(EXT::agenda_static ALIAS ext_agenda_static)
set(agenda_targets ext_agenda_static)

if(EXT_AGENDA_SHARED)
  agenda_target(ext_agenda_shared SHARED)
  set_target_properties(ext_agenda_shared PROPERTIES EXPORT_NAME agenda_shared OUTPUT_NAME ext_agenda SOVERSION 1)
  add_library(EXT::agenda_shared ALIAS ext_agenda_shared)
  list(APPEND agenda_targets ext_agenda_shared)
endif()

install(TARGETS ${agenda_targets} EXPORT ext_agenda_targets)
install(EXPORT ext_agenda_targets NAMESPACE EXT:: FILE ext_agenda-config.cmake
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ext_agenda")
install(FILES include/ext_agenda.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES "${util_sources}/yyjson/LICENSE" RENAME yyjson.LICENSE
  DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ext_agenda")
install(FILES "../../LICENSE" RENAME EXT.LICENSE
  DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ext_agenda")

if(EXT_AGENDA_TESTS)
  enable_testing()
  add_executable(agenda_fixtures tests/fixtures.c)
  agenda_private_parser(agenda_fixtures)
  target_link_libraries(agenda_fixtures PRIVATE EXT::agenda_static)
  add_test(NAME agenda_fixtures COMMAND agenda_fixtures
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/v1" "${CMAKE_CURRENT_SOURCE_DIR}/interface.json")
  add_executable(agenda_action_wire tests/action_wire.c)
  agenda_private_parser(agenda_action_wire)
  target_link_libraries(agenda_action_wire PRIVATE EXT::agenda_static)
  add_test(NAME agenda_action_wire COMMAND agenda_action_wire
    "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/system/action/v1/cases.json")
endif()
