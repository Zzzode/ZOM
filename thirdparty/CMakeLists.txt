# LLVM and Unicode carry lock and reference assets. The five source
# distributions below share the checked manifest and file-driven build stamp.
file(
  GLOB_RECURSE thirdparty_inputs
  LIST_DIRECTORIES TRUE
  CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/libarchive/*"
  "${CMAKE_CURRENT_SOURCE_DIR}/libsodium/*"
  "${CMAKE_CURRENT_SOURCE_DIR}/tomlplusplus/*"
  "${CMAKE_CURRENT_SOURCE_DIR}/yyjson/*"
  "${CMAKE_CURRENT_SOURCE_DIR}/zstd/*")

# Record changes to the set of paths so a deletion also invalidates the stamp.
set(thirdparty_inventory "${CMAKE_CURRENT_BINARY_DIR}/thirdparty-files.txt")
string(JOIN "\n" thirdparty_files ${thirdparty_inputs})
file(GENERATE OUTPUT "${thirdparty_inventory}" CONTENT "${thirdparty_files}\n")

set(thirdparty_checker "${ZOM_ROOT}/scripts/check-thirdparty.py")
set(thirdparty_stamp "${CMAKE_CURRENT_BINARY_DIR}/thirdparty-integrity.stamp")
add_custom_command(
  OUTPUT "${thirdparty_stamp}"
  COMMAND "${Python3_EXECUTABLE}" "${thirdparty_checker}" --check
  COMMAND "${CMAKE_COMMAND}" -E touch "${thirdparty_stamp}"
  DEPENDS "${thirdparty_checker}"
          "${CMAKE_CURRENT_LIST_FILE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/third-party-manifest.json"
          "${thirdparty_inventory}"
          ${thirdparty_inputs}
  COMMENT "Checking third-party source integrity"
  VERBATIM)
add_custom_target(check-thirdparty DEPENDS "${thirdparty_stamp}")

add_subdirectory(libarchive)
add_subdirectory(libsodium)
add_subdirectory(tomlplusplus)
add_subdirectory(yyjson)
add_subdirectory(zstd)

foreach(target IN ITEMS
        zom_vendor_archive zom_vendor_sodium zom_vendor_tomlplusplus yyjson zom_vendor_zstd)
  add_dependencies(${target} check-thirdparty)
endforeach()
