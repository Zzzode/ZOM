// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/built-mir-internal.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir::detail {
namespace {

using checker::checked::CaptureMode;

zc::Maybe<identity::SemanticTypeId> ownedEnvironment(const hir::VerifiedHirModule& hir,
                                                     identity::DefId definition) {
  for (const auto& function : hir.functions()) {
    if (function.definition == definition) return function.ownedClosureEnvironment;
  }
  return zc::none;
}

bool verifyConstruction(const MirClosureEnvironment& environment,
                        const hir::VerifiedHirModule& hir) {
  for (const auto& source : hir.closureEnvironments()) {
    if (source.closure != environment.closure) continue;
    if (source.type != environment.resultType ||
        source.captures.size() != environment.modes.size() ||
        environment.modes.size() != environment.elements.size())
      return false;
    for (size_t index = 0; index < source.captures.size(); ++index) {
      const auto mode = environment.modes[index];
      const auto& operand = environment.elements[index];
      const auto expectedUse = mode == CaptureMode::Move || mode == CaptureMode::MutableReference
                                   ? MirOperandKind::Move
                                   : MirOperandKind::Copy;
      if (mode != source.captures[index].mode || operand.kind() != expectedUse ||
          operand.place().resultType() != source.captures[index].fieldType) {
        return false;
      }
    }
    return true;
  }
  return false;
}

zc::Maybe<MirLocalId> borrowedEnvironment(const MirBasicBlock& block, const MirCallTerminator& call,
                                          identity::SemanticTypeId tuple) {
  if (call.unwindTarget != zc::none || call.arguments.empty()) return zc::none;
  const auto& pointer = call.arguments[0];
  if (pointer.kind() != MirOperandKind::Move || pointer.place().projections().size() != 0) {
    return zc::none;
  }
  const auto temporary = pointer.place().local();
  for (size_t index = block.statements.size(); index != 0; --index) {
    const auto& statement = block.statements[index - 1];
    if (statement.kind() == MirStatementKind::Deinitialize &&
        statement.deinitializeValue().destination.local() == call.destination.local()) {
      continue;
    }
    if (statement.kind() != MirStatementKind::BorrowCreation) return zc::none;
    const auto& borrow = statement.borrowCreationValue();
    if (borrow.kind == MirBorrowKind::Mutable && borrow.destination.local() == temporary &&
        borrow.destination.projections().size() == 0 && borrow.source.projections().size() == 0 &&
        borrow.source.resultType() == tuple) {
      return borrow.source.local();
    }
    return zc::none;
  }
  return zc::none;
}

}  // namespace

bool verifyClosureBoundaries(const MirFunction& function, const hir::VerifiedHirModule& hir) {
  const auto taken = ownedEnvironment(hir, function.owner);
  zc::HashMap<uint32_t, identity::DefId> localEnvironments;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != MirRvalueKind::ClosureEnvironment) continue;
      const auto& environment = assignment.value.closureEnvironmentValue();
      const auto destination = assignment.destination.local().ordinal();
      const auto previous = localEnvironments.find(destination);
      if (assignment.destination.projections().size() != 0 ||
          (previous != zc::none && ZC_ASSERT_NONNULL(previous) != environment.closure) ||
          !verifyConstruction(environment, hir)) {
        return false;
      }
      localEnvironments.upsert(destination, environment.closure);
    }
  }
  bool foundTake = false;
  for (const auto& block : function.blocks) {
    bool canTake = block.id.ordinal() == 1;
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::StorageLive) continue;
      if (statement.kind() == MirStatementKind::Assign) {
        const auto& value = statement.assignmentValue().value;
        if (value.kind() == MirRvalueKind::TakeClosureEnvironment) {
          const auto& source = value.takeClosureEnvironmentValue().source;
          if (taken == zc::none || !canTake || foundTake || function.locals.empty() ||
              function.sourceDefinitionKind != identity::DefinitionKind::Closure ||
              function.locals[0].kind != MirLocalKind::Parameter ||
              source.local() != function.locals[0].id || source.projections().size() != 1 ||
              source.projections()[0].kind() != MirProjectionKind::Dereference ||
              source.resultType() != ZC_ASSERT_NONNULL(taken)) {
            return false;
          }
          foundTake = true;
        }
      }
      canTake = false;
    }
    if (block.terminator.kind() != MirTerminatorKind::Call) continue;
    const auto& call = block.terminator.callValue();
    bool hasEnvironment = false;
    for (const auto& environment : hir.closureEnvironments()) {
      if (!call.callee.isSourceFor(environment.closure)) continue;
      const auto local = borrowedEnvironment(block, call, environment.type);
      if (local == zc::none) return false;
      const auto construction = localEnvironments.find(ZC_ASSERT_NONNULL(local).ordinal());
      if (construction == zc::none || ZC_ASSERT_NONNULL(construction) != environment.closure) {
        return false;
      }
      const auto transfer = call.effect.consumedClosureEnvironment();
      const bool consumes = ownedEnvironment(hir, environment.closure) != zc::none;
      if (consumes ? transfer != local : transfer != zc::none) return false;
      hasEnvironment = true;
      break;
    }
    if (!hasEnvironment && call.effect.consumedClosureEnvironment() != zc::none) return false;
  }
  return foundTake == (taken != zc::none);
}

}  // namespace zomlang::compiler::mir::detail
