set(OWNERSHIP_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/ownership-event-overlay.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/overlay-drop-plan.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/overlay-internal.h
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/overlay-project.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/ownership-checked-mir.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/overlay/drop-elaborated-mir.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/ownership-source-diagnostic-projector.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics/source-suppression.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/inputs.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/flow.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/flow-subset.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/init.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/init-source.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/init-internal.h
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/init-transfer.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/borrow-source.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/loan-access.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/loan-access.h
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/loan-liveness.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/reference-provenance.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/loans.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/ownership-budget.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/paths.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/resources.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/escape.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/capture.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/capture-detail.h
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/regions.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/region-membership.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/region-outlives.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/refs.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/facts/states.cc
)

add_library(ownership STATIC ${OWNERSHIP_SRC})
target_link_libraries(ownership PUBLIC mir PRIVATE surface_admission)
