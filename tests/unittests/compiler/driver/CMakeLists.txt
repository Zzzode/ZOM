add_ztest_unit_test(
  session-compiler-session-package-test session/compiler-session-package-test.cc
  LIBRARIES driver
  SHARDS 4)
add_ztest_unit_test(
  session-compiler-session-test session/compiler-session-test.cc
  LIBRARIES driver
  SHARDS 4)
add_ztest_unit_test(
  session-interface-alias-test session/interface-alias-test.cc
  LIBRARIES driver)

# Session suites drive every case through a real CompilerSession under ASan;
# they are split into shards at configure time so their cases run concurrently
# with the rest of -j instead of as one serial slot.
foreach(ZTEST_SHARD_INDEX RANGE 0 3)
  set_tests_properties(session-compiler-session-package-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 600)
  set_tests_properties(session-compiler-session-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 900)
endforeach()
