set(BINDER_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/canonical/canonical-definition-header-producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/canonical/canonical-header-type-producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/canonical/canonical-header-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/canonical/canonical-impl-header-producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/canonical/canonical-input-payload-digest.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/materialized-module-skeleton.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/module-skeleton-query-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/module-binding-allocation-plan.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/module-dependency-requests.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/module-graph-revision.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/module-graph-source-failure.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/module-resolution.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/graph/parsed-module.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/materialized-export-surface-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/module-body-syntax.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/module-body-syntax-producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/module-body-syntax-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/owner-body-query.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/owner-body-syntax.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/surface/verified-export-surface.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/metadata/binding-metadata.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/metadata/definition-inventory.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/metadata/definition-site.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/metadata/immutable-binding-metadata.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/metadata/immutable-definition-inventory.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/identity/identity-pre-admission.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/identity/local-identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/identity/named-identity-inventory.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/identity/revision-local-identity-sites.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/binder-diagnostic-id.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/binding-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/binding-source-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/module-graph-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/module-graph-source-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/stable-binding-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/stable-binding-diagnostic-fact.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/stable-binding-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/definition/header-producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/header/verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/implementation/header-producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/candidate/producer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/stable/candidate/verifier.cc)

add_library(binder STATIC ${BINDER_SRC})
target_link_libraries(binder PUBLIC ast diagnostics identity parser query)

add_library(binder_materialization STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/query/materialized-module-skeleton-query.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/query/materialized-owner-body-query.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/query/verified-bound-module-query.cc)
target_link_libraries(binder_materialization PUBLIC driver_module_graph)
