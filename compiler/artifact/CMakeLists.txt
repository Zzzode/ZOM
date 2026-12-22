add_library(artifact STATIC
  link/hosted-link-plan.cc
  link/invoke-linker.cc
  link/link-plan-codec.cc
  link/snapshot-tree.cc
  publication/executable-inspector.cc
  publication/executable-manifest-codec.cc
  publication/executable-publication.cc
  publication/manifest-binding.cc
  target/host-execution-profile.cc
  target/toolchain-discovery.cc)
target_link_libraries(artifact PUBLIC ir target_registry)
