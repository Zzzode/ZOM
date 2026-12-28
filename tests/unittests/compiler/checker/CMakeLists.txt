add_ztest_unit_test(body-body-checker-test body/body-checker-test.cc LIBRARIES driver)
add_ztest_unit_test(body-borrows-test body/body-borrows-test.cc LIBRARIES driver)
add_ztest_unit_test(body-closures-test body/body-closures-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-control-flow-admission-test body/control-flow-admission-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  body-dyn-method-dispatch-test body/body-dyn-method-dispatch-test.cc
  LIBRARIES driver)
add_ztest_unit_test(body-dyn-upcast-test body/body-dyn-upcast-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-existential-erasure-test body/body-existential-erasure-test.cc
  LIBRARIES driver)
add_ztest_unit_test(body-function-values-test body/body-function-values-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-generic-nominal-instantiation-test body/generic-nominal-instantiation-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  body-generic-method-call-test body/generic-method-call-test.cc
  LIBRARIES driver lir)
add_ztest_unit_test(body-marker-proof-test body/marker-proof-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-marker-existential-proof-test body/marker-existential-proof-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  body-primitive-binary-operation-test body/primitive-binary-operation-test.cc
  LIBRARIES driver)
target_sources(
  body-primitive-binary-operation-test PRIVATE
  body/primitive-binary-dyn-erasure-test.cc)
add_ztest_unit_test(
  body-primitive-binary-diagnostics-test body/primitive-binary-body-diagnostics-test.cc
  LIBRARIES driver)
add_ztest_unit_test(body-error-flow-test body/error-flow-test.cc LIBRARIES driver)
add_ztest_unit_test(borrow-borrow-interface-test borrow/borrow-interface-test.cc LIBRARIES driver)
add_ztest_unit_test(
  diagnostics-checker-diagnostic-id-test diagnostics/checker-diagnostic-id-test.cc
  LIBRARIES checker)
add_ztest_unit_test(
  diagnostics-checker-diagnostic-projector-test diagnostics/checker-diagnostic-projector-test.cc
  LIBRARIES checker)
add_ztest_unit_test(
  diagnostics-checker-source-diagnostic-projector-test diagnostics/checker-source-diagnostic-projector-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  facts-associated-projection-test facts/associated-projection-test.cc
  LIBRARIES driver lir)
add_ztest_unit_test(facts-cross-module-facts-test facts/cross-module-facts-test.cc LIBRARIES checker)
add_ztest_unit_test(facts-dispatch-facts-test facts/dispatch-facts-test.cc LIBRARIES driver)
add_ztest_unit_test(
  facts-constant-evaluation-test facts/constant-evaluation-test.cc
  LIBRARIES driver)
add_ztest_unit_test(facts-signature-facts-test facts/signature-facts-test.cc LIBRARIES driver)
target_sources(
  facts-signature-facts-test PRIVATE
  facts/signature-facts-codec-test.cc
  facts/signature-facts-source-test.cc
  facts/signature-facts-verifier-test.cc)
add_ztest_unit_test(
  facts-union-canonicalization-test facts/union-canonicalization-test.cc
  LIBRARIES driver)
add_ztest_unit_test(inference-checked-facts-test inference/checked-facts-test.cc LIBRARIES driver)
add_ztest_unit_test(
  inference-inference-recovery-context-test inference/inference-recovery-context-test.cc
  LIBRARIES driver)
add_ztest_unit_test(operator-kind-test operator-kind-test.cc LIBRARIES checker)
add_ztest_unit_test(semantic-type-data-test semantic-type-data-test.cc LIBRARIES type)
add_ztest_unit_test(semantic-type-key-test semantic-type-key-test.cc LIBRARIES type)
add_ztest_unit_test(semantic-type-store-test semantic-type-store-test.cc LIBRARIES type)

set_tests_properties(body-body-checker-test PROPERTIES TIMEOUT 180)
set_tests_properties(body-borrows-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-control-flow-admission-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-dyn-method-dispatch-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-dyn-upcast-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-existential-erasure-test PROPERTIES TIMEOUT 600)
set_tests_properties(inference-checked-facts-test PROPERTIES TIMEOUT 180)
set_tests_properties(facts-associated-projection-test PROPERTIES TIMEOUT 600)
set_tests_properties(facts-dispatch-facts-test PROPERTIES TIMEOUT 180)
set_tests_properties(facts-constant-evaluation-test PROPERTIES TIMEOUT 600)
set_tests_properties(facts-signature-facts-test PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)
set_tests_properties(body-marker-proof-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-marker-existential-proof-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-primitive-binary-operation-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-primitive-binary-diagnostics-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-generic-nominal-instantiation-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-generic-method-call-test PROPERTIES TIMEOUT 600)
