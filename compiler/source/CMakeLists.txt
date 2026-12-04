set(SOURCE_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/location.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/manager.cc)

add_library(source STATIC ${SOURCE_SRC})
target_link_libraries(source PUBLIC basic)

add_library(core_distribution STATIC core-distribution.cc)
target_link_libraries(core_distribution PUBLIC type)
