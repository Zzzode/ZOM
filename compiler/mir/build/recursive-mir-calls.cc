// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/call-identity.h"
#include "compiler/mir/build/recursive-mir-internal.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::mir::detail {

using checker::checked::CanonicalConstValue;

bool FunctionBuilder::appendArguments(zc::Vector<MirOperand>& operands,
                                      zc::ArrayPtr<const hir::HirDirectCallArgument> arguments) {
  size_t lastEffectful = arguments.size();
  while (lastEffectful != 0) {
    const auto expression = arguments[lastEffectful - 1].expression;
    ZC_IF_SOME(node, expression) {
      if (hasEvaluationEffects(node)) break;
    }
    --lastEffectful;
  }
  for (size_t index = 0; index < arguments.size(); ++index) {
    const auto& arg = arguments[index];
    ZC_IF_SOME(expression, arg.expression) {
      auto value = operand(expression, arg.type);
      if (value == zc::none) return !fallsThrough;
      // An explicit borrow already initialized a distinct temporary. The loan
      // must remain attached to that slot until the call consumes it.
      if (index + 1 < lastEffectful && module.borrows(expression) == zc::none) {
        value = capture(zc::mv(ZC_ASSERT_NONNULL(value)), arg.type, arg.sourceSpan);
        if (value == zc::none) return false;
      }
      operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
      continue;
    }
    if (arg.value != zc::none && arg.comparisonOperation == zc::none) {
      operands.add(MirOperand::constant(arg.type, ZC_ASSERT_NONNULL(arg.value).clone()));
      continue;
    }
    zc::Maybe<Local> local;
    ZC_IF_SOME(id, arg.local) { local = locals.find(id.ordinal()); }
    ZC_IF_SOME(key, arg.parameter) { local = parameter(key); }
    ZC_IF_SOME(source, local) {
      auto target = localPlace(source.id, source.type);
      const auto operandType =
          arg.comparisonOperandType.isValid() ? arg.comparisonOperandType : arg.type;
      ZC_IF_SOME(member, arg.field) { target = field(target, member, operandType); }
      auto value = read(zc::mv(target));
      if (value == zc::none) return false;
      ZC_IF_SOME(operation, arg.comparisonOperation) {
        const auto op = comparisonOperatorFor(operation);
        if (op == zc::none || arg.value == zc::none || !arg.comparisonOperandType.isValid())
          return unsupported(arg.sourceSpan);
        auto temp = storage(MirLocalKind::Temporary, arg.type, arg.sourceSpan);
        assign(
            temp.clone(),
            MirRvalue::comparison(
                ZC_ASSERT_NONNULL(op), zc::mv(ZC_ASSERT_NONNULL(value)),
                MirOperand::constant(operandType, ZC_ASSERT_NONNULL(arg.value).clone()), arg.type),
            MirInitializationKind::Initialize, arg.sourceSpan);
        value = read(zc::mv(temp));
        if (value == zc::none) return false;
      }
      operands.add(zc::mv(ZC_ASSERT_NONNULL(value)));
    } else {
      return false;
    }
  }
  return true;
}

bool FunctionBuilder::directCall(const hir::HirDirectCallExpression& call, MirPlace destination) {
  auto callee = callIdentityFor(call, identities);
  zc::Vector<MirOperand> arguments;
  if (callee == zc::none || !appendArguments(arguments, call.arguments)) return false;
  if (!fallsThrough) return true;
  prepareRepeatedDestination(destination, call.sourceSpan);
  const auto next = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::call(zc::mv(ZC_ASSERT_NONNULL(callee)), zc::mv(arguments),
                                         MirCallEffect::noActivation(), zc::mv(destination), next,
                                         zc::none, call.sourceSpan));
  ctx.selectBlock(next);
  return true;
}

bool FunctionBuilder::receiverCall(const hir::HirReceiverCallExpression& call,
                                   MirPlace destination) {
  using checker::checked::ReceiverAdjustmentStep;
  zc::Maybe<MirPlace> source;
  if (call.receiver.isValid()) {
    ZC_IF_SOME(upcast, module.dynUpcasts(call.receiver)) {
      auto temporary = storage(MirLocalKind::Temporary, upcast.type, upcast.sourceSpan);
      if (!into(call.receiver, temporary.clone(), MirInitializationKind::Initialize,
                upcast.sourceSpan))
        return false;
      if (!fallsThrough) return true;
      source = zc::mv(temporary);
    } else {
      source = place(call.receiver);
      if (!fallsThrough) return true;
      if (source == zc::none) {
        auto temporary = storage(MirLocalKind::Temporary, call.receiverSourceType, call.sourceSpan);
        if (!into(call.receiver, temporary.clone(), MirInitializationKind::Initialize,
                  span(call.receiver)))
          return false;
        if (!fallsThrough) return true;
        source = zc::mv(temporary);
      }
    }
  } else if (declaration.receiver != zc::none && !parameters.empty()) {
    source = localPlace(parameters[0].id, parameters[0].type);
  }
  if (source == zc::none) return false;
  auto receiver = zc::mv(ZC_ASSERT_NONNULL(source));
  auto effect = MirCallEffect::noActivation();
  zc::Maybe<MirOperand> adjusted;
  for (auto step : call.receiverAdjustments) {
    switch (step) {
      case ReceiverAdjustmentStep::DereferenceShared:
      case ReceiverAdjustmentStep::DereferenceMutable: {
        const auto data = typeData(receiver.resultType());
        if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::ReferenceTypeData>())
          return false;
        const auto referent =
            ZC_ASSERT_NONNULL(data).get<type::semantic::ReferenceTypeData>().referent;
        receiver = project(receiver, MirProjection::dereference(receiver.resultType(), referent));
        break;
      }
      case ReceiverAdjustmentStep::CopyValue:
        adjusted = MirOperand::copy(receiver.clone());
        break;
      case ReceiverAdjustmentStep::MoveValue:
        adjusted = MirOperand::move(receiver.clone());
        break;
      case ReceiverAdjustmentStep::BorrowShared:
      case ReceiverAdjustmentStep::BorrowMutable:
      case ReceiverAdjustmentStep::ReborrowShared:
      case ReceiverAdjustmentStep::ReborrowMutable: {
        const bool isMutable = step == ReceiverAdjustmentStep::BorrowMutable ||
                               step == ReceiverAdjustmentStep::ReborrowMutable;
        const bool isReborrow = step == ReceiverAdjustmentStep::ReborrowShared ||
                                step == ReceiverAdjustmentStep::ReborrowMutable;
        if (isMutable && (call.receiverAdjustments.size() != 1 || isReborrow)) {
          return unsupported(call.sourceSpan);
        }
        if (isReborrow && !isMutable && receiver.resultType() == call.receiverType) {
          adjusted = read(receiver.clone());
          break;
        }
        auto temporary = storage(MirLocalKind::Temporary, call.receiverType, call.sourceSpan);
        if (isReborrow) {
          const auto data = typeData(receiver.resultType());
          if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::ReferenceTypeData>())
            return false;
          const auto referent =
              ZC_ASSERT_NONNULL(data).get<type::semantic::ReferenceTypeData>().referent;
          receiver = project(receiver, MirProjection::dereference(receiver.resultType(), referent));
        }
        borrow(temporary.clone(), receiver.clone(),
               isMutable ? MirBorrowKind::Mutable : MirBorrowKind::Shared, call.sourceSpan);
        if (isMutable) effect = MirCallEffect::activateMutableReceiver(temporary.local());
        adjusted = read(zc::mv(temporary));
        break;
      }
    }
  }
  if (adjusted == zc::none) adjusted = read(zc::mv(receiver));
  if (adjusted == zc::none) return false;
  zc::Vector<MirOperand> arguments;
  if (call.interface == zc::none) arguments.add(zc::mv(ZC_ASSERT_NONNULL(adjusted)));
  const auto receiverBlock = ctx.openBlock();
  if (!appendArguments(arguments, call.arguments)) return false;
  if (!fallsThrough) return true;
  if (effect.activatedMutableReceiver() != zc::none && ctx.openBlock() != receiverBlock) {
    // The ownership overlay proves an activated receiver's borrow in its call block.
    return unsupported(call.sourceSpan);
  }
  prepareRepeatedDestination(destination, call.sourceSpan);
  const auto next = ctx.reserveBlock(scope);
  ZC_IF_SOME(interface, call.interface) {
    ctx.terminateBlock(MirTerminator::indirectCall(
        interface, call.callee, zc::mv(ZC_ASSERT_NONNULL(adjusted)), zc::mv(arguments),
        zc::mv(effect), zc::mv(destination), next, zc::none, call.sourceSpan));
  } else {
    ctx.terminateBlock(MirTerminator::call(MirCallableIdentity::source(call.callee),
                                           zc::mv(arguments), zc::mv(effect), zc::mv(destination),
                                           next, zc::none, call.sourceSpan));
  }
  ctx.selectBlock(next);
  return true;
}

bool FunctionBuilder::indirectCall(const hir::HirIndirectCallExpression& call,
                                   MirPlace destination) {
  auto callee = operand(call.function);
  if (callee == zc::none) return !fallsThrough;
  return codePointerCall(zc::mv(ZC_ASSERT_NONNULL(callee)), call.arguments, zc::mv(destination),
                         call.sourceSpan);
}

bool FunctionBuilder::functionValueCall(const hir::HirFunctionValueCallExpression& call,
                                        MirPlace destination) {
  auto callee = operand(call.function, call.functionType);
  if (callee == zc::none) return !fallsThrough;
  for (const auto& argument : call.arguments) {
    ZC_IF_SOME(expression, argument.expression) {
      if (hasEvaluationEffects(expression)) {
        callee = capture(zc::mv(ZC_ASSERT_NONNULL(callee)), call.functionType, span(call.function));
        if (callee == zc::none) return false;
        break;
      }
    }
  }
  return codePointerCall(zc::mv(ZC_ASSERT_NONNULL(callee)), call.arguments.asPtr(),
                         zc::mv(destination), call.sourceSpan);
}

bool FunctionBuilder::codePointerCall(
    MirOperand callee, zc::ArrayPtr<const hir::HirDirectCallArgument> sourceArguments,
    MirPlace destination, CompactSpan source) {
  zc::Vector<MirOperand> arguments;
  if (!appendArguments(arguments, sourceArguments)) return false;
  if (!fallsThrough) return true;
  prepareRepeatedDestination(destination, source);
  const auto next = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::codePointerCall(zc::mv(callee), zc::mv(arguments),
                                                    MirCallEffect::noActivation(),
                                                    zc::mv(destination), next, zc::none, source));
  ctx.selectBlock(next);
  return true;
}

bool FunctionBuilder::unwrap(const hir::HirReturnStatement& value) {
  const auto tagType = declaration.errorUnwrapTagType;
  const auto predicateType = declaration.errorUnwrapBoolType;
  if (tagType == zc::none || predicateType == zc::none) return false;
  auto result = operand(value.value);
  if (result == zc::none) return !fallsThrough;
  auto& carrier = ZC_ASSERT_NONNULL(result);
  if (carrier.kind() == MirOperandKind::Constant) return false;
  auto tag = storage(MirLocalKind::Temporary, ZC_ASSERT_NONNULL(tagType), value.sourceSpan);
  assign(tag.clone(), MirRvalue::discriminant(carrier.place().clone(), ZC_ASSERT_NONNULL(tagType)),
         MirInitializationKind::Initialize, value.sourceSpan);
  auto predicate =
      storage(MirLocalKind::Temporary, ZC_ASSERT_NONNULL(predicateType), value.sourceSpan);
  auto tagValue = read(zc::mv(tag));
  if (tagValue == zc::none) return false;
  auto zero = CanonicalConstValue::integer(checker::signature::CanonicalInteger{
      checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
  assign(predicate.clone(),
         MirRvalue::comparison(MirComparisonOperator::Eq, zc::mv(ZC_ASSERT_NONNULL(tagValue)),
                               MirOperand::constant(ZC_ASSERT_NONNULL(tagType), zc::mv(zero)),
                               ZC_ASSERT_NONNULL(predicateType)),
         MirInitializationKind::Initialize, value.sourceSpan);
  auto discriminant = read(zc::mv(predicate));
  if (discriminant == zc::none) return false;
  const auto trap = ctx.reserveBlock(scope);
  const auto success = ctx.reserveBlock(scope);
  switchBool(zc::mv(ZC_ASSERT_NONNULL(discriminant)), success, trap, value.sourceSpan);
  ctx.selectBlock(trap);
  appendUnsafeExits(0);
  ctx.terminateBlock(MirTerminator::unreachable(value.sourceSpan));
  ctx.selectBlock(success);
  auto payload = storage(MirLocalKind::FunctionResult, value.resultType, value.sourceSpan);
  assign(payload.clone(), MirRvalue::extractField(zc::mv(carrier), 1, value.resultType),
         MirInitializationKind::Initialize, value.sourceSpan);
  auto extracted = read(zc::mv(payload));
  if (extracted == zc::none) return false;
  if (!cleanupLocals(0, value.sourceSpan)) return false;
  appendUnsafeExits(0);
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(extracted)), value.sourceSpan));
  fallsThrough = false;
  return true;
}

}  // namespace zomlang::compiler::mir::detail
