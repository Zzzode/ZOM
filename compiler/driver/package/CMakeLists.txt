add_library(driver_package_request STATIC
  canonical-package-compilation-request.cc
  source-tree-record.cc)
target_link_libraries(driver_package_request PUBLIC identity target_registry)

add_library(
  driver_package STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../graph/crate-graph.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/archive-reader.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build-script-plan.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build-script-runtime.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/dependency-manifest.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/feature-resolver.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lockfile.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/linux-native-sandbox.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/linux-native-sandbox-platform.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/linux-sandbox-policy.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/manifest-model.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/manifest-parser.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/package-compilation-request.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/package-diagnostic.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/package-input-installer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/package-resolver.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/registry-record.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/semver-constraint.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/source-archive.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/source-inventory.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/source-record.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/source-snapshot.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/source-tree.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/trusted-runtime-manifest.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/trusted-runtime-elf.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/sodium-runtime.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/verified-package-inputs.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/workspace-loader.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/workspace-normalizer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/workspace-package-resolver.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/zstd-decoder.cc)
target_link_libraries(
  driver_package
  PUBLIC diagnostics driver_package_request target_registry
  PRIVATE zom_vendor_archive
          zom_vendor_sodium
          zom_vendor_tomlplusplus
          zom_vendor_zstd)
