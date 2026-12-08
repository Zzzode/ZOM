// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/diagnostics/checker-diagnostic-id.h"

#include <cstdint>

#include "compiler/diagnostics/core/diagnostic-info.h"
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

ZC_TEST("CheckerDiagnosticId.HasStableInvalidDynUpcastCodeAndSignature") {
  auto id = CheckerErrorId::InvalidDynUpcast().diagnosticId();
  ZC_EXPECT(static_cast<uint32_t>(id) == 4044);
  const auto& info = diagnostics::getDiagnosticInfo(id);
  ZC_EXPECT(info.severity == diagnostics::DiagSeverity::kError);
  ZC_EXPECT(info.message == "Invalid dyn upcast from {0} to {1}"_zc);
  ZC_EXPECT(info.argCount == 2);
}

ZC_TEST("CheckerDiagnosticId.HasStableAssociatedTypeProjectionCodesAndSignatures") {
  const auto missing = CheckerErrorId::NoAssociatedTypeProjection().diagnosticId();
  ZC_EXPECT(static_cast<uint32_t>(missing) == 4020);
  const auto& missingInfo = diagnostics::getDiagnosticInfo(missing);
  ZC_EXPECT(missingInfo.severity == diagnostics::DiagSeverity::kError);
  ZC_EXPECT(missingInfo.message == "No associated type {0} is available for {1}"_zc);
  ZC_EXPECT(missingInfo.argCount == 2);

  const auto ambiguous = CheckerErrorId::AmbiguousAssociatedTypeProjection().diagnosticId();
  ZC_EXPECT(static_cast<uint32_t>(ambiguous) == 4021);
  const auto& ambiguousInfo = diagnostics::getDiagnosticInfo(ambiguous);
  ZC_EXPECT(ambiguousInfo.severity == diagnostics::DiagSeverity::kError);
  ZC_EXPECT(ambiguousInfo.message ==
            "Associated type {0} is ambiguous for {1}; use a qualified projection"_zc);
  ZC_EXPECT(ambiguousInfo.argCount == 2);
}

}  // namespace zomlang::compiler::checker::checked
