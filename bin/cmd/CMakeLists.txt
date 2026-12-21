cmake_minimum_required(VERSION 3.18)
project(ext_cli VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(EXT_VERSION "0.1.0-dev" CACHE STRING "The version ext reports")
option(EXT_CLI_BUILD_TESTS "Build the unit tests" ON)
option(EXT_CLI_BUILD_SHARED_ENGINE "Also build the shared engine guests load (ext-lib)" OFF)

# The engine is the canonical C library; the CLI links it and reimplements none of it.
set(EXT_BUILD_SHARED ${EXT_CLI_BUILD_SHARED_ENGINE} CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../lib/pledge" "${CMAKE_CURRENT_BINARY_DIR}/engine" EXCLUDE_FROM_ALL)

# The ledger, the graph store other ext processes observe, is linked in the same way. Its SQLite
# backend is built only against a SQLite the system already has.
find_package(SQLite3 QUIET)
set(EXT_LEDGER_SQLITE ${SQLite3_FOUND} CACHE BOOL "" FORCE)
set(EXT_LEDGER_TESTS OFF CACHE BOOL "" FORCE)
set(EXT_LEDGER_COMMAND OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../lib/ledger" "${CMAKE_CURRENT_BINARY_DIR}/ledger" EXCLUDE_FROM_ALL)

if(MSVC)
  set(EXT_CLI_WARN /W4 /permissive-)
else()
  set(EXT_CLI_WARN -Wall -Wextra -Wpedantic -Werror)
endif()

# The release citations this build pins (citations/*.citation.json), embedded so a missing shared
# library can be downloaded as the release it was built against.
file(GLOB EXT_CITATION_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/citations/*.citation.json")
set(EXT_CITATION_ENTRIES "")
foreach(citation_file ${EXT_CITATION_FILES})
  get_filename_component(citation_name "${citation_file}" NAME)
  string(REPLACE ".citation.json" "" citation_library "${citation_name}")
  file(READ "${citation_file}" citation_text)
  string(APPEND EXT_CITATION_ENTRIES "      {\"${citation_library}\", R\"EXTCITATION(${citation_text})EXTCITATION\"},\n")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/embedded_citations.cpp.in"
  "#include \"nativelib.hpp\"\n\nnamespace ext {\n\nconst std::map<std::string, std::string>& embedded_citations() {\n  static const std::map<std::string, std::string> citations = {\n${EXT_CITATION_ENTRIES}  };\n  return citations;\n}\n\n}  // namespace ext\n")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/embedded_citations.cpp.in" "${CMAKE_CURRENT_BINARY_DIR}/embedded_citations.cpp" COPYONLY)

add_library(ext_cli_core STATIC
  src/app.cpp
  src/command_graph.cpp
  src/config.cpp
  src/discover.cpp
  src/bridge.cpp
  src/author.cpp
  src/bindgen.cpp
  src/bundle.cpp
  src/canonical.cpp
  src/citation.cpp
  src/download.cpp
  src/engine.cpp
  src/execution.cpp
  src/fetchlib.cpp
  src/fsutil.cpp
  src/home.cpp
  src/graph.cpp
  src/index.cpp
  src/inventory.cpp
  src/ledger.cpp
  src/ledger_objects.cpp
  src/libcmd.cpp
  src/json.cpp
  src/launcher.cpp
  src/lock.cpp
  src/manage.cpp
  src/native.cpp
  src/nativelib.cpp
  src/package.cpp
  src/peer.cpp
  src/plan.cpp
  src/publication.cpp
  src/registry.cpp
  src/platform.cpp
  src/relay.cpp
  src/resolve.cpp
  src/resource.cpp
  src/sha256.cpp
  src/serve.cpp
  src/source.cpp
  src/targz.cpp
  src/text.cpp
  src/url.cpp
  src/zip.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/embedded_citations.cpp")
target_include_directories(ext_cli_core PUBLIC src)
target_compile_definitions(ext_cli_core PUBLIC EXT_VERSION="${EXT_VERSION}")
target_compile_options(ext_cli_core PRIVATE ${EXT_CLI_WARN})
target_link_libraries(ext_cli_core PUBLIC EXT::host_static EXT::ledger_static)
find_package(Threads REQUIRED)
# HTTPS downloads use the system's libcurl when there is one (nothing is vendored);
# without it, ext still builds and refuses a remote archive with a clear message.
option(EXT_CLI_REQUIRE_HTTPS "Fail the configure step when HTTPS downloads cannot be built (a release sets it)" OFF)
if(EXT_CLI_REQUIRE_HTTPS)
  find_package(CURL REQUIRED)
else()
  find_package(CURL QUIET)
endif()
if(CURL_FOUND)
  target_compile_definitions(ext_cli_core PUBLIC EXT_HAVE_CURL=1)
  target_link_libraries(ext_cli_core PUBLIC CURL::libcurl)
  message(STATUS "ext: HTTPS downloads enabled (libcurl ${CURL_VERSION_STRING})")
else()
  message(STATUS "ext: libcurl not found; HTTPS downloads disabled")
endif()
target_link_libraries(ext_cli_core PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(ext_cli_core PUBLIC ws2_32 bcrypt)
endif()

add_executable(ext src/main.cpp)
target_compile_options(ext PRIVATE ${EXT_CLI_WARN})
target_link_libraries(ext PRIVATE ext_cli_core)

if(EXT_CLI_BUILD_SHARED_ENGINE)
  # ext-lib beside the executable, as the release bundle lays it out, under the
  # file name the guests look for (no soversion).
  if(WIN32)
    set(EXT_ENGINE_FILE "ext_pledge_host${CMAKE_SHARED_LIBRARY_SUFFIX}")
  else()
    set(EXT_ENGINE_FILE "${CMAKE_SHARED_LIBRARY_PREFIX}ext_pledge_host${CMAKE_SHARED_LIBRARY_SUFFIX}")
  endif()
  add_custom_command(TARGET ext POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ext>/ext-lib"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:ext_pledge_host_shared>" "$<TARGET_FILE_DIR:ext>/ext-lib/${EXT_ENGINE_FILE}")
  add_dependencies(ext ext_pledge_host_shared)
endif()

if(EXT_CLI_BUILD_TESTS)
  enable_testing()
  add_executable(ext_cli_ledger_objects_tool tests/ledger_objects_tool.cpp)
  target_compile_options(ext_cli_ledger_objects_tool PRIVATE ${EXT_CLI_WARN})
  target_link_libraries(ext_cli_ledger_objects_tool PRIVATE ext_cli_core)
  add_test(NAME ext_cli_e2e_ledger_objects
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_ledger_objects.sh" "$<TARGET_FILE:ext>"
            "$<TARGET_FILE:ext_cli_ledger_objects_tool>")
  set_tests_properties(ext_cli_e2e_ledger_objects PROPERTIES SKIP_RETURN_CODE 77)
  foreach(t json registry config app package support source)
    add_executable(ext_cli_${t}_test tests/${t}_test.cpp)
    target_compile_options(ext_cli_${t}_test PRIVATE ${EXT_CLI_WARN})
    target_link_libraries(ext_cli_${t}_test PRIVATE ext_cli_core)
    add_test(NAME ext_cli_${t} COMMAND ext_cli_${t}_test)
  endforeach()
  # The real binary against the real engine, with a Python guest.
  add_test(NAME ext_cli_e2e
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e.sh" "$<TARGET_FILE:ext>"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../pkg/ext-python")
  set_tests_properties(ext_cli_e2e PROPERTIES SKIP_RETURN_CODE 77)
  add_executable(ext_cli_download_tool tests/download_tool.cpp)
  target_compile_options(ext_cli_download_tool PRIVATE ${EXT_CLI_WARN})
  target_link_libraries(ext_cli_download_tool PRIVATE ext_cli_core)
  add_executable(ext_cli_library_tool tests/library_tool.cpp)
  target_compile_options(ext_cli_library_tool PRIVATE ${EXT_CLI_WARN})
  target_link_libraries(ext_cli_library_tool PRIVATE ext_cli_core)
  add_test(NAME ext_cli_e2e_library
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_library.sh" "$<TARGET_FILE:ext_cli_library_tool>" "$<TARGET_FILE:ext>")
  set_tests_properties(ext_cli_e2e_library PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_download
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_download.sh" "$<TARGET_FILE:ext_cli_download_tool>")
  set_tests_properties(ext_cli_e2e_download PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_resource
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_resource.sh" "$<TARGET_FILE:ext>"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../pkg/ext-python")
  set_tests_properties(ext_cli_e2e_resource PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_bridge
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_bridge.sh" "$<TARGET_FILE:ext>"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../pkg/ext-python")
  set_tests_properties(ext_cli_e2e_bridge PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_inventory
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_inventory.sh" "$<TARGET_FILE:ext>")
  set_tests_properties(ext_cli_e2e_inventory PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_resolve
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_resolve.sh" "$<TARGET_FILE:ext>")
  set_tests_properties(ext_cli_e2e_resolve PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_source
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_source.sh" "$<TARGET_FILE:ext>")
  set_tests_properties(ext_cli_e2e_source PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_peer
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_peer.sh" "$<TARGET_FILE:ext>"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../pkg/ext-python")
  set_tests_properties(ext_cli_e2e_peer PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_author
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_author.sh" "$<TARGET_FILE:ext>")
  set_tests_properties(ext_cli_e2e_author PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_products
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_products.sh" "$<TARGET_FILE:ext>" "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  set_tests_properties(ext_cli_e2e_products PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME ext_cli_e2e_launcher
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_launcher.sh" "$<TARGET_FILE:ext>")
  set_tests_properties(ext_cli_e2e_launcher PROPERTIES SKIP_RETURN_CODE 77)
endif()

install(TARGETS ext RUNTIME DESTINATION bin)
