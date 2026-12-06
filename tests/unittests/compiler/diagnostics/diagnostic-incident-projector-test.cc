// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/diagnostics/incident/diagnostic-incident-projector.h"

#include "zc/ztest/test.h"

namespace zomlang::compiler::diagnostics {

ZC_TEST("DiagnosticIncidentProjector maps each collection failure") {
  using Failure = DiagnosticCollectionFailure;
  using Kind = DiagnosticIncidentKind;
  constexpr struct {
    Failure failure;
    Kind kind;
  } cases[] = {
      {Failure::CapacityExceeded, Kind::CapacityExceeded},
      {Failure::ConflictingOccurrence, Kind::ConflictingOccurrence},
      {Failure::ConflictingAuthority, Kind::ConflictingAuthority},
      {Failure::MissingAuthority, Kind::MissingAuthority},
      {Failure::ConflictingProvenance, Kind::ConflictingProvenance},
      {Failure::InvalidProvenance, Kind::InvalidProvenance},
  };

  for (const auto& test : cases) {
    ZC_EXPECT(DiagnosticIncidentProjector::collectionFailureKind(test.failure) == test.kind);
  }
}

ZC_TEST("DiagnosticIncidentProjector preserves incident identity and count") {
  using Phase = DiagnosticIncidentPhase;
  using Kind = DiagnosticIncidentKind;
  using Producer = DiagnosticIncidentProducer;
  const auto descriptor = DiagnosticIncidentProjector::project(
      Phase::Collection, Kind::ConflictingProvenance, Producer::Checker, 17);
  ZC_EXPECT(descriptor.domain() == basic::CompilerIncidentDomain::Diagnostics);
  ZC_EXPECT(descriptor.phase().tag() == static_cast<uint32_t>(Phase::Collection));
  ZC_EXPECT(descriptor.kind().tag() == static_cast<uint32_t>(Kind::ConflictingProvenance));
  ZC_EXPECT(descriptor.producer().tag() == static_cast<uint32_t>(Producer::Checker));
  ZC_EXPECT(descriptor.occurrences() == 17);

  const auto single = DiagnosticIncidentProjector::project(
      Phase::Collection, Kind::ConflictingProvenance, Producer::Checker);
  ZC_EXPECT(single == descriptor.repeated(1));
}

}  // namespace zomlang::compiler::diagnostics
