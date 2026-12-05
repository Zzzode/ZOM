// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/graph/parsed-module.h"
#include "compiler/identity/source/source-query-input.h"
#include "compiler/identity/source/source-snapshot.h"
#include "compiler/parser/query/canonical-parsed-source.h"
#include "compiler/parser/token-snapshot.h"
#include "compiler/source/manager.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::binder::test {

inline zc::Maybe<parser::CanonicalParsedSource> canonicalParsedSource(
    const identity::ImmutableSourceSnapshot& snapshot, zc::Own<source::SourceManager>&& sources,
    const source::BufferId& buffer, parser::ParsedTokenSnapshot&& tokens, ast::Tree&& tree) {
  zc::Vector<diagnostics::DiagnosticFact> facts;
  zc::Vector<diagnostics::SourceDiagnosticProvenanceEntry> entries;
  auto provenance =
      diagnostics::SourceDiagnosticProvenanceMap::from(zc::mv(entries), snapshot.bytes().size());
  auto querySource = identity::source_query::CanonicalSourceSnapshot::fromVerified(snapshot);
  if (provenance == zc::none || querySource == zc::none) { return zc::none; }
  const auto sourceKey = snapshot.source().encode();
  return parser::CanonicalParsedSource::fromParsed(
      sourceKey.asPtr(), ZC_ASSERT_NONNULL(querySource), parser::CanonicalParserOptions{},
      zc::mv(sources), buffer, zc::mv(tree), zc::mv(tokens), zc::mv(facts),
      zc::mv(ZC_ASSERT_NONNULL(provenance)));
}

inline ParsedModuleVerificationResult verifyParsedSource(
    identity::SemanticContextBrand context, const identity::ImmutableSourceSnapshot& snapshot,
    zc::Own<source::SourceManager>&& sources, const source::BufferId& buffer,
    parser::ParsedTokenSnapshot&& tokens, ast::Tree&& tree) {
  auto parsed =
      canonicalParsedSource(snapshot, zc::mv(sources), buffer, zc::mv(tokens), zc::mv(tree));
  if (parsed == zc::none) {
    return ParsedModuleInvariantFact{ParsedModuleInvariantKind::InvalidTree, 1};
  }
  auto& result = ZC_ASSERT_NONNULL(parsed);
  return ParsedModuleVerifier::verifyQueryResult(context, snapshot, snapshot.source(),
                                                 result.sourceManager(), result.buffer(),
                                                 zc::mv(result));
}

inline VerifiedParsedModule requireVerifiedParsedSource(
    identity::SemanticContextBrand context, const identity::ImmutableSourceSnapshot& snapshot,
    zc::Own<source::SourceManager>&& sources, const source::BufferId& buffer,
    parser::ParsedTokenSnapshot&& tokens, ast::Tree&& tree) {
  auto result =
      verifyParsedSource(context, snapshot, zc::mv(sources), buffer, zc::mv(tokens), zc::mv(tree));
  ZC_REQUIRE(result.is<VerifiedParsedModule>());
  return zc::mv(result.get<VerifiedParsedModule>());
}

}  // namespace zomlang::compiler::binder::test
