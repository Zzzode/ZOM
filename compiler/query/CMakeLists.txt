set(QUERY_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/query-database.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/query-types.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/semantic-context-capability-arena.cc)

set(QUERY_DESCRIPTOR_SCHEMA
  ${CMAKE_CURRENT_SOURCE_DIR}/query-descriptor-schema.def)
set(QUERY_DESCRIPTOR_GENERATOR
  ${CMAKE_SOURCE_DIR}/scripts/generate-query-descriptor-schema.py)
set(QUERY_DESCRIPTOR_GENERATED_HEADER
  ${CMAKE_CURRENT_BINARY_DIR}/query-descriptor-inventory.generated.h)

add_custom_command(
  OUTPUT ${QUERY_DESCRIPTOR_GENERATED_HEADER}
  COMMAND
    "${Python3_EXECUTABLE}" ${QUERY_DESCRIPTOR_GENERATOR}
      --production-schema ${QUERY_DESCRIPTOR_SCHEMA}
      --production-output ${QUERY_DESCRIPTOR_GENERATED_HEADER}
  DEPENDS
    ${QUERY_DESCRIPTOR_SCHEMA}
    ${QUERY_DESCRIPTOR_GENERATOR}
  VERBATIM)

add_custom_target(query-descriptor-inventory
  DEPENDS ${QUERY_DESCRIPTOR_GENERATED_HEADER})

add_library(query STATIC ${QUERY_SRC} ${QUERY_DESCRIPTOR_GENERATED_HEADER})
add_dependencies(query query-descriptor-inventory)
target_link_libraries(query PUBLIC zc basic)
target_link_libraries(query PRIVATE compiler_sha256)
target_include_directories(query PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")

add_library(source_query_input STATIC source-query-input.cc)
target_link_libraries(source_query_input PUBLIC identity query PRIVATE target_registry)
