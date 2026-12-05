add_ztest_unit_tests_from_directory(
  ${CMAKE_CURRENT_SOURCE_DIR}
  LIBRARIES runtime
)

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
  target_link_libraries(task-runtime-integration-test PRIVATE ztest runtime)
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
