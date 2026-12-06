add_ztest_unit_tests_from_directory(
  ${CMAKE_CURRENT_SOURCE_DIR}
  LIBRARIES query compiler_sha256)

set(QUERY_TEST_DESCRIPTOR_SCHEMA
  ${CMAKE_CURRENT_SOURCE_DIR}/query-test-descriptor-schema.def)
set(QUERY_TEST_DESCRIPTOR_HEADER
  ${CMAKE_CURRENT_BINARY_DIR}/query-descriptor-inventory.generated.h)
set(QUERY_DESCRIPTOR_SCHEMA
  ${CMAKE_SOURCE_DIR}/compiler/query/query-descriptor-schema.def)
set(QUERY_DESCRIPTOR_HEADER
  ${CMAKE_BINARY_DIR}/compiler/query/query-descriptor-inventory.generated.h)
set(QUERY_DESCRIPTOR_GENERATOR
  ${CMAKE_SOURCE_DIR}/scripts/generate-query-descriptor-schema.py)

add_custom_command(
  OUTPUT ${QUERY_TEST_DESCRIPTOR_HEADER}
  COMMAND
    "${Python3_EXECUTABLE}" ${QUERY_DESCRIPTOR_GENERATOR}
      --production-schema ${QUERY_DESCRIPTOR_SCHEMA}
      --test-schema ${QUERY_TEST_DESCRIPTOR_SCHEMA}
      --test-output ${QUERY_TEST_DESCRIPTOR_HEADER}
  DEPENDS
    ${QUERY_DESCRIPTOR_SCHEMA}
    ${QUERY_TEST_DESCRIPTOR_SCHEMA}
    ${QUERY_DESCRIPTOR_GENERATOR}
  VERBATIM)

add_custom_target(query-test-descriptor-inventory
  DEPENDS ${QUERY_TEST_DESCRIPTOR_HEADER})

add_library(
  query-capability-production-fixture STATIC
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/binding/active-definition-authority-query.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/binding/incremental-binding-query-adapter.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/module-graph/incremental-module-resolution-query.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/binding/incremental-package-graph-query-input.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/module-graph/module-graph-query-input-authority.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/module-graph/module-graph-query-input-codec.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/module-graph/module-graph-query-input-transaction.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/module-graph/module-graph-query-input.cc
  ${CMAKE_SOURCE_DIR}/compiler/workspace/query/module-graph/module-graph-query.cc)
add_dependencies(query-capability-production-fixture query-test-descriptor-inventory)
# The fixture compiles the driver providers with the test inventory's bindings.
target_include_directories(query-capability-production-fixture
  BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${ZOM_ROOT}" "${ZOM_ROOT}/libraries")
target_link_libraries(
  query-capability-production-fixture
  PRIVATE driver_module_graph)
target_link_libraries(
  query-capability-test
  PRIVATE query-capability-production-fixture driver_module_graph)

add_test(
  NAME query-descriptor-schema
  COMMAND
    "${Python3_EXECUTABLE}" ${QUERY_DESCRIPTOR_GENERATOR}
      --check
      --production-schema ${QUERY_DESCRIPTOR_SCHEMA}
      --test-schema ${QUERY_TEST_DESCRIPTOR_SCHEMA}
      --production-output ${QUERY_DESCRIPTOR_HEADER}
      --test-output ${QUERY_TEST_DESCRIPTOR_HEADER})
set_tests_properties(
  query-descriptor-schema
  PROPERTIES LABELS "unittest;query;architecture" TIMEOUT 30)

add_test(
  NAME query-descriptor-schema-negative
  COMMAND "${Python3_EXECUTABLE}" ${QUERY_DESCRIPTOR_GENERATOR} --self-test)
set_tests_properties(
  query-descriptor-schema-negative
  PROPERTIES LABELS "unittest;query;architecture" TIMEOUT 30)

foreach(target IN ITEMS
    query-capability-test
    query-concurrency-test
    query-database-test
    query-eviction-test
    query-observability-test
    query-red-green-test)
  add_dependencies(${target} query-test-descriptor-inventory)
  target_include_directories(${target} BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endforeach()
