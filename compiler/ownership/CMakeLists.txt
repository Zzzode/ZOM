set(OWNERSHIP_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/ownership-event-overlay.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/ownership-checked-mir.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/ownership-proof-validation.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/drop-elaborated-mir.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ownership-source-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/source-suppression.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/inputs.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/flow.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/flow-subset.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/init.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/borrow-source.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/loans.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/ownership-budget.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/ownership-facts-codec.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/ownership-facts-revision.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/paths.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/resources.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/escape.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/capture.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/regions.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/region-membership.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/region-outlives.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/refs.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/states.cc
)

add_library(ownership STATIC ${OWNERSHIP_SRC})
add_library(surface_admission STATIC admission/surface-admission.cc)
target_link_libraries(surface_admission PUBLIC driver_module_graph)

target_link_libraries(ownership PUBLIC mir PRIVATE surface_admission)
