add_library(driver_interface STATIC
  module-interface-diagnostic-projector.cc
  borrow-evidence.cc
  coherence-builder.cc
  imported-signature-view-projector.cc
  module-interface.cc)
target_link_libraries(driver_interface PUBLIC checker ir PRIVATE surface_admission)
