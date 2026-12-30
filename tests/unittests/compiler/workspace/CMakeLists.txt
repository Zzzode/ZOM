add_ztest_unit_test(
  graph-module-discovery-test graph/module-discovery-test.cc
  LIBRARIES driver_module_graph driver_package)
add_ztest_unit_test(
  graph-module-initialization-capability-test graph/module-initialization-capability-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-active-definition-authority-query-test query/binding/active-definition-authority-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-active-definition-authority-session-test query/binding/active-definition-authority-session-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  query-binding-active-identity-membership-query-test query/binding/active-identity-membership-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-incremental-binding-query-adapter-test query/binding/incremental-binding-query-adapter-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-named-identity-inventory-query-test query/binding/named-identity-inventory-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-named-item-query-test query/binding/named-item-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-binding-owner-body-query-test query/binding/owner-body-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-module-graph-incremental-module-resolution-query-test query/module-graph/incremental-module-resolution-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-module-graph-module-dependency-provenance-query-test query/module-graph/module-dependency-provenance-query-test.cc
  LIBRARIES driver_module_graph)
add_ztest_unit_test(
  query-module-graph-module-graph-query-input-test query/module-graph/module-graph-query-input-test.cc
  LIBRARIES driver)

set_tests_properties(query-binding-active-definition-authority-session-test
                     PROPERTIES TIMEOUT 600)
