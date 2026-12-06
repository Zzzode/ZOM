add_ztest_unit_test(
  package-archive-reader-test archive-reader-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-build-script-execution-key-test build-script-execution-key-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-build-script-plan-test build-script-plan-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-build-script-runtime-test build-script-runtime-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-dependency-manifest-test dependency-manifest-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-feature-resolver-test feature-resolver-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-linux-native-sandbox-test linux-native-sandbox-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-linux-sandbox-policy-test linux-sandbox-policy-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-lockfile-test lockfile-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  package-manifest-model-test manifest-model-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-manifest-parser-test manifest-parser-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-compilation-request-test package-compilation-request-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-diagnostic-test package-diagnostic-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-input-installer-test package-input-installer-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  package-package-resolver-test package-resolver-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-resource-clone-test package-resource-clone-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-semver-constraint-test semver-constraint-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-sodium-runtime-test sodium-runtime-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-source-archive-test source-archive-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-source-inventory-test source-inventory-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-source-record-test source-record-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  package-source-snapshot-test source-snapshot-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-source-tree-test source-tree-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  package-trusted-runtime-elf-test trusted-runtime-elf-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-trusted-runtime-manifest-test trusted-runtime-manifest-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-verified-package-inputs-test verified-package-inputs-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  package-workspace-loader-test workspace-loader-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-workspace-normalizer-test workspace-normalizer-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-workspace-package-resolver-test workspace-package-resolver-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-zstd-decoder-test zstd-decoder-test.cc LIBRARIES driver_package)

add_test(
  NAME pubgrub-scenarios-oracle
  COMMAND
    ${Python3_EXECUTABLE}
    "${ZOM_ROOT}/tests/tools/check-pubgrub-scenarios.py"
    --corpus
    "${ZOM_ROOT}/tests/fixtures/pubgrub-scenarios.json"
    --replay-source
    "${CMAKE_CURRENT_SOURCE_DIR}/package-resolver-test.cc")
set_tests_properties(pubgrub-scenarios-oracle
                     PROPERTIES LABELS "unittest;package" TIMEOUT 30)

target_compile_definitions(
  package-lockfile-test
  PRIVATE
    ZOM_LOCKFILE_GOLDEN="${ZOM_ROOT}/tests/fixtures/Zom.lock.golden")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
  enable_language(C)
  add_executable(
    zom-linux-sandbox-runtime-fixture
    ${ZOM_ROOT}/tests/fixtures/linux-sandbox-runtime-fixture.c)
  set_target_properties(
    zom-linux-sandbox-runtime-fixture
    PROPERTIES C_STANDARD 11
               C_STANDARD_REQUIRED ON
               C_EXTENSIONS OFF)
  zom_disable_coverage_for_target(zom-linux-sandbox-runtime-fixture)
  target_compile_options(
    zom-linux-sandbox-runtime-fixture
    PRIVATE -ffreestanding -fPIE -fno-asynchronous-unwind-tables
            -fno-stack-protector -fno-sanitize=all)
  target_link_options(
    zom-linux-sandbox-runtime-fixture
    PRIVATE -nostdlib -static-pie -Wl,--build-id=none -Wl,-e,_start
            -Wl,-z,noexecstack -fno-sanitize=all)
  add_dependencies(package-linux-native-sandbox-test zom-linux-sandbox-runtime-fixture)
  target_compile_definitions(
    package-linux-native-sandbox-test
    PRIVATE
      ZOM_LINUX_SANDBOX_RUNTIME_FIXTURE="$<TARGET_FILE:zom-linux-sandbox-runtime-fixture>")

  if(ZOM_ENABLE_PRIVILEGED_LINUX_SANDBOX_TESTS)
    add_executable(
      package-linux-native-sandbox-integration-test
      ${CMAKE_CURRENT_SOURCE_DIR}/linux-native-sandbox-integration.cc)
    target_link_libraries(
      package-linux-native-sandbox-integration-test PRIVATE ztest driver_package)
    target_include_directories(
      package-linux-native-sandbox-integration-test
      PRIVATE ${ZOM_ROOT}/libraries ${ZOM_ROOT})
    target_compile_options(
      package-linux-native-sandbox-integration-test PRIVATE -Wno-global-constructors)
    target_compile_definitions(
      package-linux-native-sandbox-integration-test
      PRIVATE
        ZOM_LINUX_SANDBOX_RUNTIME_FIXTURE="$<TARGET_FILE:zom-linux-sandbox-runtime-fixture>")
    add_dependencies(
      package-linux-native-sandbox-integration-test zom-linux-sandbox-runtime-fixture)
    add_test(
      NAME linux-native-sandbox-integration
      COMMAND $<TARGET_FILE:package-linux-native-sandbox-integration-test>)
    set_tests_properties(
      linux-native-sandbox-integration
      PROPERTIES LABELS "integration;package;linux;privileged;release"
                 TIMEOUT 180)
  endif()
endif()
