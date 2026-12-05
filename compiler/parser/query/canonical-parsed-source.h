// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/ast/tree.h"
#include "compiler/diagnostics/fact/diagnostic-fact.h"
#include "compiler/identity/crypto/sha256.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/refcount.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler {
namespace identity::source_query {
class CanonicalSourceSnapshot;
}  // namespace identity::source_query

namespace source {
class BufferId;
class SourceManager;
}  // namespace source

namespace parser {

class ParsedTokenSnapshot;

struct CanonicalParserOptions final {
  bool useUnicode = true;
  bool allowDollarIdentifiers = false;
  bool supportRegexLiterals = true;

  bool operator==(const CanonicalParserOptions& other) const noexcept = default;
};

struct CanonicalParsedToken final {
  ast::SyntaxKind kind = ast::SyntaxKind::Unknown;
  uint64_t byteStart = 0;
  uint64_t byteEnd = 0;
  zc::String canonicalText;

  bool operator==(const CanonicalParsedToken& other) const noexcept;
};

/// \brief Immutable parsed source with shared ownership of AST and source locations.
class CanonicalParsedSource final {
public:
  ~CanonicalParsedSource() noexcept(false);
  CanonicalParsedSource(CanonicalParsedSource&&) noexcept;
  CanonicalParsedSource& operator=(CanonicalParsedSource&&) noexcept;
  ZC_DISALLOW_COPY(CanonicalParsedSource);

  /// \brief Retains the live AST and its single-buffer source manager with a canonical query
  /// witness.
  ZC_NODISCARD static zc::Maybe<CanonicalParsedSource> fromParsed(
      zc::ArrayPtr<const uint8_t> canonicalSourceKey,
      const identity::source_query::CanonicalSourceSnapshot& source, CanonicalParserOptions options,
      zc::Own<source::SourceManager>&& parsedSources, const source::BufferId& parsedBuffer,
      ast::Tree&& tree, ParsedTokenSnapshot&& tokens,
      zc::Vector<diagnostics::DiagnosticFact>&& facts,
      diagnostics::SourceDiagnosticProvenanceMap&& provenance);

  /// \brief Strictly decodes a complete canonical parsed-source value.
  ZC_NODISCARD static zc::Maybe<CanonicalParsedSource> decodeCanonical(
      zc::ArrayPtr<const uint8_t> encoded);

  ZC_NODISCARD CanonicalParsedSource clone() const;
  ZC_NODISCARD zc::Array<uint8_t> encodeCanonical() const;
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> canonicalSourceKey() const ZC_LIFETIMEBOUND;
  ZC_NODISCARD const identity::Sha256Digest& contentDigest() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> sourceBytes() const ZC_LIFETIMEBOUND;
  ZC_NODISCARD zc::StringPtr logicalName() const ZC_LIFETIMEBOUND;
  ZC_NODISCARD CanonicalParserOptions options() const noexcept;
  ZC_NODISCARD const source::SourceManager& sourceManager() const noexcept;
  ZC_NODISCARD const source::BufferId& buffer() const noexcept;
  ZC_NODISCARD const ast::Tree& tree() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const CanonicalParsedToken> tokens() const ZC_LIFETIMEBOUND;
  ZC_NODISCARD zc::ArrayPtr<const diagnostics::DiagnosticFact> facts() const ZC_LIFETIMEBOUND;
  ZC_NODISCARD const diagnostics::SourceDiagnosticProvenanceMap& provenance() const noexcept;

private:
  struct Impl;
  explicit CanonicalParsedSource(zc::Arc<Impl>&& impl) noexcept;
  zc::Arc<Impl> impl;
};

}  // namespace parser
}  // namespace zomlang::compiler
