// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"

namespace zomlang::compiler::mir::detail {
namespace {

MirOperand indexConstant(SemanticTypeId type, uint64_t value) {
  return MirOperand::constant(type, checker::checked::CanonicalConstValue::integer(
                                        checker::signature::CanonicalInteger::fromScalar(
                                            checker::signature::IntegerSign::NonNegative, value)));
}

}  // namespace

bool FunctionBuilder::forInBody(const hir::HirForInStatement& loop, const MirPlace& element,
                                MirBlockId next, MirBlockId exit, bool& hasBreak,
                                bool& hasContinue) {
  ctx.pushLoopContext(detail::LoopContext{exit, next, lexicalLocals.size(), unsafeRegions.size()});
  lexicalLocals.add(zc::Vector<Local>{});
  zc::Vector<PatternBinding> bindings;
  patternBindings(loop.pattern, element, bindings);
  for (const auto& binding : bindings) {
    if (!bindPattern(binding)) return false;
  }
  if (!statement(loop.body)) return false;
  if (fallsThrough && !loopJump(hir::HirLoopJumpKind::Continue, 0, loop.sourceSpan)) return false;
  const auto context = ctx.loopTarget(0);
  ctx.popLoopContext();
  lexicalLocals.removeLast();
  hasBreak |= context.hasBreak;
  hasContinue = context.hasContinue;
  return true;
}

bool FunctionBuilder::forInMoves(const hir::HirForInStatement& loop, const MirPlace& array,
                                 uint64_t length) {
  if (length > UINT32_MAX) return unsupported(loop.sourceSpan);
  const auto exit = ctx.reserveBlock(scope);
  const auto parent = scope;
  bool hasBreak = false;
  bool hasContinue = true;
  // Give every owned element a distinct move path. The position is static
  // and the forward edge cannot revisit an already consumed slot.
  for (uint32_t position = 0; position < length && hasContinue; ++position) {
    scope = ctx.pushScope(parent, loop.sourceSpan);
    const auto body = ctx.reserveBlock(scope);
    const auto next = position + 1 == length ? exit : ctx.reserveBlock(parent);
    ctx.terminateBlock(MirTerminator::gotoTarget(body, loop.sourceSpan));
    ctx.selectBlock(body);
    fallsThrough = true;
    const auto element =
        project(array, MirProjection::positionalField(position, loop.arrayType, loop.pattern.type));
    if (!forInBody(loop, element, next, exit, hasBreak, hasContinue)) return false;
    scope = parent;
    if (hasContinue && next != exit) ctx.selectBlock(next);
  }
  fallsThrough = hasBreak || hasContinue;
  if (fallsThrough) ctx.selectBlock(exit);
  return true;
}

bool FunctionBuilder::forIn(const hir::HirForInStatement& loop) {
  const auto data = typeData(loop.arrayType);
  if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::FixedArrayTypeData>()) {
    return false;
  }
  const auto& fixed = ZC_ASSERT_NONNULL(data).get<type::semantic::FixedArrayTypeData>();
  const auto source = loop.sourceSpan;
  auto array = storage(MirLocalKind::Temporary, loop.arrayType, source);
  if (!into(loop.collection, array.clone(), MirInitializationKind::Initialize,
            span(loop.collection))) {
    return false;
  }
  if (!fallsThrough || fixed.length == 0) return true;
  if (!proofs.prove(copyMarker, fixed.element).is<checker::marker::MarkerProofPositive>()) {
    return forInMoves(loop, array, fixed.length);
  }

  auto index = storage(MirLocalKind::Temporary, loop.indexType, source);
  assign(index.clone(), MirRvalue::use(indexConstant(loop.indexType, 0)),
         MirInitializationKind::Initialize, source);
  const auto parent = scope;
  const auto header = ctx.reserveBlock(parent);
  const auto bodyScope = ctx.pushScope(parent, source);
  const auto body = ctx.reserveBlock(bodyScope);
  const auto increment = ctx.reserveBlock(parent);
  const auto exit = ctx.reserveBlock(parent);
  ctx.terminateBlock(MirTerminator::gotoTarget(header, source));
  ctx.selectBlock(header);
  ++loopDepth;
  auto condition = storage(MirLocalKind::Temporary, loop.boolType, source);
  assign(condition.clone(),
         MirRvalue::comparison(MirComparisonOperator::Lt, MirOperand::copy(index.clone()),
                               indexConstant(loop.indexType, fixed.length), loop.boolType),
         MirInitializationKind::Initialize, source);
  switchBool(MirOperand::copy(zc::mv(condition)), body, exit, source);

  scope = bodyScope;
  ctx.selectBlock(body);
  const auto element =
      project(array, MirProjection::index(index.local(), loop.arrayType, fixed.element));
  bool hasBreak = false;
  bool hasContinue = false;
  if (!forInBody(loop, element, increment, exit, hasBreak, hasContinue)) return false;
  scope = parent;
  if (hasContinue) {
    ctx.selectBlock(increment);
    assign(index.clone(),
           MirRvalue::arithmetic(MirArithmeticOperator::Add, MirOperand::copy(index.clone()),
                                 indexConstant(loop.indexType, 1), loop.indexType),
           MirInitializationKind::Overwrite, source);
    ctx.terminateBlock(MirTerminator::gotoTarget(header, source));
  }
  --loopDepth;
  ctx.selectBlock(exit);
  fallsThrough = true;
  return true;
}

}  // namespace zomlang::compiler::mir::detail
