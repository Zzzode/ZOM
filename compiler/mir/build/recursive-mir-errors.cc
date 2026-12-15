// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::mir::detail {

using checker::checked::CanonicalConstValue;
using checker::signature::CanonicalInteger;
using checker::signature::IntegerSign;
using type::semantic::ErrorUnionShape;

namespace {

CanonicalConstValue tagConstant(uint32_t tag) {
  return CanonicalConstValue::integer(CanonicalInteger::fromScalar(IntegerSign::NonNegative, tag));
}

}  // namespace

zc::Maybe<ErrorUnionShape> FunctionBuilder::declarationShape() const {
  if (declaration.successType == zc::none || declaration.raisesType == zc::none) return zc::none;
  return type::semantic::flattenErrorUnionShape(types, ZC_ASSERT_NONNULL(declaration.successType),
                                                ZC_ASSERT_NONNULL(declaration.raisesType));
}

bool FunctionBuilder::raiseDestination(identity::SemanticTypeId residual, MirPlace carrier,
                                       CompactSpan span) {
  const auto destinationShape = declarationShape();
  if (destinationShape == zc::none) return unsupported(span);
  const auto destinationTag = ZC_ASSERT_NONNULL(destinationShape).tagFor(residual);
  if (destinationTag == zc::none || ZC_ASSERT_NONNULL(destinationTag) > 255) {
    return unsupported(span);
  }
  auto payload = storage(MirLocalKind::Temporary, residual, span);
  assign(payload.clone(), MirRvalue::extractField(MirOperand::move(zc::mv(carrier)), 1, residual),
         MirInitializationKind::Initialize, span);
  auto extracted = read(zc::mv(payload));
  if (extracted == zc::none) return false;
  auto result = storage(MirLocalKind::FunctionResult, declaration.resultType, span);
  assign(result.clone(),
         MirRvalue::errorUnion(declaration.resultType, ZC_ASSERT_NONNULL(destinationShape).success,
                               residual, static_cast<uint8_t>(ZC_ASSERT_NONNULL(destinationTag)),
                               zc::mv(ZC_ASSERT_NONNULL(extracted))),
         MirInitializationKind::Initialize, span);
  auto returned = read(zc::mv(result));
  if (returned == zc::none) return false;
  cleanupLocals(0, span);
  appendUnsafeExits(0);
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returned)), span));
  fallsThrough = false;
  return true;
}

bool FunctionBuilder::errorOperator(const hir::HirErrorOperatorExpression& value,
                                    MirPlace destination, MirInitializationKind initialization,
                                    CompactSpan source) {
  auto carrier = storage(MirLocalKind::Temporary, value.operandType, value.sourceSpan);
  if (!into(value.operand, carrier.clone(), MirInitializationKind::Initialize, value.sourceSpan)) {
    return false;
  }
  if (!fallsThrough) return true;

  auto tag = storage(MirLocalKind::Temporary, value.tagType, value.sourceSpan);
  assign(tag.clone(), MirRvalue::discriminant(carrier.clone(), value.tagType),
         MirInitializationKind::Initialize, value.sourceSpan);
  auto tagValue = read(tag.clone());
  if (tagValue == zc::none) return false;
  auto predicate = storage(MirLocalKind::Temporary, value.predicateType, value.sourceSpan);
  assign(predicate.clone(),
         MirRvalue::comparison(MirComparisonOperator::Eq, zc::mv(ZC_ASSERT_NONNULL(tagValue)),
                               MirOperand::constant(value.tagType, tagConstant(0)),
                               value.predicateType),
         MirInitializationKind::Initialize, value.sourceSpan);
  auto isSuccess = read(zc::mv(predicate));
  if (isSuccess == zc::none) return false;

  const auto successBlock = ctx.reserveBlock(scope);
  const auto errorBlock = ctx.reserveBlock(scope);
  const auto join = ctx.reserveBlock(scope);
  switchBool(zc::mv(ZC_ASSERT_NONNULL(isSuccess)), successBlock, errorBlock, value.sourceSpan);

  // Success: extract the tag-zero payload and continue in the destination.
  ctx.selectBlock(successBlock);
  fallsThrough = true;
  assign(destination.clone(),
         MirRvalue::extractField(MirOperand::move(carrier.clone()), 1, value.type), initialization,
         source);
  if (fallsThrough) ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));

  // Error: propagate the residual or panic, depending on the operator.
  ctx.selectBlock(errorBlock);
  fallsThrough = true;
  if (value.kind == checker::checked::ErrorOperatorKind::ForcedUnwrap) {
    // RFC 0006: the `!!` error edge calls the runtime `__zom_panic` entry with
    // the operator's validated source span and then terminates. The dedicated
    // kind keeps the panic fact in the canonical record instead of hiding it
    // in a bare trap.
    appendUnsafeExits(0);
    ctx.terminateBlock(MirTerminator::forcedUnwrapPanic(value.sourceSpan));
  } else {
    const auto sourceShape =
        type::semantic::errorUnionShapeOfType(types, value.operandType, value.type);
    if (sourceShape == zc::none) return unsupported(value.sourceSpan);
    const auto destinationShape = declarationShape();
    if (destinationShape == zc::none) return unsupported(value.sourceSpan);
    for (const auto& residual : ZC_ASSERT_NONNULL(sourceShape).residuals) {
      if (ZC_ASSERT_NONNULL(destinationShape).tagFor(residual.type) == zc::none) {
        return unsupported(value.sourceSpan);
      }
    }
    if (ZC_ASSERT_NONNULL(sourceShape).residuals.size() == 1) {
      const auto& residual = ZC_ASSERT_NONNULL(sourceShape).residuals[0];
      if (!raiseDestination(residual.type, carrier.clone(), value.sourceSpan)) { return false; }
    } else {
      // The active source tag selects one residual alternative; each arm
      // remaps it onto the enclosing canonical tag.
      zc::Vector<MirSwitchIntArm> arms;
      zc::Vector<MirBlockId> armBlocks;
      for (const auto& residual : ZC_ASSERT_NONNULL(sourceShape).residuals) {
        const auto armBlock = ctx.reserveBlock(scope);
        arms.add(MirSwitchIntArm{tagConstant(residual.tag), armBlock});
        armBlocks.add(armBlock);
      }
      const auto fallback = ctx.reserveBlock(scope);
      auto tagOperand = read(tag.clone());
      if (tagOperand == zc::none) return false;
      ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(tagOperand)),
                                                  zc::mv(arms), fallback, value.sourceSpan));
      const auto& residuals = ZC_ASSERT_NONNULL(sourceShape).residuals;
      for (size_t index = 0; index < residuals.size(); ++index) {
        ctx.selectBlock(armBlocks[index]);
        fallsThrough = true;
        if (!raiseDestination(residuals[index].type, carrier.clone(), value.sourceSpan)) {
          return false;
        }
      }
      ctx.selectBlock(fallback);
      fallsThrough = true;
      ctx.terminateBlock(MirTerminator::unreachable(value.sourceSpan));
    }
  }
  fallsThrough = true;
  ctx.selectBlock(join);
  return true;
}

bool FunctionBuilder::errorUnionConstruction(const hir::HirErrorUnionConstructionExpression& value,
                                             MirPlace destination,
                                             MirInitializationKind initialization,
                                             CompactSpan source) {
  if (value.valueType == value.type) {
    return into(value.value, zc::mv(destination), initialization, source);
  }
  if (value.valueType == value.successType) {
    auto payload = operand(value.value, value.successType);
    if (payload == zc::none) return !fallsThrough;
    assign(zc::mv(destination),
           MirRvalue::errorUnion(value.type, value.successType, value.residualType, 0,
                                 zc::mv(ZC_ASSERT_NONNULL(payload))),
           initialization, source);
    return true;
  }
  const auto destinationShape =
      type::semantic::errorUnionShapeOfType(types, value.type, value.successType);
  if (destinationShape == zc::none) return unsupported(source);
  const auto directTag = ZC_ASSERT_NONNULL(destinationShape).tagFor(value.valueType);
  if (directTag != zc::none) {
    if (ZC_ASSERT_NONNULL(directTag) > 255) return unsupported(source);
    auto payload = operand(value.value, value.valueType);
    if (payload == zc::none) return !fallsThrough;
    assign(zc::mv(destination),
           MirRvalue::errorUnion(value.type, value.successType, value.valueType,
                                 static_cast<uint8_t>(ZC_ASSERT_NONNULL(directTag)),
                                 zc::mv(ZC_ASSERT_NONNULL(payload))),
           initialization, source);
    return true;
  }
  // A subset error union widens: the tag-zero success and every active
  // residual alternative are remapped onto the enclosing canonical tags.
  const auto sourceShape =
      type::semantic::errorUnionShapeOfType(types, value.valueType, value.successType);
  if (sourceShape == zc::none) return unsupported(source);
  for (const auto& residual : ZC_ASSERT_NONNULL(sourceShape).residuals) {
    if (ZC_ASSERT_NONNULL(destinationShape).tagFor(residual.type) == zc::none) {
      return unsupported(source);
    }
  }
  auto carrier = storage(MirLocalKind::Temporary, value.valueType, source);
  if (!into(value.value, carrier.clone(), MirInitializationKind::Initialize, source)) return false;
  if (!fallsThrough) return true;
  auto tag = storage(MirLocalKind::Temporary, value.tagType, source);
  assign(tag.clone(), MirRvalue::discriminant(carrier.clone(), value.tagType),
         MirInitializationKind::Initialize, source);
  auto tagValue = read(tag.clone());
  if (tagValue == zc::none) return false;
  auto predicate = storage(MirLocalKind::Temporary, value.predicateType, source);
  assign(predicate.clone(),
         MirRvalue::comparison(MirComparisonOperator::Eq, zc::mv(ZC_ASSERT_NONNULL(tagValue)),
                               MirOperand::constant(value.tagType, tagConstant(0)),
                               value.predicateType),
         MirInitializationKind::Initialize, source);
  auto isSuccess = read(zc::mv(predicate));
  if (isSuccess == zc::none) return false;

  const auto successBlock = ctx.reserveBlock(scope);
  const auto errorBlock = ctx.reserveBlock(scope);
  const auto join = ctx.reserveBlock(scope);
  switchBool(zc::mv(ZC_ASSERT_NONNULL(isSuccess)), successBlock, errorBlock, source);

  ctx.selectBlock(successBlock);
  fallsThrough = true;
  auto successPayload = storage(MirLocalKind::Temporary, value.successType, source);
  assign(successPayload.clone(),
         MirRvalue::extractField(MirOperand::move(carrier.clone()), 1, value.successType),
         MirInitializationKind::Initialize, source);
  auto successValue = read(zc::mv(successPayload));
  if (successValue == zc::none) return false;
  assign(destination.clone(),
         MirRvalue::errorUnion(value.type, value.successType, value.residualType, 0,
                               zc::mv(ZC_ASSERT_NONNULL(successValue))),
         initialization, source);
  if (fallsThrough) ctx.terminateBlock(MirTerminator::gotoTarget(join, source));

  ctx.selectBlock(errorBlock);
  fallsThrough = true;
  {
    zc::Vector<MirSwitchIntArm> arms;
    zc::Vector<MirBlockId> armBlocks;
    for (const auto& residual : ZC_ASSERT_NONNULL(sourceShape).residuals) {
      const auto armBlock = ctx.reserveBlock(scope);
      arms.add(MirSwitchIntArm{tagConstant(residual.tag), armBlock});
      armBlocks.add(armBlock);
    }
    const auto fallback = ctx.reserveBlock(scope);
    auto tagOperand = read(tag.clone());
    if (tagOperand == zc::none) return false;
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(tagOperand)), zc::mv(arms),
                                                fallback, source));
    const auto& residuals = ZC_ASSERT_NONNULL(sourceShape).residuals;
    for (size_t index = 0; index < residuals.size(); ++index) {
      ctx.selectBlock(armBlocks[index]);
      fallsThrough = true;
      auto payload = storage(MirLocalKind::Temporary, residuals[index].type, source);
      assign(payload.clone(),
             MirRvalue::extractField(MirOperand::move(carrier.clone()), 1, residuals[index].type),
             MirInitializationKind::Initialize, source);
      auto extracted = read(zc::mv(payload));
      if (extracted == zc::none) return false;
      const auto destinationTag = ZC_ASSERT_NONNULL(destinationShape).tagFor(residuals[index].type);
      if (destinationTag == zc::none || ZC_ASSERT_NONNULL(destinationTag) > 255) {
        return unsupported(source);
      }
      assign(destination.clone(),
             MirRvalue::errorUnion(value.type, value.successType, residuals[index].type,
                                   static_cast<uint8_t>(ZC_ASSERT_NONNULL(destinationTag)),
                                   zc::mv(ZC_ASSERT_NONNULL(extracted))),
             initialization, source);
      if (fallsThrough) ctx.terminateBlock(MirTerminator::gotoTarget(join, source));
    }
    ctx.selectBlock(fallback);
    fallsThrough = true;
    ctx.terminateBlock(MirTerminator::unreachable(source));
  }
  fallsThrough = true;
  ctx.selectBlock(join);
  return true;
}

}  // namespace zomlang::compiler::mir::detail
