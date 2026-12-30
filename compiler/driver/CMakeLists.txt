add_library(driver STATIC
  session/backend-pipeline.cc
  session/compiler-session.cc
  session/frontend-pipeline.cc
  session/initialization-plan-assembly.cc
  session/module-graph-staging-diagnostics.cc
  session/package-graph-query-projection.cc
  session/package-workspace.cc
  core/diagnostic-projector.cc)
target_link_libraries(driver PUBLIC mono PRIVATE artifact driver_package trace)
