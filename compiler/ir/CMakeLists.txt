set(IR_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ir-capability-failure-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ir-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ir-failure.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/ir-identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/instance-identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/layout/error-union-layout-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/layout/error-union-layout-revision.cc
)

add_library(hir_node_id INTERFACE)
target_link_libraries(hir_node_id INTERFACE zc)

add_library(ir STATIC ${IR_SRC})
target_link_libraries(ir PUBLIC checker diagnostics hir_node_id target_registry)
