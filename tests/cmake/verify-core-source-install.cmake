cmake_minimum_required(VERSION 3.25.0)

if(NOT DEFINED ZOM_BINARY_DIR OR NOT DEFINED ZOM_PYTHON OR NOT DEFINED ZOM_SOURCE_ROOT OR
   NOT DEFINED ZOM_TEST_PREFIX OR NOT DEFINED ZOMC_FILE_NAME OR
   NOT DEFINED ZOM_INSTALL_BINDIR OR NOT DEFINED ZOM_INSTALL_LIBDIR OR
   NOT DEFINED ZOM_EXPECT_RUNTIME_ENTRY)
  message(FATAL_ERROR "Core source install test inputs are incomplete")
endif()

file(REMOVE_RECURSE "${ZOM_TEST_PREFIX}")
execute_process(
  COMMAND
    "${CMAKE_COMMAND}" --install "${ZOM_BINARY_DIR}" --prefix "${ZOM_TEST_PREFIX}"
  RESULT_VARIABLE ZOM_INSTALL_RESULT
  OUTPUT_VARIABLE ZOM_INSTALL_OUTPUT
  ERROR_VARIABLE ZOM_INSTALL_ERROR)
if(NOT ZOM_INSTALL_RESULT EQUAL 0)
  message(
    FATAL_ERROR
      "Installing the core source layout failed:\n${ZOM_INSTALL_OUTPUT}${ZOM_INSTALL_ERROR}")
endif()

set(ZOM_INSTALLED_CORE "${ZOM_TEST_PREFIX}/share/zom/core/src/core.zom")
set(ZOM_INSTALLED_MARKER
    "${ZOM_TEST_PREFIX}/share/zom/core/src/core/marker.zom")
set(ZOM_INSTALLED_PRELUDE
    "${ZOM_TEST_PREFIX}/share/zom/core/src/core/prelude.zom")
set(ZOM_INSTALLED_MATH
    "${ZOM_TEST_PREFIX}/share/zom/core/src/core/math.zom")
set(ZOM_INSTALLED_ORDERING
    "${ZOM_TEST_PREFIX}/share/zom/core/src/core/ordering.zom")
set(ZOM_INSTALLED_TASK
    "${ZOM_TEST_PREFIX}/share/zom/core/src/core/task.zom")
set(ZOM_INSTALLED_MANIFEST "${ZOM_TEST_PREFIX}/share/zom/core/Zom.toml")
set(ZOM_INSTALLED_DIGEST_MANIFEST "${ZOM_TEST_PREFIX}/share/zom/core/SHA256SUMS")
set(ZOM_INSTALLED_COMPILER "${ZOM_TEST_PREFIX}/${ZOM_INSTALL_BINDIR}/${ZOMC_FILE_NAME}")
set(ZOM_INSTALLED_GDB "${ZOM_TEST_PREFIX}/share/zom/debuggers/gdb/zomlang_gdb.py")
set(ZOM_INSTALLED_LLDB "${ZOM_TEST_PREFIX}/share/zom/debuggers/lldb/zomlang_lldb.py")

foreach(
    ZOM_REQUIRED_FILE
    IN ITEMS
       "${ZOM_INSTALLED_COMPILER}"
       "${ZOM_INSTALLED_CORE}"
       "${ZOM_INSTALLED_MARKER}"
       "${ZOM_INSTALLED_PRELUDE}"
       "${ZOM_INSTALLED_MATH}"
       "${ZOM_INSTALLED_ORDERING}"
       "${ZOM_INSTALLED_TASK}"
       "${ZOM_INSTALLED_MANIFEST}"
       "${ZOM_INSTALLED_DIGEST_MANIFEST}"
       "${ZOM_INSTALLED_GDB}"
       "${ZOM_INSTALLED_LLDB}")
  if(NOT EXISTS "${ZOM_REQUIRED_FILE}")
    message(FATAL_ERROR "Installed distribution is missing ${ZOM_REQUIRED_FILE}")
  endif()
endforeach()

foreach(
    ZOM_DEBUGGER
    IN ITEMS
       "gdb/zomlang_gdb.py"
       "lldb/zomlang_lldb.py")
  file(SHA256 "${ZOM_SOURCE_ROOT}/tools/debuggers/${ZOM_DEBUGGER}" ZOM_SOURCE_DIGEST)
  file(SHA256 "${ZOM_TEST_PREFIX}/share/zom/debuggers/${ZOM_DEBUGGER}" ZOM_INSTALLED_DIGEST)
  if(NOT ZOM_SOURCE_DIGEST STREQUAL ZOM_INSTALLED_DIGEST)
    message(FATAL_ERROR "Installed debugger helper bytes differ for ${ZOM_DEBUGGER}")
  endif()
endforeach()

file(
  GLOB_RECURSE ZOM_INSTALLED_FILES
  LIST_DIRECTORIES false
  RELATIVE "${ZOM_TEST_PREFIX}"
  "${ZOM_TEST_PREFIX}/*")
list(SORT ZOM_INSTALLED_FILES)
set(
  ZOM_EXPECTED_FILES
  "${ZOM_INSTALL_BINDIR}/${ZOMC_FILE_NAME}"
  "share/zom/core/Zom.toml"
  "share/zom/core/SHA256SUMS"
  "share/zom/core/src/core.zom"
  "share/zom/core/src/core/marker.zom"
  "share/zom/core/src/core/prelude.zom"
  "share/zom/core/src/core/math.zom"
  "share/zom/core/src/core/ordering.zom"
  "share/zom/core/src/core/task.zom"
  "share/zom/debuggers/gdb/zomlang_gdb.py"
  "share/zom/debuggers/lldb/zomlang_lldb.py")
set(ZOM_RUNTIME_FILES "${ZOM_INSTALL_LIBDIR}/zom/runtime/libruntime.a")
if(ZOM_EXPECT_RUNTIME_ENTRY)
  list(APPEND ZOM_RUNTIME_FILES "${ZOM_INSTALL_LIBDIR}/zom/runtime/entry.o")
endif()
list(APPEND ZOM_EXPECTED_FILES ${ZOM_RUNTIME_FILES})
list(SORT ZOM_EXPECTED_FILES)
if(NOT ZOM_INSTALLED_FILES STREQUAL ZOM_EXPECTED_FILES)
  message(
    FATAL_ERROR
      "Installed distribution file set differs: ${ZOM_INSTALLED_FILES}")
endif()

foreach(ZOM_RUNTIME_FILE IN LISTS ZOM_RUNTIME_FILES)
  file(SHA256 "${ZOM_BINARY_DIR}/${ZOM_RUNTIME_FILE}" ZOM_SOURCE_DIGEST)
  file(SHA256 "${ZOM_TEST_PREFIX}/${ZOM_RUNTIME_FILE}" ZOM_INSTALLED_DIGEST)
  if(NOT ZOM_SOURCE_DIGEST STREQUAL ZOM_INSTALLED_DIGEST)
    message(FATAL_ERROR "Installed runtime asset bytes differ for ${ZOM_RUNTIME_FILE}")
  endif()
endforeach()

# Verify the distribution digest. Each SHA256SUMS line is
# "<lowercase hex sha256>  <distribution-relative path>"; the manifest must
# list exactly the shipped core set (Zom.toml plus everything under src/) and
# every recorded hash must match the bytes actually installed.
set(ZOM_DIGEST_CORE_ROOT "${ZOM_TEST_PREFIX}/share/zom/core")
file(STRINGS "${ZOM_INSTALLED_DIGEST_MANIFEST}" ZOM_DIGEST_LINES)
set(ZOM_DIGEST_LISTED_PATHS "")
foreach(ZOM_DIGEST_LINE IN LISTS ZOM_DIGEST_LINES)
  if(ZOM_DIGEST_LINE STREQUAL "")
    continue()
  endif()
  # Split on the two-space separator into hash and relative path. CMake regex
  # has no interval quantifier, so match the hex run greedily and validate its
  # exact 64-character length separately.
  string(REGEX MATCH "^([0-9a-f]+)  (.+)$" ZOM_DIGEST_MATCH "${ZOM_DIGEST_LINE}")
  if(NOT ZOM_DIGEST_MATCH)
    message(FATAL_ERROR "Malformed SHA256SUMS line: ${ZOM_DIGEST_LINE}")
  endif()
  set(ZOM_DIGEST_HASH "${CMAKE_MATCH_1}")
  set(ZOM_DIGEST_RELATIVE "${CMAKE_MATCH_2}")
  string(LENGTH "${ZOM_DIGEST_HASH}" ZOM_DIGEST_HASH_LENGTH)
  if(NOT ZOM_DIGEST_HASH_LENGTH EQUAL 64)
    message(FATAL_ERROR "SHA256SUMS hash is not 64 hex digits: ${ZOM_DIGEST_LINE}")
  endif()
  # Reject absolute paths or any path escaping the core root.
  if(IS_ABSOLUTE "${ZOM_DIGEST_RELATIVE}" OR
     "${ZOM_DIGEST_RELATIVE}" MATCHES "(^|/)[.][.](/|$)")
    message(FATAL_ERROR "SHA256SUMS path escapes the core root: ${ZOM_DIGEST_RELATIVE}")
  endif()
  if(ZOM_DIGEST_RELATIVE IN_LIST ZOM_DIGEST_LISTED_PATHS)
    message(FATAL_ERROR "Duplicate SHA256SUMS path: ${ZOM_DIGEST_RELATIVE}")
  endif()
  list(APPEND ZOM_DIGEST_LISTED_PATHS "${ZOM_DIGEST_RELATIVE}")
  set(ZOM_DIGEST_TARGET "${ZOM_DIGEST_CORE_ROOT}/${ZOM_DIGEST_RELATIVE}")
  if(NOT EXISTS "${ZOM_DIGEST_TARGET}")
    message(FATAL_ERROR "SHA256SUMS names a missing file: ${ZOM_DIGEST_RELATIVE}")
  endif()
  file(SHA256 "${ZOM_DIGEST_TARGET}" ZOM_DIGEST_ACTUAL)
  if(NOT ZOM_DIGEST_ACTUAL STREQUAL ZOM_DIGEST_HASH)
    message(FATAL_ERROR "Digest mismatch for ${ZOM_DIGEST_RELATIVE}")
  endif()
endforeach()

# Independently enumerate the shipped core set and require it to match the
# manifest path set exactly, so an added or removed source cannot pass.
set(ZOM_SHIPPED_CORE_FILES "")
file(GLOB_RECURSE ZOM_SHIPPED_CORE_ABS
  LIST_DIRECTORIES false
  RELATIVE "${ZOM_DIGEST_CORE_ROOT}"
  "${ZOM_DIGEST_CORE_ROOT}/*")
foreach(ZOM_SHIPPED_RELATIVE IN LISTS ZOM_SHIPPED_CORE_ABS)
  list(APPEND ZOM_SHIPPED_CORE_FILES "${ZOM_SHIPPED_RELATIVE}")
endforeach()
# The manifest never lists itself; exclude it from the independently
# enumerated shipped set before comparing the two path sets.
list(REMOVE_ITEM ZOM_SHIPPED_CORE_FILES "SHA256SUMS")
list(SORT ZOM_DIGEST_LISTED_PATHS)
list(SORT ZOM_SHIPPED_CORE_FILES)
if(NOT ZOM_DIGEST_LISTED_PATHS STREQUAL ZOM_SHIPPED_CORE_FILES)
  message(
    FATAL_ERROR
      "SHA256SUMS path set differs from the shipped core set: manifest "
      "${ZOM_DIGEST_LISTED_PATHS} vs shipped ${ZOM_SHIPPED_CORE_FILES}")
endif()

foreach(ZOM_DEBUGGER_HELPER IN ITEMS "${ZOM_INSTALLED_GDB}" "${ZOM_INSTALLED_LLDB}")
  execute_process(
    COMMAND "${ZOM_PYTHON}" -m py_compile "${ZOM_DEBUGGER_HELPER}"
    RESULT_VARIABLE ZOM_PYTHON_COMPILE_RESULT
    OUTPUT_VARIABLE ZOM_PYTHON_COMPILE_OUTPUT
    ERROR_VARIABLE ZOM_PYTHON_COMPILE_ERROR)
  if(NOT ZOM_PYTHON_COMPILE_RESULT EQUAL 0)
    message(
      FATAL_ERROR
        "Installed debugger helper syntax check failed for ${ZOM_DEBUGGER_HELPER}:\n"
        "${ZOM_PYTHON_COMPILE_OUTPUT}${ZOM_PYTHON_COMPILE_ERROR}")
  endif()
endforeach()

file(REMOVE_RECURSE "${ZOM_TEST_PREFIX}")
