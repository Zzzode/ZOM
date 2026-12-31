set(HIR_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/checked-module.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-internal.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-callable-dyn-upcast.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-callable-header.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-task-invocation.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/hir-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/hir-builder-materialize.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-closed-value.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-task-body.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-arrays.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-callables.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-closures.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-composites.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-errors.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-destructors.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-expressions.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-match.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/recursive-hir-places.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-module.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-runtime-initializer-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-composite-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-closure-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-match-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-value-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-match-dump.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-dump.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-dump.h
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-graph.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-graph.h
)

add_library(hir STATIC ${HIR_SRC})
target_link_libraries(hir PUBLIC checker driver_interface ir PRIVATE surface_admission)
