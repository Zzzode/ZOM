set(runtime_test_library runtime)
if(ZOM_ENABLE_COVERAGE)
  # Build a hosted, instrumented copy for ztest. The native ABI test and
  # generated executables still link the delivered archive and entry object.
  add_library(runtime_coverage STATIC
    ${ZOM_ROOT}/runtime/drop.c
    ${ZOM_ROOT}/runtime/panic.c
    ${ZOM_ROOT}/runtime/process.c)
  set_target_properties(runtime_coverage PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_include_directories(runtime_coverage PRIVATE "${ZOM_ROOT}")
  target_compile_definitions(runtime_coverage PRIVATE ZOM_RUNTIME_HOST_COVERAGE_TEST)
  set(runtime_test_library runtime_coverage)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
    target_sources(runtime_coverage PRIVATE
      ${ZOM_ROOT}/runtime/memory-linux.c
      ${ZOM_ROOT}/runtime/task/task-linux.c
      ${ZOM_ROOT}/runtime/task/trampoline-linux.S)
    target_compile_definitions(runtime_coverage PRIVATE ZOM_FREESTANDING_LINUX_RUNTIME)
    add_ztest_unit_test(memory-linux-test ${CMAKE_CURRENT_SOURCE_DIR}/memory-linux-test.cc
      LIBRARIES runtime_coverage)
  endif()
endif()

foreach(test drop panic process)
  add_ztest_unit_test(${test}-test ${CMAKE_CURRENT_SOURCE_DIR}/${test}-test.cc
    LIBRARIES ${runtime_test_library})
endforeach()

if(TARGET zom-runtime-entry)
  # Link the same C archive and startup object used by generated executables.
  add_executable(runtime-c-abi-test runtime-c-abi.c $<TARGET_OBJECTS:zom-runtime-entry>)
  target_link_libraries(runtime-c-abi-test PRIVATE runtime)
  target_include_directories(runtime-c-abi-test PRIVATE "${ZOM_ROOT}")
  zom_disable_coverage_for_target(runtime-c-abi-test)
  target_compile_options(runtime-c-abi-test PRIVATE -fno-sanitize=all)
  target_link_options(runtime-c-abi-test PRIVATE -fno-sanitize=all)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_options(
      runtime-c-abi-test PRIVATE -ffreestanding -fno-stack-protector -fno-builtin)
    target_link_options(runtime-c-abi-test PRIVATE -nostdlib -static -Wl,-e,_start)
  endif()
  add_test(NAME runtime-c-abi COMMAND $<TARGET_FILE:runtime-c-abi-test>)
  set_tests_properties(runtime-c-abi PROPERTIES LABELS "unittest;runtime" TIMEOUT 20)
endif()

# Exercise Linux-specific mapping failure, futex and fault behavior in process
# isolation. The assembly probe observes the actual stack on thunk entry.
if(ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
  add_executable(
    task-runtime-integration-test
    ${CMAKE_CURRENT_SOURCE_DIR}/task-runtime-integration.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/task-alignment-probe.S)
  target_link_libraries(task-runtime-integration-test PRIVATE ztest ${runtime_test_library})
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
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(task-runtime-integration)
    add_test_to_coverage(task-runtime-integration-test)
  endif()
endif()
