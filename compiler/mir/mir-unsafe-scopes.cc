// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/mir-unsafe-scopes.h"

#include "compiler/mir/mir-cfg.h"

namespace zomlang::compiler::mir {
namespace {

bool sameStack(zc::ArrayPtr<const MirUnsafeScopeEntry> first,
               zc::ArrayPtr<const MirUnsafeScopeEntry> second) {
  if (first.size() != second.size()) return false;
  for (size_t index = 0; index < first.size(); ++index) {
    if (first[index] != second[index]) return false;
  }
  return true;
}

}  // namespace

zc::Maybe<zc::Array<zc::Vector<MirUnsafeScopeEntry>>> computeUnsafeScopeEntries(
    const MirFunction& function) {
  if (function.blocks.empty()) return zc::none;
  auto entries = zc::heapArray<zc::Vector<MirUnsafeScopeEntry>>(function.blocks.size());
  auto reached = zc::heapArray<bool>(function.blocks.size());
  for (auto& known : reached) { known = false; }
  zc::Vector<uint32_t> pending;
  pending.add(0);
  reached[0] = true;
  size_t visited = 0;
  while (!pending.empty()) {
    const auto index = pending.back();
    pending.removeLast();
    ++visited;
    const auto& block = function.blocks[index];
    auto stack = zc::Vector<MirUnsafeScopeEntry>();
    stack.addAll(entries[index].asPtr());
    uint32_t ordinal = 0;
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::UnsafeScopeBoundary) {
        const auto& boundary = statement.unsafeScopeBoundaryValue();
        if (!boundary.scope.isValid() || boundary.scope.ordinal() > function.sourceScopes.size()) {
          return zc::none;
        }
        const auto& scope = function.sourceScopes[boundary.scope.ordinal() - 1];
        if (scope.id != boundary.scope || scope.sourceSpan != statement.sourceSpan()) {
          return zc::none;
        }
        if (boundary.kind == MirUnsafeScopeBoundaryKind::Enter) {
          for (const auto& entry : stack) {
            if (entry.scope == boundary.scope) return zc::none;
          }
          stack.add(MirUnsafeScopeEntry{boundary.scope, block.id, ordinal});
        } else {
          if (boundary.kind != MirUnsafeScopeBoundaryKind::Exit || stack.empty() ||
              stack.back().scope != boundary.scope) {
            return zc::none;
          }
          stack.removeLast();
        }
      }
      ++ordinal;
    }

    const auto kind = block.terminator.kind();
    if ((kind == MirTerminatorKind::Return || kind == MirTerminatorKind::Unreachable) &&
        !stack.empty()) {
      return zc::none;
    }
    const auto propagate = [&](MirBlockId target) {
      if (!target.isValid() || target.ordinal() > function.blocks.size()) return false;
      const auto successor = target.ordinal() - 1;
      if (reached[successor]) return sameStack(entries[successor].asPtr(), stack.asPtr());
      reached[successor] = true;
      entries[successor].addAll(stack.asPtr());
      pending.add(successor);
      return true;
    };
    if (!forEachMirSuccessor(block.terminator, propagate)) return zc::none;
  }
  if (visited != function.blocks.size()) return zc::none;
  return zc::mv(entries);
}

}  // namespace zomlang::compiler::mir
