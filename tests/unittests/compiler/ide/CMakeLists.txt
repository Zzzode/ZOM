add_ztest_unit_test(document-document-version-test document/document-version-test.cc LIBRARIES ide)
add_ztest_unit_test(
  document-editor-document-adapter-test document/editor-document-adapter-test.cc
  LIBRARIES driver_module_graph ide)
add_ztest_unit_test(
  snapshot-semantic-snapshot-facade-test snapshot/semantic-snapshot-facade-test.cc
  LIBRARIES driver_module_graph ide)
add_ztest_unit_test(
  snapshot-semantic-snapshot-freshness-test snapshot/semantic-snapshot-freshness-test.cc
  LIBRARIES driver_module_graph ide)
add_ztest_unit_test(
  snapshot-semantic-snapshot-key-oracle-test snapshot/semantic-snapshot-key-oracle-test.cc
  LIBRARIES ide)
add_ztest_unit_test(snapshot-semantic-snapshot-test snapshot/semantic-snapshot-test.cc LIBRARIES ide)
add_ztest_unit_test(
  snapshot-snapshot-diagnostic-test snapshot/snapshot-diagnostic-test.cc
  LIBRARIES ide)
