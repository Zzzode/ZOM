set(runtime_install_dir "${CMAKE_INSTALL_LIBDIR}/zom/runtime")
set(runtime_build_dir "${CMAKE_BINARY_DIR}/${runtime_install_dir}")

add_library(runtime STATIC drop.c panic.c process.c)
set_target_properties(runtime PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  C_EXTENSIONS OFF
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${runtime_build_dir}")
target_include_directories(runtime PRIVATE "${ZOM_ROOT}")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
  target_sources(runtime PRIVATE memory-linux.c task/task-linux.c task/trampoline-linux.S)
  target_compile_definitions(runtime PRIVATE ZOM_FREESTANDING_LINUX_RUNTIME)
  target_compile_options(
    runtime PRIVATE "$<$<COMPILE_LANGUAGE:C>:-ffreestanding;-fno-stack-protector;-fno-builtin>")
  add_library(zom-runtime-entry OBJECT entry-linux.S)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  target_sources(runtime PRIVATE task/task-darwin.c)
  add_library(zom-runtime-entry OBJECT entry-darwin.c)
endif()

# This archive and the entry are linked directly by the target linker. They
# must depend only on the target's freestanding or platform runtime ABI.
if(TARGET zom-runtime-entry)
  set_target_properties(zom-runtime-entry PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(zom-runtime-entry PRIVATE "${ZOM_ROOT}")
  foreach(target runtime zom-runtime-entry)
    zom_disable_coverage_for_target(${target})
    target_compile_options(${target} PRIVATE -fno-sanitize=all)
  endforeach()

  set(runtime_entry_object "${runtime_build_dir}/entry.o")
  add_custom_command(
    OUTPUT "${runtime_entry_object}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${runtime_build_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_OBJECTS:zom-runtime-entry>
            "${runtime_entry_object}"
    DEPENDS $<TARGET_OBJECTS:zom-runtime-entry>
    VERBATIM)
  add_custom_target(zom-runtime-assets ALL DEPENDS "${runtime_entry_object}")
  add_dependencies(zom-runtime-assets runtime zom-runtime-entry)

  install(FILES "${runtime_entry_object}" DESTINATION "${runtime_install_dir}")
endif()

# Copy the built archive byte for byte. A CMake archive install reindexes it on macOS.
install(FILES "$<TARGET_FILE:runtime>" DESTINATION "${runtime_install_dir}")
