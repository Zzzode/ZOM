add_library(target_registry STATIC
  registered-target-selection.cc
  target-registry.cc)
target_link_libraries(target_registry PUBLIC identity)
