set(LIR_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-algebra-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-drop-glue.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-drop-lowerer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-error-lowering.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-fat-pointers.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-function-lowerer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-legalization.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-module-globals.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-module-initialization.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-module-lowerer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-module.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-panic-lowering.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-pointers.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/lir-store.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/mir-to-lir.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/verify/lir-provenance.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/verify/lir-module-initialization-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/verify/lir-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/verify/lir-verification-failure.cc
)

add_library(lir STATIC ${LIR_SRC})
# Per-instance LIR verification failures are admitted as canonical IR failure
# facts, so the verification boundary links the IR failure algebra directly.
target_link_libraries(lir PUBLIC mir ir PRIVATE artifact)
