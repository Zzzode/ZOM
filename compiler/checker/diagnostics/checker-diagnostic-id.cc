// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/diagnostics/checker-diagnostic-id.h"

#include "zc/core/array.h"

namespace zomlang::compiler::checker::checked {
namespace {

using diagnostics::DiagID;

constexpr DiagID errorIds[] = {
#define CHECKER_ERROR(Name) DiagID::Name,
#define CHECKER_WARNING(Name)
#define CHECKER_NOTE(Name)
#include "compiler/checker/checker-source-diagnostics.def"
#undef CHECKER_NOTE
#undef CHECKER_WARNING
#undef CHECKER_ERROR
};

// Keep a nonempty backing array while the registry has no warning members.
constexpr DiagID warningIds[] = {
    static_cast<DiagID>(0),
#define CHECKER_ERROR(Name)
#define CHECKER_WARNING(Name) DiagID::Name,
#define CHECKER_NOTE(Name)
#include "compiler/checker/checker-source-diagnostics.def"
#undef CHECKER_NOTE
#undef CHECKER_WARNING
#undef CHECKER_ERROR
};

constexpr DiagID noteIds[] = {
#define CHECKER_ERROR(Name)
#define CHECKER_WARNING(Name)
#define CHECKER_NOTE(Name) DiagID::Name,
#include "compiler/checker/checker-source-diagnostics.def"
#undef CHECKER_NOTE
#undef CHECKER_WARNING
#undef CHECKER_ERROR
};

bool containsId(zc::ArrayPtr<const DiagID> values, DiagID diagnostic) noexcept {
  for (const auto value : values) {
    if (value == diagnostic) { return true; }
  }
  return false;
}

}  // namespace

zc::Maybe<CheckerErrorId> CheckerErrorId::fromDiagnosticId(DiagID diagnostic) noexcept {
  if (!containsId(zc::arrayPtr(errorIds), diagnostic)) { return zc::none; }
  return CheckerErrorId(diagnostic);
}

DiagID CheckerErrorId::diagnosticId() const noexcept { return value; }

zc::Maybe<CheckerWarningId> CheckerWarningId::fromDiagnosticId(DiagID diagnostic) noexcept {
  if (!containsId(zc::arrayPtr(warningIds).slice(1), diagnostic)) { return zc::none; }
  return CheckerWarningId(diagnostic);
}

DiagID CheckerWarningId::diagnosticId() const noexcept { return value; }

zc::Maybe<CheckerNoteId> CheckerNoteId::fromDiagnosticId(DiagID diagnostic) noexcept {
  if (!containsId(zc::arrayPtr(noteIds), diagnostic)) { return zc::none; }
  return CheckerNoteId(diagnostic);
}

DiagID CheckerNoteId::diagnosticId() const noexcept { return value; }

}  // namespace zomlang::compiler::checker::checked
