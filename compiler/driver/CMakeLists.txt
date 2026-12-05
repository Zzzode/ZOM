add_subdirectory(package)

add_library(driver_module_graph STATIC
  graph/module-discovery.cc
  query/binding/active-definition-authority-query.cc
  query/binding/active-definition-authority-session.cc
  query/binding/active-identity-membership-query.cc
  query/binding/contextual-binding-key.cc
  query/binding/incremental-binding-query-adapter.cc
  query/binding/incremental-package-graph-query-input.cc
  query/binding/named-identity-inventory-query.cc
  query/binding/named-item-query.cc
  query/binding/owner-body-query.cc
  query/module-graph/incremental-module-resolution-query.cc
  query/module-graph/materialized-module-graph-query.cc
  query/module-graph/module-dependency-provenance-query.cc
  query/module-graph/module-graph-query.cc
  query/module-graph/module-graph-query-input.cc
  query/module-graph/module-skeleton-query.cc)
target_link_libraries(driver_module_graph PUBLIC binder core_distribution driver_package_request)

add_library(driver_interface STATIC
  diagnostics/module-interface-diagnostic-projector.cc
  interface/borrow-evidence.cc
  interface/coherence-builder.cc
  interface/imported-signature-view-projector.cc
  interface/module-interface.cc)
target_link_libraries(driver_interface PUBLIC checker ir PRIVATE surface_admission)

add_library(driver STATIC
  package/package-graph-query-projection.cc
  session/backend-pipeline.cc
  session/compiler-session.cc
  session/frontend-pipeline.cc
  session/package-workspace.cc
  core/diagnostic-projector.cc)
target_link_libraries(driver PUBLIC mono PRIVATE driver_package trace)
