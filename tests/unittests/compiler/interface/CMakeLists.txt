add_ztest_unit_test(
  diagnostics-module-interface-diagnostic-projector-test module-interface-diagnostic-projector-test.cc
  LIBRARIES driver_interface)
add_ztest_unit_test(interface-borrow-evidence-test borrow-evidence-test.cc LIBRARIES driver)
add_ztest_unit_test(
  interface-module-interface-test module-interface-test.cc
  LIBRARIES driver_interface)

set_tests_properties(interface-borrow-evidence-test
                     PROPERTIES TIMEOUT 180)
