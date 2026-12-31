set(CHECKER_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/checker-identity-authority.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/module-interface-contract.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/operator-kind.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-checker.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-aggregates.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-bindings.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-borrows.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-call-resolution.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-self-calls.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-calls.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-captures.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-closures.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-composites.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-diagnostics.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-error-flow.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-existential-erasure.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-existential.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-expressions.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-function-values.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-generic-bounds.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-generic-method-call.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-places.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-requirements.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-return-paths.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-statements.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-tasks.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-members.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-types.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-arrays.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-match.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-enum-patterns.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/body-match-coverage.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/body/marker-proof.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/borrow/borrow-interface.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/core/marker-authority.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/borrow-interface-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/checker-source-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/checker-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/checker-diagnostic-id.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/checked-facts-repository.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/closed-interface-hierarchy.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/coherence-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/cross-module-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/dispatch-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/dispatch-facts-revision.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/nominal-substitution.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/scalar-literal-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/constant-evaluation.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/constant-evaluation-runtime.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/module-initialization-analysis.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/constant-evaluation-scalar.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-fact-records.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-record-decoder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-facts-builder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-facts-verifier.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-impl-source.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-interface-heritage.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-item-bindings.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-item-callables.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-item-types.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-marker-registry.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-source-parameters.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-source-type.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-source-type-alias.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-source-type-dyn.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-source-type-projection.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-source-type-resolution.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/signature-type-patterns.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/inference/checked-facts.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/inference/checked-facts-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/inference/checked-facts-validation.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/inference/inference-recovery-context.cc
)

add_library(checker_bound_module STATIC checker-bound-module-view.cc)
target_link_libraries(checker_bound_module PUBLIC binder_materialization)

add_library(surface_admission STATIC admission/surface-admission.cc)
target_link_libraries(surface_admission PUBLIC checker_bound_module)

add_library(checker STATIC "${CHECKER_SRC}")
target_link_libraries(
  checker PUBLIC binder checker_bound_module core_distribution type
          PRIVATE surface_admission)
