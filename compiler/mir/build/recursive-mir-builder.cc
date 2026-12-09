// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-builder.h"

#include "compiler/mir/build/call-identity.h"
#include "compiler/mir/build/mir-fn-builder.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir {
namespace {

using checker::checked::CanonicalConstValue;
using hir::HirNodeId;
using hir::HirNodeKind;
using identity::SemanticTypeId;
using ir::CompactSpan;

MirPlace localPlace(MirLocalId local, SemanticTypeId type) {
  return MirPlace(local, type, {}, type);
}

MirPlace project(const MirPlace& base, MirProjection projection) {
  zc::Vector<MirProjection> projections;
  for (const auto& step : base.projections()) { projections.add(step.clone()); }
  const auto type = projection.resultType();
  projections.add(zc::mv(projection));
  return MirPlace(base.local(), base.rootType(), zc::mv(projections), type);
}

zc::Maybe<MirOperand> placeUse(checker::marker::MarkerProofEngine& proofs, identity::DefId copy,
                               MirPlace place, bool carrierTransfer) {
  const auto proof = proofs.prove(copy, place.resultType());
  if (proof.is<checker::marker::MarkerProofPositive>()) {
    if (carrierTransfer) return MirOperand::move(zc::mv(place));
    return MirOperand::copy(zc::mv(place));
  }
  if (proof.is<checker::marker::MarkerProofNegative>() ||
      proof.is<checker::marker::MarkerProofUnsatisfied>())
    return MirOperand::move(zc::mv(place));
  return zc::none;
}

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

class FunctionBuilder final {
public:
  FunctionBuilder(const hir::VerifiedHirModule& module,
                  const hir::HirFunctionDeclaration& declaration,
                  const checker::CheckerIdentityAuthority& identities,
                  const type::SemanticTypeStore& types, checker::marker::MarkerProofEngine& proofs,
                  identity::DefId copyMarker)
      : module(module),
        declaration(declaration),
        identities(identities),
        types(types),
        proofs(proofs),
        copyMarker(copyMarker) {}

  RecursiveMirResult build();

private:
  struct Local final {
    MirLocalId id;
    SemanticTypeId type;
  };

  zc::Maybe<Local> parameter(const identity::CallableParameterKey& key) const;
  zc::Maybe<const type::semantic::TypeData&> typeData(SemanticTypeId type) const;
  CompactSpan span(HirNodeId node) const;
  SemanticTypeId expressionType(HirNodeId node) const;
  MirPlace storage(MirLocalKind kind, SemanticTypeId type, CompactSpan span);
  zc::Maybe<MirOperand> read(MirPlace place);
  MirPlace field(const MirPlace& base, identity::DefId field, SemanticTypeId type) const;
  zc::Maybe<MirPlace> indexed(const MirPlace& base, HirNodeId index, SemanticTypeId type);
  bool unsupported(CompactSpan span);
  RecursiveMirResult failure() const;
  void prepareRepeatedDestination(const MirPlace& destination, CompactSpan span);
  void assign(MirPlace destination, MirRvalue value, MirInitializationKind initialization,
              CompactSpan span);
  bool branch(HirNodeId condition, MirBlockId whenTrue, MirBlockId whenFalse, CompactSpan span);
  void switchBool(MirOperand condition, MirBlockId whenTrue, MirBlockId whenFalse,
                  CompactSpan span);

  bool statement(HirNodeId node);
  bool statementList(zc::ArrayPtr<const HirNodeId> statements);
  bool binding(const hir::HirLocalBinding& binding);
  bool scoped(zc::ArrayPtr<const HirNodeId> statements, CompactSpan source,
              zc::Maybe<HirNodeId> tail, zc::Maybe<MirPlace> destination,
              MirInitializationKind initialization);
  bool scopedContents(zc::ArrayPtr<const HirNodeId> statements, CompactSpan source,
                      zc::Maybe<HirNodeId> tail = zc::none,
                      zc::Maybe<MirPlace> destination = zc::none,
                      MirInitializationKind initialization = MirInitializationKind::Initialize);
  bool cleanupLocals(size_t depth, CompactSpan source);
  bool isLexicalLocal(MirLocalId id) const;
  bool ret(const hir::HirReturnStatement& value);
  bool ifStatement(const hir::HirIfStatement& statement);
  bool loop(const hir::HirLoopStatement& loop);
  bool loopJump(hir::HirLoopJumpKind kind, size_t depth, CompactSpan span);
  zc::Maybe<MirPlace> place(HirNodeId node);
  zc::Maybe<MirOperand> operand(HirNodeId node, SemanticTypeId expected = {});
  zc::Maybe<MirOperand> capture(MirOperand operand, SemanticTypeId type, CompactSpan source);
  bool hasEvaluationEffects(HirNodeId node);
  bool into(HirNodeId node, MirPlace destination, MirInitializationKind initialization,
            CompactSpan span);
  bool binary(const hir::HirPrimitiveBinaryExpression& value, MirPlace destination,
              MirInitializationKind initialization, CompactSpan span);
  bool aggregate(const hir::HirNominalAggregateExpression& value, MirPlace destination,
                 MirInitializationKind initialization, CompactSpan span);
  bool erase(HirNodeId source, const hir::HirErasureRecord& erasure, MirPlace destination,
             MirInitializationKind initialization, CompactSpan span);
  bool unwrap(const hir::HirReturnStatement& value);
  bool directCall(const hir::HirDirectCallExpression& call, MirPlace destination);
  bool receiverCall(const hir::HirReceiverCallExpression& call, MirPlace destination);
  bool indirectCall(const hir::HirIndirectCallExpression& call, MirPlace destination);
  bool appendArguments(zc::Vector<MirOperand>& operands,
                       zc::ArrayPtr<const hir::HirDirectCallArgument> arguments);
  bool borrow(MirPlace destination, MirPlace source, MirBorrowKind kind, CompactSpan span);

  const hir::VerifiedHirModule& module;
  const hir::HirFunctionDeclaration& declaration;
  const checker::CheckerIdentityAuthority& identities;
  const type::SemanticTypeStore& types;
  checker::marker::MarkerProofEngine& proofs;
  identity::DefId copyMarker;
  detail::MirFnCtx ctx;
  MirSourceScopeId scope;
  zc::Vector<Local> parameters;
  zc::HashMap<uint32_t, Local> locals;
  zc::HashMap<uint32_t, bool> expressionEffects;
  zc::Vector<zc::Vector<Local>> lexicalLocals;
  zc::HashSet<uint32_t> repeatedLocals;
  size_t loopDepth = 0;
  size_t unsafeDepth = 0;
  zc::Maybe<CompactSpan> unsupportedSpan;
  bool fallsThrough = true;
};

RecursiveMirResult FunctionBuilder::build() {
  const auto body = module.blocks(declaration.body);
  const auto owner = identities.definition(declaration.definition);
  if (body == zc::none || owner == zc::none) return InvalidHirInput{};
  scope = ctx.pushRootScope(declaration.sourceSpan);

  const auto declareParameter = [&](const hir::HirParameter& source) {
    parameters.add(
        Local{ctx.declareLocal(MirLocalKind::Parameter, source.type, scope, source.sourceSpan),
              source.type});
  };
  ZC_IF_SOME(receiver, declaration.receiver) { declareParameter(receiver); }
  for (const auto& param : declaration.parameters) { declareParameter(param); }

  ctx.selectBlock(ctx.reserveBlock(scope));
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

zc::Maybe<FunctionBuilder::Local> FunctionBuilder::parameter(
    const identity::CallableParameterKey& key) const {
  ZC_IF_SOME(receiver, declaration.receiver) {
    if (receiver.key == key) return parameters[0];
  }
  const size_t offset = declaration.receiver != zc::none ? 1 : 0;
  for (size_t index = 0; index < declaration.parameters.size(); ++index) {
    if (declaration.parameters[index].key == key) return parameters[index + offset];
  }
  return zc::none;
}

zc::Maybe<const type::semantic::TypeData&> FunctionBuilder::typeData(SemanticTypeId type) const {
  const auto result = types.get(type);
  if (result.is<type::SemanticTypeLookup>()) return result.get<type::SemanticTypeLookup>().data();
  return zc::none;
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

SemanticTypeId FunctionBuilder::expressionType(HirNodeId node) const {
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
#define TYPE_CASE(kind, accessor, member) \
  case HirNodeKind::kind:                 \
    return ZC_ASSERT_NONNULL(module.accessor(node)).member;
    TYPE_CASE(ScalarLiteral, expressions, type)
    TYPE_CASE(Aggregate, aggregates, type)
    TYPE_CASE(DynUpcastExpression, dynUpcasts, type)
    TYPE_CASE(LocalReference, localReferences, type)
    TYPE_CASE(LocalIndexProjection, localIndexProjections, type)
    TYPE_CASE(LocalFieldProjection, localFieldProjections, type)
    TYPE_CASE(ParameterReference, parameterReferences, type)
    TYPE_CASE(ParameterFieldProjection, parameterFieldProjections, type)
    TYPE_CASE(ParameterReborrow, parameterReborrows, type)
    TYPE_CASE(LocalBorrow, localBorrows, type)
    TYPE_CASE(DirectCall, calls, resultType)
    TYPE_CASE(ReceiverCall, receiverCalls, resultType)
    TYPE_CASE(IndirectCall, indirectCalls, resultType)
    TYPE_CASE(ClosureAddress, closureAddresses, functionType)
    TYPE_CASE(TaskSpawn, taskSpawns, resultType)
    TYPE_CASE(TaskJoin, taskJoins, resultType)
    TYPE_CASE(UnsafeBlock, unsafeBlocks, type)
    TYPE_CASE(PrimitiveBinary, primitiveBinaryOperations, type)
    TYPE_CASE(Conditional, conditionals, type)
    TYPE_CASE(ScopeExpression, scopeExpressions, type)
#undef TYPE_CASE
    default:
      return {};
  }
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

zc::Maybe<MirOperand> FunctionBuilder::read(MirPlace place) {
  const auto type = typeData(place.resultType());
  // A marker proof for the hidden value describes its capabilities. Built MIR
  // transfers the owned existential carrier by move.
  const bool carrierTransfer =
      type != zc::none && ZC_ASSERT_NONNULL(type).is<type::semantic::ExistentialTypeData>();
  return placeUse(proofs, copyMarker, zc::mv(place), carrierTransfer);
}

MirPlace FunctionBuilder::field(const MirPlace& base, identity::DefId definition,
                                SemanticTypeId type) const {
  const auto data = typeData(base.resultType());
  ZC_IF_SOME(value, data) {
    if (value.is<type::semantic::ReferenceTypeData>()) {
      const auto referent = value.get<type::semantic::ReferenceTypeData>().referent;
      auto dereference = project(base, MirProjection::dereference(base.resultType(), referent));
      return project(dereference, MirProjection::field(definition, referent, type));
    }
  }
  return project(base, MirProjection::field(definition, base.resultType(), type));
}

zc::Maybe<MirPlace> FunctionBuilder::indexed(const MirPlace& base, HirNodeId index,
                                             SemanticTypeId type) {
  const auto indexType = expressionType(index);
  if (!indexType.isValid()) return zc::none;
  auto slot = storage(MirLocalKind::Temporary, indexType, span(index));
  if (!into(index, slot.clone(), MirInitializationKind::Initialize, span(index))) return zc::none;
  return project(base, MirProjection::index(slot.local(), base.resultType(), type));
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
  if (value == zc::none) return false;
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
    case HirNodeKind::LocalWrite: {
      const auto& write = ZC_ASSERT_NONNULL(module.localWrites(node));
      const auto found = locals.find(write.local.ordinal());
      if (found == zc::none) return false;
      const auto& local = ZC_ASSERT_NONNULL(found);
      auto target = localPlace(local.id, local.type);
      if (write.index.isValid()) {
        auto element = indexed(target, write.index, write.type);
        if (element == zc::none || write.field != zc::none) return false;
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
      const auto previous = scope;
      scope = ctx.pushScope(scope, region.sourceSpan);
      ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                            scope, region.sourceSpan));
      auto step = MirProjection::dereference(local.type, write.type);
      if (!into(write.value, project(localPlace(local.id, local.type), zc::mv(step)),
                MirInitializationKind::Overwrite, write.sourceSpan))
        return false;
      ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit, scope,
                                                            region.sourceSpan));
      scope = previous;
      return true;
    }
    case HirNodeKind::Return:
      return ret(ZC_ASSERT_NONNULL(module.returns(node)));
    case HirNodeKind::IfStatement:
      return ifStatement(ZC_ASSERT_NONNULL(module.ifStatements(node)));
    case HirNodeKind::Loop:
      return loop(ZC_ASSERT_NONNULL(module.loops(node)));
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
      ctx.selectBlock(thenBlock);
      if (!statement(value.thenWrite)) return false;
      ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      ctx.selectBlock(elseBlock);
      if (value.elseWrite.isValid() && !statement(value.elseWrite)) return false;
      ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      ctx.selectBlock(join);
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
  locals.insert(binding.local.ordinal(), Local{target.local(), binding.type});
  if (!lexicalLocals.empty()) lexicalLocals.back().add(Local{target.local(), binding.type});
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
    if (!fallsThrough) return unsupported(source);
    if (destination == zc::none ||
        !into(value, zc::mv(ZC_ASSERT_NONNULL(destination)), initialization, span(value)))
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
      const auto proof = proofs.prove(copyMarker, local.type);
      if (!proof.is<checker::marker::MarkerProofPositive>()) return unsupported(source);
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
    result = read(zc::mv(dest));
  } else {
    result = operand(declaration.unsafeBlock.orDefault(value.value), value.resultType);
  }
  if (result == zc::none) return false;
  auto& operand = ZC_ASSERT_NONNULL(result);
  if (operand.kind() != MirOperandKind::Constant && isLexicalLocal(operand.place().local())) {
    auto resultSlot = storage(MirLocalKind::FunctionResult, value.resultType, value.sourceSpan);
    assign(resultSlot.clone(), MirRvalue::use(zc::mv(operand)), MirInitializationKind::Initialize,
           value.sourceSpan);
    result = read(zc::mv(resultSlot));
    if (result == zc::none) return false;
  }
  if (!cleanupLocals(0, value.sourceSpan)) return false;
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
  const auto emitCondition = [&] {
    ctx.selectBlock(header);
    if (loop.condition.isValid()) return branch(loop.condition, bodyBlock, exit, loop.sourceSpan);
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyBlock, loop.sourceSpan));
    return true;
  };
  if (!loop.isDoWhile && !emitCondition()) return false;
  ctx.pushLoopContext(detail::LoopContext{exit, continueTarget, lexicalLocals.size()});
  ctx.selectBlock(bodyBlock);
  if (loop.breakCondition.isValid()) {
    const auto remaining = ctx.reserveBlock(scope);
    if (!branch(loop.breakCondition, exit, remaining, loop.sourceSpan)) return false;
    ctx.selectBlock(remaining);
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
  const bool hasConditionExit = loop.condition.isValid() && (!loop.isDoWhile || reachesCondition);
  fallsThrough = hasConditionExit || context.hasBreak || loop.breakCondition.isValid();
  if (fallsThrough) ctx.selectBlock(exit);
  return true;
}

bool FunctionBuilder::loopJump(hir::HirLoopJumpKind kind, size_t depth, CompactSpan source) {
  auto& target = ctx.loopTarget(depth);
  if (!cleanupLocals(target.lexicalDepth, source)) return false;
  const bool isBreak = kind == hir::HirLoopJumpKind::Break;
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

zc::Maybe<MirPlace> FunctionBuilder::place(HirNodeId node) {
  ZC_IF_SOME(value, module.localReferences(node)) {
    ZC_IF_SOME(local, locals.find(value.local.ordinal())) {
      return localPlace(local.id, local.type);
    }
  }
  ZC_IF_SOME(value, module.parameterReferences(node)) {
    ZC_IF_SOME(local, parameter(value.parameter)) { return localPlace(local.id, local.type); }
  }
  ZC_IF_SOME(value, module.localIndexProjections(node)) {
    ZC_IF_SOME(local, locals.find(value.local.ordinal())) {
      return indexed(localPlace(local.id, local.type), value.index, value.type);
    }
  }
  ZC_IF_SOME(value, module.localFieldProjections(node)) {
    ZC_IF_SOME(local, locals.find(value.local.ordinal())) {
      return field(localPlace(local.id, local.type), value.field, value.type);
    }
  }
  ZC_IF_SOME(value, module.parameterFieldProjections(node)) {
    if (value.fieldIndex != 0) return zc::none;
    ZC_IF_SOME(local, parameter(value.parameter)) {
      return field(localPlace(local.id, local.type), value.field, value.type);
    }
  }
  return zc::none;
}

zc::Maybe<MirOperand> FunctionBuilder::operand(HirNodeId node, SemanticTypeId expected) {
  if (!expected.isValid()) expected = expressionType(node);
  if (!expected.isValid()) {
    unsupported(span(node));
    return zc::none;
  }
  ZC_IF_SOME(value, module.expressions(node)) {
    if (expected == value.type) return MirOperand::constant(value.type, value.value.clone());
    return zc::none;
  }
  ZC_IF_SOME(source, place(node)) {
    if (source.resultType() == expected) return read(zc::mv(source));
    ZC_IF_SOME(data, typeData(source.resultType())) {
      if (data.is<type::semantic::RawPointerTypeData>() &&
          data.get<type::semantic::RawPointerTypeData>().pointee == expected && unsafeDepth != 0) {
        return read(project(source, MirProjection::dereference(source.resultType(), expected)));
      }
    }
    return zc::none;
  }
  ZC_IF_SOME(block, module.unsafeBlocks(node)) {
    const auto previous = scope;
    scope = ctx.pushScope(scope, block.sourceSpan);
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter, scope,
                                                          block.sourceSpan));
    ++unsafeDepth;
    auto temp = storage(MirLocalKind::Temporary, expected, block.sourceSpan);
    const bool lowered =
        into(block.body, temp.clone(), MirInitializationKind::Initialize, span(block.body));
    --unsafeDepth;
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit, scope,
                                                          block.sourceSpan));
    scope = previous;
    if (!lowered) return zc::none;
    return read(zc::mv(temp));
  }
  if (module.localReferences(node) != zc::none || module.parameterReferences(node) != zc::none ||
      module.localFieldProjections(node) != zc::none ||
      module.localIndexProjections(node) != zc::none)
    return zc::none;
  auto temp = storage(MirLocalKind::Temporary, expected, span(node));
  if (!into(node, temp.clone(), MirInitializationKind::Initialize, span(node))) return zc::none;
  return read(zc::mv(temp));
}

zc::Maybe<MirOperand> FunctionBuilder::capture(MirOperand operand, SemanticTypeId type,
                                               CompactSpan source) {
  if (operand.kind() == MirOperandKind::Constant) return zc::mv(operand);
  auto temporary = storage(MirLocalKind::Temporary, type, source);
  assign(temporary.clone(), MirRvalue::use(zc::mv(operand)), MirInitializationKind::Initialize,
         source);
  return read(zc::mv(temporary));
}

bool FunctionBuilder::hasEvaluationEffects(HirNodeId node) {
  ZC_IF_SOME(cached, expressionEffects.find(node.ordinal())) { return cached; }
  bool effectful = false;
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
    case HirNodeKind::DirectCall:
    case HirNodeKind::ReceiverCall:
    case HirNodeKind::IndirectCall:
    case HirNodeKind::TaskSpawn:
    case HirNodeKind::TaskJoin:
    case HirNodeKind::ScopeExpression:
      effectful = true;
      break;
    case HirNodeKind::PrimitiveBinary: {
      const auto& value = ZC_ASSERT_NONNULL(module.primitiveBinaryOperations(node));
      effectful = hasEvaluationEffects(value.left) || hasEvaluationEffects(value.right);
      break;
    }
    case HirNodeKind::Conditional: {
      const auto& value = ZC_ASSERT_NONNULL(module.conditionals(node));
      effectful = hasEvaluationEffects(value.condition) ||
                  hasEvaluationEffects(value.thenReturnValue) ||
                  hasEvaluationEffects(value.elseReturnValue);
      break;
    }
    case HirNodeKind::LocalIndexProjection:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.localIndexProjections(node)).index);
      break;
    case HirNodeKind::DynUpcastExpression:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.dynUpcasts(node)).operand);
      break;
    case HirNodeKind::UnsafeBlock:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.unsafeBlocks(node)).body);
      break;
    case HirNodeKind::Aggregate:
      for (const auto& field : ZC_ASSERT_NONNULL(module.aggregates(node)).evaluatedElements) {
        if (hasEvaluationEffects(field.expression)) {
          effectful = true;
          break;
        }
      }
      break;
    default:
      break;
  }
  expressionEffects.insert(node.ordinal(), effectful);
  return effectful;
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
    case HirNodeKind::UnsafeBlock: {
      auto value = operand(node, type);
      if (value == zc::none) return false;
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
      ctx.selectBlock(thenBlock);
      if (!into(value.thenReturnValue, destination.clone(), initialization,
                this->span(value.thenReturnValue)))
        return false;
      ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      ctx.selectBlock(elseBlock);
      if (!into(value.elseReturnValue, zc::mv(destination), initialization,
                this->span(value.elseReturnValue)))
        return false;
      ctx.terminateBlock(MirTerminator::gotoTarget(join, value.sourceSpan));
      ctx.selectBlock(join);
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
    case HirNodeKind::DynUpcastExpression: {
      const auto& upcast = ZC_ASSERT_NONNULL(module.dynUpcasts(node));
      if (upcast.type != type) return unsupported(span);
      auto source = operand(upcast.operand, upcast.sourceType);
      if (source == zc::none) return false;
      assign(zc::mv(destination),
             MirRvalue::erase(zc::mv(ZC_ASSERT_NONNULL(source)), upcast.sourceType, upcast.type),
             initialization, span);
      return true;
    }
    case HirNodeKind::LocalBorrow: {
      const auto& value = ZC_ASSERT_NONNULL(module.localBorrows(node));
      const auto local = locals.find(value.local.ordinal());
      if (local == zc::none) return false;
      return borrow(zc::mv(destination), localPlace(ZC_ASSERT_NONNULL(local).id, value.sourceType),
                    value.mutability == type::semantic::Mutability::Const ? MirBorrowKind::Shared
                                                                          : MirBorrowKind::Mutable,
                    span);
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
      assign(zc::mv(destination), MirRvalue::functionAddress(value.closure, value.functionType),
             initialization, span);
      return true;
    }
    case HirNodeKind::DirectCall:
    case HirNodeKind::ReceiverCall: {
      if (initialization == MirInitializationKind::Overwrite ||
          destination.projections().size() != 0) {
        // The call initializes a fresh slot before the assignment updates the destination.
        // Its arguments can still read the old value of an overwritten local.
        auto temporary = storage(MirLocalKind::Temporary, type, span);
        if (!into(node, temporary.clone(), MirInitializationKind::Initialize, span)) return false;
        auto value = read(zc::mv(temporary));
        if (value == zc::none) return false;
        assign(zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(value))),
               initialization, span);
        return true;
      }
      ZC_IF_SOME(call, module.calls(node)) { return directCall(call, zc::mv(destination)); }
      return receiverCall(ZC_ASSERT_NONNULL(module.receiverCalls(node)), zc::mv(destination));
    }
    case HirNodeKind::IndirectCall:
      return indirectCall(ZC_ASSERT_NONNULL(module.indirectCalls(node)), zc::mv(destination));
    case HirNodeKind::TaskSpawn: {
      const auto& spawn = ZC_ASSERT_NONNULL(module.taskSpawns(node));
      auto argument = operand(spawn.argument);
      if (argument == zc::none) return false;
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
                             MirInitializationKind initialization, CompactSpan span) {
  using checker::PrimitiveOperation;
  auto left = operand(value.left, value.operandType);
  if (left == zc::none) return false;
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
    ctx.terminateBlock(MirTerminator::gotoTarget(join, span));
    ctx.selectBlock(shortCircuit);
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
  if (right == zc::none) return false;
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
    if (argument == zc::none) return false;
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
  if (value == zc::none) return false;
  assign(zc::mv(destination),
         MirRvalue::erase(zc::mv(ZC_ASSERT_NONNULL(value)), erasure.sourceType, erasure.targetType),
         initialization, span);
  return true;
}

bool FunctionBuilder::borrow(MirPlace destination, MirPlace source, MirBorrowKind kind,
                             CompactSpan span) {
  prepareRepeatedDestination(destination, span);
  ctx.appendStatement(
      MirStatement::borrowCreation(zc::mv(destination), kind, zc::mv(source), span));
  return true;
}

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
      if (value == zc::none) return false;
      if (index + 1 < lastEffectful) {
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
      source = zc::mv(temporary);
    } else {
      source = place(call.receiver);
      if (source == zc::none) {
        auto temporary = storage(MirLocalKind::Temporary, call.receiverSourceType, call.sourceSpan);
        if (!into(call.receiver, temporary.clone(), MirInitializationKind::Initialize,
                  span(call.receiver)))
          return false;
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
  zc::Vector<MirOperand> arguments;
  if (callee == zc::none || !appendArguments(arguments, call.arguments)) return false;
  prepareRepeatedDestination(destination, call.sourceSpan);
  const auto next = ctx.reserveBlock(scope);
  ctx.terminateBlock(MirTerminator::codePointerCall(
      zc::mv(ZC_ASSERT_NONNULL(callee)), zc::mv(arguments), MirCallEffect::noActivation(),
      zc::mv(destination), next, zc::none, call.sourceSpan));
  ctx.selectBlock(next);
  return true;
}

bool FunctionBuilder::unwrap(const hir::HirReturnStatement& value) {
  const auto tagType = declaration.errorUnwrapTagType;
  const auto predicateType = declaration.errorUnwrapBoolType;
  if (tagType == zc::none || predicateType == zc::none) return false;
  auto result = operand(value.value);
  if (result == zc::none) return false;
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
  ctx.terminateBlock(MirTerminator::unreachable(value.sourceSpan));
  ctx.selectBlock(success);
  auto payload = storage(MirLocalKind::FunctionResult, value.resultType, value.sourceSpan);
  assign(payload.clone(), MirRvalue::extractField(zc::mv(carrier), 1, value.resultType),
         MirInitializationKind::Initialize, value.sourceSpan);
  auto extracted = read(zc::mv(payload));
  if (extracted == zc::none) return false;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(extracted)), value.sourceSpan));
  fallsThrough = false;
  return true;
}

}  // namespace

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
