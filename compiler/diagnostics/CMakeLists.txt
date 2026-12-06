add_library(diagnostics STATIC
  consumer/diagnostic-policy.cc
  consumer/terminal-diagnostic-renderer.cc
  fact/compilation-diagnostic-facts.cc
  fact/diagnostic-fact.cc
  fact/diagnostic-materializer.cc
  fact/semantic-diagnostic-fact.cc
  fact/source-diagnostic-draft-buffer.cc
  incident/compiler-incident-renderer.cc
  incident/diagnostic-incident-projector.cc
  text/diagnostic-text.cc
  toolchain/module-root-argument.cc)
target_link_libraries(diagnostics PUBLIC basic identity source)
