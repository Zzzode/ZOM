set(IR_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ir-capability-failure-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ir-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ir-failure.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/ir-identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/instance-identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/layout/error-union-layout-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/layout/error-union-layout-revision.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/link/invoke-linker.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/link/link-plan-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/publication/executable-inspector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/publication/executable-manifest-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/publication/executable-publication.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/target/host-execution-profile.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/target/toolchain-discovery.cc
)

add_library(ir STATIC ${IR_SRC})

add_library(target_registry STATIC
  target/registered-target-selection.cc
  target/target-registry.cc)
target_link_libraries(target_registry PUBLIC identity)

target_link_libraries(ir PUBLIC checker diagnostics hir_node_id target_registry)
