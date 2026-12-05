// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/parser/query/canonical-parsed-source.h"

#include "compiler/ast/canonical-tree-codec.h"
#include "compiler/ast/generated/node-schema.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/source-key.h"
#include "compiler/identity/source/source-query-input.h"
#include "compiler/parser/token-snapshot.h"
#include "compiler/source/manager.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::parser {
namespace {

constexpr zc::StringPtr kParsedSourceDomain = "zom.canonical-parsed-source"_zc;
constexpr uint64_t kMaximumSourceKeyBytes = 64 * 1024;
constexpr uint64_t kMaximumSourceBytes = 64 * 1024 * 1024;
constexpr uint64_t kMaximumLogicalNameBytes = 64 * 1024;
constexpr uint64_t kMaximumAstBytes = 256 * 1024 * 1024;
constexpr uint64_t kMaximumFactBytes = 64 * 1024 * 1024;
constexpr uint64_t kMaximumProvenanceBytes = 64 * 1024 * 1024;
constexpr uint64_t kMaximumValueBodyBytes = 512 * 1024 * 1024;
constexpr uint64_t kMaximumTokens = 16 * 1024 * 1024;
constexpr uint64_t kMaximumTextBytes = 64 * 1024 * 1024;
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

diagnostics::DiagnosticProvenanceCodecLimits sourceProvenanceLimits(uint64_t sourceByteLength) {
  return diagnostics::DiagnosticProvenanceCodecLimits{
      .maximumEntries = 528384,
      .maximumEncodedBytes = kMaximumProvenanceBytes,
      .maximumProvenanceComponentsPerKey = 3,
      .maximumSourceByteOffset = sourceByteLength,
  };
}

bool validSourceKey(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumSourceKeyBytes) { return false; }
  identity::CanonicalDecoder decoder(bytes);
  auto source = identity::SourceFileKey::decodeCanonical(decoder);
  if (source == zc::none || !decoder.finished()) { return false; }
  return ZC_ASSERT_NONNULL(source).encode().asPtr() == bytes;
}

zc::Maybe<uint64_t> offsetFor(const source::CharSourceRange& range, source::SourceLoc location) {
  if (location.isInvalid()) { return zc::none; }
  const auto start = range.getStart();
  if (location < start || location > range.getEnd()) { return zc::none; }
  return static_cast<uint64_t>(location.getOpaqueValue() - start.getOpaqueValue());
}

zc::Maybe<zc::Vector<CanonicalParsedToken>> detachTokens(
    const source::SourceManager* snapshotSources, const source::BufferId& snapshotBuffer,
    zc::ArrayPtr<const ParsedTokenRange> snapshotTokens, const source::SourceManager& sources,
    const source::BufferId& buffer, uint64_t sourceByteLength) {
  if (snapshotSources != &sources || snapshotBuffer != buffer || snapshotTokens.size() == 0 ||
      snapshotTokens.size() > kMaximumTokens) {
    return zc::none;
  }
  zc::Vector<CanonicalParsedToken> tokens(snapshotTokens.size());
  const auto sourceRange = sources.getRangeForBuffer(buffer);
  uint64_t previousStart = 0;
  for (const auto& token : snapshotTokens) {
    auto start = offsetFor(sourceRange, token.source.getStart());
    auto end = offsetFor(sourceRange, token.source.getEnd());
    if (start == zc::none || end == zc::none || ZC_ASSERT_NONNULL(start) > ZC_ASSERT_NONNULL(end) ||
        ZC_ASSERT_NONNULL(end) > sourceByteLength ||
        (tokens.size() != 0 && ZC_ASSERT_NONNULL(start) < previousStart) ||
        token.kind <= ast::SyntaxKind::Unknown || token.kind > ast::SyntaxKind::EndOfFile) {
      return zc::none;
    }
    previousStart = ZC_ASSERT_NONNULL(start);
    tokens.add(CanonicalParsedToken{token.kind, ZC_ASSERT_NONNULL(start), ZC_ASSERT_NONNULL(end),
                                    zc::str(token.canonicalText)});
  }
  if (tokens.back().kind != ast::SyntaxKind::EndOfFile) { return zc::none; }
  return zc::mv(tokens);
}

void encodeTokens(identity::CanonicalEncoder& encoder,
                  zc::ArrayPtr<const CanonicalParsedToken> tokens) {
  encoder.encodeSequenceSize(tokens.size());
  for (const auto& token : tokens) {
    encoder.encodeUint32(static_cast<uint32_t>(token.kind));
    encoder.encodeUint64(token.byteStart);
    encoder.encodeUint64(token.byteEnd);
    encoder.encodeByteString(token.canonicalText.asBytes());
  }
}

zc::Maybe<zc::Vector<CanonicalParsedToken>> decodeTokens(identity::CanonicalDecoder& decoder,
                                                         uint64_t sourceByteLength) {
  auto count = decoder.decodeSequenceSize(kMaximumTokens);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0) { return zc::none; }
  zc::Vector<CanonicalParsedToken> tokens(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  uint64_t previousStart = 0;
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto kindValue = decoder.decodeUint32();
    auto start = decoder.decodeUint64();
    auto end = decoder.decodeUint64();
    auto text = decoder.decodeByteString(kMaximumTextBytes);
    if (kindValue == zc::none || start == zc::none || end == zc::none || text == zc::none) {
      return zc::none;
    }
    const auto kind = static_cast<ast::SyntaxKind>(ZC_ASSERT_NONNULL(kindValue));
    if (kind <= ast::SyntaxKind::Unknown || kind > ast::SyntaxKind::EndOfFile ||
        ZC_ASSERT_NONNULL(start) > ZC_ASSERT_NONNULL(end) ||
        ZC_ASSERT_NONNULL(end) > sourceByteLength ||
        (index != 0 && ZC_ASSERT_NONNULL(start) < previousStart) ||
        (index + 1 != ZC_ASSERT_NONNULL(count) && kind == ast::SyntaxKind::EndOfFile)) {
      return zc::none;
    }
    previousStart = ZC_ASSERT_NONNULL(start);
    tokens.add(CanonicalParsedToken{kind, ZC_ASSERT_NONNULL(start), ZC_ASSERT_NONNULL(end),
                                    zc::str(ZC_ASSERT_NONNULL(text).asChars())});
  }
  if (tokens.back().kind != ast::SyntaxKind::EndOfFile) { return zc::none; }
  return zc::mv(tokens);
}

zc::Maybe<zc::Array<uint8_t>> encodeBody(
    zc::ArrayPtr<const uint8_t> canonicalSourceKey, const identity::Sha256Digest& contentDigest,
    zc::ArrayPtr<const uint8_t> sourceBytes, zc::StringPtr logicalName,
    CanonicalParserOptions options, const ast::Tree& tree, const source::SourceManager& sources,
    const source::BufferId& buffer, zc::ArrayPtr<const CanonicalParsedToken> tokens,
    zc::ArrayPtr<const diagnostics::DiagnosticFact> facts,
    const diagnostics::SourceDiagnosticProvenanceMap& provenance) {
  auto astBytes = ast::encodeCanonicalTree(tree, sources, buffer);
  if (astBytes == zc::none || ZC_ASSERT_NONNULL(astBytes).size() > kMaximumAstBytes) {
    return zc::none;
  }
  auto factBytes = diagnostics::encodeDiagnosticFacts(zc::none, facts, sourceFactLimits());
  if (factBytes == zc::none) { return zc::none; }
  auto provenanceBytes = diagnostics::encodeSourceDiagnosticProvenance(
      zc::none, provenance, sourceProvenanceLimits(sourceBytes.size()));
  if (provenanceBytes == zc::none) { return zc::none; }
  identity::CanonicalEncoder encoder;
  encoder.encodeByteString(kParsedSourceDomain.asBytes());
  encoder.encodeByteString(canonicalSourceKey);
  encoder.encodeDigest(contentDigest);
  encoder.encodeByteString(sourceBytes);
  encoder.encodeByteString(logicalName.asBytes());
  encoder.encodeBool(options.useUnicode);
  encoder.encodeBool(options.allowDollarIdentifiers);
  encoder.encodeBool(options.supportRegexLiterals);
  encoder.encodeByteString(zc::StringPtr(ast::kAstSchemaFingerprint).asBytes());
  encoder.encodeByteString(ZC_ASSERT_NONNULL(astBytes).asPtr());
  encodeTokens(encoder, tokens);
  encoder.encodeByteString(ZC_ASSERT_NONNULL(factBytes).asPtr());
  encoder.encodeByteString(ZC_ASSERT_NONNULL(provenanceBytes).asPtr());
  return encoder.finish();
}

}  // namespace

struct CanonicalParsedSource::Impl final : zc::AtomicRefcounted {
  Impl(zc::Array<uint8_t>&& canonicalBytes, zc::Array<uint8_t>&& sourceKey,
       const identity::Sha256Digest& contentDigest, CanonicalParserOptions options,
       zc::Own<source::SourceManager>&& sourceManager, const source::BufferId& buffer,
       ast::Tree&& tree, zc::Vector<CanonicalParsedToken>&& tokens,
       zc::Vector<diagnostics::DiagnosticFact>&& facts,
       diagnostics::SourceDiagnosticProvenanceMap&& provenance)
      : canonicalBytes(zc::mv(canonicalBytes)),
        sourceKey(zc::mv(sourceKey)),
        contentDigest(contentDigest),
        options(options),
        sourceManager(zc::mv(sourceManager)),
        buffer(buffer),
        tree(zc::mv(tree)),
        tokens(zc::mv(tokens)),
        facts(zc::mv(facts)),
        provenance(zc::mv(provenance)) {
    // Populate the single-buffer location cache and line index before sharing the tree.
    static_cast<void>(this->sourceManager->getLineAndColumn(
        this->sourceManager->getLocForBufferStart(this->buffer)));
  }

  zc::Array<uint8_t> canonicalBytes;
  zc::Array<uint8_t> sourceKey;
  identity::Sha256Digest contentDigest;
  CanonicalParserOptions options;
  zc::Own<source::SourceManager> sourceManager;
  source::BufferId buffer;
  ast::Tree tree;
  zc::Vector<CanonicalParsedToken> tokens;
  zc::Vector<diagnostics::DiagnosticFact> facts;
  diagnostics::SourceDiagnosticProvenanceMap provenance;
};

bool CanonicalParsedToken::operator==(const CanonicalParsedToken& other) const noexcept {
  return kind == other.kind && byteStart == other.byteStart && byteEnd == other.byteEnd &&
         canonicalText == other.canonicalText;
}

CanonicalParsedSource::CanonicalParsedSource(zc::Arc<Impl>&& value) noexcept
    : impl(zc::mv(value)) {}
CanonicalParsedSource::~CanonicalParsedSource() noexcept(false) = default;
CanonicalParsedSource::CanonicalParsedSource(CanonicalParsedSource&&) noexcept = default;
CanonicalParsedSource& CanonicalParsedSource::operator=(CanonicalParsedSource&&) noexcept = default;

zc::Maybe<CanonicalParsedSource> CanonicalParsedSource::fromParsed(
    zc::ArrayPtr<const uint8_t> canonicalSourceKey,
    const identity::source_query::CanonicalSourceSnapshot& source, CanonicalParserOptions options,
    zc::Own<source::SourceManager>&& parsedSources, const source::BufferId& parsedBuffer,
    ast::Tree&& tree, ParsedTokenSnapshot&& tokens, zc::Vector<diagnostics::DiagnosticFact>&& facts,
    diagnostics::SourceDiagnosticProvenanceMap&& provenance) {
  if (parsedSources.get() == nullptr) { return zc::none; }
  const auto managedBuffers = parsedSources->getManagedBufferIds();
  if (managedBuffers.size() != 1 || managedBuffers[0] != parsedBuffer) { return zc::none; }
  const auto sourceBytes = parsedSources->getEntireTextForBuffer(parsedBuffer);
  const auto logicalName = parsedSources->getIdentifierForBuffer(parsedBuffer);
  if (!validSourceKey(canonicalSourceKey) || sourceBytes.size() > kMaximumSourceBytes ||
      logicalName.size() == 0 || logicalName.size() > kMaximumLogicalNameBytes ||
      sourceBytes != source.bytes() || provenance.sourceByteLength() != sourceBytes.size() ||
      !diagnostics::validateDiagnosticProvenance(facts.asPtr(), provenance)) {
    return zc::none;
  }
  auto name = ast::canonicalSourceFileName(tree);
  if (name == zc::none || ZC_ASSERT_NONNULL(name) != logicalName) { return zc::none; }
  auto detachedTokens = detachTokens(tokens.sourceManager, tokens.buffer, tokens.tokenValues,
                                     *parsedSources, parsedBuffer, sourceBytes.size());
  if (detachedTokens == zc::none) { return zc::none; }
  auto witness = encodeBody(canonicalSourceKey, source.contentDigest(), sourceBytes, logicalName,
                            options, tree, *parsedSources, parsedBuffer,
                            ZC_ASSERT_NONNULL(detachedTokens).asPtr(), facts.asPtr(), provenance);
  if (witness == zc::none || ZC_ASSERT_NONNULL(witness).size() > kMaximumValueBodyBytes) {
    return zc::none;
  }
  return CanonicalParsedSource(zc::arc<Impl>(
      zc::mv(ZC_ASSERT_NONNULL(witness)), zc::heapArray<uint8_t>(canonicalSourceKey),
      source.contentDigest(), options, zc::mv(parsedSources), parsedBuffer, zc::mv(tree),
      zc::mv(ZC_ASSERT_NONNULL(detachedTokens)), zc::mv(facts), zc::mv(provenance)));
}

zc::Maybe<CanonicalParsedSource> CanonicalParsedSource::decodeCanonical(
    zc::ArrayPtr<const uint8_t> encoded) {
  if (encoded.size() > kMaximumValueBodyBytes) { return zc::none; }
  identity::CanonicalDecoder decoder(encoded);
  auto domain = decoder.decodeByteString(kParsedSourceDomain.size());
  if (domain == zc::none || ZC_ASSERT_NONNULL(domain).asPtr() != kParsedSourceDomain.asBytes()) {
    return zc::none;
  }
  auto sourceKey = decoder.decodeByteString(kMaximumSourceKeyBytes);
  auto contentDigest = decoder.decodeDigest();
  auto sourceBytes = decoder.decodeByteString(kMaximumSourceBytes);
  auto logicalName = decoder.decodeByteString(kMaximumLogicalNameBytes);
  auto useUnicode = decoder.decodeBool();
  auto allowDollarIdentifiers = decoder.decodeBool();
  auto supportRegexLiterals = decoder.decodeBool();
  auto schema = decoder.decodeByteString(zc::StringPtr(ast::kAstSchemaFingerprint).size());
  auto astBytes = decoder.decodeByteString(kMaximumAstBytes);
  auto computedContent = sourceBytes == zc::none
                             ? zc::Maybe<identity::Sha256Digest>()
                             : identity::sha256(ZC_ASSERT_NONNULL(sourceBytes).asPtr());
  if (sourceKey == zc::none || contentDigest == zc::none || sourceBytes == zc::none ||
      logicalName == zc::none || useUnicode == zc::none || allowDollarIdentifiers == zc::none ||
      supportRegexLiterals == zc::none || schema == zc::none || astBytes == zc::none ||
      !validSourceKey(ZC_ASSERT_NONNULL(sourceKey).asPtr()) ||
      ZC_ASSERT_NONNULL(logicalName).size() == 0 ||
      ZC_ASSERT_NONNULL(schema).asPtr() != zc::StringPtr(ast::kAstSchemaFingerprint).asBytes() ||
      computedContent == zc::none ||
      ZC_ASSERT_NONNULL(computedContent) != ZC_ASSERT_NONNULL(contentDigest)) {
    return zc::none;
  }

  const auto retainedName = zc::str(ZC_ASSERT_NONNULL(logicalName).asChars());
  auto tokens = decodeTokens(decoder, ZC_ASSERT_NONNULL(sourceBytes).size());
  auto factBytes = decoder.decodeByteString(kMaximumFactBytes);
  auto provenanceBytes = decoder.decodeByteString(kMaximumProvenanceBytes);
  if (tokens == zc::none || factBytes == zc::none || provenanceBytes == zc::none ||
      !decoder.finished()) {
    return zc::none;
  }
  auto facts = diagnostics::decodeDiagnosticFacts(zc::none, ZC_ASSERT_NONNULL(factBytes).asPtr(),
                                                  sourceFactLimits());
  auto provenance = diagnostics::decodeSourceDiagnosticProvenance(
      zc::none, ZC_ASSERT_NONNULL(provenanceBytes).asPtr(), ZC_ASSERT_NONNULL(sourceBytes).size(),
      sourceProvenanceLimits(ZC_ASSERT_NONNULL(sourceBytes).size()));
  if (facts == zc::none || provenance == zc::none ||
      !diagnostics::validateDiagnosticProvenance(ZC_ASSERT_NONNULL(facts).asPtr(),
                                                 ZC_ASSERT_NONNULL(provenance))) {
    return zc::none;
  }
  auto sources = zc::heap<source::SourceManager>();
  const auto buffer =
      sources->addNewSourceBuffer(zc::mv(ZC_ASSERT_NONNULL(sourceBytes)), retainedName);
  auto tree = ast::decodeCanonicalTree(ZC_ASSERT_NONNULL(astBytes).asPtr(), *sources, buffer,
                                       sources->getEntireTextForBuffer(buffer).size());
  if (tree == zc::none) { return zc::none; }
  auto sourceFileName = ast::canonicalSourceFileName(ZC_ASSERT_NONNULL(tree));
  if (sourceFileName == zc::none || ZC_ASSERT_NONNULL(sourceFileName) != retainedName) {
    return zc::none;
  }

  return CanonicalParsedSource(zc::arc<Impl>(
      zc::heapArray<uint8_t>(encoded), zc::mv(ZC_ASSERT_NONNULL(sourceKey)),
      ZC_ASSERT_NONNULL(contentDigest),
      CanonicalParserOptions{ZC_ASSERT_NONNULL(useUnicode),
                             ZC_ASSERT_NONNULL(allowDollarIdentifiers),
                             ZC_ASSERT_NONNULL(supportRegexLiterals)},
      zc::mv(sources), buffer, zc::mv(ZC_ASSERT_NONNULL(tree)), zc::mv(ZC_ASSERT_NONNULL(tokens)),
      zc::mv(ZC_ASSERT_NONNULL(facts)), zc::mv(ZC_ASSERT_NONNULL(provenance))));
}

CanonicalParsedSource CanonicalParsedSource::clone() const {
  return CanonicalParsedSource(impl.addRef());
}

zc::Array<uint8_t> CanonicalParsedSource::encodeCanonical() const {
  return zc::heapArray<uint8_t>(impl->canonicalBytes.asPtr());
}

zc::ArrayPtr<const uint8_t> CanonicalParsedSource::canonicalSourceKey() const {
  return impl->sourceKey.asPtr();
}
const identity::Sha256Digest& CanonicalParsedSource::contentDigest() const noexcept {
  return impl->contentDigest;
}
zc::ArrayPtr<const uint8_t> CanonicalParsedSource::sourceBytes() const {
  return impl->sourceManager->getEntireTextForBuffer(impl->buffer);
}
zc::StringPtr CanonicalParsedSource::logicalName() const {
  return impl->sourceManager->getIdentifierForBuffer(impl->buffer);
}
CanonicalParserOptions CanonicalParsedSource::options() const noexcept { return impl->options; }
const source::SourceManager& CanonicalParsedSource::sourceManager() const noexcept {
  return *impl->sourceManager;
}
const source::BufferId& CanonicalParsedSource::buffer() const noexcept { return impl->buffer; }
const ast::Tree& CanonicalParsedSource::tree() const noexcept { return impl->tree; }
zc::ArrayPtr<const CanonicalParsedToken> CanonicalParsedSource::tokens() const {
  return impl->tokens.asPtr();
}
zc::ArrayPtr<const diagnostics::DiagnosticFact> CanonicalParsedSource::facts() const {
  return impl->facts.asPtr();
}
const diagnostics::SourceDiagnosticProvenanceMap& CanonicalParsedSource::provenance()
    const noexcept {
  return impl->provenance;
}

}  // namespace zomlang::compiler::parser
