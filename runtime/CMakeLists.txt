set(RUNTIME_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/drop.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/panic.cc)

add_library(runtime STATIC ${RUNTIME_SRC})
target_link_libraries(runtime PUBLIC zc)
set_target_include_directories("${INCLUDE_DIRS}" runtime)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
  add_library(zom-runtime-entry OBJECT entry-linux-x86_64.S)
  zom_disable_coverage_for_target(zom-runtime-entry)
  target_compile_options(zom-runtime-entry PRIVATE -fno-sanitize=all)

  # Freestanding physical-task runtime (RFC 0060). This OBJECT target uses only
  # raw Linux syscalls and never links libc or zc. The C++ translation unit is
  # built freestanding with no implicit libcalls and no instrumentation; the
  # assembly translation unit only needs sanitizers disabled.
  add_library(
    zom-task-runtime OBJECT
    ${CMAKE_CURRENT_SOURCE_DIR}/task/task.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/task/trampoline-x86_64.S)
  set_target_include_directories("${INCLUDE_DIRS}" zom-task-runtime)
  zom_disable_coverage_for_target(zom-task-runtime)
  target_compile_options(
    zom-task-runtime
    PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-ffreestanding>
            $<$<COMPILE_LANGUAGE:CXX>:-fno-stack-protector>
            $<$<COMPILE_LANGUAGE:CXX>:-fno-builtin>
            -fno-sanitize=all)
endif()
