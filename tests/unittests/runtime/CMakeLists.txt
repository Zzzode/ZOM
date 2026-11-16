add_ztest_unit_tests_from_directory(
  ${CMAKE_CURRENT_SOURCE_DIR}
  LIBRARIES runtime
)

# Privileged task-runtime integration (RFC 0060). This file intentionally does
# not use the *-test.cc suffix so the glob above skips it; it exercises real
# clone/futex/mmap behavior and is registered only when the privileged Linux
# sandbox test option is enabled. The freestanding task OBJECT is linked into
# a hosted ztest driver that asserts on whole-process death in forked children.
if(ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
  add_executable(
    task-runtime-integration-test
    ${CMAKE_CURRENT_SOURCE_DIR}/task-runtime-integration.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/task-alignment-probe.S)
  target_link_libraries(
    task-runtime-integration-test PRIVATE ztest zom-task-runtime)
  set_target_include_directories("${INCLUDE_DIRS}" task-runtime-integration-test)
  target_compile_options(
    task-runtime-integration-test PRIVATE -Wno-global-constructors)
  add_test(
    NAME task-runtime-integration
    COMMAND $<TARGET_FILE:task-runtime-integration-test>)
  set_tests_properties(
    task-runtime-integration
    PROPERTIES LABELS "integration;package;linux;privileged;release"
               TIMEOUT 180)
endif()
