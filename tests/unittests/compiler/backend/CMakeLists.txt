# RFC 0021 O2/KR2.4 backend translation test. Built and run ONLY when the LLVM
# backend is enabled, since it links the LLVM translation shim. The parent
# unittests CMake auto-includes this directory; guard the contents so the
# frontend-only build (backend OFF) registers no target and no test.

if(ZOM_ENABLE_LLVM_BACKEND)
  add_ztest_unit_test(
    llvm-translation-test
    ${CMAKE_CURRENT_SOURCE_DIR}/llvm-translation-test.cc
    LIBRARIES backend_llvm
  )
  if(NOT CMAKE_CROSSCOMPILING AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE) AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
    target_compile_definitions(
      llvm-translation-test PRIVATE
      ZOM_ABI_FIXTURE_CC="${CMAKE_C_COMPILER}"
      ZOM_ABI_FIXTURE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/external-aggregate-fixture.c")
  endif()
endif()
