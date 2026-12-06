add_executable(zomc
  zomc.cc
  zomc-emit.cc
  zomc-fmt-lsp.cc
  zomc-host-target.cc
  zomc-native.cc
)
target_link_libraries(zomc PRIVATE artifact driver format lsp)
target_compile_definitions(zomc PRIVATE "VERSION=\"${VERSION}\"")

# RFC 0021 O5/KR5.1: when the LLVM backend is built, link the isolation-wall
# shim into zomc and expose the flag to C++ so `emitBinary()` can lower
# MIR -> LIR -> a native object. The frontend-only build links no LLVM and
# keeps the operational binary-emission-unavailable path.
if(ZOM_ENABLE_LLVM_BACKEND)
  target_link_libraries(zomc PRIVATE backend_llvm)
  target_compile_definitions(zomc PRIVATE ZOM_ENABLE_LLVM_BACKEND=1)
  if(TARGET zom-runtime-assets)
    file(RELATIVE_PATH ZOM_RUNTIME_ASSET_DIRECTORY
         "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}/zom/runtime")
    target_compile_definitions(
      zomc PRIVATE ZOM_RUNTIME_ASSET_DIRECTORY="${ZOM_RUNTIME_ASSET_DIRECTORY}")
    add_dependencies(zomc zom-runtime-assets)
  endif()
endif()

set_target_include_directories("${INCLUDE_DIRS}" zomc)
set_target_properties(
  zomc
  PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_BINDIR}")
add_dependencies(zomc zomcore-distribution)
install(TARGETS zomc RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(
  FILES "${CMAKE_SOURCE_DIR}/tools/debuggers/gdb/zomlang_gdb.py"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/zom/debuggers/gdb")
install(
  FILES "${CMAKE_SOURCE_DIR}/tools/debuggers/lldb/zomlang_lldb.py"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/zom/debuggers/lldb")
