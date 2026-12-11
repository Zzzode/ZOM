// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::mir {
namespace detail {

using checker::checked::CanonicalConstValue;
using hir::HirNodeId;
using hir::HirNodeKind;
using identity::SemanticTypeId;
using ir::CompactSpan;

zc::Maybe<MirComparisonOperator> comparisonOperatorFor(
    checker::PrimitiveOperation operation) noexcept {
  switch (operation) {
    case checker::PrimitiveOperation::Eq:
      return MirComparisonOperator::Eq;
    case checker::PrimitiveOperation::Ne:
      return MirComparisonOperator::Ne;
    case checker::PrimitiveOperation::Lt:
      return MirComparisonOperator::Lt;
    case checker::PrimitiveOperation::Le:
      return MirComparisonOperator::Le;
    case checker::PrimitiveOperation::Gt:
      return MirComparisonOperator::Gt;
    case checker::PrimitiveOperation::Ge:
      return MirComparisonOperator::Ge;
    default:
      return zc::none;
  }
}

zc::Maybe<MirArithmeticOperator> arithmeticOperatorFor(
    checker::PrimitiveOperation operation) noexcept {
  switch (operation) {
    case checker::PrimitiveOperation::Add:
      return MirArithmeticOperator::Add;
    case checker::PrimitiveOperation::Sub:
      return MirArithmeticOperator::Sub;
    case checker::PrimitiveOperation::Mul:
      return MirArithmeticOperator::Mul;
    case checker::PrimitiveOperation::Div:
      return MirArithmeticOperator::Div;
    case checker::PrimitiveOperation::Rem:
      return MirArithmeticOperator::Rem;
    case checker::PrimitiveOperation::Pow:
      return MirArithmeticOperator::Pow;
    case checker::PrimitiveOperation::Shl:
      return MirArithmeticOperator::Shl;
    case checker::PrimitiveOperation::Shr:
      return MirArithmeticOperator::Shr;
    case checker::PrimitiveOperation::UShr:
      return MirArithmeticOperator::UShr;
    case checker::PrimitiveOperation::BitAnd:
      return MirArithmeticOperator::BitAnd;
    case checker::PrimitiveOperation::BitOr:
      return MirArithmeticOperator::BitOr;
    case checker::PrimitiveOperation::BitXor:
      return MirArithmeticOperator::BitXor;
    default:
      return zc::none;
  }
}

RecursiveMirResult FunctionBuilder::build() {
  const auto body = module.blocks(declaration.body);
  const auto owner = identities.definition(declaration.definition);
  if (body == zc::none || owner == zc::none) return InvalidHirInput{};
  closureBody = ZC_ASSERT_NONNULL(owner).record().kind() == identity::DefinitionKind::Closure;
  scope = ctx.pushRootScope(declaration.sourceSpan);

  const auto declareParameter = [&](const hir::HirParameter& source) {
    parameters.add(
        Local{ctx.declareLocal(MirLocalKind::Parameter, source.type, scope, source.sourceSpan),
              source.type});
  };
  ZC_IF_SOME(receiver, declaration.receiver) { declareParameter(receiver); }
  for (const auto& param : declaration.parameters) { declareParameter(param); }

  ctx.selectBlock(ctx.reserveBlock(scope));
  if (!enterClosureEnvironment()) return failure();
  if (!statementList(ZC_ASSERT_NONNULL(body).statements)) return failure();
  if (fallsThrough) {
    const auto resultType = typeData(declaration.resultType);
    if (resultType == zc::none ||
        ZC_ASSERT_NONNULL(resultType).primitiveKind() != type::semantic::PrimitiveKind::Unit) {
      return UnsupportedHirConstruct{declaration.sourceSpan};
    }
    ctx.terminateBlock(MirTerminator::returnVoid(declaration.sourceSpan));
  }
  return ctx.finish(declaration.definition, MirFunctionKind::Function,
                    ZC_ASSERT_NONNULL(owner).record().kind(), declaration.resultType,
                    declaration.sourceSpan);
}

CompactSpan FunctionBuilder::span(HirNodeId node) const {
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
#define ZOM_HIR_NODE(kind, record, accessor) \
  case HirNodeKind::kind:                    \
    return ZC_ASSERT_NONNULL(module.accessor(node)).sourceSpan;
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE
    case HirNodeKind::Invalid:
      return declaration.sourceSpan;
  }
  ZC_UNREACHABLE
}

MirPlace FunctionBuilder::storage(MirLocalKind kind, SemanticTypeId type, CompactSpan span) {
  const auto id = ctx.declareLocal(kind, type, scope, span);
  if (loopDepth == 0 || (kind == MirLocalKind::UserLocal && !lexicalLocals.empty())) {
    ctx.appendStatement(MirStatement::storageLive(id, span));
  } else {
    // A loop can execute the same HIR node repeatedly. Its slots have
    // function activation storage while each evaluation produces a value.
    ctx.reserveActivationStorage(id, span);
    repeatedLocals.insert(id.ordinal());
  }
  return localPlace(id, type);
}

void FunctionBuilder::prepareRepeatedDestination(const MirPlace& destination, CompactSpan span) {
  if (repeatedLocals.contains(destination.local().ordinal())) {
    ctx.appendStatement(MirStatement::deinitialize(destination.clone(), span));
  }
}

bool FunctionBuilder::unsupported(CompactSpan span) {
  unsupportedSpan = span;
  return false;
}

RecursiveMirResult FunctionBuilder::failure() const {
  ZC_IF_SOME(span, unsupportedSpan) { return UnsupportedHirConstruct{span}; }
  return InvalidHirInput{};
}

void FunctionBuilder::assign(MirPlace destination, MirRvalue value,
                             MirInitializationKind initialization, CompactSpan span) {
  if (repeatedLocals.contains(destination.local().ordinal())) {
    initialization = MirInitializationKind::Overwrite;
  }
  ctx.appendStatement(
      MirStatement::assign(zc::mv(destination), zc::mv(value), initialization, span));
}

bool FunctionBuilder::branch(HirNodeId condition, MirBlockId whenTrue, MirBlockId whenFalse,
                             CompactSpan source) {
  auto value = operand(condition);
  if (value == zc::none) return !fallsThrough;
  switchBool(zc::mv(ZC_ASSERT_NONNULL(value)), whenTrue, whenFalse, source);
  return true;
}

void FunctionBuilder::switchBool(MirOperand condition, MirBlockId whenTrue, MirBlockId whenFalse,
                                 CompactSpan span) {
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{CanonicalConstValue::boolean(true), whenTrue});
  ctx.terminateBlock(MirTerminator::switchInt(zc::mv(condition), zc::mv(arms), whenFalse, span));
}

bool FunctionBuilder::statement(HirNodeId node) {
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
    case HirNodeKind::LocalBinding:
      return binding(ZC_ASSERT_NONNULL(module.locals(node)));
    case HirNodeKind::PlaceWrite:
      return placeWrite(ZC_ASSERT_NONNULL(module.placeWrites(node)));
    case HirNodeKind::LocalWrite: {
      const auto& write = ZC_ASSERT_NONNULL(module.localWrites(node));
      const auto found = locals.find(write.local.ordinal());
      if (found == zc::none) return false;
      const auto& local = ZC_ASSERT_NONNULL(found);
      auto target = localPlace(local.id, local.type);
      if (write.index.isValid()) {
        auto element = indexed(target, write.index, write.type);
        if (element == zc::none) return !fallsThrough;
        if (write.field != zc::none) return false;
        target = zc::mv(ZC_ASSERT_NONNULL(element));
      }
      ZC_IF_SOME(member, write.field) { target = field(target, member, write.type); }
      const auto initialization = write.kind == hir::HirLocalWriteKind::Initialize
                                      ? MirInitializationKind::Initialize
                                      : MirInitializationKind::Overwrite;
      ZC_IF_SOME(erasure, write.erasure) {
        return erase(write.value, erasure, zc::mv(target), initialization, write.sourceSpan);
      }
      return into(write.value, zc::mv(target), initialization, write.sourceSpan);
    }
    case HirNodeKind::ParameterFieldWrite: {
      const auto& write = ZC_ASSERT_NONNULL(module.parameterFieldWrites(node));
      const auto found = parameter(write.parameter);
      if (found == zc::none) return false;
      const auto& local = ZC_ASSERT_NONNULL(found);
      return into(write.value, field(localPlace(local.id, local.type), write.field, write.type),
                  MirInitializationKind::Overwrite, write.sourceSpan);
    }
    case HirNodeKind::RawPointerWrite: {
      const auto& write = ZC_ASSERT_NONNULL(module.rawPointerWrites(node));
      const auto found = parameter(write.parameter);
      if (found == zc::none || declaration.writeUnsafeBlock == zc::none) return false;
      const auto& local = ZC_ASSERT_NONNULL(found);
      const auto& region =
          ZC_ASSERT_NONNULL(module.unsafeBlocks(ZC_ASSERT_NONNULL(declaration.writeUnsafeBlock)));
      const auto previous = enterUnsafe(region.sourceSpan);
      auto step = MirProjection::dereference(local.type, write.type);
      if (!into(write.value, project(localPlace(local.id, local.type), zc::mv(step)),
                MirInitializationKind::Overwrite, write.sourceSpan))
        return false;
      leaveUnsafe(previous);
      return true;
    }
    case HirNodeKind::DereferenceWrite:
      return dereferenceWrite(ZC_ASSERT_NONNULL(module.dereferenceWrites(node)));
    case HirNodeKind::UnsafeStatement: {
      const auto& region = ZC_ASSERT_NONNULL(module.unsafeStatements(node));
      const auto parent = enterUnsafe(region.sourceSpan);
      if (!scopedContents(region.statements, region.sourceSpan)) return false;
      leaveUnsafe(parent);
      return true;
    }
    case HirNodeKind::Return:
      return ret(ZC_ASSERT_NONNULL(module.returns(node)));
    case HirNodeKind::IfStatement:
      return ifStatement(ZC_ASSERT_NONNULL(module.ifStatements(node)));
    case HirNodeKind::Loop:
      return loop(ZC_ASSERT_NONNULL(module.loops(node)));
    case HirNodeKind::ForInStatement:
      return forIn(ZC_ASSERT_NONNULL(module.forInStatements(node)));
    case HirNodeKind::MatchStatement: {
      const auto& value = ZC_ASSERT_NONNULL(module.matchStatements(node));
      return lowerMatch(value.scrutinee, value.scrutineeType, value.arms.asPtr(), value.defaultArm,
                        zc::none, MirInitializationKind::Initialize, value.sourceSpan);
    }
    case HirNodeKind::LoopJumpStatement: {
      const auto& jump = ZC_ASSERT_NONNULL(module.loopJumps(node));
      return loopJump(jump.kind, jump.targetDepth, jump.sourceSpan);
    }
    case HirNodeKind::ConditionalLocalWrite: {
      const auto& value = ZC_ASSERT_NONNULL(module.conditionalLocalWrites(node));
      const auto thenBlock = ctx.reserveBlock(scope);
      const auto elseBlock = ctx.reserveBlock(scope);
      const auto join = ctx.reserveBlock(scope);
      if (!branch(value.condition, thenBlock, elseBlock, value.sourceSpan)) return false;
      if (!fallsThrough) return true;
      ctx.selectBlock(thenBlock);
      if (!statement(value.thenWrite)) return false;
      const bool thenContinues = fallsThrough;
      if (thenContinues) ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      ctx.selectBlock(elseBlock);
      fallsThrough = true;
      if (value.elseWrite.isValid() && !statement(value.elseWrite)) return false;
      if (fallsThrough) ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      fallsThrough |= thenContinues;
      if (fallsThrough) ctx.selectBlock(join);
      return true;
    }
    case HirNodeKind::ScopeStatement: {
      const auto& region = ZC_ASSERT_NONNULL(module.scopeStatements(node));
      return scoped(region.statements, region.sourceSpan, zc::none, zc::none,
                    MirInitializationKind::Initialize);
    }
    case HirNodeKind::Block: {
      const auto& block = ZC_ASSERT_NONNULL(module.blocks(node));
      return scoped(block.statements, block.sourceSpan, zc::none, zc::none,
                    MirInitializationKind::Initialize);
    }
    case HirNodeKind::Invalid:
      return false;
    default: {
      const auto type = expressionType(node);
      if (!type.isValid()) return unsupported(span(node));
      return into(node, storage(MirLocalKind::Temporary, type, span(node)),
                  MirInitializationKind::Initialize, span(node));
    }
  }
}

bool FunctionBuilder::statementList(zc::ArrayPtr<const HirNodeId> statements) {
  for (auto child : statements) {
    if (!fallsThrough) break;
    if (!statement(child)) return false;
  }
  return true;
}

bool FunctionBuilder::binding(const hir::HirLocalBinding& binding) {
  auto target = storage(MirLocalKind::UserLocal, binding.type, binding.sourceSpan);
  if (binding.initializer != zc::none) {
    const auto init = ZC_ASSERT_NONNULL(binding.initializer);
    ZC_IF_SOME(erasure, binding.erasure) {
      if (!erase(init, erasure, target.clone(), MirInitializationKind::Initialize, span(init)))
        return false;
    } else {
      if (!into(init, target.clone(), MirInitializationKind::Initialize, span(init))) return false;
    }
  } else {
    prepareRepeatedDestination(target, binding.sourceSpan);
  }
  if (!fallsThrough) return true;
  const Local local{target.local(), binding.type, false, binding.moveCaptured};
  locals.upsert(binding.local.ordinal(), local);
  if (!lexicalLocals.empty()) lexicalLocals.back().add(local);
  return true;
}

bool FunctionBuilder::scoped(zc::ArrayPtr<const HirNodeId> statements, CompactSpan source,
                             zc::Maybe<HirNodeId> tail, zc::Maybe<MirPlace> destination,
                             MirInitializationKind initialization) {
  const auto parent = scope;
  scope = ctx.pushScope(parent, source);
  const auto entry = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::gotoTarget(entry, source));
  ctx.selectBlock(entry);
  const bool lowered =
      scopedContents(statements, source, tail, zc::mv(destination), initialization);
  scope = parent;
  if (!lowered || !fallsThrough) return lowered;
  const auto continuation = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::gotoTarget(continuation, source));
  ctx.selectBlock(continuation);
  return true;
}

bool FunctionBuilder::scopedContents(zc::ArrayPtr<const HirNodeId> statements, CompactSpan source,
                                     zc::Maybe<HirNodeId> tail, zc::Maybe<MirPlace> destination,
                                     MirInitializationKind initialization) {
  lexicalLocals.add(zc::Vector<Local>{});
  if (!statementList(statements)) return false;
  ZC_IF_SOME(value, tail) {
    if (fallsThrough &&
        (destination == zc::none ||
         !into(value, zc::mv(ZC_ASSERT_NONNULL(destination)), initialization, span(value))))
      return false;
  }
  if (fallsThrough && !cleanupLocals(lexicalLocals.size() - 1, source)) return false;
  lexicalLocals.removeLast();
  return true;
}

bool FunctionBuilder::cleanupLocals(size_t depth, CompactSpan source) {
  for (size_t scopeDepth = lexicalLocals.size(); scopeDepth > depth; --scopeDepth) {
    const auto& declared = lexicalLocals[scopeDepth - 1];
    for (size_t index = declared.size(); index != 0; --index) {
      const auto& local = declared[index - 1];
      if (closureEnvironmentLocals.contains(local.id.ordinal())) {
        ctx.appendStatement(MirStatement::storageDead(local.id, source));
        continue;
      }
      const auto data = typeData(local.type);
      const bool reference =
          data != zc::none && ZC_ASSERT_NONNULL(data).is<type::semantic::ReferenceTypeData>();
      if (!local.patternBinding && !reference && !local.moveCaptured &&
          !proofs.prove(copyMarker, local.type).is<checker::marker::MarkerProofPositive>()) {
        return unsupported(source);
      }
      ctx.appendStatement(MirStatement::deinitialize(localPlace(local.id, local.type), source));
      ctx.appendStatement(MirStatement::storageDead(local.id, source));
    }
  }
  return true;
}

bool FunctionBuilder::isLexicalLocal(MirLocalId id) const {
  for (const auto& declared : lexicalLocals) {
    for (const auto& local : declared) {
      if (local.id == id) return true;
    }
  }
  return false;
}

bool FunctionBuilder::ret(const hir::HirReturnStatement& value) {
  if (!value.value.isValid()) {
    if (!cleanupLocals(0, value.sourceSpan)) return false;
    appendUnsafeExits(0);
    ctx.terminateBlock(MirTerminator::returnVoid(value.sourceSpan));
    fallsThrough = false;
    return true;
  }
  if (declaration.returnsErrorUnwrapCall) return unwrap(value);
  zc::Maybe<MirOperand> result;
  ZC_IF_SOME(erasure, declaration.returnErasure) {
    auto dest = storage(MirLocalKind::FunctionResult, value.resultType, value.sourceSpan);
    ZC_IF_SOME(source, place(value.value)) {
      if (source.resultType() != erasure.sourceType) return false;
      assign(dest.clone(),
             MirRvalue::erase(MirOperand::move(zc::mv(source)), erasure.sourceType,
                              erasure.targetType),
             MirInitializationKind::Initialize, value.sourceSpan);
    } else if (!erase(value.value, erasure, dest.clone(), MirInitializationKind::Initialize,
                      value.sourceSpan)) {
      return false;
    }
    if (!fallsThrough) return true;
    result = read(zc::mv(dest));
  } else {
    result = operand(declaration.unsafeBlock.orDefault(value.value), value.resultType);
  }
  if (result == zc::none) return !fallsThrough;
  auto& operand = ZC_ASSERT_NONNULL(result);
  if (operand.kind() != MirOperandKind::Constant &&
      (isLexicalLocal(operand.place().local()) || hasRawDereference(operand.place()))) {
    auto resultSlot = storage(MirLocalKind::FunctionResult, value.resultType, value.sourceSpan);
    assign(resultSlot.clone(), MirRvalue::use(zc::mv(operand)), MirInitializationKind::Initialize,
           value.sourceSpan);
    result = read(zc::mv(resultSlot));
    if (result == zc::none) return false;
  }
  if (!cleanupLocals(0, value.sourceSpan)) return false;
  appendUnsafeExits(0);
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(result)), value.sourceSpan));
  fallsThrough = false;
  return true;
}

bool FunctionBuilder::ifStatement(const hir::HirIfStatement& statement) {
  const auto& thenBody = ZC_ASSERT_NONNULL(module.blocks(statement.thenBlock));
  const auto elseBody = module.blocks(statement.elseBlock);
  const auto parent = scope;
  const auto thenScope = ctx.pushScope(parent, thenBody.sourceSpan);
  const auto thenBlock = ctx.reserveBlock(thenScope);
  MirBlockId elseBlock;
  MirBlockId join;
  auto elseScope = parent;
  ZC_IF_SOME(body, elseBody) {
    elseScope = ctx.pushScope(parent, body.sourceSpan);
    elseBlock = ctx.reserveBlock(elseScope);
  } else {
    join = ctx.reserveBlock(parent);
    elseBlock = join;
  }
  if (!branch(statement.condition, thenBlock, elseBlock, statement.sourceSpan)) return false;
  if (!fallsThrough) return true;

  const auto lowerArm = [&](const hir::HirBlockStatement& body, MirSourceScopeId armScope,
                            MirBlockId armBlock) {
    scope = armScope;
    ctx.selectBlock(armBlock);
    fallsThrough = true;
    const bool lowered = scopedContents(body.statements, body.sourceSpan);
    scope = parent;
    if (!lowered || !fallsThrough) return lowered;
    if (!join.isValid()) join = ctx.reserveBlock(parent);
    ctx.terminateBlock(MirTerminator::gotoTarget(join, statement.sourceSpan));
    return true;
  };
  if (!lowerArm(thenBody, thenScope, thenBlock)) return false;
  ZC_IF_SOME(body, elseBody) {
    if (!lowerArm(body, elseScope, elseBlock)) return false;
  }
  fallsThrough = join.isValid();
  if (fallsThrough) ctx.selectBlock(join);
  return true;
}

bool FunctionBuilder::loop(const hir::HirLoopStatement& loop) {
  const auto body = loop.isDoWhile ? ctx.reserveBlock(scope) : MirBlockId{};
  const auto header = ctx.reserveBlock(scope);
  const auto bodyBlock = body.isValid() ? body : ctx.reserveBlock(scope);
  const auto exit = ctx.reserveBlock(scope);
  const auto continueTarget = loop.update.isValid() ? ctx.reserveBlock(scope) : header;
  ctx.terminateBlock(
      MirTerminator::gotoTarget(loop.isDoWhile ? bodyBlock : header, loop.sourceSpan));

  ++loopDepth;
  bool hasConditionExit = false;
  const auto emitCondition = [&] {
    ctx.selectBlock(header);
    fallsThrough = true;
    if (loop.condition.isValid()) {
      if (!branch(loop.condition, bodyBlock, exit, loop.sourceSpan)) return false;
      hasConditionExit = fallsThrough;
      return true;
    }
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyBlock, loop.sourceSpan));
    return true;
  };
  if (!loop.isDoWhile) {
    if (!emitCondition()) return false;
    if (!fallsThrough) {
      --loopDepth;
      return true;
    }
  }
  ctx.pushLoopContext(
      detail::LoopContext{exit, continueTarget, lexicalLocals.size(), unsafeRegions.size()});
  ctx.selectBlock(bodyBlock);
  bool hasBreakConditionExit = false;
  if (loop.breakCondition.isValid()) {
    const auto remaining = ctx.reserveBlock(scope);
    if (!branch(loop.breakCondition, exit, remaining, loop.sourceSpan)) return false;
    hasBreakConditionExit = fallsThrough;
    if (fallsThrough) ctx.selectBlock(remaining);
  }
  if (!statementList(loop.body)) return false;
  if (fallsThrough) {
    ZC_IF_SOME(breakSpan, loop.breakSpan) {
      if (!loopJump(hir::HirLoopJumpKind::Break, loop.breakTargetsEnclosing ? 1 : 0, breakSpan))
        return false;
    } else {
      if (!loopJump(hir::HirLoopJumpKind::Continue, loop.continueTargetsEnclosing ? 1 : 0,
                    loop.continueSpan.orDefault(loop.sourceSpan)))
        return false;
    }
  }
  const auto context = ctx.loopTarget(0);
  ctx.popLoopContext();
  bool reachesCondition = context.hasContinue;
  if (loop.update.isValid() && context.hasContinue) {
    ctx.selectBlock(continueTarget);
    fallsThrough = true;
    if (!statement(loop.update)) return false;
    reachesCondition = fallsThrough;
    if (reachesCondition) ctx.terminateBlock(MirTerminator::gotoTarget(header, loop.sourceSpan));
  }
  if (loop.isDoWhile && reachesCondition && !emitCondition()) return false;
  --loopDepth;
  fallsThrough = hasConditionExit || context.hasBreak || hasBreakConditionExit;
  if (fallsThrough) ctx.selectBlock(exit);
  return true;
}

bool FunctionBuilder::loopJump(hir::HirLoopJumpKind kind, size_t depth, CompactSpan source) {
  const bool isBreak = kind == hir::HirLoopJumpKind::Break;
  auto& target = ctx.loopTarget(depth, !isBreak);
  if (!cleanupLocals(target.lexicalDepth, source)) return false;
  appendUnsafeExits(target.unsafeDepth);
  if (isBreak) {
    target.hasBreak = true;
  } else {
    target.hasContinue = true;
  }
  ctx.terminateBlock(
      MirTerminator::gotoTarget(isBreak ? target.exit : target.continueTarget, source));
  fallsThrough = false;
  return true;
}

bool FunctionBuilder::into(HirNodeId node, MirPlace destination,
                           MirInitializationKind initialization, CompactSpan span) {
  const auto type = destination.resultType();
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
    case HirNodeKind::ScalarLiteral:
    case HirNodeKind::LocalReference:
    case HirNodeKind::ParameterReference:
    case HirNodeKind::LocalIndexProjection:
    case HirNodeKind::LocalFieldProjection:
    case HirNodeKind::Dereference:
    case HirNodeKind::FieldProjection:
    case HirNodeKind::IndexProjection:
    case HirNodeKind::UnsafeBlock: {
      auto value = operand(node, type);
      if (value == zc::none) return !fallsThrough;
      const auto& source = ZC_ASSERT_NONNULL(value);
      if (source.kind() != MirOperandKind::Constant && source.place().projections().size() == 0 &&
          destination.projections().size() == 0 &&
          closureCarriers.contains(source.place().local().ordinal())) {
        closureCarriers.insert(destination.local().ordinal());
      }
      assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(value))), initialization,
             span);
      return true;
    }
    case HirNodeKind::ParameterFieldProjection: {
      const auto& value = ZC_ASSERT_NONNULL(module.parameterFieldProjections(node));
      if (value.fieldIndex == 0) {
        auto source = place(node);
        if (source == zc::none) return false;
        auto readValue = read(zc::mv(ZC_ASSERT_NONNULL(source)));
        if (readValue == zc::none) return false;
        assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(readValue))),
               initialization, span);
      } else {
        const auto found = parameter(value.parameter);
        if (found == zc::none) return false;
        const auto& source = ZC_ASSERT_NONNULL(found);
        auto readValue = read(localPlace(source.id, source.type));
        if (readValue == zc::none) return false;
        assign(
            zc::mv(destination),
            MirRvalue::extractField(zc::mv(ZC_ASSERT_NONNULL(readValue)), value.fieldIndex, type),
            initialization, span);
      }
      return true;
    }
    case HirNodeKind::PrimitiveBinary:
      return binary(ZC_ASSERT_NONNULL(module.primitiveBinaryOperations(node)), zc::mv(destination),
                    initialization, span);
    case HirNodeKind::Conditional: {
      const auto& value = ZC_ASSERT_NONNULL(module.conditionals(node));
      const auto thenBlock = ctx.reserveBlock(scope);
      const auto elseBlock = ctx.reserveBlock(scope);
      const auto join = ctx.reserveBlock(scope);
      if (!branch(value.condition, thenBlock, elseBlock, value.sourceSpan)) return false;
      if (!fallsThrough) return true;
      ctx.selectBlock(thenBlock);
      if (!into(value.thenReturnValue, destination.clone(), initialization,
                this->span(value.thenReturnValue)))
        return false;
      const bool thenContinues = fallsThrough;
      if (thenContinues) ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      ctx.selectBlock(elseBlock);
      fallsThrough = true;
      if (!into(value.elseReturnValue, zc::mv(destination), initialization,
                this->span(value.elseReturnValue)))
        return false;
      if (fallsThrough) ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      fallsThrough |= thenContinues;
      if (fallsThrough) ctx.selectBlock(join);
      return true;
    }
    case HirNodeKind::ScopeExpression: {
      const auto& region = ZC_ASSERT_NONNULL(module.scopeExpressions(node));
      return scoped(region.statements, region.sourceSpan, region.value, zc::mv(destination),
                    initialization);
    }
    case HirNodeKind::Aggregate:
      return aggregate(ZC_ASSERT_NONNULL(module.aggregates(node)), zc::mv(destination),
                       initialization, span);
    case HirNodeKind::TupleAggregate:
      return tupleAggregate(ZC_ASSERT_NONNULL(module.tupleAggregates(node)), zc::mv(destination),
                            initialization, span);
    case HirNodeKind::ArrayAggregate:
      return arrayAggregate(ZC_ASSERT_NONNULL(module.arrayAggregates(node)), zc::mv(destination),
                            initialization, span);
    case HirNodeKind::ClosureEnvironment:
      return closureEnvironment(ZC_ASSERT_NONNULL(module.closureEnvironments(node)),
                                zc::mv(destination), initialization);
    case HirNodeKind::MatchExpression: {
      const auto& value = ZC_ASSERT_NONNULL(module.matchExpressions(node));
      return lowerMatch(value.scrutinee, value.scrutineeType, value.arms.asPtr(), value.defaultArm,
                        zc::mv(destination), initialization, span);
    }
    case HirNodeKind::TupleProjection:
      return tupleProjection(ZC_ASSERT_NONNULL(module.tupleProjections(node)), zc::mv(destination),
                             initialization, span);
    case HirNodeKind::EnumConstruction:
      return enumConstruction(ZC_ASSERT_NONNULL(module.enumConstructions(node)),
                              zc::mv(destination), initialization, span);
    case HirNodeKind::DynUpcastExpression: {
      const auto& upcast = ZC_ASSERT_NONNULL(module.dynUpcasts(node));
      if (upcast.type != type) return unsupported(span);
      auto source = operand(upcast.operand, upcast.sourceType);
      if (source == zc::none) return !fallsThrough;
      assign(zc::mv(destination),
             MirRvalue::erase(zc::mv(ZC_ASSERT_NONNULL(source)), upcast.sourceType, upcast.type),
             initialization, span);
      return true;
    }
    case HirNodeKind::LocalBorrow: {
      const auto& value = ZC_ASSERT_NONNULL(module.localBorrows(node));
      auto local = localReference(value.local);
      if (local == zc::none) return false;
      return borrow(zc::mv(destination), zc::mv(ZC_ASSERT_NONNULL(local)),
                    value.mutability == type::semantic::Mutability::Const ? MirBorrowKind::Shared
                                                                          : MirBorrowKind::Mutable,
                    span);
    }
    case HirNodeKind::Borrow: {
      const auto& value = ZC_ASSERT_NONNULL(module.borrows(node));
      auto source = place(value.place);
      if (source == zc::none) return !fallsThrough;
      const auto kind = value.mutability == type::semantic::Mutability::Const
                            ? MirBorrowKind::Shared
                            : MirBorrowKind::Mutable;
      if (initialization == MirInitializationKind::Initialize &&
          destination.projections().size() == 0) {
        return borrow(zc::mv(destination), zc::mv(ZC_ASSERT_NONNULL(source)), kind, span);
      }
      auto fresh = storage(MirLocalKind::Temporary, type, span);
      borrow(fresh.clone(), zc::mv(ZC_ASSERT_NONNULL(source)), kind, span);
      auto reference = read(zc::mv(fresh));
      if (reference == zc::none) return false;
      assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(reference))),
             initialization, span);
      return true;
    }
    case HirNodeKind::ParameterReborrow: {
      const auto& value = ZC_ASSERT_NONNULL(module.parameterReborrows(node));
      auto local = parameter(value.parameter);
      ZC_IF_SOME(alias, value.sourceAlias) { local = locals.find(alias.ordinal()); }
      if (local == zc::none) return false;
      auto source = localPlace(ZC_ASSERT_NONNULL(local).id, value.sourceType);
      return borrow(zc::mv(destination),
                    project(source, MirProjection::dereference(value.sourceType, value.type)),
                    value.mutability == type::semantic::Mutability::Const ? MirBorrowKind::Shared
                                                                          : MirBorrowKind::Mutable,
                    span);
    }
    case HirNodeKind::ClosureAddress: {
      const auto& value = ZC_ASSERT_NONNULL(module.closureAddresses(node));
      closureCarriers.insert(destination.local().ordinal());
      assign(zc::mv(destination), MirRvalue::functionAddress(value.closure, value.functionType),
             initialization, span);
      return true;
    }
    case HirNodeKind::FunctionAddress: {
      const auto& value = ZC_ASSERT_NONNULL(module.functionAddresses(node));
      assign(zc::mv(destination), MirRvalue::functionAddress(value.function, value.functionType),
             initialization, span);
      return true;
    }
    case HirNodeKind::DirectCall:
    case HirNodeKind::ClosureCall:
    case HirNodeKind::FunctionValueCall:
    case HirNodeKind::ReceiverCall: {
      if (initialization == MirInitializationKind::Overwrite ||
          destination.projections().size() != 0) {
        // The call initializes a fresh slot before the assignment updates the destination.
        // Its arguments can still read the old value of an overwritten local.
        auto temporary = storage(MirLocalKind::Temporary, type, span);
        if (!into(node, temporary.clone(), MirInitializationKind::Initialize, span)) return false;
        if (!fallsThrough) return true;
        auto value = read(zc::mv(temporary));
        if (value == zc::none) return false;
        assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(value))),
               initialization, span);
        return true;
      }
      ZC_IF_SOME(call, module.calls(node)) { return directCall(call, zc::mv(destination)); }
      ZC_IF_SOME(call, module.closureCalls(node)) { return closureCall(call, zc::mv(destination)); }
      ZC_IF_SOME(call, module.functionValueCalls(node)) {
        return functionValueCall(call, zc::mv(destination));
      }
      return receiverCall(ZC_ASSERT_NONNULL(module.receiverCalls(node)), zc::mv(destination));
    }
    case HirNodeKind::IndirectCall:
      return indirectCall(ZC_ASSERT_NONNULL(module.indirectCalls(node)), zc::mv(destination));
    case HirNodeKind::TaskSpawn: {
      const auto& spawn = ZC_ASSERT_NONNULL(module.taskSpawns(node));
      auto argument = operand(spawn.argument);
      if (argument == zc::none) return !fallsThrough;
      prepareRepeatedDestination(destination, spawn.sourceSpan);
      const auto next = ctx.reserveBlock(scope);
      ctx.terminateBlock(MirTerminator::taskSpawn(MirCallableIdentity::source(spawn.entryCallee),
                                                  zc::mv(ZC_ASSERT_NONNULL(argument)),
                                                  zc::mv(destination), next, spawn.sourceSpan));
      ctx.selectBlock(next);
      return true;
    }
    case HirNodeKind::TaskJoin: {
      const auto& join = ZC_ASSERT_NONNULL(module.taskJoins(node));
      auto handle = place(join.handle);
      if (handle == zc::none) return false;
      prepareRepeatedDestination(destination, join.sourceSpan);
      const auto next = ctx.reserveBlock(scope);
      ctx.terminateBlock(
          MirTerminator::taskJoin(MirOperand::move(zc::mv(ZC_ASSERT_NONNULL(handle))),
                                  zc::mv(destination), next, join.sourceSpan));
      ctx.selectBlock(next);
      return true;
    }
    case HirNodeKind::Invalid:
      return false;
    default:
      return unsupported(span);
  }
}

bool FunctionBuilder::binary(const hir::HirPrimitiveBinaryExpression& value, MirPlace destination,
                             MirInitializationKind initialization, CompactSpan span,
                             zc::Maybe<MirOperand> evaluatedLeft) {
  using checker::PrimitiveOperation;
  auto left =
      evaluatedLeft != zc::none ? zc::mv(evaluatedLeft) : operand(value.left, value.operandType);
  if (left == zc::none) return !fallsThrough;
  if (value.operation == PrimitiveOperation::LogicalAnd ||
      value.operation == PrimitiveOperation::LogicalOr) {
    const bool isAnd = value.operation == PrimitiveOperation::LogicalAnd;
    const auto rhs = ctx.reserveBlock(scope);
    const auto shortCircuit = ctx.reserveBlock(scope);
    const auto join = ctx.reserveBlock(scope);
    switchBool(zc::mv(ZC_ASSERT_NONNULL(left)), isAnd ? rhs : shortCircuit,
               isAnd ? shortCircuit : rhs, span);
    ctx.selectBlock(rhs);
    if (!into(value.right, destination.clone(), initialization, span)) return false;
    if (fallsThrough) ctx.terminateBlock(MirTerminator::gotoTarget(join, span));
    ctx.selectBlock(shortCircuit);
    fallsThrough = true;
    assign(zc::mv(destination),
           MirRvalue::use(MirOperand::constant(value.type, CanonicalConstValue::boolean(!isAnd))),
           initialization, span);
    ctx.terminateBlock(MirTerminator::gotoTarget(join, span));
    ctx.selectBlock(join);
    return true;
  }
  if (hasEvaluationEffects(value.right)) {
    left = capture(zc::mv(ZC_ASSERT_NONNULL(left)), value.operandType, this->span(value.left));
    if (left == zc::none) return false;
  }
  auto right = operand(value.right, value.operandType);
  if (right == zc::none) return !fallsThrough;
  const auto comparison = comparisonOperatorFor(value.operation);
  const auto arithmetic = arithmeticOperatorFor(value.operation);
  if (comparison == zc::none && arithmetic == zc::none) return unsupported(value.sourceSpan);
  auto result =
      comparison != zc::none
          ? MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison), zc::mv(ZC_ASSERT_NONNULL(left)),
                                  zc::mv(ZC_ASSERT_NONNULL(right)), value.type)
          : MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                  zc::mv(ZC_ASSERT_NONNULL(right)), value.type);
  assign(zc::mv(destination), zc::mv(result), initialization, span);
  return true;
}

bool FunctionBuilder::aggregate(const hir::HirNominalAggregateExpression& value,
                                MirPlace destination, MirInitializationKind initialization,
                                CompactSpan span) {
  zc::Vector<MirNominalAggregateElement> fields;
  size_t lastEffectful = value.evaluatedElements.size();
  while (lastEffectful != 0 &&
         !hasEvaluationEffects(value.evaluatedElements[lastEffectful - 1].expression)) {
    --lastEffectful;
  }
  for (const auto& field : value.evaluatedElements) {
    auto argument = operand(field.expression, field.type);
    if (argument == zc::none) return !fallsThrough;
    if (fields.size() + 1 < lastEffectful) {
      argument = capture(zc::mv(ZC_ASSERT_NONNULL(argument)), field.type, field.sourceSpan);
      if (argument == zc::none) return false;
    }
    fields.add(MirNominalAggregateElement{field.field, zc::mv(ZC_ASSERT_NONNULL(argument))});
  }
  for (const auto& field : value.elements) {
    ZC_IF_SOME(erasure, field.erasure) {
      zc::Vector<MirNominalAggregateElement> concrete;
      for (const auto& member : field.concreteElements) {
        concrete.add(MirNominalAggregateElement{
            member.field, MirOperand::constant(member.type, member.value.clone())});
      }
      auto original = storage(MirLocalKind::Temporary, erasure.sourceType, field.sourceSpan);
      assign(original.clone(),
             MirRvalue::nominalAggregate(erasure.concreteDefinition, erasure.sourceType,
                                         zc::mv(concrete)),
             MirInitializationKind::Initialize, field.sourceSpan);
      auto source = read(zc::mv(original));
      if (source == zc::none) return false;
      auto erased = storage(MirLocalKind::Temporary, erasure.targetType, field.sourceSpan);
      assign(erased.clone(),
             MirRvalue::erase(zc::mv(ZC_ASSERT_NONNULL(source)), erasure.sourceType,
                              erasure.targetType),
             MirInitializationKind::Initialize, field.sourceSpan);
      auto element = read(zc::mv(erased));
      if (element == zc::none) return false;
      fields.add(MirNominalAggregateElement{field.field, zc::mv(ZC_ASSERT_NONNULL(element))});
    } else {
      fields.add(MirNominalAggregateElement{field.field,
                                            MirOperand::constant(field.type, field.value.clone())});
    }
  }
  assign(zc::mv(destination),
         MirRvalue::nominalAggregate(value.definition, value.type, zc::mv(fields)), initialization,
         span);
  return true;
}

bool FunctionBuilder::erase(HirNodeId source, const hir::HirErasureRecord& erasure,
                            MirPlace destination, MirInitializationKind initialization,
                            CompactSpan span) {
  auto value = operand(source, erasure.sourceType);
  if (value == zc::none) return !fallsThrough;
  assign(zc::mv(destination),
         MirRvalue::erase(zc::mv(ZC_ASSERT_NONNULL(value)), erasure.sourceType, erasure.targetType),
         initialization, span);
  return true;
}

}  // namespace detail

using detail::FunctionBuilder;
using detail::localPlace;
using detail::placeUse;

RecursiveMirResult buildRecursiveFunction(const hir::VerifiedHirModule& module,
                                          const hir::HirFunctionDeclaration& declaration,
                                          const checker::CheckerIdentityAuthority& identities,
                                          const type::SemanticTypeStore& types,
                                          checker::marker::MarkerProofEngine& proofs,
                                          identity::DefId copyMarker) {
  return FunctionBuilder(module, declaration, identities, types, proofs, copyMarker).build();
}

RecursiveMirResult buildModuleInitializer(const hir::VerifiedHirModule& module,
                                          const hir::HirValueDeclaration& declaration,
                                          checker::marker::MarkerProofEngine& proofs,
                                          identity::DefId copyMarker) {
  const auto source = module.expressions(declaration.initializer);
  if (source == zc::none) return UnsupportedHirConstruct{declaration.sourceSpan};
  const auto& literal = ZC_ASSERT_NONNULL(source);
  detail::MirFnCtx ctx;
  const auto scope = ctx.pushRootScope(declaration.sourceSpan);
  ctx.selectBlock(ctx.reserveBlock(scope));
  const auto local = ctx.declareLocal(MirLocalKind::ModuleInitializerResult,
                                      declaration.inferredType, scope, literal.sourceSpan);
  ctx.appendStatement(MirStatement::storageLive(local, literal.sourceSpan));
  ctx.appendStatement(MirStatement::assign(
      localPlace(local, declaration.inferredType),
      MirRvalue::use(MirOperand::constant(declaration.inferredType, literal.value.clone())),
      MirInitializationKind::Initialize, literal.sourceSpan));
  auto result = placeUse(proofs, copyMarker, localPlace(local, declaration.inferredType),
                         /*carrierTransfer=*/false);
  if (result == zc::none) return InvalidHirInput{};
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(result)), literal.sourceSpan));
  return ctx.finish(declaration.definition, MirFunctionKind::ModuleInitializer,
                    declaration.definitionKind, declaration.inferredType, declaration.sourceSpan);
}

}  // namespace zomlang::compiler::mir
