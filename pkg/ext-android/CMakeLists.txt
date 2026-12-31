cmake_minimum_required(VERSION 3.18)
project(ext_pledge_java C)

# JNI binding over the guest half of the shared C engine, and over its package store
# (ext_store_* and ext_layered_*, which live in the host half). The same files build on
# a desktop JDK and, unchanged, with the Android NDK toolchain file.
#
# libextjni links the host half as a static archive. Android references only the guest,
# event stream and package store objects. Desktop macOS/Linux JNI also binds the described object
# interface for live peers. The default library carries no WebAssembly interpreter.
#
# EXT_WAMR_ROOT (a WAMR checkout, see scripts/plugin-wamr-source.sh) also builds
# libextwamrjni: the host half of the engine with the WAMR backend, a separate
# library so the default guest SDK carries no interpreter.
set(EXT_WAMR_ROOT "" CACHE PATH "A WAMR checkout; builds the optional extwamrjni host")
set(EXT_BUILD_HOST ON CACHE BOOL "The package store needs the host half" FORCE)
if(EXT_WAMR_ROOT)
  # WAMR's hardware bound checks install signal handlers and probe the native stack, which the
  # JVM and ART own (the JVM aborts with SIGILL at first use), so check in software here.
  set(EXT_WAMR_DISABLE_HW_BOUND_CHECK ON CACHE BOOL "Software bound checks inside a JVM or ART" FORCE)
  set(EXT_WITH_WAMR ON CACHE BOOL "The WAMR backend" FORCE)
endif()
add_subdirectory(../../lib/pledge plugin-engine EXCLUDE_FROM_ALL)

add_library(extjni SHARED src/main/native/ext_jni.c src/main/native/ext_store_jni.c
  src/main/native/ext_stream_jni.c)
target_link_libraries(extjni PRIVATE ext_pledge_host_static)
set_target_properties(extjni PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
if(NOT ANDROID)
  find_package(JNI REQUIRED)
  target_include_directories(extjni PRIVATE ${JNI_INCLUDE_DIRS})
endif()
target_compile_options(extjni PRIVATE -Wall -Wextra -Werror)

if(EXT_WAMR_ROOT)
  add_library(extwamrjni SHARED src/main/native/ext_wamr_jni.c)
  target_link_libraries(extwamrjni PRIVATE ext_wamr)
  set_target_properties(extwamrjni PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden)
  if(NOT ANDROID)
    target_include_directories(extwamrjni PRIVATE ${JNI_INCLUDE_DIRS})
  endif()
  target_compile_options(extwamrjni PRIVATE -Wall -Wextra -Werror)
endif()
