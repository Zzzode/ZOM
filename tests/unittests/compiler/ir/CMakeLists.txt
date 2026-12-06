add_ztest_unit_test(
  diagnostics-ir-capability-failure-projector-test diagnostics/ir-capability-failure-projector-test.cc
  LIBRARIES artifact ir)
add_ztest_unit_test(diagnostics-ir-failure-test diagnostics/ir-failure-test.cc LIBRARIES ir)
add_ztest_unit_test(instance-identity-test instance-identity-test.cc LIBRARIES ir)
add_ztest_unit_test(
  layout-error-union-layout-oracle-test layout/error-union-layout-oracle-test.cc
  LIBRARIES ir)
