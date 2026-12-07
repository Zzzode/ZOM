// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/diagnostics/checker-diagnostic-id.h"

#include <cstdint>

#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::checked {

namespace {

using diagnostics::DiagID;

template <typename Id>
concept PublicDiagnosticIdConstructor = requires(DiagID diagnostic) { Id(diagnostic); };

static_assert(!PublicDiagnosticIdConstructor<CheckerErrorId>);
static_assert(!PublicDiagnosticIdConstructor<CheckerWarningId>);
static_assert(!PublicDiagnosticIdConstructor<CheckerNoteId>);

template <typename Id>
void expectRegistryMember(DiagID diagnostic, Id named) {
  const auto converted = Id::fromDiagnosticId(diagnostic);
  ZC_REQUIRE(converted != zc::none);
  ZC_IF_SOME(value, converted) {
    ZC_EXPECT(value == named);
    ZC_EXPECT(value.diagnosticId() == diagnostic);
  }
}

}  // namespace

ZC_TEST("CheckerDiagnosticId.PartitionsEveryRegisteredIdBySeverity") {
#define CHECKER_ERROR(Name)                                                \
  expectRegistryMember(DiagID::Name, CheckerErrorId::Name());              \
  ZC_EXPECT(CheckerWarningId::fromDiagnosticId(DiagID::Name) == zc::none); \
  ZC_EXPECT(CheckerNoteId::fromDiagnosticId(DiagID::Name) == zc::none);
#define CHECKER_WARNING(Name)                                            \
  expectRegistryMember(DiagID::Name, CheckerWarningId::Name());          \
  ZC_EXPECT(CheckerErrorId::fromDiagnosticId(DiagID::Name) == zc::none); \
  ZC_EXPECT(CheckerNoteId::fromDiagnosticId(DiagID::Name) == zc::none);
#define CHECKER_NOTE(Name)                                               \
  expectRegistryMember(DiagID::Name, CheckerNoteId::Name());             \
  ZC_EXPECT(CheckerErrorId::fromDiagnosticId(DiagID::Name) == zc::none); \
  ZC_EXPECT(CheckerWarningId::fromDiagnosticId(DiagID::Name) == zc::none);
#include "compiler/checker/checker-source-diagnostics.def"
#undef CHECKER_NOTE
#undef CHECKER_WARNING
#undef CHECKER_ERROR
}

ZC_TEST("CheckerDiagnosticId.RejectsForeignAndUnknownIdsAtEverySeverity") {
  const DiagID foreignIds[] = {
      DiagID::UseAfterMove,
      DiagID::ValueMovedHere,
      DiagID::MarkerInterfaceRequiresBodylessImpl,
      static_cast<DiagID>(0),
      static_cast<DiagID>(UINT32_MAX),
  };
  for (const auto diagnostic : foreignIds) {
    ZC_EXPECT(CheckerErrorId::fromDiagnosticId(diagnostic) == zc::none);
    ZC_EXPECT(CheckerWarningId::fromDiagnosticId(diagnostic) == zc::none);
    ZC_EXPECT(CheckerNoteId::fromDiagnosticId(diagnostic) == zc::none);
  }
}

}  // namespace zomlang::compiler::checker::checked
