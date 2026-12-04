add_executable(zomc zomc.cc)
target_link_libraries(zomc PRIVATE driver format lsp)
target_compile_definitions(zomc PRIVATE "VERSION=\"${VERSION}\"")

# RFC 0021 O5/KR5.1: when the LLVM backend is built, link the isolation-wall
# shim into zomc and expose the flag to C++ so `emitBinary()` can lower
# MIR -> LIR -> a native object. The frontend-only build links no LLVM and
# keeps the operational binary-emission-unavailable path.
if(ZOM_ENABLE_LLVM_BACKEND)
  target_link_libraries(zomc PRIVATE backend_llvm)
  target_compile_definitions(zomc PRIVATE ZOM_ENABLE_LLVM_BACKEND=1)
  if(TARGET zom-runtime-entry)
    find_program(ZOM_HOST_LINKER NAMES ld REQUIRED)
    add_dependencies(zomc zom-runtime-entry)
    set(ZOM_TASK_OBJECT_DEFINITION "")
    if(TARGET zom-task-runtime)
      # The task runtime is an OBJECT library with two translation units
      # (task.cc and trampoline-x86_64.S), so TARGET_OBJECTS expands to two
      # paths and cannot populate a single path-valued compile definition.
      # Fold both into one relocatable ELF object; the compiler-side reader
      # and link plan stay single-file exactly like the entry object.
      set(ZOM_TASK_MERGED_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/zom-task-runtime.merged.o")
      add_custom_command(
        OUTPUT "${ZOM_TASK_MERGED_OBJECT}"
        COMMAND "${ZOM_HOST_LINKER}" -r $<TARGET_OBJECTS:zom-task-runtime> -o
                "${ZOM_TASK_MERGED_OBJECT}"
        DEPENDS zom-task-runtime
        COMMENT "Merging freestanding task runtime into one relocatable object"
        VERBATIM
        COMMAND_EXPAND_LISTS)
      add_custom_target(zom-task-runtime-merged DEPENDS "${ZOM_TASK_MERGED_OBJECT}")
      add_dependencies(zomc zom-task-runtime-merged)
      set(ZOM_TASK_OBJECT_DEFINITION
          ZOM_RUNTIME_TASK_OBJECT="${ZOM_TASK_MERGED_OBJECT}")
    endif()
    target_compile_definitions(
      zomc
      PRIVATE
        ZOM_RUNTIME_ENTRY_OBJECT="$<TARGET_OBJECTS:zom-runtime-entry>"
        ${ZOM_TASK_OBJECT_DEFINITION}
        ZOM_HOST_LINKER="${ZOM_HOST_LINKER}")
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
  FILES "${CMAKE_SOURCE_DIR}/tools/gdb/zomlang_gdb.py"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/zom/debuggers/gdb")
install(
  FILES "${CMAKE_SOURCE_DIR}/tools/lldb/zomlang_lldb.py"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/zom/debuggers/lldb")
