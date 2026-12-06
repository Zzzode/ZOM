add_ztest_unit_test(
  compilation-diagnostic-facts-test compilation-diagnostic-facts-test.cc
  LIBRARIES diagnostics)
add_ztest_unit_test(compiler-incident-test compiler-incident-test.cc LIBRARIES driver)
add_ztest_unit_test(diagnostic-fact-codec-test diagnostic-fact-codec-test.cc LIBRARIES diagnostics)
add_ztest_unit_test(diagnostic-fact-test diagnostic-fact-test.cc LIBRARIES diagnostics)
add_ztest_unit_test(
  diagnostic-incident-projector-test diagnostic-incident-projector-test.cc
  LIBRARIES diagnostics)
add_ztest_unit_test(diagnostic-materializer-test diagnostic-materializer-test.cc LIBRARIES binder)
add_ztest_unit_test(diagnostic-policy-test diagnostic-policy-test.cc LIBRARIES diagnostics)
add_ztest_unit_test(diagnostic-test diagnostic-test.cc LIBRARIES diagnostics)
add_ztest_unit_test(diagnostic-text-test diagnostic-text-test.cc LIBRARIES diagnostics)
add_ztest_unit_test(
  semantic-diagnostic-fact-test semantic-diagnostic-fact-test.cc
  LIBRARIES diagnostics)
add_ztest_unit_test(
  source-diagnostic-draft-buffer-test source-diagnostic-draft-buffer-test.cc
  LIBRARIES diagnostics)
add_ztest_unit_test(
  terminal-diagnostic-renderer-test terminal-diagnostic-renderer-test.cc
  LIBRARIES diagnostics)
add_ztest_unit_test(
  toolchain-module-root-argument-test toolchain-module-root-argument-test.cc
  LIBRARIES diagnostics)
