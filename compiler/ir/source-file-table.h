// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/source-key.h"
#include "zc/core/common.h"

namespace zomlang::compiler::ir {

/// \brief An index governed by the source table of the enclosing IR artifact.
enum class SourceFileId : uint32_t { ModuleSource = 1 };

/// \brief Half-open byte offsets into the source of an immutable IR artifact.
struct CompactSpan final {
  SourceFileId file;
  uint32_t byteStart;
  uint32_t byteEnd;

  bool operator==(const CompactSpan&) const noexcept = default;
};

static_assert(sizeof(CompactSpan) == 12);
static_assert(__is_trivial(CompactSpan));
static_assert(__is_standard_layout(CompactSpan));

/// \brief Immutable source provenance for IR lowered from a single parsed module.
class SourceFileTable final {
public:
  SourceFileTable(const identity::SourceFileKey& source, uint64_t byteLength)
      : sourceKey(source.clone()), byteLength(byteLength) {}
  SourceFileTable(const SourceFileTable& other)
      : SourceFileTable(other.sourceKey, other.byteLength) {}
  SourceFileTable(SourceFileTable&&) noexcept = default;

  /// \brief Check the table's source binding against a retained parsed module.
  bool matches(const identity::SourceFileKey& source, uint64_t length) const noexcept {
    return byteLength == length && sourceKey == source;
  }

  /// \brief Resolve a file ID from this artifact.
  zc::Maybe<const identity::SourceFileKey&> find(SourceFileId file) const noexcept {
    if (file != SourceFileId::ModuleSource) { return zc::none; }
    return sourceKey;
  }

  /// \brief Admit source-local offsets from the owning parsed module.
  zc::Maybe<CompactSpan> span(uint64_t start, uint64_t end) const noexcept {
    if (start > end || end > byteLength || end > UINT32_MAX) { return zc::none; }
    return CompactSpan{SourceFileId::ModuleSource, static_cast<uint32_t>(start),
                       static_cast<uint32_t>(end)};
  }

  /// \brief Admit a canonical span only when it belongs to this source.
  zc::Maybe<CompactSpan> compact(const identity::SourceSpan& value) const noexcept {
    if (value.source() != sourceKey) { return zc::none; }
    return span(value.byteStart(), value.byteEnd());
  }

  /// \brief Check a range before it is published or projected.
  bool contains(CompactSpan span) const noexcept {
    return span.file == SourceFileId::ModuleSource && span.byteStart <= span.byteEnd &&
           span.byteEnd <= byteLength;
  }

  /// \brief Recover the canonical diagnostic span for a verified range.
  identity::SourceSpan expand(CompactSpan span) const {
    ZC_IREQUIRE(contains(span), "compact span does not belong to the source table");
    return identity::SourceSpan(sourceKey.clone(), span.byteStart, span.byteEnd);
  }

  /// \brief Encode the canonical diagnostic form at an explicit serialization boundary.
  bool encode(identity::CanonicalEncoder& encoder, CompactSpan span) const {
    if (!contains(span)) { return false; }
    sourceKey.encode(encoder);
    encoder.encodeUint64(span.byteStart);
    encoder.encodeUint64(span.byteEnd);
    return true;
  }

private:
  identity::SourceFileKey sourceKey;
  uint64_t byteLength;
};

}  // namespace zomlang::compiler::ir
