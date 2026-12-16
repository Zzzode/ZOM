add_ztest_unit_test(dyn-mutable-return-ir-test dyn-mutable-return-ir-test.cc LIBRARIES driver lir)
add_ztest_unit_test(dyn-upcast-ir-test dyn-upcast-ir-test.cc LIBRARIES driver lir)
add_ztest_unit_test(extended-dyn-lir-test extended-dyn-lir-test.cc LIBRARIES driver lir)
add_ztest_unit_test(lir-aggregate-test lir-aggregate-test.cc LIBRARIES lir)
add_ztest_unit_test(lir-algebra-codec-oracle-test lir-algebra-codec-oracle-test.cc LIBRARIES lir)
add_ztest_unit_test(
  lir-instance-verifier-test lir-instance-verifier-test.cc LIBRARIES driver lir)
add_ztest_unit_test(lir-legalization-test lir-legalization-test.cc LIBRARIES lir)
add_ztest_unit_test(lir-module-test lir-module-test.cc LIBRARIES lir)
add_ztest_unit_test(
  lir-verification-failure-test lir-verification-failure-test.cc LIBRARIES driver lir)
add_ztest_unit_test(lir-verifier-test lir-verifier-test.cc LIBRARIES lir)
add_ztest_unit_test(mir-to-lir-test mir-to-lir-test.cc LIBRARIES driver lir)
add_ztest_unit_test(unsafe-and-borrows-lir-test unsafe-and-borrows-lir-test.cc LIBRARIES driver lir)
