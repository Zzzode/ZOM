// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/diagnostics/binding-diagnostic-projector.h"

#include "compiler/binder/diagnostics/binder-diagnostic-id.h"
#include "compiler/diagnostics/core/diagnostic-info.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::binder {
namespace {

BinderInvariantFact fact(BinderInvariantKind kind, BinderEmitterSite producer,
                         uint32_t ordinal = 0) {
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  return BinderInvariantFact{kind, identity::ModuleId(), zc::mv(noRange), producer, ordinal};
}

}  // namespace

ZC_TEST("BinderDiagnosticProjector preserves every invariant kind") {
  const BinderInvariantKind kinds[] = {
      BinderInvariantKind::MalformedScopeGraph,
      BinderInvariantKind::MissingRequiredResolution,
      BinderInvariantKind::AliasCycle,
      BinderInvariantKind::InvalidBindingFact,
      BinderInvariantKind::InvalidEmitterOrdinal,
  };
  for (const auto kind : kinds) {
    const auto descriptor =
        BinderDiagnosticProjector::project(fact(kind, BinderEmitterSite::ModuleSkeleton));
    ZC_EXPECT(descriptor.domain() == basic::CompilerIncidentDomain::Binder);
    ZC_EXPECT(descriptor.phase().tag() == 1);
    ZC_EXPECT(descriptor.kind().tag() == static_cast<uint32_t>(kind));
    ZC_EXPECT(descriptor.producer().tag() ==
              static_cast<uint32_t>(BinderEmitterSite::ModuleSkeleton));
  }
}

ZC_TEST("BinderDiagnosticProjector aggregates by kind and producer") {
  zc::Vector<BinderInvariantFact> facts;
  facts.add(fact(BinderInvariantKind::InvalidBindingFact, BinderEmitterSite::ImportBinding, 1));
  facts.add(fact(BinderInvariantKind::InvalidBindingFact, BinderEmitterSite::ImportBinding, 9));
  facts.add(fact(BinderInvariantKind::InvalidBindingFact, BinderEmitterSite::LabelAndClosure, 1));

  auto incidents = ZC_REQUIRE_NONNULL(BinderDiagnosticProjector::projectAll(facts.asPtr()));
  ZC_REQUIRE(incidents.size() == 2);
  ZC_EXPECT(incidents.descriptors()[0].occurrences() == 2);
  ZC_EXPECT(incidents.descriptors()[1].occurrences() == 1);
}

ZC_TEST("BinderDiagnosticProjector rejects an empty invariant set") {
  zc::ArrayPtr<const BinderInvariantFact> facts;
  ZC_EXPECT(BinderDiagnosticProjector::projectAll(facts) == zc::none);
}

ZC_TEST("Binder diagnostic IDs admit only registered errors and notes") {
  using diagnostics::DiagID;
  const struct {
    DiagID id;
    uint32_t code;
  } errors[] = {
      {DiagID::UndefinedIdentifier, 3001},    {DiagID::SymbolNamespaceMismatch, 3002},
      {DiagID::RedeclareVariable, 3003},      {DiagID::RedeclareFunction, 3005},
      {DiagID::RedeclareClass, 3006},         {DiagID::RedeclareInterface, 3007},
      {DiagID::RedeclareEnum, 3008},          {DiagID::RedeclareTypeAlias, 3009},
      {DiagID::DuplicateIdentifier, 3010},    {DiagID::BreakTargetNotFound, 3020},
      {DiagID::ContinueTargetNotFound, 3021}, {DiagID::ContinueTargetNotLoop, 3022},
  };
  for (const auto& entry : errors) {
    const auto error = ZC_REQUIRE_NONNULL(BinderErrorId::fromDiagnosticId(entry.id));
    ZC_EXPECT(static_cast<uint32_t>(error.diagnosticId()) == entry.code);
    ZC_EXPECT(diagnostics::getDiagnosticInfo(error.diagnosticId()).severity ==
              diagnostics::DiagSeverity::kError);
    ZC_EXPECT(BinderNoteId::fromDiagnosticId(entry.id) == zc::none);
  }
  const auto note =
      ZC_REQUIRE_NONNULL(BinderNoteId::fromDiagnosticId(DiagID::PreviousDeclarationHere));
  ZC_EXPECT(static_cast<uint32_t>(note.diagnosticId()) == 3017);
  ZC_EXPECT(diagnostics::getDiagnosticInfo(note.diagnosticId()).message ==
            "Previous declaration is here"_zc);
  ZC_EXPECT(BinderErrorId::fromDiagnosticId(note.diagnosticId()) == zc::none);
  ZC_EXPECT(BinderErrorId::fromDiagnosticId(DiagID::AmbiguousIdentifier) == zc::none);
  ZC_EXPECT(BinderNoteId::fromDiagnosticId(DiagID::AmbiguousIdentifier) == zc::none);
}

}  // namespace zomlang::compiler::binder
