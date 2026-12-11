// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/mir-fn-builder.h"

#include "compiler/ir/diagnostics/ir-failure.h"

namespace zomlang::compiler::mir {
namespace detail {

MirSourceScopeId MirFnCtx::pushRootScope(ir::CompactSpan sourceSpan) {
  const auto id = MirSourceScopeId::fromOrdinal(nextScope);
  ZC_IF_SOME(value, id) {
    ++nextScope;
    zc::Maybe<MirSourceScopeId> noParent;
    scopes.add(MirSourceScope{value, zc::mv(noParent), sourceSpan});
    return value;
  }
  ZC_UNREACHABLE
}

MirSourceScopeId MirFnCtx::pushScope(MirSourceScopeId parent, ir::CompactSpan sourceSpan) {
  const auto id = MirSourceScopeId::fromOrdinal(nextScope);
  ZC_IF_SOME(value, id) {
    ++nextScope;
    scopes.add(MirSourceScope{value, parent, sourceSpan});
    return value;
  }
  ZC_UNREACHABLE
}

MirLocalId MirFnCtx::declareLocal(MirLocalKind kind, identity::SemanticTypeId type,
                                  MirSourceScopeId scope, ir::CompactSpan sourceSpan) {
  const auto id = MirLocalId::fromOrdinal(nextLocal);
  ZC_IF_SOME(value, id) {
    ++nextLocal;
    locals.add(MirLocalDeclaration{value, kind, type, scope, sourceSpan});
    return value;
  }
  ZC_UNREACHABLE
}

MirBlockId MirFnCtx::reserveBlock(MirSourceScopeId scope) {
  const auto id =
      ZC_ASSERT_NONNULL(MirBlockId::fromOrdinal(static_cast<uint32_t>(blocks.size() + 1)));
  blocks.add(PendingBlock{scope, zc::Vector<MirStatement>{}, zc::none});
  return id;
}

void MirFnCtx::selectBlock(MirBlockId block) {
  ZC_IREQUIRE(!currentBlock.isValid(), "MIR block switch requires a closed block");
  ZC_IREQUIRE(block.isValid() && block.ordinal() <= blocks.size() &&
                  blocks[block.ordinal() - 1].terminator == zc::none,
              "MIR block must be reserved and unterminated");
  emissionOrder.add(block);
  currentBlock = block;
}

void MirFnCtx::appendStatement(MirStatement statement) {
  ZC_IREQUIRE(currentBlock.isValid(), "MIR statement requires an open block");
  blocks[currentBlock.ordinal() - 1].statements.add(zc::mv(statement));
}

void MirFnCtx::reserveActivationStorage(MirLocalId local, ir::CompactSpan span) {
  activationStorage.add(MirStatement::storageLive(local, span));
}

void MirFnCtx::terminateBlock(MirTerminator terminator) {
  ZC_IREQUIRE(currentBlock.isValid(), "MIR terminator requires an open block");
  blocks[currentBlock.ordinal() - 1].terminator = zc::mv(terminator);
  currentBlock = MirBlockId{};
}

void MirFnCtx::pushLoopContext(LoopContext context) { loopContexts.push(zc::mv(context)); }

void MirFnCtx::popLoopContext() noexcept { loopContexts.pop(); }

LoopContext& MirFnCtx::loopTarget(size_t depth, bool loopsOnly) {
  return loopContexts.atDepth(depth, loopsOnly);
}

template <typename Visitor>
void MirFnCtx::visitTargets(MirTerminator& terminator, Visitor&& visit) {
  auto& value = terminator.value;
  const auto callTargets = [&](auto& call) {
    visit(call.normalTarget);
    ZC_IF_SOME(unwind, call.unwindTarget) { visit(unwind); }
  };
  switch (terminator.kind()) {
    case MirTerminatorKind::Return:
    case MirTerminatorKind::Unreachable:
      break;
    case MirTerminatorKind::Goto:
      visit(value.get<MirGotoTerminator>().target);
      break;
    case MirTerminatorKind::SwitchInt: {
      auto& branch = value.get<MirSwitchIntTerminator>();
      for (auto& arm : branch.arms) { visit(arm.target); }
      visit(branch.defaultTarget);
      break;
    }
    case MirTerminatorKind::Call:
      callTargets(value.get<MirCallTerminator>());
      break;
    case MirTerminatorKind::IndirectCall:
      callTargets(value.get<MirIndirectCallTerminator>());
      break;
    case MirTerminatorKind::CodePointerCall:
      callTargets(value.get<MirCodePointerCallTerminator>());
      break;
    case MirTerminatorKind::TaskSpawn:
      visit(value.get<MirTaskSpawnTerminator>().normalTarget);
      break;
    case MirTerminatorKind::TaskJoin:
      visit(value.get<MirTaskJoinTerminator>().normalTarget);
      break;
  }
}

MirFunction MirFnCtx::finish(identity::DefId owner, MirFunctionKind kind,
                             identity::DefinitionKind sourceDefinitionKind,
                             identity::SemanticTypeId resultType, ir::CompactSpan sourceSpan) {
  ZC_IREQUIRE(!currentBlock.isValid() && !emissionOrder.empty(),
              "MIR function must close every emitted block");
  auto reached = zc::heapArray<bool>(blocks.size());
  for (auto& item : reached) { item = false; }
  zc::Vector<MirBlockId> pending;
  pending.add(emissionOrder[0]);
  reached[emissionOrder[0].ordinal() - 1] = true;
  while (!pending.empty()) {
    const auto block = pending.back();
    pending.removeLast();
    auto& terminator = blocks[block.ordinal() - 1].terminator;
    ZC_IREQUIRE(terminator != zc::none, "reachable MIR block needs a terminator");
    visitTargets(ZC_ASSERT_NONNULL(terminator), [&](MirBlockId target) {
      ZC_IREQUIRE(target.isValid() && target.ordinal() <= blocks.size(),
                  "MIR terminator target must be reserved");
      if (!reached[target.ordinal() - 1]) {
        reached[target.ordinal() - 1] = true;
        pending.add(target);
      }
    });
  }

  // Publish in emission order so branch-local storage follows the statements
  // that create it even if the branch's destination was reserved earlier.
  auto published = zc::heapArray<MirBlockId>(blocks.size());
  uint32_t next = 1;
  for (auto id : emissionOrder) {
    if (reached[id.ordinal() - 1])
      published[id.ordinal() - 1] = ZC_ASSERT_NONNULL(MirBlockId::fromOrdinal(next++));
  }
  auto& entry = blocks[emissionOrder[0].ordinal() - 1];
  if (!activationStorage.empty()) {
    for (auto& statement : entry.statements) { activationStorage.add(zc::mv(statement)); }
    entry.statements = zc::mv(activationStorage);
  }
  zc::Vector<MirBasicBlock> built;
  for (auto id : emissionOrder) {
    if (!reached[id.ordinal() - 1]) continue;
    auto& block = blocks[id.ordinal() - 1];
    auto& terminator = ZC_ASSERT_NONNULL(block.terminator);
    visitTargets(terminator, [&](MirBlockId& target) { target = published[target.ordinal() - 1]; });
    built.add(MirBasicBlock{published[id.ordinal() - 1], block.sourceScope,
                            zc::mv(block.statements), zc::mv(terminator)});
  }
  return MirFunction{owner,      kind,           sourceDefinitionKind, resultType,
                     sourceSpan, zc::mv(scopes), zc::mv(locals),       zc::mv(built)};
}

}  // namespace detail
}  // namespace zomlang::compiler::mir
