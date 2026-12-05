set(HIR_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/checked-module.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-internal.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-shape.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-call-arithmetic.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-callable-body.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-closure-bodies.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-loop-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/collect-specialized-callables.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/hir-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/hir-fn-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/loop-context.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-closed-value.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-fixed-array.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-expr-binary.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-expr-field-arithmetic.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-expr-aggregate.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-expr-borrow.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-expr-call.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-stmt-discarded-call.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-stmt-write.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-stmt-control.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/build/lower-generic.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/hir-module.cc
)

add_library(hir STATIC ${HIR_SRC})
add_library(hir_node_id INTERFACE)
target_link_libraries(hir_node_id INTERFACE zc)
target_link_libraries(hir PUBLIC checker driver_interface ir PRIVATE surface_admission)
