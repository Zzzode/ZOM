// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"

namespace zomlang::compiler::mir::detail {
namespace {

using hir::HirMatchPattern;
using hir::HirMatchPatternKind;

bool needsTest(const HirMatchPattern& pattern) {
  if (pattern.kind == HirMatchPatternKind::Literal || pattern.kind == HirMatchPatternKind::Enum) {
    return true;
  }
  for (const auto& child : pattern.children) {
    if (needsTest(child)) return true;
  }
  return false;
}

MirPlace patternField(const HirMatchPattern& parent, const HirMatchPattern& child,
                      const MirPlace& scrutinee) {
  if (parent.kind == HirMatchPatternKind::Struct) {
    return project(scrutinee, MirProjection::field(child.field, parent.type, child.type));
  }
  return project(scrutinee, MirProjection::positionalField(child.index, parent.type, child.type,
                                                           parent.variant));
}

bool distinctFields(const MirProjection& left, const MirProjection& right) {
  if (left.kind() == MirProjectionKind::Field && right.kind() == MirProjectionKind::Field) {
    return left.fieldValue().field != right.fieldValue().field;
  }
  if (left.kind() == MirProjectionKind::PositionalField &&
      right.kind() == MirProjectionKind::PositionalField) {
    const auto& leftField = left.positionalFieldValue();
    const auto& rightField = right.positionalFieldValue();
    return leftField.variant != rightField.variant || leftField.index != rightField.index;
  }
  return false;
}

bool placesOverlap(const MirPlace& left, const MirPlace& right) {
  if (left.local() != right.local()) return false;
  const auto shared = zc::min(left.projections().size(), right.projections().size());
  for (size_t index = 0; index < shared; ++index) {
    const auto& leftStep = left.projections()[index];
    const auto& rightStep = right.projections()[index];
    if (distinctFields(leftStep, rightStep)) return false;
    if (leftStep.kind() != rightStep.kind() || leftStep.kind() == MirProjectionKind::Index ||
        leftStep.kind() == MirProjectionKind::Dereference) {
      return true;
    }
  }
  return true;
}

}  // namespace

bool FunctionBuilder::guardedPlace(const MirPlace& place) const {
  for (const auto& alias : guardAliases) {
    if (placesOverlap(alias.value, place)) return true;
  }
  return false;
}

void FunctionBuilder::patternTests(const HirMatchPattern& pattern, const MirPlace& place,
                                   MirBlockId miss) {
  if (pattern.kind == HirMatchPatternKind::Literal || pattern.kind == HirMatchPatternKind::Enum) {
    auto discriminant = place.clone();
    if (pattern.kind == HirMatchPatternKind::Enum) {
      discriminant = storage(MirLocalKind::Temporary, pattern.tagType, pattern.sourceSpan);
      assign(discriminant.clone(), MirRvalue::discriminant(place.clone(), pattern.tagType),
             MirInitializationKind::Initialize, pattern.sourceSpan);
    }
    const auto success = ctx.reserveBlock(scope);
    zc::Vector<MirSwitchIntArm> cases;
    cases.add(MirSwitchIntArm{ZC_ASSERT_NONNULL(pattern.value).clone(), success});
    ctx.terminateBlock(MirTerminator::switchInt(MirOperand::copy(zc::mv(discriminant)),
                                                zc::mv(cases), miss, pattern.sourceSpan));
    ctx.selectBlock(success);
  }
  for (const auto& child : pattern.children) {
    patternTests(child, patternField(pattern, child, place), miss);
  }
}

void FunctionBuilder::patternBindings(const HirMatchPattern& pattern, const MirPlace& place,
                                      zc::Vector<PatternBinding>& result) {
  if (pattern.kind == HirMatchPatternKind::Binding) {
    result.add(PatternBinding{pattern.local, place.clone(), pattern.sourceSpan});
  }
  for (const auto& child : pattern.children) {
    patternBindings(child, patternField(pattern, child, place), result);
  }
}

bool FunctionBuilder::bindPattern(const PatternBinding& binding) {
  auto operand = read(binding.source.clone());
  if (operand == zc::none) return false;
  const auto type = binding.source.resultType();
  auto destination = storage(MirLocalKind::UserLocal, type, binding.span);
  const Local local{destination.local(), type, true};
  assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand))),
         MirInitializationKind::Initialize, binding.span);
  locals.upsert(binding.local.ordinal(), local);
  lexicalLocals.back().add(local);
  return true;
}

bool FunctionBuilder::matchArm(const hir::HirMatchArm& arm, const MirPlace& scrutinee,
                               MirBlockId miss, zc::Maybe<const MirPlace&> destination,
                               MirInitializationKind initialization, bool& guardCanFail) {
  const auto parent = scope;
  const auto source = arm.pattern.sourceSpan;
  scope = ctx.pushScope(parent, source);
  const auto entry = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::gotoTarget(entry, source));
  ctx.selectBlock(entry);
  lexicalLocals.add(zc::Vector<Local>{});
  zc::Vector<PatternBinding> bindings;
  patternBindings(arm.pattern, scrutinee, bindings);
  zc::Vector<size_t> deferred;

  if (arm.guard.isValid()) {
    for (size_t index = 0; index < bindings.size(); ++index) {
      const auto& binding = bindings[index];
      auto operand = read(binding.source.clone());
      if (operand == zc::none) return false;
      if (ZC_ASSERT_NONNULL(operand).kind() == MirOperandKind::Copy) {
        if (!bindPattern(binding)) return false;
      } else {
        deferred.add(index);
      }
    }
    // Ownership transfers on the success edge. The next arm retains the
    // source value when the guard was false.
    for (const auto index : deferred) {
      const auto& binding = bindings[index];
      guardAliases.insert(binding.local.ordinal(), binding.source.clone());
    }
    const bool cleanFailure = !lexicalLocals.back().empty();
    const auto success = ctx.reserveBlock(scope);
    const auto failure = cleanFailure ? ctx.reserveBlock(scope) : miss;
    const auto previousGuard = guardSpan;
    guardSpan = span(arm.guard);
    const bool guarded = branch(arm.guard, success, failure, span(arm.guard));
    guardSpan = previousGuard;
    for (const auto index : deferred) { guardAliases.erase(bindings[index].local.ordinal()); }
    if (!guarded) return false;
    guardCanFail = fallsThrough;
    if (guardCanFail) {
      if (cleanFailure) {
        ctx.selectBlock(failure);
        if (!cleanupLocals(lexicalLocals.size() - 1, source)) return false;
        ctx.terminateBlock(MirTerminator::gotoTarget(miss, source));
      }
      ctx.selectBlock(success);
    }
  } else {
    for (size_t index = 0; index < bindings.size(); ++index) { deferred.add(index); }
  }
  if (fallsThrough) {
    for (const auto index : deferred) {
      if (!bindPattern(bindings[index])) return false;
    }
    ZC_IF_SOME(place, destination) {
      if (!into(arm.body, place.clone(), initialization, span(arm.body))) return false;
    } else if (!statement(arm.body)) {
      return false;
    }
  }
  if (fallsThrough && !cleanupLocals(lexicalLocals.size() - 1, source)) return false;
  lexicalLocals.removeLast();
  scope = parent;
  return true;
}

bool FunctionBuilder::lowerMatch(HirNodeId scrutinee, SemanticTypeId scrutineeType,
                                 zc::ArrayPtr<const hir::HirMatchArm> arms, HirNodeId defaultArm,
                                 zc::Maybe<MirPlace> destination,
                                 MirInitializationKind initialization, CompactSpan source) {
  const bool isStatement = destination == zc::none;
  MirBlockId join;
  bool reachesJoin = false;
  if (isStatement) {
    join = ctx.reserveBlock(scope);
    ctx.pushLoopContext(LoopContext{join, {}, lexicalLocals.size(), unsafeRegions.size()});
  }
  const auto finishMatch = [&] {
    if (isStatement) {
      reachesJoin |= ctx.loopTarget(0).hasBreak;
      ctx.popLoopContext();
    }
    fallsThrough = reachesJoin;
    if (fallsThrough) ctx.selectBlock(join);
    return true;
  };
  auto evaluated = placeOrTemporary(scrutinee, scrutineeType);
  if (evaluated == zc::none) return !fallsThrough && finishMatch();
  const auto& place = ZC_ASSERT_NONNULL(evaluated);
  const auto finishArm = [&] {
    if (!fallsThrough) return;
    reachesJoin = true;
    if (!join.isValid()) join = ctx.reserveBlock(scope);
    ctx.terminateBlock(MirTerminator::gotoTarget(join, source));
  };
  bool hasNextArm = true;
  for (const auto& arm : arms) {
    const bool refutable = needsTest(arm.pattern);
    const auto miss = refutable || arm.guard.isValid() ? ctx.reserveBlock(scope) : MirBlockId{};
    if (refutable) patternTests(arm.pattern, place, miss);
    zc::Maybe<const MirPlace&> resultPlace;
    ZC_IF_SOME(result, destination) { resultPlace = result; }
    bool guardCanFail = false;
    if (!matchArm(arm, place, miss, resultPlace, initialization, guardCanFail)) return false;
    finishArm();
    hasNextArm = refutable || guardCanFail;
    if (!hasNextArm) break;
    ctx.selectBlock(miss);
    fallsThrough = true;
  }
  if (hasNextArm) {
    if (defaultArm.isValid()) {
      ZC_IF_SOME(place, destination) {
        if (!into(defaultArm, place.clone(), initialization, span(defaultArm))) return false;
      } else if (!statement(defaultArm)) {
        return false;
      }
      finishArm();
    } else {
      appendUnsafeExits(0);
      ctx.terminateBlock(MirTerminator::unreachable(source));
    }
  }
  return finishMatch();
}

}  // namespace zomlang::compiler::mir::detail
