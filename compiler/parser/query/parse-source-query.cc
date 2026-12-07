// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/parser/query/parse-source-query.h"

#include "compiler/basic/string-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/diagnostics/core/diagnostic-info.h"
#include "compiler/diagnostics/fact/source-diagnostic-draft-buffer.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/key/source-key.h"
#include "compiler/parser/parser.h"
#include "compiler/parser/query/effective-source-query.h"
#include "compiler/query/query-database.h"
#include "compiler/source/manager.h"
#include "query-descriptor-inventory.generated.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::parser {
namespace {

constexpr uint64_t kMaximumSourceBytes = 64 * 1024 * 1024;
constexpr uint64_t kMaximumFactBytes = 64 * 1024 * 1024;
constexpr uint64_t kMaximumFacts = 4096;

diagnostics::DiagnosticFactCodecLimits sourceFactLimits() {
  return diagnostics::DiagnosticFactCodecLimits{
      .maximumFacts = kMaximumFacts,
      .maximumEncodedBytes = kMaximumFactBytes,
      .maximumProvenanceComponentsPerKey = 3,
      .maximumArgumentBytesPerRecord = 64 * 1024 * 1024,
      .maximumSecondaryPerFact = 128,
  };
}

bool validSourceKey(zc::ArrayPtr<const uint8_t> bytes) {
  return identity::source_query::StableSourceQueryKey::decodeBounded(bytes) != zc::none;
}

bool containsError(zc::ArrayPtr<const diagnostics::DiagnosticFact> facts) {
  for (const auto& fact : facts) {
    if (diagnostics::getDiagnosticInfo(fact.code()).severity >= diagnostics::DiagSeverity::kError) {
      return true;
    }
  }
  return false;
}

bool containsOnlySourceSyntaxDiagnostics(zc::ArrayPtr<const diagnostics::DiagnosticFact> facts) {
  for (const auto& fact : facts) {
    if (!diagnostics::isSourceSyntaxDiagnostic(fact.code())) { return false; }
  }
  return true;
}

CanonicalParserOptions parserOptions(
    const identity::source_query::CanonicalCompilationOptions& options) {
  return CanonicalParserOptions{options.useUnicode(), options.allowDollarIdentifiers(),
                                options.supportRegexLiterals()};
}

basic::LangOptions languageOptions(
    const identity::source_query::CanonicalCompilationOptions& options) {
  basic::LangOptions result;
  result.useUnicode = options.useUnicode();
  result.allowDollarIdentifiers = options.allowDollarIdentifiers();
  result.supportRegexLiterals = options.supportRegexLiterals();
  return result;
}

zc::Maybe<identity::SourceFileKey> sourceFile(
    const identity::source_query::StableSourceQueryKey& key) {
  identity::CanonicalDecoder decoder(key.canonicalSourceBytes());
  auto source = identity::SourceFileKey::decodeCanonical(decoder);
  if (source == zc::none || !decoder.finished()) { return zc::none; }
  return zc::mv(source);
}

}  // namespace

struct ParseRejected::Impl final {
  Impl(zc::Array<uint8_t>&& sourceKey, const identity::Sha256Digest& contentDigest,
       uint64_t sourceByteLength, CanonicalParserOptions options,
       zc::Vector<diagnostics::DiagnosticFact>&& facts,
       diagnostics::SourceDiagnosticProvenanceMap&& provenance)
      : sourceKey(zc::mv(sourceKey)),
        contentDigest(contentDigest),
        sourceByteLength(sourceByteLength),
        options(options),
        facts(zc::mv(facts)),
        provenance(zc::mv(provenance)) {}
  zc::Array<uint8_t> sourceKey;
  identity::Sha256Digest contentDigest;
  uint64_t sourceByteLength;
  CanonicalParserOptions options;
  zc::Vector<diagnostics::DiagnosticFact> facts;
  diagnostics::SourceDiagnosticProvenanceMap provenance;
};

ParseRejected::ParseRejected(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
ParseRejected::~ParseRejected() noexcept(false) = default;
ParseRejected::ParseRejected(ParseRejected&&) noexcept = default;
ParseRejected& ParseRejected::operator=(ParseRejected&&) noexcept = default;

zc::Maybe<ParseRejected> ParseRejected::fromFacts(
    zc::ArrayPtr<const uint8_t> canonicalSourceKey, const identity::Sha256Digest& contentDigest,
    uint64_t sourceByteLength, CanonicalParserOptions options,
    zc::Vector<diagnostics::DiagnosticFact>&& facts,
    diagnostics::SourceDiagnosticProvenanceMap&& provenance) {
  if (!validSourceKey(canonicalSourceKey) || sourceByteLength > kMaximumSourceBytes) {
    return zc::none;
  }
  if (facts.size() == 0 || facts.size() > kMaximumFacts || !containsError(facts.asPtr()) ||
      !containsOnlySourceSyntaxDiagnostics(facts.asPtr()) ||
      provenance.sourceByteLength() != sourceByteLength ||
      !diagnostics::validateDiagnosticProvenance(facts.asPtr(), provenance)) {
    return zc::none;
  }
  return ParseRejected(zc::heap<Impl>(zc::heapArray<uint8_t>(canonicalSourceKey), contentDigest,
                                      sourceByteLength, options, zc::mv(facts),
                                      zc::mv(provenance)));
}

zc::ArrayPtr<const uint8_t> ParseRejected::canonicalSourceKey() const {
  return impl->sourceKey.asPtr();
}
const identity::Sha256Digest& ParseRejected::contentDigest() const noexcept {
  return impl->contentDigest;
}
uint64_t ParseRejected::sourceByteLength() const noexcept { return impl->sourceByteLength; }
CanonicalParserOptions ParseRejected::options() const noexcept { return impl->options; }
zc::ArrayPtr<const diagnostics::DiagnosticFact> ParseRejected::values() const {
  return impl->facts.asPtr();
}
const diagnostics::SourceDiagnosticProvenanceMap& ParseRejected::provenance() const noexcept {
  return impl->provenance;
}

zc::Array<uint8_t> ParseSourceQuery::encodeKey(const Key& key) {
  return zc::heapArray<uint8_t>(key.canonicalSourceBytes());
}

zc::Maybe<ParseSourceQuery::Key> ParseSourceQuery::decodeKey(zc::ArrayPtr<const uint8_t> bytes) {
  return identity::source_query::StableSourceQueryKey::decodeBounded(bytes);
}

query::CapabilityProviderResult<ParseSourceQuery> ParseSourceQuery::provide(
    query::CapabilityQueryContext<ParseSourceQuery>& context, const Key& key) {
  auto sourceResult = context.get<EffectiveSourceSnapshot>(key);
  if (sourceResult.isRuntimeFailure()) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        sourceResult.runtimeFailure());
  }
  if (sourceResult.kind() != query::QueryValueKind::Value) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::ProviderRejected);
  }
  auto sourceFileKey = sourceFile(key);
  if (sourceFileKey == zc::none) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto optionsResult = context.get<identity::source_query::CompilationOptionsInput>(
      ZC_ASSERT_NONNULL(sourceFileKey).crate());
  if (optionsResult.isRuntimeFailure()) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        optionsResult.runtimeFailure());
  }
  if (optionsResult.kind() != query::QueryValueKind::Value) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::ProviderRejected);
  }

  const auto& source = sourceResult.value();
  const auto& options = optionsResult.value();
  auto maybeLogicalName = ZC_ASSERT_NONNULL(sourceFileKey).logicalFileName();
  if (maybeLogicalName == zc::none) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto logicalName = zc::mv(ZC_ASSERT_NONNULL(maybeLogicalName));
  auto sourceManager = zc::heap<source::SourceManager>();
  const auto buffer = sourceManager->addMemBufferCopy(source.bytes(), logicalName);
  diagnostics::SourceDiagnosticDraftBuffer diagnosticFacts(*sourceManager, buffer);
  basic::StringPool stringPool;
  const auto langOptions = languageOptions(options);
  Parser sourceParser(*sourceManager, diagnosticFacts, langOptions, stringPool, buffer);
  auto tree = sourceParser.parse();
  if (diagnosticFacts.hasInvariantViolation()) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto published = diagnosticFacts.publish(ZC_ASSERT_NONNULL(sourceFileKey), source.bytes().size());
  if (published == zc::none) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  if (tree == zc::none) {
    auto rejected = ParseRejected::fromFacts(key.canonicalSourceBytes(), source.contentDigest(),
                                             source.bytes().size(), parserOptions(options),
                                             ZC_ASSERT_NONNULL(published).takeFacts(),
                                             ZC_ASSERT_NONNULL(published).takeProvenance());
    if (rejected == zc::none) {
      return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
          query::QueryRuntimeFailure::InvariantViolation);
    }
    return query::CapabilityProviderResult<ParseSourceQuery>::sourceRejected<
        diagnostics::DiagnosticFact>(zc::mv(ZC_ASSERT_NONNULL(rejected)));
  }
  auto tokens = sourceParser.takeTokenSnapshot();
  if (tokens == zc::none) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  auto parsed = CanonicalParsedSource::fromParsed(
      key.canonicalSourceBytes(), source, parserOptions(options), zc::mv(sourceManager), buffer,
      zc::mv(ZC_ASSERT_NONNULL(tree)), zc::mv(ZC_ASSERT_NONNULL(tokens)),
      ZC_ASSERT_NONNULL(published).takeFacts(), ZC_ASSERT_NONNULL(published).takeProvenance());
  if (parsed == zc::none) {
    return query::CapabilityProviderResult<ParseSourceQuery>::runtimeRejected(
        query::QueryRuntimeFailure::InvariantViolation);
  }
  return query::CapabilityProviderResult<ParseSourceQuery>::candidate(
      zc::heap<Capability>(zc::mv(ZC_ASSERT_NONNULL(parsed))));
}

bool registerParseSourceQuery(query::QueryDatabase& database) {
  return database.registerDescriptor<ParseSourceQuery>().isRegistered();
}

}  // namespace zomlang::compiler::parser

namespace zomlang::compiler::query {

zc::Array<uint8_t> CapabilityFailureContract<
    parser::ParseSourceQuery,
    SourceRejection<diagnostics::DiagnosticFact>>::encode(const Sequence& diagnostics) {
  auto encoded = diagnostics::encodeDiagnosticFacts(zc::none, diagnostics.values(),
                                                    parser::sourceFactLimits());
  ZC_IREQUIRE(encoded != zc::none, "parse rejection contains non-canonical diagnostic facts");
  return zc::mv(ZC_REQUIRE_NONNULL(encoded));
}

}  // namespace zomlang::compiler::query
