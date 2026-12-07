// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/schema-verifier.h"
#include "compiler/diagnostics/core/diagnostic-info.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/key/source-key.h"
#include "compiler/parser/query/effective-source-query.h"
#include "compiler/parser/query/parse-source-query.h"
#include "compiler/query/query-database.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::parser {
namespace {

zc::Maybe<identity::SourceFileKey> decodeSourceFile(const ParseSourceQuery::Key& key) {
  identity::CanonicalDecoder decoder(key.canonicalSourceBytes());
  auto source = identity::SourceFileKey::decodeCanonical(decoder);
  if (!decoder.finished()) { return zc::none; }
  return source;
}

bool verifySourceFacts(zc::ArrayPtr<const diagnostics::DiagnosticFact> facts,
                       const identity::SourceFileKey& source, bool requireError) {
  bool hasError = false;
  for (const auto& fact : facts) {
    const auto& occurrence = fact.occurrence();
    if (occurrence.origin() != diagnostics::DiagnosticFactOrigin::Source ||
        !occurrence.source().sameAs(source) ||
        !diagnostics::isSourceSyntaxDiagnostic(fact.code())) {
      return false;
    }
    hasError |=
        diagnostics::getDiagnosticInfo(fact.code()).severity >= diagnostics::DiagSeverity::kError;
  }
  return hasError == requireError;
}

}  // namespace

bool ParseSourceQuery::verify(query::CapabilityQueryContext<ParseSourceQuery>& context,
                              const Key& key, const Capability& candidate) {
  auto sourceFile = decodeSourceFile(key);
  if (sourceFile == zc::none) { return false; }
  auto sourceResult = context.get<EffectiveSourceSnapshot>(key);
  auto optionsResult = context.get<identity::source_query::CompilationOptionsInput>(
      ZC_ASSERT_NONNULL(sourceFile).crate());
  if (sourceResult.isRuntimeFailure() || optionsResult.isRuntimeFailure() ||
      sourceResult.kind() != query::QueryValueKind::Value ||
      optionsResult.kind() != query::QueryValueKind::Value) {
    return false;
  }

  const auto& source = sourceResult.value();
  const auto& options = optionsResult.value();
  const CanonicalParserOptions expectedOptions{
      options.useUnicode(), options.allowDollarIdentifiers(), options.supportRegexLiterals()};
  auto logicalName = ZC_ASSERT_NONNULL(sourceFile).logicalFileName();
  if (logicalName == zc::none || candidate.canonicalSourceKey() != key.canonicalSourceBytes() ||
      candidate.contentDigest() != source.contentDigest() ||
      candidate.sourceBytes() != source.bytes() || candidate.options() != expectedOptions ||
      candidate.logicalName() != ZC_ASSERT_NONNULL(logicalName) ||
      !ast::verifySchema(candidate.tree()) ||
      !verifySourceFacts(candidate.facts(), ZC_ASSERT_NONNULL(sourceFile), false) ||
      !diagnostics::validateDiagnosticProvenance(candidate.facts(), candidate.provenance())) {
    return false;
  }
  return true;
}

static query::CapabilityRejectionCheck verifyParseSourceRejection(
    query::CapabilityQueryContext<ParseSourceQuery>& context, const ParseSourceQuery::Key& key,
    const ParseRejected& diagnostics) {
  auto sourceFile = decodeSourceFile(key);
  if (sourceFile == zc::none) { return query::CapabilityRejectionCheck::Rejected; }
  auto sourceResult = context.get<EffectiveSourceSnapshot>(key);
  auto optionsResult = context.get<identity::source_query::CompilationOptionsInput>(
      ZC_ASSERT_NONNULL(sourceFile).crate());
  if (sourceResult.isRuntimeFailure() || optionsResult.isRuntimeFailure() ||
      sourceResult.kind() != query::QueryValueKind::Value ||
      optionsResult.kind() != query::QueryValueKind::Value ||
      !verifySourceFacts(diagnostics.values(), ZC_ASSERT_NONNULL(sourceFile), true)) {
    return query::CapabilityRejectionCheck::Rejected;
  }
  const auto& source = sourceResult.value();
  const auto& options = optionsResult.value();
  const CanonicalParserOptions expectedOptions{
      options.useUnicode(), options.allowDollarIdentifiers(), options.supportRegexLiterals()};
  if (diagnostics.canonicalSourceKey() != key.canonicalSourceBytes() ||
      diagnostics.contentDigest() != source.contentDigest() ||
      diagnostics.sourceByteLength() != source.bytes().size() ||
      diagnostics.options() != expectedOptions) {
    return query::CapabilityRejectionCheck::Rejected;
  }
  return query::CapabilityRejectionCheck::Verified;
}

}  // namespace zomlang::compiler::parser

namespace zomlang::compiler::query {
CapabilityRejectionCheck
CapabilityFailureContract<parser::ParseSourceQuery, SourceRejection<diagnostics::DiagnosticFact>>::
    verify(CapabilityQueryContext<parser::ParseSourceQuery>& context,
           const parser::ParseSourceQuery::Key& key, const Sequence& diagnostics) {
  return parser::verifyParseSourceRejection(context, key, diagnostics);
}

}  // namespace zomlang::compiler::query
