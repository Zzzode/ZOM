add_ztest_unit_test(
  core-core-distribution-test core/core-distribution-test.cc
  LIBRARIES core_distribution)
add_ztest_unit_test(
  diagnostics-module-interface-diagnostic-projector-test diagnostics/module-interface-diagnostic-projector-test.cc
  LIBRARIES driver_interface)
add_ztest_unit_test(
  graph-module-discovery-test graph/module-discovery-test.cc
  LIBRARIES driver_module_graph driver_package)
add_ztest_unit_test(interface-borrow-evidence-test interface/borrow-evidence-test.cc LIBRARIES driver)
add_ztest_unit_test(
  interface-module-interface-test interface/module-interface-test.cc
  LIBRARIES driver_interface)
add_ztest_unit_test(
  package-archive-reader-test package/archive-reader-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-build-script-execution-key-test package/build-script-execution-key-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-build-script-plan-test package/build-script-plan-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-build-script-runtime-test package/build-script-runtime-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-dependency-manifest-test package/dependency-manifest-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-feature-resolver-test package/feature-resolver-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-linux-native-sandbox-test package/linux-native-sandbox-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-linux-sandbox-policy-test package/linux-sandbox-policy-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-lockfile-test package/lockfile-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  package-manifest-model-test package/manifest-model-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-manifest-parser-test package/manifest-parser-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-compilation-request-test package/package-compilation-request-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-diagnostic-test package/package-diagnostic-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-input-installer-test package/package-input-installer-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  package-package-resolver-test package/package-resolver-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-package-resource-clone-test package/package-resource-clone-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-semver-constraint-test package/semver-constraint-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-sodium-runtime-test package/sodium-runtime-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-source-archive-test package/source-archive-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-source-inventory-test package/source-inventory-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-source-record-test package/source-record-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  package-source-snapshot-test package/source-snapshot-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-source-tree-test package/source-tree-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  package-trusted-runtime-elf-test package/trusted-runtime-elf-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-trusted-runtime-manifest-test package/trusted-runtime-manifest-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-verified-package-inputs-test package/verified-package-inputs-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  package-workspace-loader-test package/workspace-loader-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-workspace-normalizer-test package/workspace-normalizer-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(
  package-workspace-package-resolver-test package/workspace-package-resolver-test.cc
  LIBRARIES driver_package)
add_ztest_unit_test(package-zstd-decoder-test package/zstd-decoder-test.cc LIBRARIES driver_package)
add_ztest_unit_test(
  query-binding-active-definition-authority-query-test query/binding/active-definition-authority-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-active-definition-authority-session-test query/binding/active-definition-authority-session-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  query-binding-active-identity-membership-query-test query/binding/active-identity-membership-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-incremental-binding-query-adapter-test query/binding/incremental-binding-query-adapter-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-named-identity-inventory-query-test query/binding/named-identity-inventory-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-named-item-query-test query/binding/named-item-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-owner-body-query-test query/binding/owner-body-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-module-graph-incremental-module-resolution-query-test query/module-graph/incremental-module-resolution-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-module-graph-module-dependency-provenance-query-test query/module-graph/module-dependency-provenance-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-module-graph-module-graph-query-input-test query/module-graph/module-graph-query-input-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  session-compiler-session-package-test session/compiler-session-package-test.cc
  LIBRARIES driver
  SHARDS 4)
add_ztest_unit_test(
  session-compiler-session-test session/compiler-session-test.cc
  LIBRARIES driver
  SHARDS 4)

add_test(
  NAME pubgrub-scenarios-oracle
  COMMAND
    ${Python3_EXECUTABLE}
    "${ZOM_ROOT}/tests/tools/check-pubgrub-scenarios.py"
    --corpus
    "${ZOM_ROOT}/tests/fixtures/pubgrub-scenarios.json"
    --replay-source
    "${CMAKE_CURRENT_SOURCE_DIR}/package/package-resolver-test.cc")
set_tests_properties(pubgrub-scenarios-oracle
                     PROPERTIES LABELS "unittest;package" TIMEOUT 30)

# Session suites drive every case through a real CompilerSession under ASan;
# they are split into shards at configure time so their cases run concurrently
# with the rest of -j instead of as one serial slot.
foreach(ZTEST_SHARD_INDEX RANGE 0 3)
  set_tests_properties(session-compiler-session-package-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 600)
  set_tests_properties(session-compiler-session-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 900)
endforeach()

set_tests_properties(query-binding-active-definition-authority-session-test
                     PROPERTIES TIMEOUT 600)

set_tests_properties(interface-borrow-evidence-test
                     PROPERTIES TIMEOUT 180)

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
      ${CMAKE_CURRENT_SOURCE_DIR}/package/linux-native-sandbox-integration.cc)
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
