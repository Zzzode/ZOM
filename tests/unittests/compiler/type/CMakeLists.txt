add_ztest_unit_test(
  type-error-union-type-test
  ${CMAKE_CURRENT_SOURCE_DIR}/error-union-type-test.cc
  LIBRARIES type
)

add_ztest_unit_test(
  type-semantic-type-key-test
  ${CMAKE_CURRENT_SOURCE_DIR}/semantic-type-key-test.cc
  LIBRARIES type
)

add_ztest_unit_test(
  type-semantic-type-store-test
  ${CMAKE_CURRENT_SOURCE_DIR}/semantic-type-store-test.cc
  LIBRARIES type
)

add_ztest_unit_test(
  type-type-substitution-test
  ${CMAKE_CURRENT_SOURCE_DIR}/type-substitution-test.cc
  LIBRARIES type
)

add_ztest_unit_test(
  core-core-distribution-test core-distribution-test.cc
  LIBRARIES core_distribution)
