add_ztest_unit_test(hir-module-test hir-module-test.cc LIBRARIES driver SHARDS 8)
add_ztest_unit_test(hir-shape-test hir-shape-test.cc LIBRARIES hir parser)
add_ztest_unit_test(loop-context-test loop-context-test.cc LIBRARIES hir)
add_ztest_unit_test(hir-control-flow-test hir-control-flow-test.cc LIBRARIES driver)
add_ztest_unit_test(recursive-hir-expression-test recursive-hir-expression-test.cc LIBRARIES driver)
add_ztest_unit_test(recursive-hir-borrow-test recursive-hir-borrow-test.cc LIBRARIES driver)
add_ztest_unit_test(recursive-hir-composite-test recursive-hir-composite-test.cc LIBRARIES driver)

# The suite drives every case through a real CompilerSession under ASan; it is
# split into eight shards at configure time so cases run concurrently with the
# rest of -j instead of as one ~1200s serial slot.
foreach(ZTEST_SHARD_INDEX RANGE 0 7)
  set_tests_properties(hir-module-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 900)
endforeach()
