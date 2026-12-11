// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/mir/build/mir-loop-context.h"
#include "compiler/mir/built-mir.h"
#include "zc/core/common.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::mir {
namespace detail {

/// \brief Per-function append-only recursive MIR construction context (RFC 0048 Phase 3).
///
/// Mirrors the rustc THIR-to-MIR function builder and the HIR-side HirFnCtx: one
/// monotonic dense allocator for 1-based local, block, and source-scope ids, an
/// append-only statement cursor over the block currently being built, and a
/// terminator set exactly once per block. MIR stays place-based (no block
/// parameters, no PHIs); values flow through slot locals.
///
class MirFnCtx final {
public:
  MirFnCtx() = default;
  ZC_DISALLOW_COPY(MirFnCtx);

  /// \brief Allocates the function root source scope with no parent.
  MirSourceScopeId pushRootScope(ir::CompactSpan sourceSpan);

  /// \brief Allocates a child source scope with the given parent.
  MirSourceScopeId pushScope(MirSourceScopeId parent, ir::CompactSpan sourceSpan);

  /// \brief Declares the next dense local on the given source scope.
  MirLocalId declareLocal(MirLocalKind kind, identity::SemanticTypeId type, MirSourceScopeId scope,
                          ir::CompactSpan sourceSpan);

  /// \brief Reserves a stable target before its body is emitted.
  MirBlockId reserveBlock(MirSourceScopeId scope);

  /// \brief Selects a reserved block for statement and terminator emission.
  void selectBlock(MirBlockId block);

  /// \brief Returns the block that currently accepts emitted instructions.
  ZC_NODISCARD MirBlockId openBlock() const noexcept { return currentBlock; }

  /// \brief Appends one statement to the current open, unterminated block.
  void appendStatement(MirStatement statement);

  /// \brief Reserves activation storage used across repeated evaluations.
  void reserveActivationStorage(MirLocalId local, ir::CompactSpan span);

  /// \brief Sets the current block terminator exactly once and closes the block.
  void terminateBlock(MirTerminator terminator);

  /// \brief Pushes a loop context onto the loop context stack.
  void pushLoopContext(LoopContext context);

  /// \brief Pops the innermost loop context.
  void popLoopContext() noexcept;

  /// \brief Returns the active loop at the given depth, starting at the innermost.
  LoopContext& loopTarget(size_t depth, bool loopsOnly = false);

  /// \brief Assembles the finalized MirFunction, consuming every allocation.
  MirFunction finish(identity::DefId owner, MirFunctionKind kind,
                     identity::DefinitionKind sourceDefinitionKind,
                     identity::SemanticTypeId resultType, ir::CompactSpan sourceSpan);

private:
  template <typename Visitor>
  static void visitTargets(MirTerminator& terminator, Visitor&& visit);

  struct PendingBlock final {
    MirSourceScopeId sourceScope;
    zc::Vector<MirStatement> statements;
    zc::Maybe<MirTerminator> terminator;
  };

  uint32_t nextLocal = 1;
  uint32_t nextScope = 1;
  zc::Vector<MirSourceScope> scopes;
  zc::Vector<MirLocalDeclaration> locals;
  zc::Vector<PendingBlock> blocks;
  zc::Vector<MirBlockId> emissionOrder;
  zc::Vector<MirStatement> activationStorage;
  MirBlockId currentBlock;
  LoopContextStack loopContexts;
};

}  // namespace detail
}  // namespace zomlang::compiler::mir
