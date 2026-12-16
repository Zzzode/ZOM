# RFC 0021 LLVM translation shim. The only target that links LLVM.

add_library(backend_llvm STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/llvm-c-abi.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/llvm-translator.cc
)

# LLVM headers and preprocessor definitions from find_package(LLVM CONFIG),
# validated by the RFC 0016 gate. SYSTEM so LLVM's own warnings do not trip
# -Werror in the ZOM build.
target_include_directories(backend_llvm SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(ZOM_LLVM_DEFINITIONS_LIST NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_definitions(backend_llvm PRIVATE ${ZOM_LLVM_DEFINITIONS_LIST})

# The provisioned LLVM is built -fno-rtti. This shim never derives from an LLVM
# type (it only calls factory/free functions), so it must be compiled -fno-rtti
# to match the LLVM ABI while the rest of ZOM keeps RTTI.
target_compile_options(backend_llvm PRIVATE -fno-rtti)

# Link the resolved static component libraries (exported by the gate) plus the ZOM-native
# LIR interface, and the minimal LLVM system deps.
target_link_libraries(backend_llvm
  PUBLIC lir
  PRIVATE target_registry LLVMPasses LLVMTransformUtils
          ${ZOM_LLVM_RESOLVED_COMPONENT_LIBS} ${CMAKE_DL_LIBS} m)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(backend_llvm PRIVATE rt)
endif()
