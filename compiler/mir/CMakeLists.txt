set(MIR_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/built-mir.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/built-mir-initialization.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/mir-closure-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/mir-encoding.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/mir-types.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/mir-unsafe-scopes.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/call-identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/mir-loop-context.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/mir-fn-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-calls.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-closures.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-composites.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-errors.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-for-in.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-match.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-mir-places.cc
)

add_library(mir STATIC ${MIR_SRC})
target_link_libraries(mir PUBLIC hir PRIVATE surface_admission)
