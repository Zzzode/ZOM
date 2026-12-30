add_library(driver_module_graph STATIC
  graph/module-discovery.cc
  graph/initialization-plan-skeleton.cc
  graph/module-initialization-capability.cc
  query/binding/active-definition-authority-query.cc
  query/binding/active-definition-authority-session.cc
  query/binding/active-identity-membership-query.cc
  query/binding/contextual-binding-key.cc
  query/binding/incremental-binding-query-adapter.cc
  query/binding/incremental-package-graph-query-input.cc
  query/binding/named-identity-inventory-query.cc
  query/binding/named-item-query.cc
  query/binding/workspace-owner-body-query.cc
  query/module-graph/incremental-module-resolution-query.cc
  query/module-graph/materialized-module-graph-query.cc
  query/module-graph/module-dependency-provenance-query.cc
  query/module-graph/module-graph-cycle-rejection.cc
  query/module-graph/module-graph-query.cc
  query/module-graph/module-graph-query-input-authority.cc
  query/module-graph/module-graph-query-input-codec.cc
  query/module-graph/module-graph-query-input-transaction.cc
  query/module-graph/module-graph-query-input.cc
  query/module-graph/module-skeleton-query.cc)
target_link_libraries(driver_module_graph PUBLIC binder core_distribution driver_package_request)

add_library(binder_materialization STATIC
  materialization/materialized-module-skeleton-query.cc
  materialization/materialized-owner-body-query.cc
  materialization/verified-bound-module-query.cc)
target_link_libraries(binder_materialization PUBLIC driver_module_graph)
