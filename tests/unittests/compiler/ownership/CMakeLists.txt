add_ztest_unit_test(
  facts-ownership-borrow-source-test facts/ownership-borrow-source-test.cc
  LIBRARIES driver)
add_ztest_unit_test(facts-ownership-budget-test facts/ownership-budget-test.cc LIBRARIES ownership)
add_ztest_unit_test(facts-ownership-capture-test facts/ownership-capture-test.cc LIBRARIES driver)
add_ztest_unit_test(
  facts-ownership-composite-test facts/ownership-composite-test.cc
  LIBRARIES driver)
add_ztest_unit_test(facts-ownership-escape-test facts/ownership-escape-test.cc LIBRARIES ownership)
add_ztest_unit_test(
  facts-ownership-facts-oracle-test facts/ownership-facts-oracle-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  facts-ownership-flow-subset-test facts/ownership-flow-subset-test.cc
  LIBRARIES ownership)
add_ztest_unit_test(
  facts-ownership-linear-source-test facts/ownership-linear-source-test.cc
  LIBRARIES driver)
add_ztest_unit_test(facts-ownership-loop-flow-test facts/ownership-loop-flow-test.cc LIBRARIES driver)
add_ztest_unit_test(
  facts-ownership-raw-provenance-test facts/ownership-raw-provenance-test.cc
  LIBRARIES ownership)
add_ztest_unit_test(
  facts-ownership-region-membership-test facts/ownership-region-membership-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  facts-ownership-region-outlives-test facts/ownership-region-outlives-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  facts-reference-provenance-test facts/reference-provenance-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  overlay-ownership-drop-elaboration-test overlay/ownership-drop-elaboration-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  overlay-ownership-event-overlay-test overlay/ownership-event-overlay-test.cc
  LIBRARIES driver
  SHARDS 8)
add_ztest_unit_test(
  overlay-ownership-lineage-mutation-test overlay/ownership-lineage-mutation-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  overlay-ownership-unsafe-test overlay/ownership-unsafe-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  overlay-ownership-private-constructors-test overlay/ownership-private-constructors-test.cc
  LIBRARIES ownership)

# Shard boundaries are derived at configure time; one executable, many CTest
# entries, so these full-pipeline suites run their cases concurrently with the
# rest of -j instead of as one RUN_SERIAL slot.
foreach(ZTEST_SHARD_INDEX RANGE 0 7)
  set_tests_properties(overlay-ownership-event-overlay-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 900)
endforeach()
set_tests_properties(overlay-ownership-lineage-mutation-test PROPERTIES TIMEOUT 900)
set_tests_properties(overlay-ownership-drop-elaboration-test PROPERTIES TIMEOUT 1800)
set_tests_properties(facts-ownership-linear-source-test PROPERTIES TIMEOUT 1800)
set_tests_properties(facts-ownership-capture-test PROPERTIES TIMEOUT 1800)
set_tests_properties(facts-ownership-loop-flow-test PROPERTIES TIMEOUT 1800)
set_tests_properties(facts-ownership-region-membership-test PROPERTIES TIMEOUT 300)
set_tests_properties(facts-ownership-region-outlives-test PROPERTIES TIMEOUT 300)
