// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/identity/source/source-snapshot.h"
#include "compiler/parser/query/parse-source-query.h"

namespace zomlang::compiler::binder {

inline zc::Maybe<identity::SourceSpan> sourceSpanForNode(
    const parser::CanonicalParsedSource& parsedSource,
    const identity::ImmutableSourceSnapshot& snapshot, ast::NodeId node) {
  const auto& tree = parsedSource.tree();
  if (!tree.contains(node)) { return zc::none; }
  const auto range = tree.node(node).range;
  if (!range.isValid()) { return zc::none; }
  const auto start =
      parsedSource.sourceManager().getLocOffsetInBuffer(range.getStart(), parsedSource.buffer());
  const auto end =
      parsedSource.sourceManager().getLocOffsetInBuffer(range.getEnd(), parsedSource.buffer());
  return snapshot.span(start, end);
}

}  // namespace zomlang::compiler::binder
