set(TYPE_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/error-union-type.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/semantic-type-store.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/semantic-type-key.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/type-substitution.cc
)

add_library(type STATIC ${TYPE_SRC})
target_link_libraries(type PUBLIC identity)

add_library(core_distribution STATIC core-distribution.cc)
target_link_libraries(core_distribution PUBLIC type)
