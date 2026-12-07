if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING
    AND (ZOM_ENABLE_ADDRESS_SANITIZER OR ZOM_ENABLE_LLVM_BACKEND)
    AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$"
    AND EXISTS "/home/linuxbrew/.linuxbrew/bin/ld")
  # Prefer the fixed Binutils linker when available. GNU ld 2.40 can
  # misrelax GOTPCRELX. Both GNU and Clang drivers accept -B on link commands.
  add_link_options("-B/home/linuxbrew/.linuxbrew/bin")
endif ()

if (ZOM_ENABLE_ADDRESS_SANITIZER)
  add_compile_options(-fsanitize=address)
  add_link_options(-fsanitize=address)

  # GCC on Linux does not automatically link libpthread when using ASAN
  if (UNIX
    AND NOT APPLE
    AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_link_options(-lpthread)
  endif ()
endif ()

if (ZOM_ENABLE_UNDEFINED_SANITIZER)
  add_compile_options(-fsanitize=undefined)
  add_link_options(-fsanitize=undefined)
endif ()

if (ZOM_ENABLE_FUZZING)
  # Instrument the compiler libraries as well as the fuzz entry points.
  add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=fuzzer-no-link>")
endif ()

if (ZOM_ENABLE_WERROR)
  message(STATUS "Enable Werror")
  if (MSVC)
    add_compile_options(/WX)
  else ()
    add_compile_options(-Werror)
  endif ()
endif ()

if (ZOM_ENABLE_WALL)
  message(STATUS "Enable Wall")
  if (MSVC)
    add_compile_options(/W4)
  else ()
    add_compile_options(-Wall -Wextra)
  endif ()
endif ()

if (ZOM_DISABLE_GLOB_CTOR)
  message(
    STATUS
    "Disable declare global or static variables with dynamic constructors")
  add_compile_options(
    "$<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang>:-Wglobal-constructors>"
    "$<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wglobal-constructors>")
endif ()

if (ZOM_ENABLE_UNITTESTS)
  message(STATUS "Enable Unitttests")
  enable_testing()
endif()

if(ZOM_ENABLE_COVERAGE)
  if(ZOM_ENABLE_ADDRESS_SANITIZER OR ZOM_ENABLE_UNDEFINED_SANITIZER)
    message(FATAL_ERROR "Coverage cannot be used with sanitizers")
  endif()

  message(STATUS "Enable Coverage")

  add_compile_definitions(ZOM_ENABLE_COVERAGE)

  if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(WARN "This compiler is not supported for zom")
    add_compile_options(--coverage)
    add_link_options(--coverage)
  elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-fprofile-instr-generate -fcoverage-mapping -fno-inline)
    add_link_options(-fprofile-instr-generate -fcoverage-mapping)
  endif()
endif()

function(zom_disable_coverage_for_target target)
  if(NOT TARGET ${target})
    message(FATAL_ERROR "Unknown target passed to zom_disable_coverage_for_target: ${target}")
  endif()
  if(NOT ZOM_ENABLE_COVERAGE)
    return()
  endif()

  get_target_property(compile_options ${target} COMPILE_OPTIONS)
  if(compile_options)
    list(REMOVE_ITEM compile_options -fprofile-instr-generate -fcoverage-mapping -fno-inline
         --coverage)
    set_property(TARGET ${target} PROPERTY COMPILE_OPTIONS ${compile_options})
  endif()

  get_target_property(link_options ${target} LINK_OPTIONS)
  if(link_options)
    list(REMOVE_ITEM link_options -fprofile-instr-generate -fcoverage-mapping --coverage)
    set_property(TARGET ${target} PROPERTY LINK_OPTIONS ${link_options})
  endif()
endfunction()

add_compile_options(-Wno-sign-compare -Wno-unused-parameter)
