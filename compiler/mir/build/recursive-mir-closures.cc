// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"

namespace zomlang::compiler::mir::detail {

using checker::checked::CaptureMode;

bool FunctionBuilder::enterClosureEnvironment() {
  ZC_IF_SOME(environment, declaration.ownedClosureEnvironment) {
    if (!closureBody || parameters.empty()) return false;
    const auto& pointer = parameters[0];
    auto source = project(localPlace(pointer.id, pointer.type),
                          MirProjection::dereference(pointer.type, environment));
    auto owned = storage(MirLocalKind::UserLocal, environment, declaration.sourceSpan);
    assign(owned.clone(), MirRvalue::takeClosureEnvironment(zc::mv(source)),
           MirInitializationKind::Initialize, declaration.sourceSpan);
    ownedClosureEnvironment = zc::mv(owned);
  }
  return true;
}

bool FunctionBuilder::closureEnvironment(const hir::HirClosureEnvironmentExpression& environment,
                                         MirPlace destination,
                                         MirInitializationKind initialization) {
  zc::Vector<MirOperand> elements(environment.captures.size());
  zc::Vector<CaptureMode> modes(environment.captures.size());
  for (const auto& capture : environment.captures) {
    auto source = place(capture.place);
    if (source == zc::none) return !fallsThrough;
    auto& target = ZC_ASSERT_NONNULL(source);
    if (target.resultType() != capture.type) return false;
    switch (capture.mode) {
      case CaptureMode::Copy:
        elements.add(MirOperand::copy(zc::mv(target)));
        break;
      case CaptureMode::Move:
        elements.add(MirOperand::move(zc::mv(target)));
        break;
      case CaptureMode::SharedReference:
      case CaptureMode::MutableReference: {
        const bool shared = capture.mode == CaptureMode::SharedReference;
        auto slot = storage(MirLocalKind::Temporary, capture.fieldType, environment.sourceSpan);
        if (!borrow(slot.clone(), zc::mv(target),
                    shared ? MirBorrowKind::Shared : MirBorrowKind::Mutable,
                    environment.sourceSpan)) {
          return false;
        }
        elements.add(shared ? MirOperand::copy(zc::mv(slot)) : MirOperand::move(zc::mv(slot)));
        break;
      }
    }
    modes.add(capture.mode);
  }
  closureEnvironmentLocals.insert(destination.local().ordinal());
  assign(zc::mv(destination),
         MirRvalue::closureEnvironment(environment.closure, zc::mv(elements), zc::mv(modes),
                                       environment.type),
         initialization, environment.sourceSpan);
  return true;
}

bool FunctionBuilder::closureCall(const hir::HirClosureCallExpression& call, MirPlace destination) {
  auto source = placeOrTemporary(call.environment, call.environmentType);
  if (source == zc::none) return !fallsThrough;
  auto& environment = ZC_ASSERT_NONNULL(source);
  if (environment.projections().size() != 0) return false;
  zc::Vector<MirOperand> explicitArguments;
  if (!appendArguments(explicitArguments, call.arguments)) return false;
  if (!fallsThrough) return true;

  // Taking the environment address after evaluating the arguments keeps the
  // temporary call borrow independent of argument-side evaluation.
  auto pointer = storage(MirLocalKind::Temporary, call.environmentPointerType, call.sourceSpan);
  if (!borrow(pointer.clone(), environment.clone(), MirBorrowKind::Mutable, call.sourceSpan)) {
    return false;
  }
  zc::Vector<MirOperand> arguments(explicitArguments.size() + 1);
  arguments.add(MirOperand::move(zc::mv(pointer)));
  for (auto& argument : explicitArguments) arguments.add(zc::mv(argument));

  auto effect = call.consumesEnvironment
                    ? MirCallEffect::consumeClosureEnvironment(environment.local())
                    : MirCallEffect::noActivation();
  prepareRepeatedDestination(destination, call.sourceSpan);
  const auto next = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::call(MirCallableIdentity::source(call.closure),
                                         zc::mv(arguments), zc::mv(effect), zc::mv(destination),
                                         next, zc::none, call.sourceSpan));
  ctx.selectBlock(next);
  return true;
}

bool FunctionBuilder::placeWrite(const hir::HirPlaceWriteStatement& write) {
  auto place = this->place(write.place);
  if (place == zc::none) return !fallsThrough;
  auto& destination = ZC_ASSERT_NONNULL(place);
  if (destination.resultType() != write.type) return false;
  ZC_IF_SOME(operation, module.primitiveBinaryOperations(write.value)) {
    if ((operation.isCompoundAssignmentDesugar || operation.isIncrementDesugar) &&
        operation.left == write.place) {
      auto left = read(destination.clone());
      if (left == zc::none) return false;
      return binary(operation, zc::mv(destination), MirInitializationKind::Overwrite,
                    write.sourceSpan, zc::mv(left));
    }
  }
  return into(write.value, zc::mv(destination), MirInitializationKind::Overwrite, write.valueSpan);
}

}  // namespace zomlang::compiler::mir::detail
