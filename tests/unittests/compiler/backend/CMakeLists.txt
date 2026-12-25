# RFC 0021 O2/KR2.4 backend translation test. Built and run ONLY when the LLVM
# backend is enabled, since it links the LLVM translation shim. The parent
# unittests CMake registers this directory in every build.

if(ZOM_ENABLE_LLVM_BACKEND)
  add_ztest_unit_test(
    llvm-translation-test
    ${CMAKE_CURRENT_SOURCE_DIR}/llvm-translation-test.cc
    LIBRARIES backend_llvm driver
  )
  target_sources(llvm-translation-test PRIVATE llvm-super-vtable-test.cc llvm-fat-pointer-test.cc llvm-pointer-lowering-test.cc)
  if(NOT CMAKE_CROSSCOMPILING AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
    target_compile_definitions(
      llvm-translation-test PRIVATE
      ZOM_ABI_FIXTURE_CC="${CMAKE_C_COMPILER}"
      ZOM_ABI_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/external-aggregate-fixture.c"
      ZOM_FAT_POINTER_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/fat-pointer-fixture.c"
      ZOM_POINTER_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/pointer-lowering-fixture.c"
      ZOM_ALLOCATOR_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/allocator-fixture.c"
      ZOM_FREESTANDING_ALLOCATOR_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/freestanding-allocator-fixture.c"
      ZOM_RUNTIME_ARCHIVE_PATH="$<TARGET_FILE:runtime>")
    if(ZOM_ENABLE_ADDRESS_SANITIZER)
      target_compile_definitions(llvm-translation-test PRIVATE ZOM_ALLOCATOR_FIXTURE_ASAN=1)
    endif()
    add_dependencies(llvm-translation-test runtime)
  endif()
  if(NOT CMAKE_CROSSCOMPILING AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
    add_ztest_unit_test(
      allocator-publication-test
      ${CMAKE_CURRENT_SOURCE_DIR}/allocator-publication-test.cc
      LIBRARIES backend_llvm artifact)
    target_compile_definitions(
      allocator-publication-test PRIVATE
      ZOM_RUNTIME_ARCHIVE_PATH="$<TARGET_FILE:runtime>"
      ZOM_RUNTIME_ENTRY_PATH="${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}/zom/runtime/entry.o")
    add_dependencies(allocator-publication-test runtime zom-runtime-assets)
  endif()
endif()
