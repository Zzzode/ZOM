// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/mir-builder.h"

#include <cstddef>

#include "compiler/checker/body/marker-proof.h"
#include "compiler/hir/hir-call-arithmetic.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/mir/build/call-identity.h"
#include "compiler/mir/build/mir-fn-builder.h"
#include "compiler/mir/build/recursive-mir-builder.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::mir {
namespace {

/// \brief Unique pool lookup returning none on zero or duplicate matches.
///
/// Replicates the legacy HIR accessor helper semantics so the recursive arms and
/// the shape rail resolve a node identically; the duplicate-match case stays a
/// delegation back to the legacy rejection path.
template <typename Record>
zc::Maybe<const Record&> uniqueRecordFor(zc::ArrayPtr<const Record> records, hir::HirNodeId node) {
  zc::Maybe<const Record&> result;
  for (const auto& record : records) {
    if (record.node != node) continue;
    if (result != zc::none) return zc::none;
    result = record;
  }
  return result;
}

zc::Maybe<const hir::HirScalarLiteralExpression&> expressionFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.expressions(), node);
}

zc::Maybe<const hir::HirDirectCallExpression&> callFor(const hir::VerifiedHirModule& module,
                                                       hir::HirNodeId node) {
  return uniqueRecordFor(module.calls(), node);
}

zc::Maybe<const hir::HirClosureAddressExpression&> closureAddressFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.closureAddresses(), node);
}

zc::Maybe<const hir::HirIndirectCallExpression&> indirectCallFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.indirectCalls(), node);
}

zc::Maybe<const hir::HirParameterReferenceExpression&> parameterReferenceFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.parameterReferences(), node);
}

zc::Maybe<const hir::HirConditionalExpression&> conditionalFor(const hir::VerifiedHirModule& module,
                                                               hir::HirNodeId node) {
  return uniqueRecordFor(module.conditionals(), node);
}

zc::Maybe<const hir::HirReceiverCallExpression&> receiverCallFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.receiverCalls(), node);
}

MirBlockId blockId(uint32_t ordinal) {
  auto value = MirBlockId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

zc::Maybe<const hir::HirParameterReborrowExpression&> parameterReborrowFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.parameterReborrows(), node);
}

zc::Maybe<const hir::HirLocalBinding&> localFor(const hir::VerifiedHirModule& module,
                                                hir::HirNodeId node) {
  return uniqueRecordFor(module.locals(), node);
}

zc::Maybe<const hir::HirLocalWriteStatement&> localWriteFor(const hir::VerifiedHirModule& module,
                                                            hir::HirNodeId node) {
  return uniqueRecordFor(module.localWrites(), node);
}

zc::Maybe<const hir::HirLocalReferenceExpression&> localReferenceFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.localReferences(), node);
}

zc::Maybe<const hir::HirLocalFieldProjectionExpression&> localFieldProjectionFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.localFieldProjections(), node);
}

zc::Maybe<const hir::HirLocalBorrowExpression&> localBorrowFor(const hir::VerifiedHirModule& module,
                                                               hir::HirNodeId node) {
  return uniqueRecordFor(module.localBorrows(), node);
}

zc::Maybe<const hir::HirParameterFieldProjectionExpression&> parameterFieldProjectionFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.parameterFieldProjections(), node);
}

zc::Maybe<const hir::HirParameterFieldWriteStatement&> parameterFieldWriteFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.parameterFieldWrites(), node);
}

zc::Maybe<const hir::HirRawPointerWriteStatement&> rawPointerWriteFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.rawPointerWrites(), node);
}

zc::Maybe<const hir::HirNominalAggregateExpression&> aggregateFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.aggregates(), node);
}

zc::Maybe<const hir::HirPrimitiveBinaryExpression&> primitiveBinaryFor(
    const hir::VerifiedHirModule& module, hir::HirNodeId node) {
  return uniqueRecordFor(module.primitiveBinaryOperations(), node);
}

zc::Maybe<const hir::HirReturnStatement&> returnFor(const hir::VerifiedHirModule& module,
                                                    hir::HirNodeId node) {
  return uniqueRecordFor(module.returns(), node);
}

zc::Maybe<const hir::HirLoopStatement&> loopFor(const hir::VerifiedHirModule& module,
                                                hir::HirNodeId node) {
  return uniqueRecordFor(module.loops(), node);
}

/// \brief Resolves whether a semantic type id names the canonical Unit primitive.
bool isUnitSemanticType(const type::SemanticTypeStore& semanticTypes,
                        identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  auto primitive = lookup.get<type::SemanticTypeLookup>().data().primitiveKind();
  return primitive != zc::none &&
         ZC_ASSERT_NONNULL(primitive) == type::semantic::PrimitiveKind::Unit;
}

/// \brief Resolves a place use to a copy or move operand from the Copy marker
/// proof, replicating the legacy placeUse helper.
zc::Maybe<MirOperand> placeUse(checker::marker::MarkerProofEngine& proofs, identity::DefId copy,
                               MirPlace&& place) {
  const identity::SemanticTypeId type = place.resultType();
  const auto proof = proofs.prove(copy, type);
  if (proof.is<checker::marker::MarkerProofPositive>()) { return MirOperand::copy(zc::mv(place)); }
  if (proof.is<checker::marker::MarkerProofNegative>() ||
      proof.is<checker::marker::MarkerProofUnsatisfied>()) {
    return MirOperand::move(zc::mv(place));
  }
  return zc::none;
}

/// \brief Finds the source index of the parameter matching a parameter-reference
/// key, replicating the legacy linear key match.
zc::Maybe<size_t> parameterIndexFor(const hir::HirFunctionDeclaration& declaration,
                                    const identity::CallableParameterKey& parameter) {
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    if (declaration.parameters[i].key == parameter) return i;
  }
  return zc::none;
}

/// \brief Maps a primitive operation to its MIR relational operator.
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

/// \brief Maps a primitive operation to its MIR arithmetic operator.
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
    // Logical short-circuit operators lower to bitwise And/Or: the admitted
    // HIR slice only accepts side-effect-free operands (literals, parameters,
    // earlier locals), so short-circuit and bitwise evaluation coincide.
    case checker::PrimitiveOperation::LogicalAnd:
      return MirArithmeticOperator::BitAnd;
    case checker::PrimitiveOperation::LogicalOr:
      return MirArithmeticOperator::BitOr;
    default:
      return zc::none;
  }
}

/// \brief Builds one MIR leaf operand for a primitive-binary initializer: a
/// scalar constant, a parameter place-use, or an earlier user-local
/// place-use. Projected and later-local operands return none.
zc::Maybe<MirOperand> binaryLeafOperand(
    const hir::VerifiedHirModule& hirModule, const hir::HirFunctionDeclaration& declaration,
    hir::HirNodeId operandNode, zc::ArrayPtr<MirLocalId> parameterLocals,
    zc::ArrayPtr<MirLocalId> userLocals, size_t bindingIndex, identity::SemanticTypeId operandType,
    checker::marker::MarkerProofEngine& proofs, identity::DefId copyMarker) {
  if (auto literal = expressionFor(hirModule, operandNode); literal != zc::none) {
    if (ZC_ASSERT_NONNULL(literal).type != operandType) return zc::none;
    return MirOperand::constant(operandType, ZC_ASSERT_NONNULL(literal).value.clone());
  }
  if (auto parameter = parameterReferenceFor(hirModule, operandNode); parameter != zc::none) {
    const auto& value = ZC_ASSERT_NONNULL(parameter);
    auto index = parameterIndexFor(declaration, value.parameter);
    if (index == zc::none || value.type != operandType ||
        value.category != hir::HirValueCategory::Place) {
      return zc::none;
    }
    zc::Vector<MirProjection> projections;
    return placeUse(proofs, copyMarker,
                    MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], operandType,
                             zc::mv(projections), operandType));
  }
  if (auto reference = localReferenceFor(hirModule, operandNode); reference != zc::none) {
    const auto& value = ZC_ASSERT_NONNULL(reference);
    if (value.type != operandType || value.category != hir::HirValueCategory::Place ||
        value.local.ordinal() == 0 || value.local.ordinal() > static_cast<uint32_t>(bindingIndex)) {
      return zc::none;
    }
    zc::Vector<MirProjection> projections;
    return placeUse(proofs, copyMarker,
                    MirPlace(userLocals[value.local.ordinal() - 1], operandType,
                             zc::mv(projections), operandType));
  }
  return zc::none;
}

/// rief Shared context for recursive function lowering.
///
/// Groups the common parameters threaded through every shape-specific builder
/// and caches the per-dispatch derivations so each strategy resolves them
/// once instead of re-deriving them from the declaration and block.
struct LoweringContext {
  const hir::HirFunctionDeclaration& declaration;
  const hir::HirBlockStatement& block;
  const hir::VerifiedHirModule& hirModule;
  const checker::CheckerIdentityAuthority& identities;
  const type::SemanticTypeStore& semanticTypes;
  checker::marker::MarkerProofEngine& proofs;
  identity::DefId copyMarker;

  // Cached per-dispatch derivations.
  hir::HirNodeId returnNode;
  hir::HirNodeId valueNode;
  bool hasReceiver;
  bool hasUnsafeBlock;
  bool hasWriteUnsafeBlock;
  bool hasTrailingReturn;
  bool isDestructor;
  size_t statementCount;

  LoweringContext(const hir::HirFunctionDeclaration& decl, const hir::HirBlockStatement& blk,
                  const hir::VerifiedHirModule& module,
                  const checker::CheckerIdentityAuthority& ids,
                  const type::SemanticTypeStore& types, checker::marker::MarkerProofEngine& prfs,
                  identity::DefId copy)
      : declaration(decl),
        block(blk),
        hirModule(module),
        identities(ids),
        semanticTypes(types),
        proofs(prfs),
        copyMarker(copy),
        returnNode(),
        valueNode(),
        hasReceiver(decl.receiver != zc::none),
        hasUnsafeBlock(decl.unsafeBlock != zc::none),
        hasWriteUnsafeBlock(decl.writeUnsafeBlock != zc::none),
        hasTrailingReturn(false),
        isDestructor(false),
        statementCount(blk.statements.size()) {
    auto def = identities.definition(decl.definition);
    ZC_IF_SOME(d, def) { isDestructor = d.record().kind() == identity::DefinitionKind::Destructor; }
    if (statementCount > 0) {
      auto ret = returnFor(hirModule, block.statements[statementCount - 1]);
      ZC_IF_SOME(r, ret) {
        returnNode = r.node;
        valueNode = r.value;
        hasTrailingReturn = true;
      }
    }
  }

  /// rief Returns the trailing return statement, or none when absent.
  zc::Maybe<const hir::HirReturnStatement&> sourceReturn() const {
    return returnFor(hirModule, returnNode);
  }
};

/// \brief Lowers a sequential N-local single-block body
/// (`let a = <lit/param/local>; ... let z = ...; return <local-or-param>;`,
/// N>=2): parameter locals occupy localId(1..P), user local i occupies
/// localId(P+i+1), and the single block holds StorageLive plus an Initialize
/// Assign per binding in source order followed by a Return of the selected
/// place. Each initializer is a scalar constant or a copy/move place-use of a
/// parameter or an earlier user local; literal-only bodies on parameterized
/// signatures still declare the parameter locals, unlike the dedicated
/// single-local rail. Aggregate, primitive-binary, nested-operand, and
/// unsafe-tail initializers return none so the legacy sequential rail keeps
/// them.
zc::Maybe<RecursiveFunctionProduct> buildSequentialLocalReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() < 2) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  auto sourceReturn = returnFor(hirModule, block.statements[block.statements.size() - 1]);
  if (sourceReturn == zc::none) return zc::none;

  // Resolve every leading binding; layer-local ordinals must be dense 1..N and
  // every binding carries an initializer. A prefix Increment binding
  // contributes a write statement immediately before its local binding node;
  // the write targets the incremented local (an earlier binding), and the
  // local binding's initializer is a local reference to that incremented
  // local. A postfix Increment binding contributes a write statement
  // immediately after its local binding node; the binding reads the old value
  // first, then the write fires.
  zc::Vector<const hir::HirLocalBinding*> bindings;
  zc::Vector<const hir::HirLocalWriteStatement*> bindingWrites;
  zc::Vector<bool> bindingWriteIsPostfix;
  {
    const hir::HirLocalWriteStatement* pendingWrite = nullptr;
    for (size_t i = 0; i + 1 < block.statements.size(); ++i) {
      auto write = localWriteFor(hirModule, block.statements[i]);
      if (write != zc::none) {
        if (pendingWrite != nullptr) return zc::none;
        pendingWrite = &ZC_ASSERT_NONNULL(write);
        continue;
      }
      auto sourceLocal = localFor(hirModule, block.statements[i]);
      if (sourceLocal == zc::none) return zc::none;
      const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
      if (binding.local.ordinal() != static_cast<uint32_t>(bindings.size() + 1) ||
          binding.initializer == zc::none) {
        return zc::none;
      }
      bindings.add(&binding);
      bindingWrites.add(pendingWrite);
      bindingWriteIsPostfix.add(false);
      pendingWrite = nullptr;
    }
    // A trailing write (after the last binding, before the return) is a
    // postfix increment write for the last binding.
    if (pendingWrite != nullptr) {
      if (bindings.empty()) return zc::none;
      bindingWrites[bindings.size() - 1] = pendingWrite;
      bindingWriteIsPostfix[bindings.size() - 1] = true;
      pendingWrite = nullptr;
    }
    if (pendingWrite != nullptr) return zc::none;
  }
  const size_t bindingCount = bindings.size();

  const hir::HirNodeId returnNode = ZC_ASSERT_NONNULL(sourceReturn).value;
  auto returnLocalReference = localReferenceFor(hirModule, returnNode);
  auto returnParameterReference = parameterReferenceFor(hirModule, returnNode);
  auto returnFieldProjection = localFieldProjectionFor(hirModule, returnNode);
  auto returnBinary = primitiveBinaryFor(hirModule, returnNode);
  if (returnFieldProjection != zc::none) return zc::none;
  if (returnLocalReference == zc::none && returnParameterReference == zc::none &&
      returnBinary == zc::none) {
    return zc::none;
  }

  // Ternary-initialized local: the last binding's initializer is a
  // HirConditionalExpression whose condition is a bool parameter or local
  // reference and whose arms are scalar literals. The return names the ternary
  // local. Lower to a four-block diamond: entry initializes the leading locals
  // and switches on the condition, the two arm blocks assign the branch
  // literals, and the join block returns the ternary local.
  {
    const size_t ternaryIndex = bindingCount - 1;
    hir::HirNodeId ternaryInitializerNode;
    ZC_IF_SOME(initializer, bindings[ternaryIndex]->initializer) {
      ternaryInitializerNode = initializer;
    }
    auto conditional = conditionalFor(hirModule, ternaryInitializerNode);
    if (conditional != zc::none && returnLocalReference != zc::none &&
        ZC_ASSERT_NONNULL(returnLocalReference).local.ordinal() ==
            static_cast<uint32_t>(ternaryIndex + 1)) {
      // The ternary path does not lower increment writes; reject if any binding
      // has an associated write.
      for (size_t i = 0; i < bindingCount; ++i) {
        if (bindingWrites[i] != nullptr) return zc::none;
      }
      const auto& cond = ZC_ASSERT_NONNULL(conditional);
      if (cond.type == declaration.resultType && cond.category == hir::HirValueCategory::Value) {
        auto conditionParameter = parameterReferenceFor(hirModule, cond.condition);
        auto conditionLocal = localReferenceFor(hirModule, cond.condition);
        auto conditionLiteral = expressionFor(hirModule, cond.condition);
        if (conditionParameter != zc::none || conditionLocal != zc::none ||
            conditionLiteral != zc::none) {
          auto thenLiteral = expressionFor(hirModule, cond.thenReturnValue);
          auto elseLiteral = expressionFor(hirModule, cond.elseReturnValue);
          if (thenLiteral != zc::none && elseLiteral != zc::none &&
              ZC_ASSERT_NONNULL(thenLiteral).type == declaration.resultType &&
              ZC_ASSERT_NONNULL(elseLiteral).type == declaration.resultType) {
            detail::MirFnCtx ctx;
            const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
            zc::Vector<MirLocalId> parameterLocals;
            for (size_t p = 0; p < declaration.parameters.size(); ++p) {
              parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter,
                                                   declaration.parameters[p].type, scope,
                                                   declaration.parameters[p].sourceSpan.clone()));
            }
            zc::Vector<MirLocalId> userLocals;
            for (size_t i = 0; i < bindingCount; ++i) {
              userLocals.add(ctx.declareLocal(MirLocalKind::UserLocal, bindings[i]->type, scope,
                                              bindings[i]->sourceSpan.clone()));
            }
            // A bool-literal condition needs a temporary to hold the value
            // for the SwitchInt discriminant.
            const bool conditionIsLiteral = conditionLiteral != zc::none;
            zc::Maybe<MirLocalId> conditionTemp;
            if (conditionIsLiteral) {
              conditionTemp = ctx.declareLocal(
                  MirLocalKind::Temporary, ZC_ASSERT_NONNULL(conditionLiteral).type, scope,
                  ZC_ASSERT_NONNULL(conditionLiteral).sourceSpan.clone());
            }
            const MirBlockId entry = ctx.beginBlock(scope);
            (void)entry;
            // Initialize the leading (non-ternary) locals.
            for (size_t i = 0; i < ternaryIndex; ++i) {
              const auto& binding = *bindings[i];
              hir::HirNodeId initializerNode;
              ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
              auto literal = expressionFor(hirModule, initializerNode);
              auto localReference = localReferenceFor(hirModule, initializerNode);
              auto parameterReference = parameterReferenceFor(hirModule, initializerNode);
              if (aggregateFor(hirModule, initializerNode) != zc::none ||
                  primitiveBinaryFor(hirModule, initializerNode) != zc::none ||
                  conditionalFor(hirModule, initializerNode) != zc::none) {
                return zc::none;
              }
              const int present = (literal != zc::none ? 1 : 0) +
                                  (localReference != zc::none ? 1 : 0) +
                                  (parameterReference != zc::none ? 1 : 0);
              if (present != 1) return zc::none;
              zc::Maybe<MirRvalue> rvalue;
              identity::SourceSpan assignSpan = binding.sourceSpan.clone();
              ZC_IF_SOME(value, literal) {
                if (value.type != binding.type || value.category != hir::HirValueCategory::Value) {
                  return zc::none;
                }
                rvalue = MirRvalue::use(MirOperand::constant(binding.type, value.value.clone()));
                assignSpan = value.sourceSpan.clone();
              }
              ZC_IF_SOME(value, localReference) {
                if (value.type != binding.type || value.category != hir::HirValueCategory::Place ||
                    value.local.ordinal() == 0 ||
                    value.local.ordinal() > static_cast<uint32_t>(i)) {
                  return zc::none;
                }
                zc::Vector<MirProjection> projections;
                auto operand = placeUse(proofs, copyMarker,
                                        MirPlace(userLocals[value.local.ordinal() - 1],
                                                 binding.type, zc::mv(projections), binding.type));
                if (operand == zc::none) return zc::none;
                rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
                assignSpan = value.sourceSpan.clone();
              }
              ZC_IF_SOME(value, parameterReference) {
                auto parameterIndex = parameterIndexFor(declaration, value.parameter);
                if (parameterIndex == zc::none || value.type != binding.type ||
                    value.category != hir::HirValueCategory::Place) {
                  return zc::none;
                }
                zc::Vector<MirProjection> projections;
                auto operand = placeUse(proofs, copyMarker,
                                        MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                                                 binding.type, zc::mv(projections), binding.type));
                if (operand == zc::none) return zc::none;
                rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
                assignSpan = value.sourceSpan.clone();
              }
              if (rvalue == zc::none) return zc::none;
              ctx.appendStatement(
                  MirStatement::storageLive(userLocals[i], binding.sourceSpan.clone()));
              zc::Vector<MirProjection> destinationProjections;
              ctx.appendStatement(
                  MirStatement::assign(MirPlace(userLocals[i], binding.type,
                                                zc::mv(destinationProjections), binding.type),
                                       zc::mv(ZC_ASSERT_NONNULL(rvalue)),
                                       MirInitializationKind::Initialize, zc::mv(assignSpan)));
            }
            // StorageLive the ternary local, then switch on the condition.
            ctx.appendStatement(MirStatement::storageLive(
                userLocals[ternaryIndex], bindings[ternaryIndex]->sourceSpan.clone()));
            zc::Maybe<MirOperand> discriminant;
            ZC_IF_SOME(literal, conditionLiteral) {
              if (literal.category != hir::HirValueCategory::Value) { return zc::none; }
              const MirLocalId temp = ZC_ASSERT_NONNULL(conditionTemp);
              ctx.appendStatement(MirStatement::storageLive(temp, literal.sourceSpan.clone()));
              zc::Vector<MirProjection> tempProjections;
              ctx.appendStatement(MirStatement::assign(
                  MirPlace(temp, literal.type, zc::mv(tempProjections), literal.type),
                  MirRvalue::use(MirOperand::constant(literal.type, literal.value.clone())),
                  MirInitializationKind::Initialize, literal.sourceSpan.clone()));
              zc::Vector<MirProjection> projections;
              discriminant =
                  placeUse(proofs, copyMarker,
                           MirPlace(temp, literal.type, zc::mv(projections), literal.type));
            }
            ZC_IF_SOME(param, conditionParameter) {
              auto parameterIndex = parameterIndexFor(declaration, param.parameter);
              if (parameterIndex == zc::none || param.category != hir::HirValueCategory::Place) {
                return zc::none;
              }
              zc::Vector<MirProjection> projections;
              discriminant = placeUse(proofs, copyMarker,
                                      MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                                               param.type, zc::mv(projections), param.type));
            }
            ZC_IF_SOME(local, conditionLocal) {
              if (local.category != hir::HirValueCategory::Place || local.local.ordinal() == 0 ||
                  local.local.ordinal() > static_cast<uint32_t>(ternaryIndex)) {
                return zc::none;
              }
              zc::Vector<MirProjection> projections;
              discriminant = placeUse(proofs, copyMarker,
                                      MirPlace(userLocals[local.local.ordinal() - 1], local.type,
                                               zc::mv(projections), local.type));
            }
            if (discriminant == zc::none) return zc::none;
            const MirBlockId thenBlock = ctx.peekBlockIdAt(0);
            const MirBlockId elseBlock = ctx.peekBlockIdAt(1);
            const MirBlockId joinBlock = ctx.peekBlockIdAt(2);
            zc::Vector<MirSwitchIntArm> arms;
            arms.add(
                MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), thenBlock});
            arms.add(
                MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), elseBlock});
            ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                        zc::mv(arms), elseBlock,
                                                        cond.sourceSpan.clone()));
            // Arm blocks: assign the branch literal then goto the join.
            const auto armBlock = [&](const hir::HirScalarLiteralExpression& literal) {
              (void)ctx.beginBlock(scope);
              zc::Vector<MirProjection> projections;
              ctx.appendStatement(MirStatement::assign(
                  MirPlace(userLocals[ternaryIndex], declaration.resultType, zc::mv(projections),
                           declaration.resultType),
                  MirRvalue::use(MirOperand::constant(literal.type, literal.value.clone())),
                  MirInitializationKind::Initialize, literal.sourceSpan.clone()));
              ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, literal.sourceSpan.clone()));
            };
            armBlock(ZC_ASSERT_NONNULL(thenLiteral));
            armBlock(ZC_ASSERT_NONNULL(elseLiteral));
            // Join block: return the ternary local.
            (void)ctx.beginBlock(scope);
            zc::Vector<MirProjection> returnProjections;
            auto returnOperand =
                placeUse(proofs, copyMarker,
                         MirPlace(userLocals[ternaryIndex], declaration.resultType,
                                  zc::mv(returnProjections), declaration.resultType));
            if (returnOperand == zc::none) return zc::none;
            ctx.terminateBlock(
                MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                           ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
            MirFunction function =
                ctx.finish(declaration.definition, MirFunctionKind::Function,
                           identity::DefinitionKind::Function, declaration.resultType,
                           declaration.sourceSpan.clone());
            zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
            return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
          }
        }
      }
    }
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  zc::Vector<MirLocalId> userLocals;
  for (size_t i = 0; i < bindingCount; ++i) {
    userLocals.add(ctx.declareLocal(MirLocalKind::UserLocal, bindings[i]->type, scope,
                                    bindings[i]->sourceSpan.clone()));
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  for (size_t i = 0; i < bindingCount; ++i) {
    const auto& binding = *bindings[i];
    // Lower the increment write for this binding. A prefix write overwrites
    // the incremented local (an earlier binding) with an arithmetic rvalue
    // before the binding's initializer reads the updated value. A postfix
    // write fires after the binding reads the old value.
    auto lowerIncrementWrite = [&](const hir::HirLocalWriteStatement& write) -> bool {
      auto writeBinary = primitiveBinaryFor(hirModule, write.value);
      if (writeBinary == zc::none) return false;
      const auto& binaryValue = ZC_ASSERT_NONNULL(writeBinary);
      if (!binaryValue.isIncrementDesugar) return false;
      auto arithmetic = arithmeticOperatorFor(binaryValue.operation);
      if (arithmetic == zc::none) return false;
      if (binaryValue.type != binding.type || binaryValue.operandType != binding.type) {
        return false;
      }
      auto left =
          binaryLeafOperand(hirModule, declaration, binaryValue.left, parameterLocals,
                            userLocals.asPtr(), i, binaryValue.operandType, proofs, copyMarker);
      auto right =
          binaryLeafOperand(hirModule, declaration, binaryValue.right, parameterLocals,
                            userLocals.asPtr(), i, binaryValue.operandType, proofs, copyMarker);
      if (left == zc::none || right == zc::none) return false;
      auto rvalue =
          MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                zc::mv(ZC_ASSERT_NONNULL(right)), binaryValue.type);
      if (write.local.ordinal() == 0 || write.local.ordinal() > static_cast<uint32_t>(i)) {
        return false;
      }
      zc::Vector<MirProjection> writeProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(userLocals[write.local.ordinal() - 1], write.type, zc::mv(writeProjections),
                   write.type),
          zc::mv(rvalue), MirInitializationKind::Overwrite, write.sourceSpan.clone()));
      return true;
    };
    // Prefix write: lower before the binding's assignment.
    if (bindingWrites[i] != nullptr && !bindingWriteIsPostfix[i]) {
      if (!lowerIncrementWrite(*bindingWrites[i])) return zc::none;
    }
    hir::HirNodeId initializerNode;
    ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
    auto literal = expressionFor(hirModule, initializerNode);
    auto aggregate = aggregateFor(hirModule, initializerNode);
    auto localReference = localReferenceFor(hirModule, initializerNode);
    auto parameterReference = parameterReferenceFor(hirModule, initializerNode);
    auto binary = primitiveBinaryFor(hirModule, initializerNode);
    // Aggregate and nested-operand initializers stay on the legacy rail.
    if (aggregate != zc::none) return zc::none;
    // A primitive-binary initializer (no nested binary operand) lowers to an
    // Arithmetic or Comparison rvalue over literal/parameter/local leaves.
    if (binary != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(binary);
      if (value.category != hir::HirValueCategory::Value || value.type != binding.type) {
        return zc::none;
      }
      // Both operands must themselves be leaves (a nested binary operand is
      // the Temporary family, which stays on the legacy rail).
      if (primitiveBinaryFor(hirModule, value.left) != zc::none ||
          primitiveBinaryFor(hirModule, value.right) != zc::none) {
        return zc::none;
      }
      auto comparison = comparisonOperatorFor(value.operation);
      auto arithmetic = arithmeticOperatorFor(value.operation);
      if (comparison == zc::none && arithmetic == zc::none) return zc::none;
      // An arithmetic rvalue has result type equal to its operand type; a
      // comparison rvalue yields bool with a distinct operand type.
      if (arithmetic != zc::none && value.type != value.operandType) return zc::none;
      auto left = binaryLeafOperand(hirModule, declaration, value.left, parameterLocals,
                                    userLocals.asPtr(), i, value.operandType, proofs, copyMarker);
      auto right = binaryLeafOperand(hirModule, declaration, value.right, parameterLocals,
                                     userLocals.asPtr(), i, value.operandType, proofs, copyMarker);
      if (left == zc::none || right == zc::none) return zc::none;
      zc::Maybe<MirRvalue> binaryRvalue;
      if (arithmetic != zc::none) {
        binaryRvalue =
            MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                  zc::mv(ZC_ASSERT_NONNULL(right)), value.type);
      } else {
        binaryRvalue =
            MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison), zc::mv(ZC_ASSERT_NONNULL(left)),
                                  zc::mv(ZC_ASSERT_NONNULL(right)), value.type);
      }
      ctx.appendStatement(MirStatement::storageLive(userLocals[i], binding.sourceSpan.clone()));
      zc::Vector<MirProjection> destinationProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(userLocals[i], binding.type, zc::mv(destinationProjections), binding.type),
          zc::mv(ZC_ASSERT_NONNULL(binaryRvalue)), MirInitializationKind::Initialize,
          value.sourceSpan.clone()));
      continue;
    }
    const int present = (literal != zc::none ? 1 : 0) + (localReference != zc::none ? 1 : 0) +
                        (parameterReference != zc::none ? 1 : 0);
    if (present != 1) { return zc::none; }

    zc::Maybe<MirRvalue> rvalue;
    identity::SourceSpan assignSpan = binding.sourceSpan.clone();
    ZC_IF_SOME(value, literal) {
      if (value.type != binding.type || value.category != hir::HirValueCategory::Value) {
        return zc::none;
      }
      rvalue = MirRvalue::use(MirOperand::constant(binding.type, value.value.clone()));
      assignSpan = value.sourceSpan.clone();
    }
    ZC_IF_SOME(value, localReference) {
      if (value.type != binding.type || value.category != hir::HirValueCategory::Place ||
          value.local.ordinal() == 0 || value.local.ordinal() > static_cast<uint32_t>(i)) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(userLocals[value.local.ordinal() - 1], binding.type,
                                       zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      assignSpan = value.sourceSpan.clone();
    }
    ZC_IF_SOME(value, parameterReference) {
      auto parameterIndex = parameterIndexFor(declaration, value.parameter);
      if (parameterIndex == zc::none || value.type != binding.type ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                                       binding.type, zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      assignSpan = value.sourceSpan.clone();
    }
    if (rvalue == zc::none) return zc::none;

    ctx.appendStatement(MirStatement::storageLive(userLocals[i], binding.sourceSpan.clone()));
    zc::Vector<MirProjection> destinationProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocals[i], binding.type, zc::mv(destinationProjections), binding.type),
        zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize, zc::mv(assignSpan)));
    // Postfix write: lower after the binding's assignment so the binding
    // reads the old value before the write fires.
    if (bindingWrites[i] != nullptr && bindingWriteIsPostfix[i]) {
      if (!lowerIncrementWrite(*bindingWrites[i])) return zc::none;
    }
  }

  zc::Maybe<MirOperand> returnOperand;
  // Binary return over the leading locals: `let x = ..; let y = ..;
  // return x <op> y;`. The result lands in a fresh temporary and that
  // temporary is what the Return terminator reads.
  ZC_IF_SOME(binaryValue, returnBinary) {
    if (binaryValue.type != declaration.resultType) { return zc::none; }
    auto arithmetic = arithmeticOperatorFor(binaryValue.operation);
    auto comparison = comparisonOperatorFor(binaryValue.operation);
    if (arithmetic == zc::none && comparison == zc::none) { return zc::none; }
    if (arithmetic != zc::none && binaryValue.type != binaryValue.operandType) { return zc::none; }
    // A one-level nested operand (`return a + b + c;`) evaluates into its own
    // temporary assigned a same-typed rvalue over its two leaves, and the outer
    // binary consumes a place-use of that temporary. This is the same shape the
    // binding-initializer rail emits.
    auto returnLeaf = [&](hir::HirNodeId operandNode,
                          identity::SemanticTypeId operandType) -> zc::Maybe<MirOperand> {
      auto leaf =
          binaryLeafOperand(hirModule, declaration, operandNode, parameterLocals,
                            userLocals.asPtr(), bindingCount, operandType, proofs, copyMarker);
      if (leaf != zc::none) { return leaf; }
      auto nested = primitiveBinaryFor(hirModule, operandNode);
      if (nested == zc::none) { return zc::none; }
      const auto& binary = ZC_ASSERT_NONNULL(nested);
      if (binary.type != operandType || binary.category != hir::HirValueCategory::Value) {
        return zc::none;
      }
      auto nestedArithmetic = arithmeticOperatorFor(binary.operation);
      auto nestedComparison = comparisonOperatorFor(binary.operation);
      if (nestedArithmetic == zc::none && nestedComparison == zc::none) { return zc::none; }
      auto innerLeft = binaryLeafOperand(hirModule, declaration, binary.left, parameterLocals,
                                         userLocals.asPtr(), bindingCount, binary.operandType,
                                         proofs, copyMarker);
      auto innerRight = binaryLeafOperand(hirModule, declaration, binary.right, parameterLocals,
                                          userLocals.asPtr(), bindingCount, binary.operandType,
                                          proofs, copyMarker);
      if (innerLeft == zc::none || innerRight == zc::none) { return zc::none; }
      zc::Maybe<MirRvalue> nestedRvalue;
      if (nestedArithmetic != zc::none) {
        nestedRvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(nestedArithmetic),
                                             zc::mv(ZC_ASSERT_NONNULL(innerLeft)),
                                             zc::mv(ZC_ASSERT_NONNULL(innerRight)), binary.type);
      } else {
        nestedRvalue = MirRvalue::comparison(ZC_ASSERT_NONNULL(nestedComparison),
                                             zc::mv(ZC_ASSERT_NONNULL(innerLeft)),
                                             zc::mv(ZC_ASSERT_NONNULL(innerRight)), binary.type);
      }
      const MirLocalId nestedTemp =
          ctx.declareLocal(MirLocalKind::Temporary, binary.type, scope, binary.sourceSpan.clone());
      ctx.appendStatement(MirStatement::storageLive(nestedTemp, binary.sourceSpan.clone()));
      zc::Vector<MirProjection> nestedProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(nestedTemp, binary.type, zc::mv(nestedProjections), binary.type),
          zc::mv(ZC_ASSERT_NONNULL(nestedRvalue)), MirInitializationKind::Initialize,
          binary.sourceSpan.clone()));
      zc::Vector<MirProjection> tempProjections;
      return placeUse(proofs, copyMarker,
                      MirPlace(nestedTemp, operandType, zc::mv(tempProjections), operandType));
    };
    auto binaryLeft = returnLeaf(binaryValue.left, binaryValue.operandType);
    auto binaryRight = returnLeaf(binaryValue.right, binaryValue.operandType);
    if (binaryLeft == zc::none || binaryRight == zc::none) { return zc::none; }
    const MirLocalId binaryTemp = ctx.declareLocal(MirLocalKind::Temporary, binaryValue.type, scope,
                                                   binaryValue.sourceSpan.clone());
    ctx.appendStatement(MirStatement::storageLive(binaryTemp, binaryValue.sourceSpan.clone()));
    zc::Maybe<MirRvalue> binaryRvalue;
    if (arithmetic != zc::none) {
      binaryRvalue = MirRvalue::arithmetic(
          ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(binaryLeft)),
          zc::mv(ZC_ASSERT_NONNULL(binaryRight)), binaryValue.type);
    } else {
      binaryRvalue = MirRvalue::comparison(
          ZC_ASSERT_NONNULL(comparison), zc::mv(ZC_ASSERT_NONNULL(binaryLeft)),
          zc::mv(ZC_ASSERT_NONNULL(binaryRight)), binaryValue.type);
    }
    zc::Vector<MirProjection> binaryProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(binaryTemp, binaryValue.type, zc::mv(binaryProjections), binaryValue.type),
        zc::mv(ZC_ASSERT_NONNULL(binaryRvalue)), MirInitializationKind::Initialize,
        binaryValue.sourceSpan.clone()));
    zc::Vector<MirProjection> resultProjections;
    returnOperand = placeUse(
        proofs, copyMarker,
        MirPlace(binaryTemp, binaryValue.type, zc::mv(resultProjections), binaryValue.type));
  }
  ZC_IF_SOME(reference, returnLocalReference) {
    if (returnOperand != zc::none) { return zc::none; }
    if (reference.type != declaration.resultType ||
        reference.category != hir::HirValueCategory::Place || reference.local.ordinal() == 0 ||
        reference.local.ordinal() > static_cast<uint32_t>(bindingCount)) {
      return zc::none;
    }
    zc::Vector<MirProjection> projections;
    returnOperand = placeUse(proofs, copyMarker,
                             MirPlace(userLocals[reference.local.ordinal() - 1], reference.type,
                                      zc::mv(projections), reference.type));
  }
  ZC_IF_SOME(reference, returnParameterReference) {
    auto parameterIndex = parameterIndexFor(declaration, reference.parameter);
    if (parameterIndex == zc::none || reference.type != declaration.resultType ||
        reference.category != hir::HirValueCategory::Place) {
      return zc::none;
    }
    zc::Vector<MirProjection> projections;
    returnOperand = placeUse(proofs, copyMarker,
                             MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                                      reference.type, zc::mv(projections), reference.type));
  }
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f(...) -> T { return <literal>; }`: one root scope, no
/// locals, one empty entry block returning the scalar constant. Byte-identical
/// to the legacy fallthrough scalar construction. An inherent method
/// (`fn m(this) -> T { return <literal>; }`) additionally declares its
/// implicit `this` receiver as the leading parameter local, which the admitted
/// scalar body never reads. When the body is wrapped in an unsafe block, the
/// entry block carries Enter/Exit unsafe-scope boundary statements on a child
/// source scope so the ownership overlay can acknowledge the unsafe region.
zc::Maybe<RecursiveFunctionProduct> buildScalarReturn(
    const LoweringContext& lctx, const hir::HirScalarLiteralExpression& literal) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  const bool isMethod = declaration.receiver != zc::none;
  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  ZC_IF_SOME(receiver, declaration.receiver) {
    ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());
  }
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // Unsafe blocks wrap the scalar body in Enter/Exit scope boundary statements
  // so the MIR verifier and ownership overlay can acknowledge the unsafe region.
  ZC_IF_SOME(unsafeNode, declaration.unsafeBlock) {
    zc::Maybe<const hir::HirUnsafeBlockExpression&> unsafeBlock;
    for (const auto& candidate : hirModule.unsafeBlocks()) {
      if (candidate.node != unsafeNode) continue;
      if (unsafeBlock != zc::none) return zc::none;
      unsafeBlock = candidate;
    }
    if (unsafeBlock == zc::none) return zc::none;
    const auto& unsafe = ZC_ASSERT_NONNULL(unsafeBlock);
    const auto unsafeScope = ctx.pushScope(scope, unsafe.sourceSpan.clone());
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
  }

  ctx.terminateBlock(MirTerminator::returnValue(
      MirOperand::constant(declaration.resultType, literal.value.clone()),
      sourceReturn.sourceSpan.clone()));

  MirFunction function =
      ctx.finish(declaration.definition, MirFunctionKind::Function,
                 isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function,
                 declaration.resultType, declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f(ptr: *const T) -> T { return unsafe { *ptr }; }`: one
/// root scope plus a child unsafe scope, one parameter local carrying the raw
/// pointer, one block with Enter/Exit unsafe-scope boundary statements, and a
/// Return of a copy/move place-use rooted at the parameter local through a
/// single [Dereference(*const T -> T)] projection.
zc::Maybe<RecursiveFunctionProduct> buildRawDereferenceReturn(
    const LoweringContext& lctx, const hir::HirParameterReferenceExpression& source) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (declaration.unsafeBlock == zc::none) return zc::none;
  if (declaration.receiver != zc::none) return zc::none;

  auto paramIndex = parameterIndexFor(declaration, source.parameter);
  if (paramIndex == zc::none) return zc::none;
  const auto& param = declaration.parameters[ZC_ASSERT_NONNULL(paramIndex)];

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId paramLocal =
      ctx.declareLocal(MirLocalKind::Parameter, param.type, scope, source.sourceSpan.clone());
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // Unsafe blocks wrap the body in Enter/Exit scope boundary statements so the
  // MIR verifier and ownership overlay can acknowledge the unsafe region.
  zc::Maybe<const hir::HirUnsafeBlockExpression&> unsafeBlock;
  for (const auto& candidate : hirModule.unsafeBlocks()) {
    if (candidate.node != ZC_ASSERT_NONNULL(declaration.unsafeBlock)) continue;
    if (unsafeBlock != zc::none) return zc::none;
    unsafeBlock = candidate;
  }
  if (unsafeBlock == zc::none) return zc::none;
  const auto& unsafe = ZC_ASSERT_NONNULL(unsafeBlock);
  const auto unsafeScope = ctx.pushScope(scope, unsafe.sourceSpan.clone());
  ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                        unsafeScope, unsafe.sourceSpan.clone()));

  // Read the pointee inside the unsafe region. The dereference must be a
  // statement between Enter and Exit, not part of the Return terminator: the
  // ownership overlay walks statements in order, so a dereference carried by
  // the terminator is observed after Exit has closed the region and has no
  // acknowledgement to attach. The read therefore stores into a result local
  // that the Return then copies out.
  const MirLocalId result = ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType,
                                             scope, sourceReturn.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(result, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::dereference(param.type, declaration.resultType));
  auto dereferenceOperand =
      placeUse(proofs, copyMarker,
               MirPlace(paramLocal, param.type, zc::mv(projections), declaration.resultType));
  if (dereferenceOperand == zc::none) return zc::none;
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(
      MirStatement::assign(MirPlace(result, declaration.resultType, zc::mv(destinationProjections),
                                    declaration.resultType),
                           MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(dereferenceOperand))),
                           MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));

  ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                        unsafeScope, unsafe.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(result, declaration.resultType, zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;

  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `unsafe { *ptr = <lit>; }; return unsafe { *ptr };` where
/// `ptr` is a `*mut T` parameter: one root scope, one parameter local carrying
/// the raw pointer, two unsafe scope boundary pairs (write and return), an
/// Overwrite assign to a [Dereference] projection on the parameter place, and
/// a Return of a copy/move place-use through the same [Dereference] projection.
zc::Maybe<RecursiveFunctionProduct> buildRawPointerWriteReturn(
    const LoweringContext& lctx, const hir::HirRawPointerWriteStatement& sourceWrite,
    const hir::HirScalarLiteralExpression& writeLiteral,
    const hir::HirParameterReferenceExpression& source) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (declaration.writeUnsafeBlock == zc::none) return zc::none;
  if (declaration.unsafeBlock == zc::none) return zc::none;
  if (declaration.receiver != zc::none) return zc::none;
  if (sourceWrite.type != declaration.resultType || writeLiteral.type != declaration.resultType ||
      source.type != sourceWrite.pointerType) {
    return zc::none;
  }

  auto paramIndex = parameterIndexFor(declaration, source.parameter);
  if (paramIndex == zc::none) return zc::none;
  const auto& param = declaration.parameters[ZC_ASSERT_NONNULL(paramIndex)];

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId paramLocal =
      ctx.declareLocal(MirLocalKind::Parameter, param.type, scope, source.sourceSpan.clone());
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // Write unsafe scope: Enter/Exit boundary pair delimiting the write region.
  zc::Maybe<const hir::HirUnsafeBlockExpression&> writeUnsafeBlock;
  for (const auto& candidate : hirModule.unsafeBlocks()) {
    if (candidate.node != ZC_ASSERT_NONNULL(declaration.writeUnsafeBlock)) continue;
    if (writeUnsafeBlock != zc::none) return zc::none;
    writeUnsafeBlock = candidate;
  }
  if (writeUnsafeBlock == zc::none) return zc::none;
  const auto& writeUnsafe = ZC_ASSERT_NONNULL(writeUnsafeBlock);
  const auto writeUnsafeScope = ctx.pushScope(scope, writeUnsafe.sourceSpan.clone());
  ctx.appendStatement(MirStatement::unsafeScopeBoundary(
      MirUnsafeScopeBoundaryKind::Enter, writeUnsafeScope, writeUnsafe.sourceSpan.clone()));

  // Overwrite the pointee through the [Dereference] projection.
  zc::Vector<MirProjection> writeProjections;
  writeProjections.add(MirProjection::dereference(param.type, declaration.resultType));
  ctx.appendStatement(MirStatement::assign(
      MirPlace(paramLocal, param.type, zc::mv(writeProjections), declaration.resultType),
      MirRvalue::use(MirOperand::constant(declaration.resultType, writeLiteral.value.clone())),
      MirInitializationKind::Overwrite, sourceWrite.sourceSpan.clone()));

  ctx.appendStatement(MirStatement::unsafeScopeBoundary(
      MirUnsafeScopeBoundaryKind::Exit, writeUnsafeScope, writeUnsafe.sourceSpan.clone()));

  // Return unsafe scope: Enter/Exit boundary pair delimiting the read region.
  zc::Maybe<const hir::HirUnsafeBlockExpression&> returnUnsafeBlock;
  for (const auto& candidate : hirModule.unsafeBlocks()) {
    if (candidate.node != ZC_ASSERT_NONNULL(declaration.unsafeBlock)) continue;
    if (returnUnsafeBlock != zc::none) return zc::none;
    returnUnsafeBlock = candidate;
  }
  if (returnUnsafeBlock == zc::none) return zc::none;
  const auto& returnUnsafe = ZC_ASSERT_NONNULL(returnUnsafeBlock);
  const auto returnUnsafeScope = ctx.pushScope(scope, returnUnsafe.sourceSpan.clone());
  ctx.appendStatement(MirStatement::unsafeScopeBoundary(
      MirUnsafeScopeBoundaryKind::Enter, returnUnsafeScope, returnUnsafe.sourceSpan.clone()));

  // Read the pointee inside the return-unsafe region. A dereference carried by
  // the Return terminator would be observed by the ownership overlay after
  // Exit closed the region, leaving it unacknowledged, so the read stores into
  // a result local between Enter and Exit.
  const MirLocalId result = ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType,
                                             scope, sourceReturn.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(result, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> readProjections;
  readProjections.add(MirProjection::dereference(param.type, declaration.resultType));
  auto readOperand =
      placeUse(proofs, copyMarker,
               MirPlace(paramLocal, param.type, zc::mv(readProjections), declaration.resultType));
  if (readOperand == zc::none) return zc::none;
  zc::Vector<MirProjection> readDestinationProjections;
  ctx.appendStatement(
      MirStatement::assign(MirPlace(result, declaration.resultType,
                                    zc::mv(readDestinationProjections), declaration.resultType),
                           MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(readOperand))),
                           MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));

  ctx.appendStatement(MirStatement::unsafeScopeBoundary(
      MirUnsafeScopeBoundaryKind::Exit, returnUnsafeScope, returnUnsafe.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(result, declaration.resultType, zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;

  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn m(this) -> T { return this.field; }` on a shared or
/// mutating receiver: one root scope, one receiver parameter local carrying
/// the receiver reference, and a Return of a copy/move place-use rooted at that
/// local through [Dereference(&Owner -> Owner), Field(Owner -> T)].
zc::Maybe<RecursiveFunctionProduct> buildReceiverFieldReturn(
    const LoweringContext& lctx, const hir::HirParameterFieldProjectionExpression& projection) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
  if (projection.type != declaration.resultType ||
      projection.category != hir::HirValueCategory::Place) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());

  zc::Vector<MirProjection> projections;
  // A borrowed Shared/Mutable receiver is a reference, so the field read starts
  // with a dereference. A by-value Move receiver is the owner nominal itself,
  // so the projection is a single field step with no dereference, matching the
  // ordinary by-value parameter field return.
  auto receiverLookup = lctx.semanticTypes.get(receiver.type);
  const bool byValueReceiver =
      receiverLookup.is<type::SemanticTypeLookup>() &&
      receiverLookup.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>();
  if (!byValueReceiver) {
    projections.add(MirProjection::dereference(receiver.type, projection.receiverType));
  }
  projections.add(MirProjection::field(projection.field, projection.receiverType, projection.type));
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(ZC_ASSERT_NONNULL(MirLocalId::fromOrdinal(1)),
                                         receiver.type, zc::mv(projections), projection.type));
  if (returnOperand == zc::none) return zc::none;

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f(p: Owner) -> T { return p.field; }` for an ordinary
/// by-value struct parameter: one root scope, one Parameter local carrying the
/// nominal owner, and a Return of a copy/move place-use rooted at that local
/// through a single [Field(Owner -> T)] projection (no dereference, unlike the
/// receiver twin).
zc::Maybe<RecursiveFunctionProduct> buildByValueParameterFieldReturn(
    const LoweringContext& lctx, const hir::HirParameterFieldProjectionExpression& projection) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  if (projection.type != declaration.resultType ||
      projection.category != hir::HirValueCategory::Place) {
    return zc::none;
  }
  if (declaration.parameters.size() != 1 || declaration.parameters[0].key != projection.parameter ||
      declaration.parameters[0].type != projection.receiverType) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId parameterLocal =
      ctx.declareLocal(MirLocalKind::Parameter, projection.receiverType, scope,
                       declaration.parameters[0].sourceSpan.clone());
  if (parameterLocal.ordinal() != 1) return zc::none;

  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(projection.field, projection.receiverType, projection.type));
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(parameterLocal, projection.receiverType, zc::mv(projections), projection.type));
  if (returnOperand == zc::none) return zc::none;

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers the method parameter-binary return
/// `fn m(this, p0..pN-1) -> T { return <parameter|literal> OP <parameter|literal>; }`:
/// the receiver leads the parameter locals, one FunctionResult local holds the
/// arithmetic/comparison rvalue, and the entry block stores it live, assigns
/// the result, and returns a place-use of that local.
zc::Maybe<RecursiveFunctionProduct> buildMethodBinaryReturn(
    const LoweringContext& lctx, const hir::HirPrimitiveBinaryExpression& binary) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  auto arithmetic = arithmeticOperatorFor(binary.operation);
  auto comparison = comparisonOperatorFor(binary.operation);
  if (arithmetic == zc::none && comparison == zc::none) return zc::none;
  if (arithmetic != zc::none && binary.type != binary.operandType) return zc::none;

  // Each operand is a scalar literal or a place-use of an ordinary parameter.
  // Receiver-field and nested-binary operands keep their own lowering shapes.
  auto operandFor = [&](hir::HirNodeId operandNode,
                        zc::ArrayPtr<MirLocalId> parameterLocals) -> zc::Maybe<MirOperand> {
    if (auto literal = expressionFor(hirModule, operandNode); literal != zc::none) {
      if (ZC_ASSERT_NONNULL(literal).type != binary.operandType) return zc::none;
      return MirOperand::constant(binary.operandType, ZC_ASSERT_NONNULL(literal).value.clone());
    }
    if (auto parameter = parameterReferenceFor(hirModule, operandNode); parameter != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(parameter);
      auto index = parameterIndexFor(declaration, value.parameter);
      if (index == zc::none || value.type != binary.operandType ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      return placeUse(proofs, copyMarker,
                      MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], binary.operandType,
                               zc::mv(projections), binary.operandType));
    }
    return zc::none;
  };

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (const auto& parameter : declaration.parameters) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope,
                                         parameter.sourceSpan.clone()));
  }
  const MirLocalId result = ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType,
                                             scope, sourceReturn.sourceSpan.clone());

  auto left = operandFor(binary.left, parameterLocals.asPtr());
  auto right = operandFor(binary.right, parameterLocals.asPtr());
  if (left == zc::none || right == zc::none) return zc::none;

  zc::Maybe<MirRvalue> rvalue;
  if (arithmetic != zc::none) {
    rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                   zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
  } else {
    rvalue = MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison), zc::mv(ZC_ASSERT_NONNULL(left)),
                                   zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(result, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(
      MirStatement::assign(MirPlace(result, declaration.resultType, zc::mv(destinationProjections),
                                    declaration.resultType),
                           zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize,
                           binary.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(result, declaration.resultType, zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers the free-function parameter-binary return
/// `fn f(p0..pN-1) -> T { return <parameter|literal> OP <parameter|literal>; }`:
/// one FunctionResult local holds the arithmetic/comparison rvalue, and the
/// entry block stores it live, assigns it, and returns a place-use of that
/// local.
zc::Maybe<RecursiveFunctionProduct> buildFreeFunctionBinaryReturn(
    const LoweringContext& lctx, const hir::HirPrimitiveBinaryExpression& binary) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  auto arithmetic = arithmeticOperatorFor(binary.operation);
  auto comparison = comparisonOperatorFor(binary.operation);
  if (arithmetic == zc::none && comparison == zc::none) return zc::none;
  if (arithmetic != zc::none && binary.type != binary.operandType) return zc::none;

  // Each operand is a scalar literal or a place-use of an ordinary parameter.
  auto operandFor = [&](hir::HirNodeId operandNode,
                        zc::ArrayPtr<MirLocalId> parameterLocals) -> zc::Maybe<MirOperand> {
    if (auto literal = expressionFor(hirModule, operandNode); literal != zc::none) {
      if (ZC_ASSERT_NONNULL(literal).type != binary.operandType) return zc::none;
      return MirOperand::constant(binary.operandType, ZC_ASSERT_NONNULL(literal).value.clone());
    }
    if (auto parameter = parameterReferenceFor(hirModule, operandNode); parameter != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(parameter);
      auto index = parameterIndexFor(declaration, value.parameter);
      if (index == zc::none || value.type != binary.operandType ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      return placeUse(proofs, copyMarker,
                      MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], binary.operandType,
                               zc::mv(projections), binary.operandType));
    }
    return zc::none;
  };

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (const auto& parameter : declaration.parameters) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope,
                                         parameter.sourceSpan.clone()));
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // Recursively lower an operand. A scalar literal or parameter resolves to a
  // constant or place-use directly; a one-level nested binary lowers to a fresh
  // Temporary local assigned an arithmetic rvalue, and the operand becomes a
  // place-use of that temporary. Any other operand shape returns none so the
  // capability stays a drain.
  auto lowerOperandImpl = [&](auto&& self, hir::HirNodeId operandNode,
                              identity::SemanticTypeId operandType) -> zc::Maybe<MirOperand> {
    if (auto nestedBinary = primitiveBinaryFor(hirModule, operandNode); nestedBinary != zc::none) {
      const auto& nested = ZC_ASSERT_NONNULL(nestedBinary);
      if (nested.type != operandType) { return zc::none; }
      auto nestedArithmetic = arithmeticOperatorFor(nested.operation);
      if (nestedArithmetic == zc::none) { return zc::none; }
      auto nestedLeft = self(self, nested.left, nested.operandType);
      auto nestedRight = self(self, nested.right, nested.operandType);
      if (nestedLeft == zc::none || nestedRight == zc::none) { return zc::none; }
      const MirLocalId temp =
          ctx.declareLocal(MirLocalKind::Temporary, nested.type, scope, nested.sourceSpan.clone());
      ctx.appendStatement(MirStatement::storageLive(temp, nested.sourceSpan.clone()));
      zc::Vector<MirProjection> tempProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(temp, nested.type, zc::mv(tempProjections), nested.type),
          MirRvalue::arithmetic(ZC_ASSERT_NONNULL(nestedArithmetic),
                                zc::mv(ZC_ASSERT_NONNULL(nestedLeft)),
                                zc::mv(ZC_ASSERT_NONNULL(nestedRight)), nested.type),
          MirInitializationKind::Initialize, nested.sourceSpan.clone()));
      zc::Vector<MirProjection> useProjections;
      return placeUse(proofs, copyMarker,
                      MirPlace(temp, operandType, zc::mv(useProjections), operandType));
    }
    return operandFor(operandNode, parameterLocals.asPtr());
  };
  auto lowerOperand = [&](hir::HirNodeId operandNode, identity::SemanticTypeId operandType) {
    return lowerOperandImpl(lowerOperandImpl, operandNode, operandType);
  };

  auto left = lowerOperand(binary.left, binary.operandType);
  auto right = lowerOperand(binary.right, binary.operandType);
  if (left == zc::none || right == zc::none) return zc::none;

  zc::Maybe<MirRvalue> rvalue;
  if (arithmetic != zc::none) {
    rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                   zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
  } else {
    rvalue = MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison), zc::mv(ZC_ASSERT_NONNULL(left)),
                                   zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
  }

  // The result local is declared after any nested temporaries so the local order
  // stays [parameters ..., body temporaries ..., result], which the LIR scalar
  // body lowering relies on to identify the returned last local.
  const MirLocalId result = ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType,
                                             scope, sourceReturn.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(result, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(
      MirStatement::assign(MirPlace(result, declaration.resultType, zc::mv(destinationProjections),
                                    declaration.resultType),
                           zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize,
                           binary.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(result, declaration.resultType, zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers the receiver-field arithmetic return
/// `fn m(this) -> T { return this.<field> OP <literal>; }` (and the mirrored
/// operand order): the receiver leads the single parameter local, one
/// FunctionResult local holds the arithmetic rvalue whose field operand is a
/// [Dereference, Field] place-use of the receiver and whose other operand is a
/// scalar constant, and the entry block stores the result live, assigns it, and
/// returns a place-use of that local.
zc::Maybe<RecursiveFunctionProduct> buildReceiverFieldBinaryReturn(
    const LoweringContext& lctx, const hir::HirPrimitiveBinaryExpression& binary,
    const hir::HirParameterFieldProjectionExpression& projection,
    const checker::checked::CanonicalConstValue& literalValue, bool fieldIsLeft) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  (void)hirModule;
  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  auto arithmetic = arithmeticOperatorFor(binary.operation);
  if (arithmetic == zc::none) return zc::none;
  if (binary.type != binary.operandType || projection.type != binary.operandType) {
    return zc::none;
  }

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());
  const MirLocalId result = ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType,
                                             scope, sourceReturn.sourceSpan.clone());

  zc::Vector<MirProjection> fieldProjections;
  fieldProjections.add(MirProjection::dereference(receiver.type, projection.receiverType));
  fieldProjections.add(
      MirProjection::field(projection.field, projection.receiverType, projection.type));
  zc::Maybe<MirOperand> fieldOperand =
      placeUse(proofs, copyMarker,
               MirPlace(ZC_ASSERT_NONNULL(MirLocalId::fromOrdinal(1)), receiver.type,
                        zc::mv(fieldProjections), projection.type));
  if (fieldOperand == zc::none) return zc::none;
  auto literalOperand = MirOperand::constant(projection.type, literalValue.clone());

  zc::Maybe<MirRvalue> rvalue;
  if (fieldIsLeft) {
    rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic),
                                   zc::mv(ZC_ASSERT_NONNULL(fieldOperand)), zc::mv(literalOperand),
                                   binary.type);
  } else {
    rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(literalOperand),
                                   zc::mv(ZC_ASSERT_NONNULL(fieldOperand)), binary.type);
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(result, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(
      MirStatement::assign(MirPlace(result, declaration.resultType, zc::mv(destinationProjections),
                                    declaration.resultType),
                           zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize,
                           binary.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(result, declaration.resultType, zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f(p0..pN-1) -> R { return pK; }`, or the method twin
/// `fn m(this, p0..pN-1) -> R { return pK; }`: one root scope, parameter
/// locals in source order with the implicit receiver leading for a method,
/// one empty entry block returning a copy/move place-use of the referenced
/// parameter local. Byte-identical to the legacy parameter-return construction.
zc::Maybe<RecursiveFunctionProduct> buildParameterReturn(
    const LoweringContext& lctx, const hir::HirParameterReferenceExpression& reference) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  size_t referencedIndex = 0;
  bool referencedFound = false;
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    if (declaration.parameters[i].key == reference.parameter &&
        declaration.parameters[i].type == reference.type) {
      referencedIndex = i;
      referencedFound = true;
      break;
    }
  }
  if (!referencedFound) return zc::none;
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  const bool isMethod = declaration.receiver != zc::none;
  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  ZC_IF_SOME(receiver, declaration.receiver) {
    ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());
  }
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[i].type, scope,
                     declaration.parameters[i].sourceSpan.clone());
  }
  const auto referencedLocal = ZC_ASSERT_NONNULL(
      MirLocalId::fromOrdinal(static_cast<uint32_t>(referencedIndex + 1 + (isMethod ? 1 : 0))));
  zc::Vector<MirProjection> projections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(referencedLocal, reference.type, zc::mv(projections), reference.type));
  if (returnOperand == zc::none) return zc::none;

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function =
      ctx.finish(declaration.definition, MirFunctionKind::Function,
                 isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function,
                 declaration.resultType, declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f(p: &T) -> &T { return unsafe { &*p }; }` (the unsafe
/// wrapper is optional at the HIR shape level): one root scope, one Parameter
/// local carrying the reference, one Temporary local holding the reborrow, a
/// StorageLive for the temporary, a BorrowCreation whose destination is the
/// temporary and whose source is the parameter place through a [Dereference]
/// projection, and a Return of the copy/move place-use of the temporary. A
/// trailing unsafe block adds a child scope and Enter/Exit boundary statements
/// after the borrow, matching the legacy dedicated rail byte for byte.
zc::Maybe<RecursiveFunctionProduct> buildParameterReborrowReturn(
    const LoweringContext& lctx, const hir::HirParameterReborrowExpression& reborrow) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const auto& param = declaration.parameters[0];
  const MirLocalId parameterLocal =
      ctx.declareLocal(MirLocalKind::Parameter, param.type, scope, param.sourceSpan.clone());
  const MirLocalId temporaryLocal =
      ctx.declareLocal(MirLocalKind::Temporary, reborrow.type, scope, reborrow.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  ctx.appendStatement(MirStatement::storageLive(temporaryLocal, reborrow.sourceSpan.clone()));

  zc::Vector<MirProjection> destinationProjections;
  zc::Vector<MirProjection> sourceProjections;
  sourceProjections.add(MirProjection::dereference(reborrow.sourceType, reborrow.type));
  const MirBorrowKind borrowKind = reborrow.mutability == type::semantic::Mutability::Const
                                       ? MirBorrowKind::Shared
                                       : MirBorrowKind::Mutable;
  ctx.appendStatement(MirStatement::borrowCreation(
      MirPlace(temporaryLocal, reborrow.type, zc::mv(destinationProjections), reborrow.type),
      borrowKind,
      MirPlace(parameterLocal, reborrow.sourceType, zc::mv(sourceProjections), reborrow.type),
      reborrow.sourceSpan.clone()));

  // A trailing unsafe block wraps the reborrow in a child scope with
  // Enter/Exit boundary statements, matching the legacy rail layout.
  ZC_IF_SOME(unsafeNode, declaration.unsafeBlock) {
    zc::Maybe<const hir::HirUnsafeBlockExpression&> unsafeBlock;
    for (const auto& candidate : hirModule.unsafeBlocks()) {
      if (candidate.node != unsafeNode) continue;
      if (unsafeBlock != zc::none) return zc::none;
      unsafeBlock = candidate;
    }
    if (unsafeBlock == zc::none) return zc::none;
    const auto& unsafe = ZC_ASSERT_NONNULL(unsafeBlock);
    const MirSourceScopeId unsafeScope = ctx.pushScope(scope, unsafe.sourceSpan.clone());
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
  }

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(temporaryLocal, reborrow.type, zc::mv(returnProjections), reborrow.type));
  if (returnOperand == zc::none) return zc::none;

  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a local-alias reborrow return:
/// `fn f(p: &T) -> &T { let y = p; return &*y; }` (optionally wrapped in a
/// trailing unsafe block). One root scope, one Parameter local holding the
/// reference argument, one UserLocal copying the parameter, one Temporary
/// receiving the reborrow, and a Return of the copy/move place-use of the
/// temporary. The BorrowCreation source place carries a single Dereference
/// projection from the alias type to the reborrow type. A trailing unsafe
/// block adds a child source scope and Enter/Exit boundary statements.
zc::Maybe<RecursiveFunctionProduct> buildLocalAliasReborrowReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& sourceLocal,
    const hir::HirParameterReferenceExpression& initializer,
    const hir::HirParameterReborrowExpression& reborrow) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId parameterLocal =
      ctx.declareLocal(MirLocalKind::Parameter, initializer.type, scope,
                       declaration.parameters[0].sourceSpan.clone());
  const MirLocalId userLocal = ctx.declareLocal(MirLocalKind::UserLocal, sourceLocal.type, scope,
                                                sourceLocal.sourceSpan.clone());
  const MirLocalId temporary =
      ctx.declareLocal(MirLocalKind::Temporary, reborrow.type, scope, reborrow.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, sourceLocal.sourceSpan.clone()));
  zc::Vector<MirProjection> parameterProjections;
  auto initializerOperand = placeUse(
      proofs, copyMarker,
      MirPlace(parameterLocal, initializer.type, zc::mv(parameterProjections), initializer.type));
  if (initializerOperand == zc::none) return zc::none;
  zc::Vector<MirProjection> localProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, sourceLocal.type, zc::mv(localProjections), sourceLocal.type),
      MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(initializerOperand))),
      MirInitializationKind::Initialize, initializer.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(temporary, reborrow.sourceSpan.clone()));
  const auto borrowKind = reborrow.mutability == type::semantic::Mutability::Const
                              ? MirBorrowKind::Shared
                              : MirBorrowKind::Mutable;
  zc::Vector<MirProjection> destinationProjections;
  zc::Vector<MirProjection> sourceProjections;
  sourceProjections.add(MirProjection::dereference(reborrow.sourceType, reborrow.type));
  ctx.appendStatement(MirStatement::borrowCreation(
      MirPlace(temporary, reborrow.type, zc::mv(destinationProjections), reborrow.type), borrowKind,
      MirPlace(userLocal, reborrow.sourceType, zc::mv(sourceProjections), reborrow.type),
      reborrow.sourceSpan.clone()));

  // Trailing unsafe block: a child source scope plus Enter/Exit boundary
  // statements delimiting the reborrow region.
  ZC_IF_SOME(unsafeNode, declaration.unsafeBlock) {
    zc::Maybe<const hir::HirUnsafeBlockExpression&> unsafeBlock;
    for (const auto& candidate : hirModule.unsafeBlocks()) {
      if (candidate.node != unsafeNode) continue;
      if (unsafeBlock != zc::none) return zc::none;
      unsafeBlock = candidate;
    }
    if (unsafeBlock == zc::none) return zc::none;
    const auto& unsafe = ZC_ASSERT_NONNULL(unsafeBlock);
    const auto unsafeScope = ctx.pushScope(scope, unsafe.sourceSpan.clone());
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
  }

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(temporary, reborrow.type, zc::mv(returnProjections), reborrow.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f(...) -> T { let x = <literal>; return x; }`: one root
/// scope, one UserLocal at localId(1), StorageLive followed by an Initialize
/// Assign of the scalar constant, and a Return of the copy/move place-use of
/// the local. The legacy dedicated single-local rail declares no parameter
/// locals, allocates no function-result local, and emits no StorageDead, so
/// this arm reproduces exactly that layout byte for byte.
zc::Maybe<RecursiveFunctionProduct> buildScalarLocalReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& sourceLocal,
    const hir::HirScalarLiteralExpression& initializer) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal = ctx.declareLocal(MirLocalKind::UserLocal, sourceLocal.type, scope,
                                                sourceLocal.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, sourceLocal.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, sourceLocal.type, zc::mv(destinationProjections), sourceLocal.type),
      MirRvalue::use(MirOperand::constant(sourceLocal.type, initializer.value.clone())),
      MirInitializationKind::Initialize, initializer.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, sourceLocal.type, zc::mv(returnProjections), sourceLocal.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers the local-borrow return shape
/// `fn f() -> &T { let x: T = <lit>; return &x; }`, optionally wrapped in a
/// trailing unsafe block (`return unsafe { &x };`). One UserLocal holds the
/// initializer literal; one Temporary holds the borrow created by
/// BorrowCreation. The block holds StorageLive/Initialize/StorageLive/
/// BorrowCreation followed by a Return of a place-use of the borrow temporary.
/// A trailing unsafe block adds a child source scope and Enter/Exit scope
/// boundary statements between the BorrowCreation and the Return.
zc::Maybe<RecursiveFunctionProduct> buildLocalBorrowReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& sourceLocal,
    const hir::HirScalarLiteralExpression& initializer,
    const hir::HirLocalBorrowExpression& borrow) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (declaration.receiver != zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal = ctx.declareLocal(MirLocalKind::UserLocal, sourceLocal.type, scope,
                                                sourceLocal.sourceSpan.clone());
  const MirLocalId borrowTemp =
      ctx.declareLocal(MirLocalKind::Temporary, borrow.type, scope, borrow.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, sourceLocal.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, sourceLocal.type, zc::mv(destinationProjections), sourceLocal.type),
      MirRvalue::use(MirOperand::constant(sourceLocal.type, initializer.value.clone())),
      MirInitializationKind::Initialize, initializer.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(borrowTemp, borrow.sourceSpan.clone()));
  zc::Vector<MirProjection> borrowDestProjections;
  zc::Vector<MirProjection> borrowSourceProjections;
  const MirBorrowKind borrowKind = borrow.mutability == type::semantic::Mutability::Const
                                       ? MirBorrowKind::Shared
                                       : MirBorrowKind::Mutable;
  ctx.appendStatement(MirStatement::borrowCreation(
      MirPlace(borrowTemp, borrow.type, zc::mv(borrowDestProjections), borrow.type), borrowKind,
      MirPlace(userLocal, borrow.sourceType, zc::mv(borrowSourceProjections), borrow.sourceType),
      borrow.sourceSpan.clone()));

  // A trailing unsafe block wraps the borrow in a child source scope with
  // Enter/Exit boundary statements so the MIR verifier and ownership overlay
  // can acknowledge the unsafe region.
  ZC_IF_SOME(unsafeNode, declaration.unsafeBlock) {
    zc::Maybe<const hir::HirUnsafeBlockExpression&> unsafeBlock;
    for (const auto& candidate : hirModule.unsafeBlocks()) {
      if (candidate.node != unsafeNode) continue;
      if (unsafeBlock != zc::none) return zc::none;
      unsafeBlock = candidate;
    }
    if (unsafeBlock == zc::none) return zc::none;
    const auto& unsafe = ZC_ASSERT_NONNULL(unsafeBlock);
    const auto unsafeScope = ctx.pushScope(scope, unsafe.sourceSpan.clone());
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                          unsafeScope, unsafe.sourceSpan.clone()));
  }

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(borrowTemp, borrow.type, zc::mv(returnProjections), borrow.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers the primitive-unary return shape
/// `fn f() -> T { let x: T = <lit>; return !x; }` (or `+x` / `-x` / `~x`).
/// The HIR builder desugars the unary operation to an equivalent binary with
/// a synthetic constant operand. One UserLocal holds the initializer literal;
/// one FunctionResult local holds the arithmetic/comparison rvalue whose
/// operands are a place-use of the user local and a scalar constant.
zc::Maybe<RecursiveFunctionProduct> buildPrimitiveUnaryReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& sourceLocal,
    const hir::HirScalarLiteralExpression& initializer,
    const hir::HirPrimitiveBinaryExpression& binary) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) return zc::none;
  auto arithmetic = arithmeticOperatorFor(binary.operation);
  auto comparison = comparisonOperatorFor(binary.operation);
  if (arithmetic == zc::none && comparison == zc::none) return zc::none;
  if (arithmetic != zc::none && binary.type != binary.operandType) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  // Parameters come first so the dense local ordinals match the ABI order the
  // rest of the MIR rail assumes.
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t index = 0; index < declaration.parameters.size(); ++index) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter,
                                         declaration.parameters[index].type, scope,
                                         declaration.parameters[index].sourceSpan.clone()));
  }
  const MirLocalId userLocal = ctx.declareLocal(MirLocalKind::UserLocal, sourceLocal.type, scope,
                                                sourceLocal.sourceSpan.clone());
  const MirLocalId result = ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType,
                                             scope, sourceReturn.sourceSpan.clone());
  zc::Vector<MirLocalId> userLocals;
  userLocals.add(userLocal);

  auto left = binaryLeafOperand(hirModule, declaration, binary.left, parameterLocals.asPtr(),
                                userLocals.asPtr(), 1, binary.operandType, proofs, copyMarker);
  auto right = binaryLeafOperand(hirModule, declaration, binary.right, parameterLocals.asPtr(),
                                 userLocals.asPtr(), 1, binary.operandType, proofs, copyMarker);
  if (left == zc::none || right == zc::none) return zc::none;

  zc::Maybe<MirRvalue> rvalue;
  if (arithmetic != zc::none) {
    rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                   zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
  } else {
    rvalue = MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison), zc::mv(ZC_ASSERT_NONNULL(left)),
                                   zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, sourceLocal.sourceSpan.clone()));
  zc::Vector<MirProjection> initProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, sourceLocal.type, zc::mv(initProjections), sourceLocal.type),
      MirRvalue::use(MirOperand::constant(sourceLocal.type, initializer.value.clone())),
      MirInitializationKind::Initialize, initializer.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(result, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(
      MirStatement::assign(MirPlace(result, declaration.resultType, zc::mv(destinationProjections),
                                    declaration.resultType),
                           zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize,
                           binary.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(result, declaration.resultType, zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn f() -> T { let a: [T; N] = [...]; return a[k]; }` where
/// the index read is folded to a scalar literal. The array local is declared
/// and StorageLive'd but never initialized (the array literal is folded at
/// the body-checker level and not lowered). The return is the folded constant.
zc::Maybe<RecursiveFunctionProduct> buildArrayIndexFoldReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& sourceLocal,
    const hir::HirScalarLiteralExpression& foldLiteral) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal = ctx.declareLocal(MirLocalKind::UserLocal, sourceLocal.type, scope,
                                                sourceLocal.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, sourceLocal.sourceSpan.clone()));
  ctx.terminateBlock(MirTerminator::returnValue(
      MirOperand::constant(declaration.resultType, foldLiteral.value.clone()),
      sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a single user-local body with one or more overwrite writes.
///
/// `mut x = <lit/param>; x = <lit/param/binary>; ...; return x;`. The first
/// write may be an Initialize when the local has no initializer; every
/// subsequent write is an Overwrite. A binary write value lowers to an
/// arithmetic rvalue whose left operand is a place-use of the user local and
/// whose right operand is a scalar literal, parameter, or earlier local.
zc::Maybe<RecursiveFunctionProduct> buildLocalWriteReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() < 3) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) { return zc::none; }
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1) { return zc::none; }
  if (binding.type != declaration.resultType) { return zc::none; }

  const size_t writeCount = block.statements.size() - 2;
  zc::Vector<const hir::HirLocalWriteStatement*> writes;
  for (size_t i = 0; i < writeCount; ++i) {
    auto write = localWriteFor(hirModule, block.statements[1 + i]);
    if (write == zc::none) { return zc::none; }
    const auto& w = ZC_ASSERT_NONNULL(write);
    if (w.local != binding.local || w.field != zc::none || w.type != binding.type) {
      return zc::none;
    }
    writes.add(&w);
  }

  auto sourceReturn = returnFor(hirModule, block.statements[block.statements.size() - 1]);
  if (sourceReturn == zc::none) { return zc::none; }
  auto reference = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (reference == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(reference).local != binding.local ||
      ZC_ASSERT_NONNULL(reference).type != binding.type ||
      ZC_ASSERT_NONNULL(reference).category != hir::HirValueCategory::Place) {
    return zc::none;
  }

  // Resolve the initializer (literal or parameter).
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto initializerLiteral = expressionFor(hirModule, initializerNode);
  auto initializerParameter = parameterReferenceFor(hirModule, initializerNode);
  if (initializerLiteral == zc::none && initializerParameter == zc::none) { return zc::none; }

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (const auto& parameter : declaration.parameters) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope,
                                         parameter.sourceSpan.clone()));
  }
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());

  // Operand resolver for binary write values: literal, parameter, the user
  // local itself (compound assignment desugar), or a nested binary operation
  // lowered to a temporary local.
  auto operandForImpl = [&](auto&& self, hir::HirNodeId operandNode,
                            identity::SemanticTypeId operandType) -> zc::Maybe<MirOperand> {
    if (auto literal = expressionFor(hirModule, operandNode); literal != zc::none) {
      if (ZC_ASSERT_NONNULL(literal).type != operandType) return zc::none;
      return MirOperand::constant(operandType, ZC_ASSERT_NONNULL(literal).value.clone());
    }
    if (auto parameter = parameterReferenceFor(hirModule, operandNode); parameter != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(parameter);
      auto index = parameterIndexFor(declaration, value.parameter);
      if (index == zc::none || value.type != operandType ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      return placeUse(proofs, copyMarker,
                      MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], operandType,
                               zc::mv(projections), operandType));
    }
    if (auto localRef = localReferenceFor(hirModule, operandNode); localRef != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(localRef);
      if (value.local != binding.local || value.type != operandType ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      return placeUse(proofs, copyMarker,
                      MirPlace(userLocal, operandType, zc::mv(projections), operandType));
    }
    // A nested binary operand: lower it to a temporary local assigned an
    // arithmetic rvalue, then return a place-use of that temporary.
    if (auto nestedBinary = primitiveBinaryFor(hirModule, operandNode); nestedBinary != zc::none) {
      const auto& binary = ZC_ASSERT_NONNULL(nestedBinary);
      if (binary.type != operandType) return zc::none;
      auto arithmetic = arithmeticOperatorFor(binary.operation);
      if (arithmetic == zc::none) return zc::none;
      auto left = self(self, binary.left, binary.operandType);
      auto right = self(self, binary.right, binary.operandType);
      if (left == zc::none || right == zc::none) return zc::none;
      const MirLocalId temp =
          ctx.declareLocal(MirLocalKind::Temporary, binary.type, scope, binary.sourceSpan.clone());
      ctx.appendStatement(MirStatement::storageLive(temp, binary.sourceSpan.clone()));
      zc::Vector<MirProjection> projections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(temp, binary.type, zc::mv(projections), binary.type),
          MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                zc::mv(ZC_ASSERT_NONNULL(right)), binary.type),
          MirInitializationKind::Initialize, binary.sourceSpan.clone()));
      zc::Vector<MirProjection> tempProjections;
      return placeUse(proofs, copyMarker,
                      MirPlace(temp, operandType, zc::mv(tempProjections), operandType));
    }
    return zc::none;
  };
  auto operandFor = [&](hir::HirNodeId node, identity::SemanticTypeId type) {
    return operandForImpl(operandForImpl, node, type);
  };

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));

  // Initialize the user local.
  {
    zc::Maybe<MirRvalue> rvalue;
    identity::SourceSpan initializerSpan = binding.sourceSpan.clone();
    ZC_IF_SOME(literal, initializerLiteral) {
      rvalue = MirRvalue::use(MirOperand::constant(binding.type, literal.value.clone()));
      initializerSpan = literal.sourceSpan.clone();
    }
    ZC_IF_SOME(parameter, initializerParameter) {
      auto index = parameterIndexFor(declaration, parameter.parameter);
      if (index == zc::none || parameter.type != binding.type ||
          parameter.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], binding.type,
                                       zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      initializerSpan = parameter.sourceSpan.clone();
    }
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(
        MirStatement::assign(MirPlace(userLocal, binding.type, zc::mv(projections), binding.type),
                             zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize,
                             zc::mv(initializerSpan)));
  }

  // Apply each write.
  for (size_t i = 0; i < writeCount; ++i) {
    const auto& write = *writes[i];
    auto writeLiteral = expressionFor(hirModule, write.value);
    auto writeParameter = parameterReferenceFor(hirModule, write.value);
    auto writeBinary = primitiveBinaryFor(hirModule, write.value);

    zc::Maybe<MirRvalue> rvalue;
    if (writeLiteral != zc::none) {
      if (ZC_ASSERT_NONNULL(writeLiteral).type != binding.type) return zc::none;
      rvalue = MirRvalue::use(
          MirOperand::constant(binding.type, ZC_ASSERT_NONNULL(writeLiteral).value.clone()));
    } else if (writeParameter != zc::none) {
      const auto& parameter = ZC_ASSERT_NONNULL(writeParameter);
      auto index = parameterIndexFor(declaration, parameter.parameter);
      if (index == zc::none || parameter.type != binding.type ||
          parameter.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], binding.type,
                                       zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
    } else if (writeBinary != zc::none) {
      const auto& binary = ZC_ASSERT_NONNULL(writeBinary);
      auto arithmetic = arithmeticOperatorFor(binary.operation);
      if (arithmetic == zc::none) { return zc::none; }
      if (binary.type != binding.type || binary.operandType != binding.type) { return zc::none; }
      auto left = operandFor(binary.left, binary.operandType);
      auto right = operandFor(binary.right, binary.operandType);
      if (left == zc::none || right == zc::none) { return zc::none; }
      rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                     zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
    } else {
      return zc::none;
    }

    zc::Vector<MirProjection> projections;
    ctx.appendStatement(
        MirStatement::assign(MirPlace(userLocal, binding.type, zc::mv(projections), binding.type),
                             zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Overwrite,
                             write.sourceSpan.clone()));
  }

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, binding.type, zc::mv(returnProjections), binding.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a local field-projection return body: one user local (either
/// aggregate-initialized or uninitialized) followed by one or more literal
/// field writes, returning a single field projection of that local.
///
/// Byte-identical to the legacy dedicated field-write rails: one root scope,
/// one UserLocal at localId(1) (no parameter locals, even when the signature
/// has parameters), StorageLive plus an optional nominal-aggregate Initialize,
/// one field Assign per write (Initialize for the first write to a field of an
/// uninitialized local, Overwrite otherwise), and a Return selecting one field
/// projection of the local.
///
/// - N>=3 statements: one leading binding, N-2 field writes, and a trailing
///   return.
/// - The binding is either uninitialized or aggregate-initialized with
///   constant elements; a literal/parameter/local/binary initializer keeps the
///   legacy rail.
/// - Every write targets a named field of the binding with a scalar literal
///   value; parameter and binary field-write values keep the legacy rail.
/// - The return is a single field projection of the binding whose type matches
///   the function result type.
/// - No unsafe-tail variant joins this arm.
zc::Maybe<RecursiveFunctionProduct> buildLocalFieldProjectionReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() < 3) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1) return zc::none;

  auto sourceReturn = returnFor(hirModule, block.statements[block.statements.size() - 1]);
  if (sourceReturn == zc::none) return zc::none;
  auto returnProjection = localFieldProjectionFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (returnProjection == zc::none) return zc::none;
  const auto& projection = ZC_ASSERT_NONNULL(returnProjection);
  if (projection.local != binding.local || projection.receiverType != binding.type ||
      projection.type != declaration.resultType ||
      projection.category != hir::HirValueCategory::Place) {
    return zc::none;
  }

  // The binding is either uninitialized or aggregate-initialized with constant
  // elements.
  zc::Maybe<const hir::HirNominalAggregateExpression&> initializerAggregate;
  ZC_IF_SOME(initializerNode, binding.initializer) {
    auto aggregate = aggregateFor(hirModule, initializerNode);
    if (aggregate == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(aggregate).type != binding.type ||
        ZC_ASSERT_NONNULL(aggregate).category != hir::HirValueCategory::Value) {
      return zc::none;
    }
    initializerAggregate = aggregate;
  }

  // Every intermediate statement is a field write with a scalar literal value.
  const size_t writeCount = block.statements.size() - 2;
  zc::Vector<const hir::HirLocalWriteStatement*> writes;
  for (size_t i = 0; i < writeCount; ++i) {
    auto write = localWriteFor(hirModule, block.statements[1 + i]);
    if (write == zc::none) return zc::none;
    const auto& w = ZC_ASSERT_NONNULL(write);
    if (w.local != binding.local || w.field == zc::none) return zc::none;
    auto value = expressionFor(hirModule, w.value);
    if (value == zc::none || ZC_ASSERT_NONNULL(value).type != w.type) return zc::none;
    writes.add(&w);
  }

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));

  // Aggregate initializer (when the binding is aggregate-initialized).
  ZC_IF_SOME(aggregate, initializerAggregate) {
    zc::Vector<MirNominalAggregateElement> elements;
    for (const auto& element : aggregate.elements) {
      elements.add(MirNominalAggregateElement{
          element.field, MirOperand::constant(element.type, element.value.clone())});
    }
    zc::Vector<MirProjection> initializeProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocal, binding.type, zc::mv(initializeProjections), binding.type),
        MirRvalue::nominalAggregate(aggregate.definition, aggregate.type, zc::mv(elements)),
        MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));
  }

  // Field writes.
  for (const auto* write : writes) {
    auto value = expressionFor(hirModule, write->value);
    const auto& literal = ZC_ASSERT_NONNULL(value);
    zc::Vector<MirProjection> writeProjections;
    writeProjections.add(
        MirProjection::field(ZC_ASSERT_NONNULL(write->field), binding.type, write->type));
    const auto initKind = write->kind == hir::HirLocalWriteKind::Initialize
                              ? MirInitializationKind::Initialize
                              : MirInitializationKind::Overwrite;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocal, binding.type, zc::mv(writeProjections), write->type),
        MirRvalue::use(MirOperand::constant(write->type, literal.value.clone())), initKind,
        write->sourceSpan.clone()));
  }

  // Return the projected field.
  zc::Vector<MirProjection> returnProjections;
  returnProjections.add(MirProjection::field(projection.field, binding.type, projection.type));
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, binding.type, zc::mv(returnProjections), projection.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers one aggregate-initializer single user-local return body.
///
/// Byte-identical to the legacy dedicated single-local aggregate rail: one
/// root scope, one UserLocal at localId(1) (no parameter locals, even when the
/// signature has parameters), StorageLive plus an Initialize Assign of a
/// nominal aggregate with constant elements, and a Return selecting either
/// that local (whole struct) or one of its fields.
///
/// - N==2 leading `let` bindings where the single binding is an aggregate
///   initializer with constant elements; a literal/parameter/local/binary
///   initializer keeps the dedicated legacy rail.
/// - The return is a bare user-local reference (whole struct) or a single
///   field projection of that local; aggregate composites and field writes
///   stay on the legacy rail.
/// - Aggregate elements must all be scalar constants of their element type.
/// - No unsafe-tail variant joins this arm.
zc::Maybe<RecursiveFunctionProduct> buildAggregateLocalReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  auto sourceReturn = returnFor(hirModule, block.statements[block.statements.size() - 1]);
  if (sourceReturn == zc::none) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);

  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto aggregate = aggregateFor(hirModule, initializerNode);
  if (aggregate == zc::none) return zc::none;
  auto returnLocalReference = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  auto returnFieldProjection =
      localFieldProjectionFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (returnLocalReference == zc::none && returnFieldProjection == zc::none) return zc::none;

  // Strict gate, self-contained.
  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 2) return zc::none;
  if (binding.local.ordinal() != 1) return zc::none;
  if (binding.type != declaration.resultType && returnLocalReference != zc::none) return zc::none;

  const auto& sourceAggregate = ZC_ASSERT_NONNULL(aggregate);
  if (sourceAggregate.type != binding.type) return zc::none;

  // The returned place must read the single aggregate user local.
  if (returnLocalReference != zc::none &&
      ZC_ASSERT_NONNULL(returnLocalReference).local != binding.local) {
    return zc::none;
  }
  if (returnFieldProjection != zc::none) {
    const auto& projection = ZC_ASSERT_NONNULL(returnFieldProjection);
    if (projection.type != declaration.resultType) return zc::none;
  }

  // Every aggregate element is a constant of its declared element type.
  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : sourceAggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, binding.type, zc::mv(destinationProjections), binding.type),
      MirRvalue::nominalAggregate(sourceAggregate.definition, sourceAggregate.type,
                                  zc::mv(elements)),
      MirInitializationKind::Initialize, sourceAggregate.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  identity::SemanticTypeId returnType = binding.type;
  if (returnFieldProjection != zc::none) {
    const auto& projection = ZC_ASSERT_NONNULL(returnFieldProjection);
    returnType = projection.type;
    returnProjections.add(MirProjection::field(projection.field, binding.type, projection.type));
  }
  auto returnOperand = placeUse(
      proofs, copyMarker, MirPlace(userLocal, binding.type, zc::mv(returnProjections), returnType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a multi-field struct-literal local summed over two of its
/// fields: `let p: P = P { ..constants.. }; return p.x <op> p.y;`.
///
/// One UserLocal at localId(1) receives the nominal aggregate; two Temporary
/// locals hold the extracted fields; a third Temporary holds the binary result
/// and is returned. The field index of each extraction is the element's
/// position in the nominal aggregate's element vector -- the source
/// struct-literal property order preserved by the HIR builder -- because the
/// MIR NominalAggregate rvalue and the LIR aggregate carrier both lay the
/// fields out in that same order.
zc::Maybe<RecursiveFunctionProduct> buildLocalFieldBinaryReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 2) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  auto sourceReturn = returnFor(hirModule, block.statements[1]);
  if (sourceLocal == zc::none || sourceReturn == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.initializer == zc::none) return zc::none;

  auto aggregate = aggregateFor(hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  auto binary = primitiveBinaryFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (aggregate == zc::none || binary == zc::none) return zc::none;
  const auto& sourceAggregate = ZC_ASSERT_NONNULL(aggregate);
  const auto& sourceBinary = ZC_ASSERT_NONNULL(binary);
  if (sourceAggregate.type != binding.type ||
      sourceAggregate.category != hir::HirValueCategory::Value ||
      sourceBinary.type != declaration.resultType ||
      sourceBinary.category != hir::HirValueCategory::Value) {
    return zc::none;
  }

  auto leftProjection = localFieldProjectionFor(hirModule, sourceBinary.left);
  auto rightProjection = localFieldProjectionFor(hirModule, sourceBinary.right);
  if (leftProjection == zc::none || rightProjection == zc::none) return zc::none;
  const auto& left = ZC_ASSERT_NONNULL(leftProjection);
  const auto& right = ZC_ASSERT_NONNULL(rightProjection);
  if (left.local != binding.local || right.local != binding.local ||
      left.receiverType != binding.type || right.receiverType != binding.type ||
      left.type != sourceBinary.operandType || right.type != sourceBinary.operandType ||
      left.category != hir::HirValueCategory::Place ||
      right.category != hir::HirValueCategory::Place) {
    return zc::none;
  }

  const auto arithmeticOperator = arithmeticOperatorFor(sourceBinary.operation);
  const auto comparisonOperator = comparisonOperatorFor(sourceBinary.operation);
  if (arithmeticOperator == zc::none && comparisonOperator == zc::none) return zc::none;

  // Resolve each projected field's zero-based index in the aggregate element
  // order. A field that is absent from the literal is a lowerer invariant
  // violation, not a user-reachable shape.
  auto fieldIndex = [&](identity::DefId field) -> zc::Maybe<uint32_t> {
    for (size_t index = 0; index < sourceAggregate.elements.size(); ++index) {
      if (sourceAggregate.elements[index].field == field) { return static_cast<uint32_t>(index); }
    }
    return zc::none;
  };
  auto leftIndex = fieldIndex(left.field);
  auto rightIndex = fieldIndex(right.field);
  if (leftIndex == zc::none || rightIndex == zc::none) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : sourceAggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  const MirLocalId leftLocal =
      ctx.declareLocal(MirLocalKind::Temporary, left.type, scope, left.sourceSpan.clone());
  const MirLocalId rightLocal =
      ctx.declareLocal(MirLocalKind::Temporary, right.type, scope, right.sourceSpan.clone());
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, sourceBinary.type, scope,
                                                  sourceBinary.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, binding.type, zc::mv(destinationProjections), binding.type),
      MirRvalue::nominalAggregate(sourceAggregate.definition, sourceAggregate.type,
                                  zc::mv(elements)),
      MirInitializationKind::Initialize, sourceAggregate.sourceSpan.clone()));

  // Materialize each field extraction as its own rvalue: the projection is not
  // folded, so MIR and LIR stay in one-to-one lockstep.
  const auto emitExtract = [&](const MirLocalId target,
                               const hir::HirLocalFieldProjectionExpression& projection,
                               uint32_t index) {
    ctx.appendStatement(MirStatement::storageLive(target, projection.sourceSpan.clone()));
    zc::Vector<MirProjection> sourceProjections;
    auto sourceOperand =
        placeUse(proofs, copyMarker,
                 MirPlace(userLocal, binding.type, zc::mv(sourceProjections), binding.type));
    zc::Vector<MirProjection> targetProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(target, projection.type, zc::mv(targetProjections), projection.type),
        MirRvalue::extractField(zc::mv(ZC_ASSERT_NONNULL(sourceOperand)), index, projection.type),
        MirInitializationKind::Initialize, projection.sourceSpan.clone()));
  };
  emitExtract(leftLocal, left, ZC_ASSERT_NONNULL(leftIndex));
  emitExtract(rightLocal, right, ZC_ASSERT_NONNULL(rightIndex));

  zc::Vector<MirProjection> leftProjections;
  zc::Vector<MirProjection> rightProjections;
  auto leftOperand = placeUse(proofs, copyMarker,
                              MirPlace(leftLocal, left.type, zc::mv(leftProjections), left.type));
  auto rightOperand = placeUse(
      proofs, copyMarker, MirPlace(rightLocal, right.type, zc::mv(rightProjections), right.type));
  if (leftOperand == zc::none || rightOperand == zc::none) return zc::none;

  zc::Maybe<MirRvalue> resultRvalue;
  if (arithmeticOperator != zc::none) {
    resultRvalue = MirRvalue::arithmetic(
        ZC_ASSERT_NONNULL(arithmeticOperator), zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
        zc::mv(ZC_ASSERT_NONNULL(rightOperand)), sourceBinary.type);
  } else {
    resultRvalue = MirRvalue::comparison(
        ZC_ASSERT_NONNULL(comparisonOperator), zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
        zc::mv(ZC_ASSERT_NONNULL(rightOperand)), sourceBinary.type);
  }
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceBinary.sourceSpan.clone()));
  zc::Vector<MirProjection> resultProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(resultLocal, sourceBinary.type, zc::mv(resultProjections), sourceBinary.type),
      zc::mv(ZC_ASSERT_NONNULL(resultRvalue)), MirInitializationKind::Initialize,
      sourceBinary.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(resultLocal, sourceBinary.type, zc::mv(returnProjections), sourceBinary.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a direct aggregate return:
/// `fn f() -> T { return T { ..constants.. }; }` (including enum construction
/// `return Result::Ok(41);`). One Temporary at localId(1) receives the nominal
/// aggregate rvalue of constant elements, and the whole temporary is returned.
/// No unsafe-tail variant joins this arm.
zc::Maybe<RecursiveFunctionProduct> buildAggregateReturn(
    const LoweringContext& lctx, const hir::HirNominalAggregateExpression& aggregate) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (aggregate.type != declaration.resultType) return zc::none;
  // Every aggregate element is a constant of its declared element type.
  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : aggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId tempLocal = ctx.declareLocal(MirLocalKind::Temporary, aggregate.type, scope,
                                                aggregate.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(tempLocal, aggregate.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(tempLocal, aggregate.type, zc::mv(destinationProjections), aggregate.type),
      MirRvalue::nominalAggregate(aggregate.definition, aggregate.type, zc::mv(elements)),
      MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(tempLocal, aggregate.type, zc::mv(returnProjections), aggregate.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers an existential aggregate construction return:
/// `fn f() -> dyn I { return P { ..constants.. }; }`. One Temporary of the
/// concrete type at localId(1) receives the nominal aggregate, one Temporary
/// of the existential type at localId(2) receives the Erase rvalue, and the
/// existential temporary is returned. The LIR builder promotes the concrete
/// aggregate to a global constant so the fat pointer's data pointer outlives
/// the function call.
zc::Maybe<RecursiveFunctionProduct> buildExistentialReturn(
    const LoweringContext& lctx, const hir::HirNominalAggregateExpression& aggregate,
    const hir::HirErasureRecord& erasure) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (aggregate.type != erasure.sourceType || declaration.resultType != erasure.targetType) {
    return zc::none;
  }
  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : aggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId concreteLocal = ctx.declareLocal(MirLocalKind::Temporary, erasure.sourceType,
                                                    scope, aggregate.sourceSpan.clone());
  if (concreteLocal.ordinal() != 1) return zc::none;
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, erasure.targetType,
                                                  scope, sourceReturn.sourceSpan.clone());
  if (resultLocal.ordinal() != 2) return zc::none;

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(concreteLocal, aggregate.sourceSpan.clone()));
  zc::Vector<MirProjection> concreteProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(concreteLocal, erasure.sourceType, zc::mv(concreteProjections), erasure.sourceType),
      MirRvalue::nominalAggregate(aggregate.definition, aggregate.type, zc::mv(elements)),
      MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> eraseProjections;
  zc::Vector<MirProjection> eraseSourceProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(resultLocal, erasure.targetType, zc::mv(eraseProjections), erasure.targetType),
      MirRvalue::erase(
          MirOperand::move(MirPlace(concreteLocal, erasure.sourceType,
                                    zc::mv(eraseSourceProjections), erasure.sourceType)),
          erasure.sourceType, erasure.targetType),
      MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(
      proofs, copyMarker,
      MirPlace(resultLocal, erasure.targetType, zc::mv(returnProjections), erasure.targetType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a dyn-field aggregate construction return:
/// `fn f() -> T { return T { field: P { ..constants.. }, .. }; }` where at
/// least one field is erased from a concrete type to an existential field type.
/// For each erased field, a concrete Temporary receives the inner aggregate, an
/// existential Temporary receives the Erase rvalue, and the outer aggregate
/// Temporary is constructed with the existential as the field value. Non-erased
/// fields remain constants. The outer aggregate is returned.
zc::Maybe<RecursiveFunctionProduct> buildDynFieldAggregateReturn(
    const LoweringContext& lctx, const hir::HirNominalAggregateExpression& aggregate) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }
  if (declaration.unsafeBlock != zc::none) { return zc::none; }
  if (aggregate.type != declaration.resultType) { return zc::none; }
  if (declaration.returnErasure != zc::none) { return zc::none; }

  // At least one element must carry a per-field erasure.
  bool hasErasure = false;
  for (const auto& element : aggregate.elements) {
    if (element.erasure != zc::none) {
      hasErasure = true;
      break;
    }
  }
  if (!hasErasure) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // For each erased element, build a concrete temporary and an existential
  // temporary. Track the existential local so the outer aggregate can reference
  // it. Non-erased elements remain constants.
  zc::Vector<MirNominalAggregateElement> outerElements;
  for (const auto& element : aggregate.elements) {
    if (element.erasure != zc::none) {
      const auto& erasure = ZC_ASSERT_NONNULL(element.erasure);
      // Concrete temporary for the inner aggregate.
      const MirLocalId concreteLocal = ctx.declareLocal(MirLocalKind::Temporary, erasure.sourceType,
                                                        scope, aggregate.sourceSpan.clone());
      // Build the inner aggregate elements from concreteElements.
      zc::Vector<MirNominalAggregateElement> innerElements;
      for (const auto& ce : element.concreteElements) {
        innerElements.add(
            MirNominalAggregateElement{ce.field, MirOperand::constant(ce.type, ce.value.clone())});
      }
      ctx.appendStatement(MirStatement::storageLive(concreteLocal, aggregate.sourceSpan.clone()));
      zc::Vector<MirProjection> concreteProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(concreteLocal, erasure.sourceType, zc::mv(concreteProjections),
                   erasure.sourceType),
          MirRvalue::nominalAggregate(erasure.concreteDefinition, erasure.sourceType,
                                      zc::mv(innerElements)),
          MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));
      // Existential temporary receives the Erase rvalue.
      const MirLocalId existentialLocal = ctx.declareLocal(
          MirLocalKind::Temporary, erasure.targetType, scope, sourceReturn.sourceSpan.clone());
      ctx.appendStatement(
          MirStatement::storageLive(existentialLocal, sourceReturn.sourceSpan.clone()));
      zc::Vector<MirProjection> eraseProjections;
      zc::Vector<MirProjection> eraseSourceProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(existentialLocal, erasure.targetType, zc::mv(eraseProjections),
                   erasure.targetType),
          MirRvalue::erase(
              MirOperand::move(MirPlace(concreteLocal, erasure.sourceType,
                                        zc::mv(eraseSourceProjections), erasure.sourceType)),
              erasure.sourceType, erasure.targetType),
          MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));
      // The outer aggregate element is a move of the existential temporary.
      zc::Vector<MirProjection> elemProjections;
      outerElements.add(MirNominalAggregateElement{
          element.field, MirOperand::move(MirPlace(existentialLocal, erasure.targetType,
                                                   zc::mv(elemProjections), erasure.targetType))});
    } else {
      // Non-erased element: constant of its declared type.
      outerElements.add(MirNominalAggregateElement{
          element.field, MirOperand::constant(element.type, element.value.clone())});
    }
  }

  // Outer aggregate temporary receives the constructed struct.
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, aggregate.type, scope,
                                                  sourceReturn.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> resultProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(resultLocal, aggregate.type, zc::mv(resultProjections), aggregate.type),
      MirRvalue::nominalAggregate(aggregate.definition, aggregate.type, zc::mv(outerElements)),
      MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(resultLocal, aggregate.type, zc::mv(returnProjections), aggregate.type));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a dyn field-access consumer return:
/// `fn entry() -> T { let zoo = Zoo { animal: Dog { ..constants.. } };
/// let a: dyn Animal = zoo.animal; return a.speak(); }`.
/// The aggregate user local stores the struct with a per-field erased
/// existential. The field-read user local extracts the existential carrier
/// from the aggregate through a field projection. The trailing return
/// dispatches a dyn-trait method indirectly through the existential carrier's
/// vtable.
zc::Maybe<RecursiveFunctionProduct> buildDynFieldAccessReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& aggregateBinding,
    const hir::HirNominalAggregateExpression& aggregate, const hir::HirLocalBinding& fieldBinding,
    const hir::HirLocalFieldProjectionExpression& projection,
    const hir::HirLocalReferenceExpression& receiverReference,
    const hir::HirReceiverCallExpression& call) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (call.interface == zc::none) return zc::none;
  if (call.arguments.size() != 0 || call.resultType != declaration.resultType) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // Build the aggregate with per-field erasure: for each erased element, build
  // a concrete temporary, an existential temporary, and an Erase rvalue.
  zc::Vector<MirNominalAggregateElement> outerElements;
  for (const auto& element : aggregate.elements) {
    if (element.erasure != zc::none) {
      const auto& erasure = ZC_ASSERT_NONNULL(element.erasure);
      const MirLocalId concreteLocal = ctx.declareLocal(MirLocalKind::Temporary, erasure.sourceType,
                                                        scope, aggregate.sourceSpan.clone());
      zc::Vector<MirNominalAggregateElement> innerElements;
      for (const auto& ce : element.concreteElements) {
        innerElements.add(
            MirNominalAggregateElement{ce.field, MirOperand::constant(ce.type, ce.value.clone())});
      }
      ctx.appendStatement(MirStatement::storageLive(concreteLocal, aggregate.sourceSpan.clone()));
      zc::Vector<MirProjection> concreteProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(concreteLocal, erasure.sourceType, zc::mv(concreteProjections),
                   erasure.sourceType),
          MirRvalue::nominalAggregate(erasure.concreteDefinition, erasure.sourceType,
                                      zc::mv(innerElements)),
          MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));
      const MirLocalId existentialLocal = ctx.declareLocal(
          MirLocalKind::Temporary, erasure.targetType, scope, sourceReturn.sourceSpan.clone());
      ctx.appendStatement(
          MirStatement::storageLive(existentialLocal, sourceReturn.sourceSpan.clone()));
      zc::Vector<MirProjection> eraseProjections;
      zc::Vector<MirProjection> eraseSourceProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(existentialLocal, erasure.targetType, zc::mv(eraseProjections),
                   erasure.targetType),
          MirRvalue::erase(
              MirOperand::move(MirPlace(concreteLocal, erasure.sourceType,
                                        zc::mv(eraseSourceProjections), erasure.sourceType)),
              erasure.sourceType, erasure.targetType),
          MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));
      zc::Vector<MirProjection> elemProjections;
      outerElements.add(MirNominalAggregateElement{
          element.field, MirOperand::move(MirPlace(existentialLocal, erasure.targetType,
                                                   zc::mv(elemProjections), erasure.targetType))});
    } else {
      outerElements.add(MirNominalAggregateElement{
          element.field, MirOperand::constant(element.type, element.value.clone())});
    }
  }

  // Aggregate user local receives the constructed struct.
  const MirLocalId zooLocal = ctx.declareLocal(MirLocalKind::UserLocal, aggregateBinding.type,
                                               scope, aggregateBinding.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(zooLocal, aggregateBinding.sourceSpan.clone()));
  zc::Vector<MirProjection> zooProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(zooLocal, aggregateBinding.type, zc::mv(zooProjections), aggregateBinding.type),
      MirRvalue::nominalAggregate(aggregate.definition, aggregate.type, zc::mv(outerElements)),
      MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));

  // Field-read user local: extract the existential carrier from the aggregate
  // through a field projection.
  const MirLocalId animalLocal = ctx.declareLocal(MirLocalKind::UserLocal, fieldBinding.type, scope,
                                                  fieldBinding.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(animalLocal, fieldBinding.sourceSpan.clone()));
  zc::Vector<MirProjection> fieldProjections;
  fieldProjections.add(
      MirProjection::field(projection.field, aggregateBinding.type, projection.type));
  auto fieldOperand = placeUse(
      proofs, copyMarker,
      MirPlace(zooLocal, aggregateBinding.type, zc::mv(fieldProjections), projection.type));
  zc::Vector<MirProjection> animalDestProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(animalLocal, fieldBinding.type, zc::mv(animalDestProjections), fieldBinding.type),
      MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(fieldOperand))), MirInitializationKind::Initialize,
      fieldBinding.sourceSpan.clone()));

  // Indirect call through the existential carrier's vtable.
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::Temporary, call.resultType, scope, call.sourceSpan.clone());
  ctx.appendStatement(MirStatement::storageLive(resultLocal, call.sourceSpan.clone()));
  zc::Vector<MirProjection> receiverProjections;
  auto receiverOperand = placeUse(proofs, copyMarker,
                                  MirPlace(animalLocal, receiverReference.type,
                                           zc::mv(receiverProjections), receiverReference.type));
  zc::Vector<MirOperand> arguments;
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  ctx.terminateBlock(MirTerminator::indirectCall(
      ZC_ASSERT_NONNULL(call.interface), call.callee, zc::mv(ZC_ASSERT_NONNULL(receiverOperand)),
      zc::mv(arguments), MirCallEffect::noActivation(),
      MirPlace(resultLocal, call.resultType, zc::mv(resultProjections), call.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), call.sourceSpan.clone()));

  // Block 2: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(resultLocal, call.resultType, zc::mv(returnProjections), call.resultType));
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a by-value aggregate caller:
/// `fn entry() -> T { let p: P = P { ..constants.. }; return f(p); }`. One
/// UserLocal of nominal type P at localId(1) is initialized from constant
/// elements, one Temporary of the call result type at localId(2) receives the
/// direct call, and the whole user local is copied as the call's sole by-value
/// argument. Block 1 calls and continues to block 2, which returns the result
/// temporary.
zc::Maybe<RecursiveFunctionProduct> buildByValueAggregateCallReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  if (block.statements.size() != 2 || declaration.parameters.size() != 0) { return zc::none; }
  auto sourceReturn = returnFor(hirModule, block.statements[1]);
  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none || sourceLocal == zc::none) { return zc::none; }
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1 || binding.initializer == zc::none) { return zc::none; }
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto aggregate = aggregateFor(hirModule, initializerNode);
  auto call = callFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (aggregate == zc::none || call == zc::none) { return zc::none; }
  const auto& sourceAggregate = ZC_ASSERT_NONNULL(aggregate);
  const auto& sourceCall = ZC_ASSERT_NONNULL(call);
  if (sourceAggregate.type != binding.type || sourceCall.resultType != declaration.resultType ||
      sourceCall.arguments.size() != 1 || sourceCall.arguments[0].value != zc::none ||
      sourceCall.arguments[0].parameter != zc::none ||
      sourceCall.arguments[0].local != binding.local ||
      sourceCall.arguments[0].type != binding.type) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }

  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : sourceAggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  if (userLocal.ordinal() != 1) { return zc::none; }
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, sourceCall.resultType,
                                                  scope, sourceCall.sourceSpan.clone());
  if (resultLocal.ordinal() != 2) { return zc::none; }

  // Block 1: initialize the aggregate local, copy it as the by-value call
  // argument, and call into block 2.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, binding.type, zc::mv(destinationProjections), binding.type),
      MirRvalue::nominalAggregate(sourceAggregate.definition, sourceAggregate.type,
                                  zc::mv(elements)),
      MirInitializationKind::Initialize, sourceAggregate.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceCall.sourceSpan.clone()));
  zc::Vector<MirProjection> argumentProjections;
  auto argumentOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, binding.type, zc::mv(argumentProjections), binding.type));
  if (argumentOperand == zc::none) { return zc::none; }
  zc::Vector<MirOperand> arguments;
  arguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentOperand)));
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  ctx.terminateBlock(MirTerminator::call(ZC_ASSERT_NONNULL(callIdentityFor(sourceCall, identities)),
                                         zc::mv(arguments), MirCallEffect::noActivation(),
                                         MirPlace(resultLocal, sourceCall.resultType,
                                                  zc::mv(resultProjections), sourceCall.resultType),
                                         ctx.peekBlockIdAt(0), zc::mv(noUnwind),
                                         sourceCall.sourceSpan.clone()));

  // Block 2: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, sourceCall.resultType,
                                         zc::mv(returnProjections), sourceCall.resultType));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers an erased-aggregate direct-call caller:
/// `fn entry() -> T { let a: dyn I = P { ..constants.. }; return f(a); }`.
/// One UserLocal of existential type at localId(1) is erased from a concrete
/// aggregate Temporary at localId(2), one Temporary of the call result type at
/// localId(3) receives the direct call, and the existential user local is
/// copied as the call's sole by-value argument. Block 1 constructs the concrete
/// aggregate, erases it into the existential local, and calls into block 2,
/// which returns the result temporary.
zc::Maybe<RecursiveFunctionProduct> buildErasedAggregateCallReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  if (block.statements.size() != 2 || declaration.parameters.size() != 0) { return zc::none; }
  auto sourceReturn = returnFor(hirModule, block.statements[1]);
  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none || sourceLocal == zc::none) { return zc::none; }
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1 || binding.initializer == zc::none ||
      binding.erasure == zc::none) {
    return zc::none;
  }
  const auto& erasure = ZC_ASSERT_NONNULL(binding.erasure);
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto aggregate = aggregateFor(hirModule, initializerNode);
  auto call = callFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (aggregate == zc::none || call == zc::none) { return zc::none; }
  const auto& sourceAggregate = ZC_ASSERT_NONNULL(aggregate);
  const auto& sourceCall = ZC_ASSERT_NONNULL(call);
  if (sourceAggregate.type != erasure.sourceType || binding.type != erasure.targetType ||
      sourceCall.resultType != declaration.resultType || sourceCall.arguments.size() != 1 ||
      sourceCall.arguments[0].value != zc::none || sourceCall.arguments[0].parameter != zc::none ||
      sourceCall.arguments[0].local != binding.local ||
      sourceCall.arguments[0].type != binding.type) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }

  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : sourceAggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  if (userLocal.ordinal() != 1) { return zc::none; }
  const MirLocalId concreteLocal = ctx.declareLocal(MirLocalKind::Temporary, erasure.sourceType,
                                                    scope, sourceAggregate.sourceSpan.clone());
  if (concreteLocal.ordinal() != 2) { return zc::none; }
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, sourceCall.resultType,
                                                  scope, sourceCall.sourceSpan.clone());
  if (resultLocal.ordinal() != 3) { return zc::none; }

  // Block 1: construct the concrete aggregate, erase it into the existential
  // user local, copy the existential as the call argument, and call into
  // block 2.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(concreteLocal, sourceAggregate.sourceSpan.clone()));
  zc::Vector<MirProjection> concreteProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(concreteLocal, erasure.sourceType, zc::mv(concreteProjections), erasure.sourceType),
      MirRvalue::nominalAggregate(sourceAggregate.definition, sourceAggregate.type,
                                  zc::mv(elements)),
      MirInitializationKind::Initialize, sourceAggregate.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  zc::Vector<MirProjection> eraseProjections;
  zc::Vector<MirProjection> eraseSourceProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, binding.type, zc::mv(eraseProjections), binding.type),
      MirRvalue::erase(
          MirOperand::move(MirPlace(concreteLocal, erasure.sourceType,
                                    zc::mv(eraseSourceProjections), erasure.sourceType)),
          erasure.sourceType, erasure.targetType),
      MirInitializationKind::Initialize, binding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceCall.sourceSpan.clone()));
  zc::Vector<MirProjection> argumentProjections;
  auto argumentOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, binding.type, zc::mv(argumentProjections), binding.type));
  if (argumentOperand == zc::none) { return zc::none; }
  zc::Vector<MirOperand> arguments;
  arguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentOperand)));
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  ctx.terminateBlock(MirTerminator::call(ZC_ASSERT_NONNULL(callIdentityFor(sourceCall, identities)),
                                         zc::mv(arguments), MirCallEffect::noActivation(),
                                         MirPlace(resultLocal, sourceCall.resultType,
                                                  zc::mv(resultProjections), sourceCall.resultType),
                                         ctx.peekBlockIdAt(0), zc::mv(noUnwind),
                                         sourceCall.sourceSpan.clone()));

  // Block 2: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, sourceCall.resultType,
                                         zc::mv(returnProjections), sourceCall.resultType));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a single-statement direct-call return:
/// `fn f(...) -> T { return g(args); }` and the codegen-identical
/// error-propagate form `return g(args)?!;`. Parameter locals occupy
/// localId(1..P), the call-result Temporary occupies localId(P+1), and the
/// FunctionResult occupies localId(P+2). Block 1 storage-lives the temporary
/// and calls into block 2, which storage-lives the result, moves the
/// temporary into it, storage-dies the temporary, and returns the result.
zc::Maybe<RecursiveFunctionProduct> buildDirectCallReturn(
    const LoweringContext& lctx, const hir::HirDirectCallExpression& call,
    const hir::HirReturnStatement& sourceReturn) {
  const auto& declaration = lctx.declaration;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  // An inherent method carries its implicit receiver as the leading parameter
  // local, ahead of the ordinary parameters. A receiver-field call argument
  // projects one field off that local.
  zc::Maybe<MirLocalId> receiverLocal;
  zc::Maybe<identity::CallableParameterKey> receiverKey;
  ZC_IF_SOME(receiver, declaration.receiver) {
    receiverLocal = ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope,
                                     receiver.sourceSpan.clone());
    receiverKey = receiver.key.clone();
  }
  const uint32_t receiverCount = declaration.receiver != zc::none ? 1u : 0u;
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  const uint32_t totalParameterCount =
      static_cast<uint32_t>(declaration.parameters.size()) + receiverCount;
  const MirLocalId temporaryLocal = ctx.declareLocal(
      MirLocalKind::Temporary, declaration.resultType, scope, call.sourceSpan.clone());
  if (temporaryLocal.ordinal() != totalParameterCount + 1) { return zc::none; }
  const MirLocalId resultLocal = ctx.declareLocal(
      MirLocalKind::FunctionResult, declaration.resultType, scope, sourceReturn.sourceSpan.clone());
  if (resultLocal.ordinal() != totalParameterCount + 2) { return zc::none; }

  // Block 1: storage-live the call-result temporary, then call into block 2.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(temporaryLocal, call.sourceSpan.clone()));
  zc::Vector<MirOperand> arguments;
  for (const auto& argument : call.arguments) {
    if (argument.value != zc::none) {
      arguments.add(MirOperand::constant(argument.type, ZC_ASSERT_NONNULL(argument.value).clone()));
    } else if (argument.parameter != zc::none) {
      // A receiver-field argument projects one field off the leading receiver
      // parameter local. An ordinary parameter argument is a bare place-use.
      if (argument.field != zc::none) {
        if (receiverLocal == zc::none || receiverKey == zc::none ||
            ZC_ASSERT_NONNULL(receiverKey) != ZC_ASSERT_NONNULL(argument.parameter) ||
            declaration.receiver == zc::none) {
          return zc::none;
        }
        const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
        auto receiverTypeLookup = lctx.semanticTypes.get(receiver.type);
        if (!receiverTypeLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
        const auto& receiverTypeData = receiverTypeLookup.get<type::SemanticTypeLookup>().data();
        zc::Vector<MirProjection> fieldProjections;
        if (receiverTypeData.is<type::semantic::NominalTypeData>()) {
          // A by-value Move receiver is the owner nominal itself: one field step.
          fieldProjections.add(MirProjection::field(ZC_ASSERT_NONNULL(argument.field),
                                                    receiver.type, argument.type));
        } else if (receiverTypeData.is<type::semantic::ReferenceTypeData>()) {
          // A borrowed Shared/Mutable receiver is a reference: dereference it to
          // the owner nominal, then step the field, matching the receiver-field
          // return projection.
          const auto referent = receiverTypeData.get<type::semantic::ReferenceTypeData>().referent;
          fieldProjections.add(MirProjection::dereference(receiver.type, referent));
          fieldProjections.add(
              MirProjection::field(ZC_ASSERT_NONNULL(argument.field), referent, argument.type));
        } else {
          return zc::none;
        }
        auto fieldOperand = placeUse(proofs, copyMarker,
                                     MirPlace(ZC_ASSERT_NONNULL(receiverLocal), receiver.type,
                                              zc::mv(fieldProjections), argument.type));
        if (fieldOperand == zc::none) return zc::none;
        arguments.add(zc::mv(ZC_ASSERT_NONNULL(fieldOperand)));
        continue;
      }
      auto paramIndex = parameterIndexFor(declaration, ZC_ASSERT_NONNULL(argument.parameter));
      if (paramIndex == zc::none) return zc::none;
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(paramIndex)],
                                       argument.type, zc::mv(projections), argument.type));
      if (operand == zc::none) return zc::none;
      arguments.add(zc::mv(ZC_ASSERT_NONNULL(operand)));
    } else {
      return zc::none;
    }
  }
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> temporaryProjections;
  ctx.terminateBlock(
      MirTerminator::call(ZC_ASSERT_NONNULL(callIdentityFor(call, identities)), zc::mv(arguments),
                          MirCallEffect::noActivation(),
                          MirPlace(temporaryLocal, declaration.resultType,
                                   zc::mv(temporaryProjections), declaration.resultType),
                          ctx.peekBlockIdAt(0), zc::mv(noUnwind), call.sourceSpan.clone()));

  // Block 2: move the temporary into the function result, storage-die the
  // temporary, and return the result.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> resultProjections;
  zc::Vector<MirProjection> temporaryMoveProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(resultLocal, declaration.resultType, zc::mv(resultProjections),
               declaration.resultType),
      MirRvalue::use(
          MirOperand::move(MirPlace(temporaryLocal, declaration.resultType,
                                    zc::mv(temporaryMoveProjections), declaration.resultType))),
      MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageDead(temporaryLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a forced-unwrap call return: `fn f(...) -> T { return g(args)!!; }`.
///
/// The call produces an error union whose success payload is the function
/// result type. A 4-block CFG extracts the tag, compares it with zero
/// (success), and either traps (Unreachable) or extracts the payload and
/// returns it. Mirrors the legacy `returnsErrorUnwrapCall` rail in
/// built-mir.cc exactly: parameters occupy localId(1..P), the error-union
/// temporary localId(P+1), the tag temporary localId(P+2), the bool
/// temporary localId(P+3), and the function result localId(P+4).
zc::Maybe<RecursiveFunctionProduct> buildErrorUnwrapCallReturn(
    const LoweringContext& lctx, const hir::HirDirectCallExpression& call,
    const hir::HirReturnStatement& sourceReturn) {
  const auto& declaration = lctx.declaration;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  const auto tagType = ZC_ASSERT_NONNULL(declaration.errorUnwrapTagType);
  const auto boolType = ZC_ASSERT_NONNULL(declaration.errorUnwrapBoolType);

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  const uint32_t parameterCount = static_cast<uint32_t>(declaration.parameters.size());
  const MirLocalId temporaryLocal =
      ctx.declareLocal(MirLocalKind::Temporary, call.resultType, scope, call.sourceSpan.clone());
  if (temporaryLocal.ordinal() != parameterCount + 1) return zc::none;
  const MirLocalId tagTempLocal =
      ctx.declareLocal(MirLocalKind::Temporary, tagType, scope, call.sourceSpan.clone());
  if (tagTempLocal.ordinal() != parameterCount + 2) return zc::none;
  const MirLocalId boolTempLocal =
      ctx.declareLocal(MirLocalKind::Temporary, boolType, scope, call.sourceSpan.clone());
  if (boolTempLocal.ordinal() != parameterCount + 3) return zc::none;
  const MirLocalId resultLocal = ctx.declareLocal(
      MirLocalKind::FunctionResult, declaration.resultType, scope, sourceReturn.sourceSpan.clone());
  if (resultLocal.ordinal() != parameterCount + 4) return zc::none;

  // Block 1 (entry): StorageLive(T) + Call(dest=T, continuation=block 2).
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(temporaryLocal, call.sourceSpan.clone()));
  zc::Vector<MirOperand> arguments;
  for (const auto& argument : call.arguments) {
    if (argument.value != zc::none) {
      arguments.add(MirOperand::constant(argument.type, ZC_ASSERT_NONNULL(argument.value).clone()));
    } else if (argument.parameter != zc::none) {
      auto paramIndex = parameterIndexFor(declaration, ZC_ASSERT_NONNULL(argument.parameter));
      if (paramIndex == zc::none) return zc::none;
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(paramIndex)],
                                       argument.type, zc::mv(projections), argument.type));
      if (operand == zc::none) return zc::none;
      arguments.add(zc::mv(ZC_ASSERT_NONNULL(operand)));
    } else {
      return zc::none;
    }
  }
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> temporaryProjections;
  ctx.terminateBlock(MirTerminator::call(
      ZC_ASSERT_NONNULL(callIdentityFor(call, identities)), zc::mv(arguments),
      MirCallEffect::noActivation(),
      MirPlace(temporaryLocal, call.resultType, zc::mv(temporaryProjections), call.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), call.sourceSpan.clone()));

  // Block 2 (test): ExtractField(tag from T, field 0) + Comparison(Eq, tag, 0)
  // + SwitchInt(bool, [true->block 4, false->block 3]).
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(tagTempLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> tagSourceProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(tagTempLocal, tagType, zc::Vector<MirProjection>{}, tagType),
      MirRvalue::extractField(
          MirOperand::move(MirPlace(temporaryLocal, call.resultType, zc::mv(tagSourceProjections),
                                    call.resultType)),
          0, tagType),
      MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(boolTempLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> tagUseProjections;
  auto tagOperand = placeUse(proofs, copyMarker,
                             MirPlace(tagTempLocal, tagType, zc::mv(tagUseProjections), tagType));
  if (tagOperand == zc::none) return zc::none;
  auto zeroConstant =
      checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
          checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
  ctx.appendStatement(MirStatement::assign(
      MirPlace(boolTempLocal, boolType, zc::Vector<MirProjection>{}, boolType),
      MirRvalue::comparison(MirComparisonOperator::Eq, zc::mv(ZC_ASSERT_NONNULL(tagOperand)),
                            MirOperand::constant(tagType, zc::mv(zeroConstant)), boolType),
      MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> discriminantProjections;
  auto discriminant =
      placeUse(proofs, copyMarker,
               MirPlace(boolTempLocal, boolType, zc::mv(discriminantProjections), boolType));
  if (discriminant == zc::none) return zc::none;
  const MirBlockId trapBlock = ctx.peekBlockIdAt(0);
  const MirBlockId successBlock = ctx.peekBlockIdAt(1);
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), successBlock});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), trapBlock});
  ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)), zc::mv(arms),
                                              trapBlock, sourceReturn.sourceSpan.clone()));

  // Block 3 (trap): Unreachable.
  (void)ctx.beginBlock(scope);
  ctx.terminateBlock(MirTerminator::unreachable(sourceReturn.sourceSpan.clone()));

  // Block 4 (success): StorageLive(R) + Assign(R=ExtractField(T, field 1)) +
  // StorageDead(T) + Return(R).
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> payloadSourceProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(resultLocal, declaration.resultType, zc::Vector<MirProjection>{},
               declaration.resultType),
      MirRvalue::extractField(
          MirOperand::move(MirPlace(temporaryLocal, call.resultType,
                                    zc::mv(payloadSourceProjections), call.resultType)),
          1, declaration.resultType),
      MirInitializationKind::Initialize, sourceReturn.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageDead(temporaryLocal, sourceReturn.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a scalar-local direct-call caller:
/// `fn entry() -> i32 { let a: i32 = <literal>; return f(a); }`. One UserLocal
/// of scalar type at localId(1) is initialized from a constant, one Temporary
/// of the call result type at localId(2) receives the direct call, and the
/// scalar user local is copied as the call's sole by-value argument. Block 1
/// calls and continues to block 2, which returns the result temporary.
zc::Maybe<RecursiveFunctionProduct> buildScalarLocalCallReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  // RFC 0058 B1/B2: one or two leading literal-initialized scalar locals
  // followed by a direct call that takes each local by value. The one-local
  // form is also the ordinary `let a: T = <lit>; return f(a);` caller.
  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  if (declaration.parameters.size() != 0 || block.statements.size() < 2 ||
      block.statements.size() > 3) {
    return zc::none;
  }
  const size_t localCount = block.statements.size() - 1;
  auto sourceReturn = returnFor(hirModule, block.statements[localCount]);
  if (sourceReturn == zc::none) { return zc::none; }
  for (size_t index = 0; index < localCount; ++index) {
    auto sourceLocal = localFor(hirModule, block.statements[index]);
    if (sourceLocal == zc::none) { return zc::none; }
    const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
    if (binding.local.ordinal() != index + 1 || binding.initializer == zc::none) {
      return zc::none;
    }
    hir::HirNodeId initializerNode;
    ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
    auto literal = expressionFor(hirModule, initializerNode);
    if (literal == zc::none || ZC_ASSERT_NONNULL(literal).type != binding.type) { return zc::none; }
  }
  auto call = callFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (call == zc::none) { return zc::none; }
  const auto& sourceCall = ZC_ASSERT_NONNULL(call);
  if (sourceCall.resultType != declaration.resultType ||
      sourceCall.arguments.size() != localCount) {
    return zc::none;
  }
  for (size_t index = 0; index < localCount; ++index) {
    const auto& binding = ZC_ASSERT_NONNULL(localFor(hirModule, block.statements[index]));
    const auto& argument = sourceCall.arguments[index];
    if (argument.value != zc::none || argument.parameter != zc::none ||
        argument.local != binding.local || argument.type != binding.type) {
      return zc::none;
    }
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> userLocals;
  for (size_t index = 0; index < localCount; ++index) {
    const auto& binding = ZC_ASSERT_NONNULL(localFor(hirModule, block.statements[index]));
    const MirLocalId userLocal =
        ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
    if (userLocal.ordinal() != userLocals.size() + 1) { return zc::none; }
    userLocals.add(userLocal);
  }
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, sourceCall.resultType,
                                                  scope, sourceCall.sourceSpan.clone());
  if (resultLocal.ordinal() != localCount + 1) { return zc::none; }

  // Block 1: initialize each scalar local from a constant, copy the locals as
  // by-value call arguments in order, and call into block 2.
  (void)ctx.beginBlock(scope);
  for (size_t index = 0; index < localCount; ++index) {
    const auto& binding = ZC_ASSERT_NONNULL(localFor(hirModule, block.statements[index]));
    hir::HirNodeId initializerNode;
    ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
    const auto& literal = ZC_ASSERT_NONNULL(expressionFor(hirModule, initializerNode));
    ctx.appendStatement(MirStatement::storageLive(userLocals[index], binding.sourceSpan.clone()));
    zc::Vector<MirProjection> destinationProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocals[index], binding.type, zc::mv(destinationProjections), binding.type),
        MirRvalue::use(MirOperand::constant(binding.type, literal.value.clone())),
        MirInitializationKind::Initialize, literal.sourceSpan.clone()));
  }
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceCall.sourceSpan.clone()));
  zc::Vector<MirOperand> arguments;
  for (size_t index = 0; index < localCount; ++index) {
    const auto& binding = ZC_ASSERT_NONNULL(localFor(hirModule, block.statements[index]));
    zc::Vector<MirProjection> argumentProjections;
    auto argumentOperand = placeUse(
        proofs, copyMarker,
        MirPlace(userLocals[index], binding.type, zc::mv(argumentProjections), binding.type));
    if (argumentOperand == zc::none) { return zc::none; }
    arguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentOperand)));
  }
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  ctx.terminateBlock(MirTerminator::call(ZC_ASSERT_NONNULL(callIdentityFor(sourceCall, identities)),
                                         zc::mv(arguments), MirCallEffect::noActivation(),
                                         MirPlace(resultLocal, sourceCall.resultType,
                                                  zc::mv(resultProjections), sourceCall.resultType),
                                         ctx.peekBlockIdAt(0), zc::mv(noUnwind),
                                         sourceCall.sourceSpan.clone()));

  // Block 2: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, sourceCall.resultType,
                                         zc::mv(returnProjections), sourceCall.resultType));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a closure-value copy-chain caller:
/// `fn entry() -> i32 { let f = fn(n: i32) -> i32 { return n; }; let g = f;
/// return g(42); }`. Dense locals 1..N optionally hold leading scalar captured
/// locals (RFC 0057 slice 2: each initialized from a constant and copied by
/// value as an implicit environment argument), locals N+1..N+K hold the pointer
/// chain (the origin is a Temporary initialized from a FunctionAddress rvalue,
/// each later slot is a UserLocal initialized from a whole-local copy of the
/// previous slot) and the last local is the FunctionResult. Block 1
/// initializes the captured locals, materializes the chain, and invokes the
/// closure through the final slot; block 2 returns the result. The shape
/// matches the proven lowerCodePointerCallModule contract.
zc::Maybe<RecursiveFunctionProduct> buildClosureValueCallReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none ||
      declaration.parameters.size() != 0 || block.statements.size() < 3) {
    return zc::none;
  }
  const size_t bindingCount = block.statements.size() - 1;
  auto sourceReturn = returnFor(hirModule, block.statements[bindingCount]);
  if (sourceReturn == zc::none) { return zc::none; }
  // Locate the pointer-chain origin: the unique binding initialized from a
  // closure-address expression. Every binding before it is a leading scalar
  // captured local; every binding after it is a pointer copy.
  zc::Vector<const hir::HirLocalBinding*> capturedBindings;
  zc::Vector<const hir::HirLocalBinding*> chainBindings;
  const hir::HirClosureAddressExpression* originAddress = nullptr;
  identity::SemanticTypeId functionType{};
  bool originSeen = false;
  for (size_t slot = 0; slot < bindingCount; ++slot) {
    auto sourceLocal = localFor(hirModule, block.statements[slot]);
    if (sourceLocal == zc::none) { return zc::none; }
    const auto* binding = &ZC_ASSERT_NONNULL(sourceLocal);
    if (binding->initializer == zc::none) { return zc::none; }
    hir::HirNodeId initializerNode;
    ZC_IF_SOME(initializer, binding->initializer) { initializerNode = initializer; }
    if (!originSeen) {
      auto address = closureAddressFor(hirModule, initializerNode);
      if (address != zc::none) {
        originAddress = &ZC_ASSERT_NONNULL(address);
        functionType = originAddress->functionType;
        if (binding->type != functionType) { return zc::none; }
        originSeen = true;
        chainBindings.add(binding);
        continue;
      }
      // A pre-origin binding must be a scalar-literal captured local.
      auto literal = expressionFor(hirModule, initializerNode);
      if (literal == zc::none || ZC_ASSERT_NONNULL(literal).type != binding->type) {
        return zc::none;
      }
      capturedBindings.add(binding);
      continue;
    }
    // Post-origin bindings are whole-local pointer copies.
    auto reference = localReferenceFor(hirModule, initializerNode);
    if (reference == zc::none) { return zc::none; }
    const auto& ref = ZC_ASSERT_NONNULL(reference);
    if (ref.type != binding->type || ref.category != hir::HirValueCategory::Place ||
        binding->type != functionType) {
      return zc::none;
    }
    chainBindings.add(binding);
  }
  if (originAddress == nullptr || capturedBindings.size() > 2) { return zc::none; }
  const size_t capturedCount = capturedBindings.size();
  const size_t slotCount = chainBindings.size();
  // Dense local ordinals: captured 1..N, pointer N+1..N+K.
  for (size_t index = 0; index < capturedCount; ++index) {
    if (capturedBindings[index]->local.ordinal() != index + 1) { return zc::none; }
  }
  for (size_t index = 0; index < slotCount; ++index) {
    if (chainBindings[index]->local.ordinal() != capturedCount + index + 1) { return zc::none; }
    if (index > 0) {
      auto reference =
          localReferenceFor(hirModule, ZC_ASSERT_NONNULL(chainBindings[index]->initializer));
      if (reference == zc::none ||
          ZC_ASSERT_NONNULL(reference).local.ordinal() != capturedCount + index) {
        return zc::none;
      }
    }
  }
  auto call = indirectCallFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (call == zc::none) { return zc::none; }
  const auto& sourceCall = ZC_ASSERT_NONNULL(call);
  if (sourceCall.resultType != declaration.resultType) { return zc::none; }
  if (sourceCall.callee != originAddress->closure) { return zc::none; }
  auto functionReference = localReferenceFor(hirModule, sourceCall.function);
  if (functionReference == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(functionReference).local.ordinal() != capturedCount + slotCount ||
      ZC_ASSERT_NONNULL(functionReference).type != functionType ||
      ZC_ASSERT_NONNULL(functionReference).category != hir::HirValueCategory::Place) {
    return zc::none;
  }
  // Every indirect-call argument is either an explicit scalar constant (the
  // declared parameter arguments of the slice-1b/mixed forms) or a place-use of
  // one captured local (the implicit environment arguments). The mixed
  // slice-2 form is exactly one leading constant followed by one captured
  // local; the captured-only form passes captured locals only.
  size_t constantArgumentCount = 0;
  size_t localArgumentCount = 0;
  for (const auto& argument : sourceCall.arguments) {
    if (argument.value != zc::none) {
      ++constantArgumentCount;
      // The declared parameter argument carries its published parameter key;
      // field and comparison projections stay impossible on this edge.
      if (argument.field != zc::none || argument.comparisonOperation != zc::none) {
        return zc::none;
      }
    } else if (argument.local != zc::none) {
      ++localArgumentCount;
      if (argument.parameter != zc::none || argument.field != zc::none ||
          argument.comparisonOperation != zc::none) {
        return zc::none;
      }
    } else {
      return zc::none;
    }
  }
  if (localArgumentCount != capturedCount) { return zc::none; }
  // Mixed only when both a declared constant and a captured local are present;
  // a constants-only non-capturing value call keeps its original edge.
  const bool mixedArguments = constantArgumentCount != 0 && localArgumentCount != 0;
  // The constants-only non-capturing edge is bounded by the HIR closure value
  // call ladder width, which mirrors the LIR call argument cap. Keeping the MIR
  // admission equal to the HIR admission prevents a widened closure from
  // reaching the legacy rejection cascade as an invariant failure.
  if (constantArgumentCount > hir::kMaxClosureValueCallArguments) { return zc::none; }
  if (mixedArguments &&
      (constantArgumentCount != 1 || localArgumentCount != 1 || sourceCall.arguments.size() != 2 ||
       sourceCall.arguments[0].value == zc::none || sourceCall.arguments[0].local != zc::none ||
       sourceCall.arguments[1].value != zc::none || sourceCall.arguments[1].local == zc::none)) {
    return zc::none;
  }
  zc::Vector<size_t> localArgumentCapturedSlots;
  for (const auto& argument : sourceCall.arguments) {
    if (argument.local == zc::none) { continue; }
    bool found = false;
    for (size_t index = 0; index < capturedCount; ++index) {
      if (capturedBindings[index]->local == ZC_ASSERT_NONNULL(argument.local) &&
          argument.type == capturedBindings[index]->type) {
        for (const auto existing : localArgumentCapturedSlots) {
          if (existing == index) { return zc::none; }
        }
        localArgumentCapturedSlots.add(index);
        found = true;
        break;
      }
    }
    if (!found) { return zc::none; }
  }
  zc::Vector<MirOperand> arguments;
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> capturedMirLocals;
  for (size_t index = 0; index < capturedCount; ++index) {
    const auto* binding = capturedBindings[index];
    const MirLocalId capturedLocal = ctx.declareLocal(MirLocalKind::UserLocal, binding->type, scope,
                                                      binding->sourceSpan.clone());
    if (capturedLocal.ordinal() != index + 1) { return zc::none; }
    capturedMirLocals.add(capturedLocal);
  }
  zc::Vector<MirLocalId> chainLocals;
  for (size_t slot = 0; slot < slotCount; ++slot) {
    const auto kind = slot == 0 ? MirLocalKind::Temporary : MirLocalKind::UserLocal;
    const MirLocalId chainLocal =
        ctx.declareLocal(kind, functionType, scope, chainBindings[slot]->sourceSpan.clone());
    if (chainLocal.ordinal() != capturedCount + slot + 1) { return zc::none; }
    chainLocals.add(chainLocal);
  }
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());
  if (resultLocal.ordinal() != capturedCount + slotCount + 1) { return zc::none; }
  // Fill the by-value call arguments in declared-first order: explicit
  // constants lower to constants in place; captured-local arguments lower to
  // place-uses naming their captured MIR local.
  for (const auto& argument : sourceCall.arguments) {
    if (argument.value != zc::none) {
      arguments.add(MirOperand::constant(argument.type, ZC_ASSERT_NONNULL(argument.value).clone()));
      continue;
    }
    size_t capturedSlot = 0;
    for (size_t index = 0; index < capturedCount; ++index) {
      if (capturedBindings[index]->local == ZC_ASSERT_NONNULL(argument.local)) {
        capturedSlot = index;
        break;
      }
    }
    zc::Vector<MirProjection> argumentProjections;
    auto operand =
        placeUse(proofs, copyMarker,
                 MirPlace(capturedMirLocals[capturedSlot], capturedBindings[capturedSlot]->type,
                          zc::mv(argumentProjections), capturedBindings[capturedSlot]->type));
    if (operand == zc::none) { return zc::none; }
    arguments.add(zc::mv(ZC_ASSERT_NONNULL(operand)));
  }

  // Block 1: initialize captured locals, materialize the pointer chain, then
  // call through the final slot.
  (void)ctx.beginBlock(scope);
  for (size_t index = 0; index < capturedCount; ++index) {
    const auto* binding = capturedBindings[index];
    hir::HirNodeId initializerNode;
    ZC_IF_SOME(initializer, binding->initializer) { initializerNode = initializer; }
    const auto& literal = ZC_ASSERT_NONNULL(expressionFor(hirModule, initializerNode));
    ctx.appendStatement(
        MirStatement::storageLive(capturedMirLocals[index], binding->sourceSpan.clone()));
    zc::Vector<MirProjection> destinationProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(capturedMirLocals[index], binding->type, zc::mv(destinationProjections),
                 binding->type),
        MirRvalue::use(MirOperand::constant(binding->type, literal.value.clone())),
        MirInitializationKind::Initialize, literal.sourceSpan.clone()));
  }
  for (size_t slot = 0; slot < slotCount; ++slot) {
    ctx.appendStatement(
        MirStatement::storageLive(chainLocals[slot], chainBindings[slot]->sourceSpan.clone()));
    zc::Vector<MirProjection> destinationProjections;
    MirPlace destination(chainLocals[slot], functionType, zc::mv(destinationProjections),
                         functionType);
    if (slot == 0) {
      ctx.appendStatement(MirStatement::assign(
          zc::mv(destination), MirRvalue::functionAddress(originAddress->closure, functionType),
          MirInitializationKind::Initialize, originAddress->sourceSpan.clone()));
    } else {
      zc::Vector<MirProjection> sourceProjections;
      auto source = placeUse(
          proofs, copyMarker,
          MirPlace(chainLocals[slot - 1], functionType, zc::mv(sourceProjections), functionType));
      if (source == zc::none) { return zc::none; }
      const identity::SourceSpan& copySpan =
          ZC_ASSERT_NONNULL(chainBindings[slot]->initializerSpan);
      ctx.appendStatement(MirStatement::assign(
          zc::mv(destination), MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(source))),
          MirInitializationKind::Initialize, copySpan.clone()));
    }
  }
  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  zc::Vector<MirProjection> pointerProjections;
  auto pointer = placeUse(
      proofs, copyMarker,
      MirPlace(chainLocals[slotCount - 1], functionType, zc::mv(pointerProjections), functionType));
  if (pointer == zc::none) { return zc::none; }
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  ctx.terminateBlock(MirTerminator::codePointerCall(
      zc::mv(ZC_ASSERT_NONNULL(pointer)), zc::mv(arguments), MirCallEffect::noActivation(),
      MirPlace(resultLocal, declaration.resultType, zc::mv(resultProjections),
               declaration.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), sourceCall.sourceSpan.clone()));

  // Block 2: return the function result.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers an existential-call caller:
/// `fn entry() -> T { let a: dyn I = makeExistential(); return f(a); }`. One
/// UserLocal of existential type at localId(1) is initialized by a zero-argument
/// direct call that produces the fat-pointer carrier directly, and one Temporary
/// of the call result type at localId(2) receives the return call. Block 1 calls
/// the initializer into the user local and continues to block 2, which copies
/// the existential as the call's sole by-value argument and calls into block 3,
/// which returns the result temporary.
zc::Maybe<RecursiveFunctionProduct> buildDirectExistentialCallReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  if (block.statements.size() != 2 || declaration.parameters.size() != 0) { return zc::none; }
  auto sourceReturn = returnFor(hirModule, block.statements[1]);
  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none || sourceLocal == zc::none) { return zc::none; }
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1 || binding.initializer == zc::none ||
      binding.erasure != zc::none) {
    return zc::none;
  }
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto initCall = callFor(hirModule, initializerNode);
  auto call = callFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (initCall == zc::none || call == zc::none) { return zc::none; }
  const auto& sourceInitCall = ZC_ASSERT_NONNULL(initCall);
  const auto& sourceCall = ZC_ASSERT_NONNULL(call);
  if (sourceInitCall.resultType != binding.type ||
      sourceCall.resultType != declaration.resultType || sourceCall.arguments.size() != 1 ||
      sourceCall.arguments[0].value != zc::none || sourceCall.arguments[0].parameter != zc::none ||
      sourceCall.arguments[0].local != binding.local ||
      sourceCall.arguments[0].type != binding.type) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  if (userLocal.ordinal() != 1) { return zc::none; }
  const MirLocalId resultLocal = ctx.declareLocal(MirLocalKind::Temporary, sourceCall.resultType,
                                                  scope, sourceCall.sourceSpan.clone());
  if (resultLocal.ordinal() != 2) { return zc::none; }

  // Block 1: call the initializer into the existential user local, then
  // continue to block 2.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  zc::Vector<MirOperand> initArguments;
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> initResultProjections;
  ctx.terminateBlock(MirTerminator::call(
      ZC_ASSERT_NONNULL(callIdentityFor(sourceInitCall, identities)), zc::mv(initArguments),
      MirCallEffect::noActivation(),
      MirPlace(userLocal, binding.type, zc::mv(initResultProjections), binding.type),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), sourceInitCall.sourceSpan.clone()));

  // Block 2: copy the existential as the call argument, call the return
  // function into the result temporary, and continue to block 3.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceCall.sourceSpan.clone()));
  zc::Vector<MirProjection> argumentProjections;
  auto argumentOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, binding.type, zc::mv(argumentProjections), binding.type));
  if (argumentOperand == zc::none) { return zc::none; }
  zc::Vector<MirOperand> arguments;
  arguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentOperand)));
  zc::Maybe<MirBlockId> noUnwindReturn;
  zc::Vector<MirProjection> resultProjections;
  ctx.terminateBlock(MirTerminator::call(ZC_ASSERT_NONNULL(callIdentityFor(sourceCall, identities)),
                                         zc::mv(arguments), MirCallEffect::noActivation(),
                                         MirPlace(resultLocal, sourceCall.resultType,
                                                  zc::mv(resultProjections), sourceCall.resultType),
                                         ctx.peekBlockIdAt(0), zc::mv(noUnwindReturn),
                                         sourceCall.sourceSpan.clone()));

  // Block 3: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, sourceCall.resultType,
                                         zc::mv(returnProjections), sourceCall.resultType));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a direct-call-initializer caller:
/// `fn f(...) -> T { let x = g(args...); return x; }`. The caller's
/// parameters lower to leading parameter locals; one UserLocal at
/// localId(N+1) is initialized by a direct call whose destination is the
/// user local itself. Block 1 storage-lives the user local, calls the
/// initializer into it, and continues to block 2, which returns the user
/// local. Each call argument is a scalar constant or a parameter place-use.
zc::Maybe<RecursiveFunctionProduct> buildDirectCallInitializerReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 2) return zc::none;
  auto sourceReturn = returnFor(hirModule, block.statements[1]);
  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none || sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1 || binding.initializer == zc::none ||
      binding.erasure != zc::none) {
    return zc::none;
  }
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto initCall = callFor(hirModule, initializerNode);
  auto reference = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (initCall == zc::none || reference == zc::none) return zc::none;
  const auto& sourceCall = ZC_ASSERT_NONNULL(initCall);
  const auto& sourceReference = ZC_ASSERT_NONNULL(reference);
  if (sourceCall.resultType != binding.type || binding.type != declaration.resultType ||
      sourceReference.local != binding.local || sourceReference.type != binding.type ||
      sourceReference.category != hir::HirValueCategory::Place) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  if (userLocal.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 1)) {
    return zc::none;
  }

  // Block 1: storage-live the user local, then call the initializer into it
  // and continue to block 2.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  zc::Vector<MirOperand> arguments;
  for (const auto& argument : sourceCall.arguments) {
    if (argument.value != zc::none) {
      arguments.add(MirOperand::constant(argument.type, ZC_ASSERT_NONNULL(argument.value).clone()));
    } else if (argument.parameter != zc::none) {
      auto paramIndex = parameterIndexFor(declaration, ZC_ASSERT_NONNULL(argument.parameter));
      if (paramIndex == zc::none) return zc::none;
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(paramIndex)],
                                       argument.type, zc::mv(projections), argument.type));
      if (operand == zc::none) return zc::none;
      arguments.add(zc::mv(ZC_ASSERT_NONNULL(operand)));
    } else {
      return zc::none;
    }
  }
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> destinationProjections;
  ctx.terminateBlock(MirTerminator::call(
      ZC_ASSERT_NONNULL(callIdentityFor(sourceCall, identities)), zc::mv(arguments),
      MirCallEffect::noActivation(),
      MirPlace(userLocal, binding.type, zc::mv(destinationProjections), binding.type),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), sourceCall.sourceSpan.clone()));

  // Block 2: return the user local.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, binding.type, zc::mv(returnProjections), binding.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers an already-admitted call-then-local-arithmetic body:
/// `fn f() -> T { let x = g(); let a: T = <const>; let y: T = a <op> <b>; return
/// y; }`. Three user locals, a two-block CFG: block 1 storage-lives the call
/// destination, calls the zero-argument callee into it, and continues to block
/// 2; block 2 initializes the constant local, computes the arithmetic into the
/// returned local, and returns it. No Temporary is declared, so the three
/// declared locals keep ordinals 1..3 and the LIR lowering can map them one to
/// one.
///
/// The shape decision is not made here: `parts` comes from
/// hir::detail::matchCallThenLocalArithmetic, the single definition of this
/// body. Every guard below is a MIR-construction invariant that cannot fire for
/// an admitted body.
zc::Maybe<RecursiveFunctionProduct> buildCallThenLocalArithmetic(
    const LoweringContext& lctx, const hir::detail::CallArithmeticParts& parts,
    MirArithmeticOperator arithmetic) {
  const auto& declaration = lctx.declaration;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;
  const auto& callBinding = parts.callLocal;
  const auto& arithmeticBinding = parts.resultLocal;
  const auto& sourceBinary = parts.binary;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId callLocalId = ctx.declareLocal(MirLocalKind::UserLocal, callBinding.type, scope,
                                                  callBinding.sourceSpan.clone());
  // The three-binding form declares the constant local at ordinal 2; the
  // two-binding form has no constant, so the result local takes ordinal 2.
  const hir::HirLocalBinding* constantBinding = nullptr;
  ZC_IF_SOME(value, parts.constantLocal) { constantBinding = &value; }
  zc::Maybe<MirLocalId> constantLocalId;
  if (constantBinding != nullptr) {
    constantLocalId = ctx.declareLocal(MirLocalKind::UserLocal, constantBinding->type, scope,
                                       constantBinding->sourceSpan.clone());
  }
  const MirLocalId resultLocalId = ctx.declareLocal(MirLocalKind::UserLocal, arithmeticBinding.type,
                                                    scope, arithmeticBinding.sourceSpan.clone());
  // The predicate pinned the HIR ordinals, and this builder declares the same
  // locals in the same order, so a mismatch is a broken invariant, not an
  // unadmitted shape.
  if (constantBinding != nullptr) {
    ZC_IREQUIRE(callLocalId.ordinal() == 1 && ZC_ASSERT_NONNULL(constantLocalId).ordinal() == 2 &&
                    resultLocalId.ordinal() == 3,
                "admitted three-binding call-then-arithmetic body must declare locals 1..3");
  } else {
    ZC_IREQUIRE(callLocalId.ordinal() == 1 && resultLocalId.ordinal() == 2,
                "admitted two-binding call-then-arithmetic body must declare locals 1..2");
  }

  // Block 1: storage-live the call destination, call the initializer into it,
  // and continue to block 2.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(callLocalId, callBinding.sourceSpan.clone()));
  zc::Vector<MirOperand> arguments;
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> destinationProjections;
  ctx.terminateBlock(MirTerminator::call(
      ZC_ASSERT_NONNULL(callIdentityFor(parts.call, identities)), zc::mv(arguments),
      MirCallEffect::noActivation(),
      MirPlace(callLocalId, callBinding.type, zc::mv(destinationProjections), callBinding.type),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), parts.call.sourceSpan.clone()));

  // Block 2: initialize the constant local when the body declares one, compute
  // the arithmetic into the result local, and return it.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirLocalId> precedingLocals;
  precedingLocals.add(callLocalId);
  if (constantBinding != nullptr) {
    const MirLocalId constantId = ZC_ASSERT_NONNULL(constantLocalId);
    // The predicate produces `constantLocal` and `constant` from the same
    // branch, so a declared constant binding always carries its literal.
    ZC_IREQUIRE(parts.constant != zc::none,
                "admitted constant binding must carry its scalar literal");
    ctx.appendStatement(MirStatement::storageLive(constantId, constantBinding->sourceSpan.clone()));
    zc::Vector<MirProjection> constantProjections;
    ZC_IF_SOME(constantValue, parts.constant) {
      ctx.appendStatement(MirStatement::assign(
          MirPlace(constantId, constantBinding->type, zc::mv(constantProjections),
                   constantBinding->type),
          MirRvalue::use(MirOperand::constant(constantBinding->type, constantValue.value.clone())),
          MirInitializationKind::Initialize, constantValue.sourceSpan.clone()));
    }
    precedingLocals.add(constantId);
  }
  // The arithmetic binding is the last declared local, so its operands may name
  // any preceding one. The admitted index is that binding's zero-based position.
  zc::Vector<MirLocalId> noParameterLocals;
  const size_t arithmeticBindingIndex = precedingLocals.size();
  auto left = binaryLeafOperand(
      hirModule, declaration, sourceBinary.left, noParameterLocals.asPtr(), precedingLocals.asPtr(),
      arithmeticBindingIndex, sourceBinary.operandType, proofs, copyMarker);
  auto right =
      binaryLeafOperand(hirModule, declaration, sourceBinary.right, noParameterLocals.asPtr(),
                        precedingLocals.asPtr(), arithmeticBindingIndex, sourceBinary.operandType,
                        proofs, copyMarker);
  if (left == zc::none || right == zc::none) return zc::none;
  ctx.appendStatement(
      MirStatement::storageLive(resultLocalId, arithmeticBinding.sourceSpan.clone()));
  zc::Vector<MirProjection> resultProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(resultLocalId, arithmeticBinding.type, zc::mv(resultProjections),
               arithmeticBinding.type),
      MirRvalue::arithmetic(arithmetic, zc::mv(ZC_ASSERT_NONNULL(left)),
                            zc::mv(ZC_ASSERT_NONNULL(right)), sourceBinary.type),
      MirInitializationKind::Initialize, sourceBinary.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocalId, arithmeticBinding.type,
                                         zc::mv(returnProjections), arithmeticBinding.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                parts.returnStatement.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn m(this) -> T { let x = <literal>; return x; }` on a shared
/// receiver: one root scope, one receiver parameter local at localId(1), one
/// UserLocal at localId(2), StorageLive followed by an Initialize Assign of the
/// scalar constant, and a Return of the copy/move place-use of the user local.
/// The receiver is unused by the body and folds away at LIR.
zc::Maybe<RecursiveFunctionProduct> buildMethodScalarLocalReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& sourceLocal,
    const hir::HirScalarLiteralExpression& initializer) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none) return zc::none;
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  (void)ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope,
                         receiver.sourceSpan.clone());
  const MirLocalId userLocal = ctx.declareLocal(MirLocalKind::UserLocal, sourceLocal.type, scope,
                                                sourceLocal.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(userLocal, sourceLocal.sourceSpan.clone()));
  zc::Vector<MirProjection> destinationProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(userLocal, sourceLocal.type, zc::mv(destinationProjections), sourceLocal.type),
      MirRvalue::use(MirOperand::constant(sourceLocal.type, initializer.value.clone())),
      MirInitializationKind::Initialize, initializer.sourceSpan.clone()));
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(userLocal, sourceLocal.type, zc::mv(returnProjections), sourceLocal.type));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn m(this) -> T { this.field = <constant>; return this.field; }`
/// on a mutable receiver: one root scope, one receiver parameter local carrying
/// the mutable reference, one Overwrite Assign to the [Dereference, Field] place
/// with a constant-use rvalue, and a Return of a copy/move place-use of that same
/// projected place.
zc::Maybe<RecursiveFunctionProduct> buildReceiverFieldWriteReturn(
    const LoweringContext& lctx, const hir::HirParameterFieldWriteStatement& sourceWrite,
    const hir::HirScalarLiteralExpression& writeLiteral,
    const hir::HirParameterFieldProjectionExpression& projection) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
  if (projection.type != declaration.resultType || sourceWrite.type != declaration.resultType ||
      writeLiteral.type != declaration.resultType || sourceWrite.field != projection.field ||
      sourceWrite.parameter != receiver.key) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId receiverLocal =
      ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  zc::Vector<MirProjection> writeProjections;
  writeProjections.add(MirProjection::dereference(receiver.type, projection.receiverType));
  writeProjections.add(
      MirProjection::field(projection.field, projection.receiverType, projection.type));
  ctx.appendStatement(MirStatement::assign(
      MirPlace(receiverLocal, receiver.type, zc::mv(writeProjections), projection.type),
      MirRvalue::use(MirOperand::constant(projection.type, writeLiteral.value.clone())),
      MirInitializationKind::Overwrite, sourceWrite.sourceSpan.clone()));

  zc::Vector<MirProjection> returnProjections;
  returnProjections.add(MirProjection::dereference(receiver.type, projection.receiverType));
  returnProjections.add(
      MirProjection::field(projection.field, projection.receiverType, projection.type));
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(receiverLocal, receiver.type, zc::mv(returnProjections), projection.type));
  if (returnOperand == zc::none) return zc::none;

  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `mutating fn m(this, x: T) { this.field = x; }` with a Unit
/// result: one root scope with the receiver parameter local at localId(1) and
/// the ordinary parameter local at localId(2), one Overwrite Assign to the
/// [Dereference, Field] place whose rvalue is a copy/move place-use of the
/// parameter local, and a void Return carrying no value.
zc::Maybe<RecursiveFunctionProduct> buildReceiverFieldWriteVoidReturn(
    const LoweringContext& lctx, const hir::HirParameterFieldWriteStatement& sourceWrite,
    const hir::HirParameterReferenceExpression& writeParameter) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& semanticTypes = lctx.semanticTypes;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none ||
      declaration.parameters.size() != 1) {
    return zc::none;
  }
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
  if (!isUnitSemanticType(semanticTypes, declaration.resultType)) return zc::none;
  if (sourceWrite.parameter != receiver.key || sourceWrite.value != writeParameter.node ||
      writeParameter.parameter != declaration.parameters[0].key ||
      writeParameter.type != declaration.parameters[0].type ||
      writeParameter.type != sourceWrite.type ||
      writeParameter.category != hir::HirValueCategory::Place) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId receiverLocal =
      ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());
  const MirLocalId parameterLocal =
      ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[0].type, scope,
                       declaration.parameters[0].sourceSpan.clone());

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  zc::Vector<MirProjection> writeProjections;
  writeProjections.add(MirProjection::dereference(receiver.type, sourceWrite.receiverType));
  writeProjections.add(
      MirProjection::field(sourceWrite.field, sourceWrite.receiverType, sourceWrite.type));
  zc::Vector<MirProjection> rhsProjections;
  auto parameterOperand = placeUse(
      proofs, copyMarker,
      MirPlace(parameterLocal, writeParameter.type, zc::mv(rhsProjections), writeParameter.type));
  if (parameterOperand == zc::none) return zc::none;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(receiverLocal, receiver.type, zc::mv(writeProjections), sourceWrite.type),
      MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(parameterOperand))), MirInitializationKind::Overwrite,
      sourceWrite.sourceSpan.clone()));

  // The void return has no HirReturnStatement to source a span from; the body
  // block span is the terminator span.
  ctx.terminateBlock(MirTerminator::returnVoid(block.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers the discarded-mutable-call then shared-call caller:
/// `fn f() -> T { let o = S{..}; o.set(c); return o.get(); }`. Five dense
/// locals (owner, the set-call mutable borrow, the unread Unit call result, the
/// get-call shared borrow, the get-call result) and three blocks: the first
/// initializes the owner, creates the mutable borrow, and calls the setter with
/// an ActivateMutableReceiver effect into the Unit temporary; the second
/// creates a distinct shared borrow of the same owner and calls the getter; the
/// third returns the getter result.
zc::Maybe<RecursiveFunctionProduct> buildVoidCallThenReceiverCallReturn(
    const LoweringContext& lctx, const hir::HirLocalBinding& binding,
    const hir::HirNominalAggregateExpression& aggregate,
    const hir::HirLocalReferenceExpression& setReceiver,
    const hir::HirReceiverCallExpression& discardedCall,
    const hir::HirLocalReferenceExpression& getReceiver,
    const hir::HirReceiverCallExpression& trailingCall, bool sharedDevirt) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId owner =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  const MirLocalId borrowMutable = ctx.declareLocal(
      MirLocalKind::Temporary, discardedCall.receiverType, scope, setReceiver.sourceSpan.clone());
  const MirLocalId unitTemp = ctx.declareLocal(MirLocalKind::Temporary, discardedCall.resultType,
                                               scope, discardedCall.sourceSpan.clone());
  const MirLocalId borrowShared = ctx.declareLocal(
      MirLocalKind::Temporary, trailingCall.receiverType, scope, getReceiver.sourceSpan.clone());
  const MirLocalId getResult = ctx.declareLocal(MirLocalKind::Temporary, trailingCall.resultType,
                                                scope, trailingCall.sourceSpan.clone());

  // Block 1: initialize the owner, create the discarded-call borrow, then call
  // the discarded method with the borrow as its receiver argument. A mutable
  // one-argument Unit call activates the receiver borrow and passes one literal
  // argument; a shared zero-argument value call leaves the borrow unactivated
  // and passes no arguments, with the result discarded into a dead temporary.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(owner, binding.sourceSpan.clone()));
  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : aggregate.elements) {
    elements.add(MirNominalAggregateElement{
        element.field, MirOperand::constant(element.type, element.value.clone())});
  }
  zc::Vector<MirProjection> ownerProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(owner, binding.type, zc::mv(ownerProjections), binding.type),
      MirRvalue::nominalAggregate(aggregate.definition, aggregate.type, zc::mv(elements)),
      MirInitializationKind::Initialize, aggregate.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(borrowMutable, setReceiver.sourceSpan.clone()));
  zc::Vector<MirProjection> borrowMutableDest;
  zc::Vector<MirProjection> borrowMutableSource;
  ctx.appendStatement(MirStatement::borrowCreation(
      MirPlace(borrowMutable, discardedCall.receiverType, zc::mv(borrowMutableDest),
               discardedCall.receiverType),
      sharedDevirt ? MirBorrowKind::Shared : MirBorrowKind::Mutable,
      MirPlace(owner, binding.type, zc::mv(borrowMutableSource), binding.type),
      setReceiver.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(unitTemp, discardedCall.sourceSpan.clone()));
  zc::Vector<MirProjection> receiverArgumentProjections;
  auto receiverArgument =
      placeUse(proofs, copyMarker,
               MirPlace(borrowMutable, discardedCall.receiverType,
                        zc::mv(receiverArgumentProjections), discardedCall.receiverType));
  if (receiverArgument == zc::none) return zc::none;
  zc::Vector<MirOperand> setArguments;
  setArguments.add(zc::mv(ZC_ASSERT_NONNULL(receiverArgument)));
  if (!sharedDevirt) {
    setArguments.add(
        MirOperand::constant(discardedCall.arguments[0].type,
                             ZC_ASSERT_NONNULL(discardedCall.arguments[0].value).clone()));
  }
  zc::Maybe<MirBlockId> noUnwindSet;
  zc::Vector<MirProjection> unitDestProjections;
  ctx.terminateBlock(MirTerminator::call(
      MirCallableIdentity::source(discardedCall.callee), zc::mv(setArguments),
      sharedDevirt ? MirCallEffect::noActivation()
                   : MirCallEffect::activateMutableReceiver(borrowMutable),
      MirPlace(unitTemp, discardedCall.resultType, zc::mv(unitDestProjections),
               discardedCall.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwindSet), discardedCall.sourceSpan.clone()));

  // Block 2: a distinct shared borrow of the same owner, then the getter call.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(borrowShared, getReceiver.sourceSpan.clone()));
  zc::Vector<MirProjection> borrowSharedDest;
  zc::Vector<MirProjection> borrowSharedSource;
  ctx.appendStatement(MirStatement::borrowCreation(
      MirPlace(borrowShared, trailingCall.receiverType, zc::mv(borrowSharedDest),
               trailingCall.receiverType),
      MirBorrowKind::Shared,
      MirPlace(owner, binding.type, zc::mv(borrowSharedSource), binding.type),
      getReceiver.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(getResult, trailingCall.sourceSpan.clone()));
  zc::Vector<MirProjection> getReceiverArgumentProjections;
  auto getReceiverArgument =
      placeUse(proofs, copyMarker,
               MirPlace(borrowShared, trailingCall.receiverType,
                        zc::mv(getReceiverArgumentProjections), trailingCall.receiverType));
  if (getReceiverArgument == zc::none) return zc::none;
  zc::Vector<MirOperand> getArguments;
  getArguments.add(zc::mv(ZC_ASSERT_NONNULL(getReceiverArgument)));
  zc::Maybe<MirBlockId> noUnwindGet;
  zc::Vector<MirProjection> getResultProjections;
  ctx.terminateBlock(MirTerminator::call(
      MirCallableIdentity::source(trailingCall.callee), zc::mv(getArguments),
      MirCallEffect::noActivation(),
      MirPlace(getResult, trailingCall.resultType, zc::mv(getResultProjections),
               trailingCall.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwindGet), trailingCall.sourceSpan.clone()));

  // Block 3: return the getter result.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(getResult, trailingCall.resultType,
                                         zc::mv(returnProjections), trailingCall.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn m(this, flag: bool) -> T { if (flag) { return a; } else {
/// return b; } }` on a shared receiver: the receiver is the leading parameter
/// local at localId(1), the ordinary parameters follow, and a FunctionResult
/// local dominates the four-block diamond (SwitchInt, two arm blocks with an
/// Initialize Assign and Goto, and an empty join returning the result).
zc::Maybe<RecursiveFunctionProduct> buildMethodConditionalReturn(
    const LoweringContext& lctx, const hir::HirConditionalExpression& conditional,
    const hir::HirParameterReferenceExpression& condition) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none) return zc::none;
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  if (conditional.type != declaration.resultType ||
      conditional.category != hir::HirValueCategory::Value) {
    return zc::none;
  }
  // The bare condition must resolve to one of the ordinary parameters.
  size_t conditionIndex = 0;
  bool conditionResolved = false;
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    if (declaration.parameters[i].key == condition.parameter) {
      conditionIndex = i;
      conditionResolved = true;
      break;
    }
  }
  if (!conditionResolved || condition.type != declaration.parameters[conditionIndex].type) {
    return zc::none;
  }
  // Each arm is a scalar literal in this slice.
  auto thenLiteral = expressionFor(hirModule, conditional.thenReturnValue);
  auto elseLiteral = expressionFor(hirModule, conditional.elseReturnValue);
  if (thenLiteral == zc::none || elseLiteral == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(thenLiteral).type != declaration.resultType ||
      ZC_ASSERT_NONNULL(elseLiteral).type != declaration.resultType) {
    return zc::none;
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  (void)ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope,
                         receiver.sourceSpan.clone());
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[i].type, scope,
                     declaration.parameters[i].sourceSpan.clone());
  }
  const MirLocalId resultLocal = ctx.declareLocal(
      MirLocalKind::FunctionResult, declaration.resultType, scope, sourceReturn.sourceSpan.clone());
  if (resultLocal.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 2)) {
    return zc::none;
  }

  const auto conditionLocalMaybe =
      MirLocalId::fromOrdinal(static_cast<uint32_t>(conditionIndex + 2));
  if (conditionLocalMaybe == zc::none) return zc::none;
  const MirLocalId conditionLocal = ZC_ASSERT_NONNULL(conditionLocalMaybe);
  zc::Vector<MirProjection> conditionProjections;
  auto discriminant = placeUse(
      proofs, copyMarker,
      MirPlace(conditionLocal, condition.type, zc::mv(conditionProjections), condition.type));
  if (discriminant == zc::none) return zc::none;
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;

  // Block 1: StorageLive(result); SwitchInt(bool) { true -> 2, false -> 3 },
  // default 3.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(MirStatement::storageLive(resultLocal, sourceReturn.sourceSpan.clone()));
  const MirBlockId thenBlock = ctx.peekBlockIdAt(0);
  const MirBlockId elseBlock = ctx.peekBlockIdAt(1);
  const MirBlockId joinBlock = ctx.peekBlockIdAt(2);
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), thenBlock});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), elseBlock});
  ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)), zc::mv(arms),
                                              elseBlock, conditional.sourceSpan.clone()));
  // Blocks 2 and 3: Initialize Assign of the arm constant then Goto block 4.
  const auto armBlock = [&](const hir::HirScalarLiteralExpression& literal) {
    (void)ctx.beginBlock(scope);
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(projections), declaration.resultType),
        MirRvalue::use(MirOperand::constant(literal.type, literal.value.clone())),
        MirInitializationKind::Initialize, literal.sourceSpan.clone()));
    ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, literal.sourceSpan.clone()));
  };
  armBlock(ZC_ASSERT_NONNULL(thenLiteral));
  armBlock(ZC_ASSERT_NONNULL(elseLiteral));
  // Block 4: empty join returning the result.
  (void)ctx.beginBlock(scope);
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers `fn m(this) -> T { return this.n(); }` on a shared receiver:
/// the leading receiver parameter is forwarded directly as the call's receiver
/// argument (a shared reborrow, so no BorrowCreation temporary), one result
/// temporary receives the call, and the continuation returns it.
zc::Maybe<RecursiveFunctionProduct> buildReceiverSelfCallReturn(
    const LoweringContext& lctx, const hir::HirReceiverCallExpression& call) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver == zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  const auto& receiver = ZC_ASSERT_NONNULL(declaration.receiver);
  if (call.receiver != hir::HirNodeId() ||
      call.receiverMode != checker::checked::ReceiverMode::Shared ||
      call.receiverAdjustments.size() != 1 ||
      call.receiverAdjustments[0] != checker::checked::ReceiverAdjustmentStep::ReborrowShared ||
      call.arguments.size() != 0 || call.resultType != declaration.resultType) {
    return zc::none;
  }
  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  const MirLocalId receiverLocal =
      ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan.clone());
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::Temporary, call.resultType, scope, call.sourceSpan.clone());

  // Block 1: storage-live the result, then call forwarding the receiver
  // parameter directly as the sole receiver argument.
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(resultLocal, call.sourceSpan.clone()));
  zc::Vector<MirProjection> receiverProjections;
  auto receiverArgument =
      placeUse(proofs, copyMarker,
               MirPlace(receiverLocal, receiver.type, zc::mv(receiverProjections), receiver.type));
  if (receiverArgument == zc::none) return zc::none;
  zc::Vector<MirOperand> arguments;
  arguments.add(zc::mv(ZC_ASSERT_NONNULL(receiverArgument)));
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  auto callTerminator = MirTerminator::call(
      MirCallableIdentity::source(call.callee), zc::mv(arguments), MirCallEffect::noActivation(),
      MirPlace(resultLocal, call.resultType, zc::mv(resultProjections), call.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), call.sourceSpan.clone());
  ctx.terminateBlock(zc::mv(callTerminator));

  // Block 2: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(resultLocal, call.resultType, zc::mv(returnProjections), call.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Method, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a parameter receiver call return:
/// `fn f(a: dyn Trait) -> T { return a.method(); }`. The receiver is a
/// dyn-trait parameter whose concrete type is not statically known, so the
/// call dispatches indirectly through the existential carrier's vtable.
zc::Maybe<RecursiveFunctionProduct> buildParameterReceiverCallReturn(
    const LoweringContext& lctx, const hir::HirReceiverCallExpression& call) {
  const auto& declaration = lctx.declaration;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) { return zc::none; }
  if (call.interface == zc::none) { return zc::none; }
  if (call.arguments.size() != 0 || call.resultType != declaration.resultType) { return zc::none; }

  // The receiver must be a parameter reference.
  auto paramRef = parameterReferenceFor(hirModule, call.receiver);
  if (paramRef == zc::none) { return zc::none; }
  const auto& reference = ZC_ASSERT_NONNULL(paramRef);

  // Find the parameter index.
  size_t receiverIndex = 0;
  bool receiverFound = false;
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    if (declaration.parameters[i].key == reference.parameter &&
        declaration.parameters[i].type == reference.type) {
      receiverIndex = i;
      receiverFound = true;
      break;
    }
  }
  if (!receiverFound) { return zc::none; }

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) { return zc::none; }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());

  // Declare parameter locals.
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[i].type, scope,
                     declaration.parameters[i].sourceSpan.clone());
  }

  auto receiverLocalMaybe = MirLocalId::fromOrdinal(static_cast<uint32_t>(receiverIndex + 1));
  if (receiverLocalMaybe == zc::none) { return zc::none; }
  const MirLocalId receiverLocal = ZC_ASSERT_NONNULL(receiverLocalMaybe);
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::Temporary, call.resultType, scope, call.sourceSpan.clone());

  // Block 1: storage-live the result, then indirect-call through the vtable.
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.appendStatement(MirStatement::storageLive(resultLocal, call.sourceSpan.clone()));

  zc::Vector<MirProjection> receiverProjections;
  auto receiverOperand = placeUse(
      proofs, copyMarker,
      MirPlace(receiverLocal, reference.type, zc::mv(receiverProjections), reference.type));
  if (receiverOperand == zc::none) { return zc::none; }

  zc::Vector<MirOperand> arguments;
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> resultProjections;
  auto callTerminator = MirTerminator::indirectCall(
      ZC_ASSERT_NONNULL(call.interface), call.callee, zc::mv(ZC_ASSERT_NONNULL(receiverOperand)),
      zc::mv(arguments), MirCallEffect::noActivation(),
      MirPlace(resultLocal, call.resultType, zc::mv(resultProjections), call.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), call.sourceSpan.clone());
  ctx.terminateBlock(zc::mv(callTerminator));

  // Block 2: return the result temporary.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand =
      placeUse(proofs, copyMarker,
               MirPlace(resultLocal, call.resultType, zc::mv(returnProjections), call.resultType));
  if (returnOperand == zc::none) { return zc::none; }
  ctx.terminateBlock(MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                                sourceReturn.sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers K leading scalar user locals followed by one comparison
/// conditional with two literal arms:
/// `let a: i32 = <lit/param/local>; ...; if (x CMP y) { return lt; } else {
/// return le; }`. Parameter locals occupy localId(1..P); user local i occupies
/// localId(P+i+1); the function result follows at P+K+1 and the bool comparison
/// temporary at P+K+2. The entry block initializes every leading local,
/// computes the comparison temporary, and switches on it; the two arm blocks
/// initialize the result and the join returns it.
zc::Maybe<RecursiveFunctionProduct> buildLeadingLocalConditionalReturn(
    const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none || declaration.receiver != zc::none) return zc::none;
  if (block.statements.empty()) return zc::none;
  const size_t bindingCount = block.statements.size() - 1;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  auto sourceReturn = returnFor(hirModule, block.statements[bindingCount]);
  if (sourceReturn == zc::none) return zc::none;

  zc::Vector<const hir::HirLocalBinding*> bindings;
  for (size_t i = 0; i < bindingCount; ++i) {
    auto sourceLocal = localFor(hirModule, block.statements[i]);
    if (sourceLocal == zc::none) return zc::none;
    const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
    if (binding.local.ordinal() != static_cast<uint32_t>(i + 1) ||
        binding.initializer == zc::none) {
      return zc::none;
    }
    bindings.add(&binding);
  }

  const hir::HirNodeId conditionalNode = ZC_ASSERT_NONNULL(sourceReturn).value;
  auto conditional = conditionalFor(hirModule, conditionalNode);
  if (conditional == zc::none) return zc::none;
  const auto& conditionalValue = ZC_ASSERT_NONNULL(conditional);
  if (conditionalValue.type != declaration.resultType ||
      conditionalValue.category != hir::HirValueCategory::Value) {
    return zc::none;
  }
  // The condition is either a primitive binary (comparison/logical) or a bare
  // bool local/parameter reference. A bare reference has no comparison node;
  // the condition temp receives a copy of the bool value directly.
  auto equality = primitiveBinaryFor(hirModule, conditionalValue.condition);
  auto conditionLocalRef = localReferenceFor(hirModule, conditionalValue.condition);
  auto conditionParamRef = parameterReferenceFor(hirModule, conditionalValue.condition);
  const bool isBareCondition = equality == zc::none;
  if (isBareCondition && conditionLocalRef == zc::none && conditionParamRef == zc::none) {
    return zc::none;
  }
  zc::Maybe<MirComparisonOperator> comparison;
  zc::Maybe<MirArithmeticOperator> arithmetic;
  if (!isBareCondition) {
    comparison = comparisonOperatorFor(ZC_ASSERT_NONNULL(equality).operation);
    arithmetic = arithmeticOperatorFor(ZC_ASSERT_NONNULL(equality).operation);
    if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  }
  auto conditionType = [&]() -> identity::SemanticTypeId {
    if (!isBareCondition) return ZC_ASSERT_NONNULL(equality).type;
    if (conditionLocalRef != zc::none) return ZC_ASSERT_NONNULL(conditionLocalRef).type;
    return ZC_ASSERT_NONNULL(conditionParamRef).type;
  };
  auto conditionSpan = [&]() -> const identity::SourceSpan& {
    if (!isBareCondition) return ZC_ASSERT_NONNULL(equality).sourceSpan;
    if (conditionLocalRef != zc::none) return ZC_ASSERT_NONNULL(conditionLocalRef).sourceSpan;
    return ZC_ASSERT_NONNULL(conditionParamRef).sourceSpan;
  };
  // Resolve one conditional arm: a scalar literal, a parameter place-use, a
  // leading-local place-use, a primitive binary (arithmetic/comparison)
  // operation over two leaf operands, or a positional field extraction off a
  // parameter (enum tuple-variant destructure).
  struct ArmValue {
    enum class Kind { Literal, Parameter, Local, Binary, ParameterFieldProjection };
    Kind kind;
    const hir::HirScalarLiteralExpression* literal = nullptr;
    const hir::HirParameterReferenceExpression* parameter = nullptr;
    const hir::HirLocalReferenceExpression* local = nullptr;
    const hir::HirPrimitiveBinaryExpression* binary = nullptr;
    const hir::HirParameterFieldProjectionExpression* parameterFieldProjection = nullptr;
  };
  auto resolveArm = [&](hir::HirNodeId armNode) -> zc::Maybe<ArmValue> {
    if (auto literal = expressionFor(hirModule, armNode); literal != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(literal);
      if (value.type != declaration.resultType) return zc::none;
      return ArmValue{ArmValue::Kind::Literal, &value, nullptr, nullptr, nullptr, nullptr};
    }
    if (auto parameter = parameterReferenceFor(hirModule, armNode); parameter != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(parameter);
      if (value.type != declaration.resultType || value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      return ArmValue{ArmValue::Kind::Parameter, nullptr, &value, nullptr, nullptr, nullptr};
    }
    if (auto local = localReferenceFor(hirModule, armNode); local != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(local);
      if (value.type != declaration.resultType || value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      return ArmValue{ArmValue::Kind::Local, nullptr, nullptr, &value, nullptr, nullptr};
    }
    if (auto binary = primitiveBinaryFor(hirModule, armNode); binary != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(binary);
      if (value.type != declaration.resultType || value.category != hir::HirValueCategory::Value) {
        return zc::none;
      }
      return ArmValue{ArmValue::Kind::Binary, nullptr, nullptr, nullptr, &value, nullptr};
    }
    if (auto projection = parameterFieldProjectionFor(hirModule, armNode); projection != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(projection);
      if (value.type != declaration.resultType || value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      return ArmValue{
          ArmValue::Kind::ParameterFieldProjection, nullptr, nullptr, nullptr, nullptr, &value};
    }
    return zc::none;
  };
  auto thenArm = resolveArm(conditionalValue.thenReturnValue);
  auto elseArm = resolveArm(conditionalValue.elseReturnValue);
  if (thenArm == zc::none || elseArm == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  zc::Vector<MirLocalId> userLocals;
  for (size_t i = 0; i < bindingCount; ++i) {
    userLocals.add(ctx.declareLocal(MirLocalKind::UserLocal, bindings[i]->type, scope,
                                    bindings[i]->sourceSpan.clone()));
  }
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());
  if (resultLocal.ordinal() !=
      static_cast<uint32_t>(declaration.parameters.size() + bindingCount + 1)) {
    return zc::none;
  }
  const MirLocalId conditionTemp =
      ctx.declareLocal(MirLocalKind::Temporary, conditionType(), scope, conditionSpan().clone());
  if (conditionTemp.ordinal() !=
      static_cast<uint32_t>(declaration.parameters.size() + bindingCount + 2)) {
    return zc::none;
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  // Leading local preamble: StorageLive plus an Initialize Assign from a scalar
  // constant or a copy of a parameter or an earlier user local.
  for (size_t i = 0; i < bindingCount; ++i) {
    const auto& binding = *bindings[i];
    hir::HirNodeId initializerNode;
    ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
    auto literal = expressionFor(hirModule, initializerNode);
    auto localReference = localReferenceFor(hirModule, initializerNode);
    auto parameterReference = parameterReferenceFor(hirModule, initializerNode);
    if (aggregateFor(hirModule, initializerNode) != zc::none) { return zc::none; }
    if (auto binary = primitiveBinaryFor(hirModule, initializerNode); binary != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(binary);
      if (value.category != hir::HirValueCategory::Value || value.type != binding.type) {
        return zc::none;
      }
      if (primitiveBinaryFor(hirModule, value.left) != zc::none ||
          primitiveBinaryFor(hirModule, value.right) != zc::none) {
        return zc::none;
      }
      auto arithmetic = arithmeticOperatorFor(value.operation);
      if (arithmetic == zc::none) return zc::none;
      if (value.type != value.operandType) return zc::none;
      auto left = binaryLeafOperand(hirModule, declaration, value.left, parameterLocals,
                                    userLocals.asPtr(), i, value.operandType, proofs, copyMarker);
      auto right = binaryLeafOperand(hirModule, declaration, value.right, parameterLocals,
                                     userLocals.asPtr(), i, value.operandType, proofs, copyMarker);
      if (left == zc::none || right == zc::none) return zc::none;
      ctx.appendStatement(MirStatement::storageLive(userLocals[i], binding.sourceSpan.clone()));
      zc::Vector<MirProjection> destinationProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(userLocals[i], binding.type, zc::mv(destinationProjections), binding.type),
          MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic), zc::mv(ZC_ASSERT_NONNULL(left)),
                                zc::mv(ZC_ASSERT_NONNULL(right)), value.type),
          MirInitializationKind::Initialize, value.sourceSpan.clone()));
      continue;
    }
    const int present = (literal != zc::none ? 1 : 0) + (localReference != zc::none ? 1 : 0) +
                        (parameterReference != zc::none ? 1 : 0);
    if (present != 1) return zc::none;
    zc::Maybe<MirRvalue> rvalue;
    identity::SourceSpan assignSpan = binding.sourceSpan.clone();
    ZC_IF_SOME(value, literal) {
      if (value.type != binding.type || value.category != hir::HirValueCategory::Value) {
        return zc::none;
      }
      rvalue = MirRvalue::use(MirOperand::constant(binding.type, value.value.clone()));
      assignSpan = value.sourceSpan.clone();
    }
    ZC_IF_SOME(value, localReference) {
      if (value.type != binding.type || value.category != hir::HirValueCategory::Place ||
          value.local.ordinal() == 0 || value.local.ordinal() > static_cast<uint32_t>(i)) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(userLocals[value.local.ordinal() - 1], binding.type,
                                       zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      assignSpan = value.sourceSpan.clone();
    }
    ZC_IF_SOME(value, parameterReference) {
      auto parameterIndex = parameterIndexFor(declaration, value.parameter);
      if (parameterIndex == zc::none || value.type != binding.type ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                                       binding.type, zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      assignSpan = value.sourceSpan.clone();
    }
    if (rvalue == zc::none) return zc::none;
    ctx.appendStatement(MirStatement::storageLive(userLocals[i], binding.sourceSpan.clone()));
    zc::Vector<MirProjection> destinationProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocals[i], binding.type, zc::mv(destinationProjections), binding.type),
        zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize, zc::mv(assignSpan)));
  }

  zc::Maybe<MirRvalue> conditionRvalue;
  if (isBareCondition) {
    // Bare bool condition: copy the bool local/parameter into the temp.
    zc::Maybe<MirOperand> conditionOperand;
    ZC_IF_SOME(value, conditionLocalRef) {
      if (value.category != hir::HirValueCategory::Place || value.local.ordinal() == 0 ||
          value.local.ordinal() > static_cast<uint32_t>(bindingCount)) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      conditionOperand = placeUse(proofs, copyMarker,
                                  MirPlace(userLocals[value.local.ordinal() - 1], value.type,
                                           zc::mv(projections), value.type));
    }
    ZC_IF_SOME(value, conditionParamRef) {
      auto parameterIndex = parameterIndexFor(declaration, value.parameter);
      if (parameterIndex == zc::none || value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      conditionOperand = placeUse(proofs, copyMarker,
                                  MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                                           value.type, zc::mv(projections), value.type));
    }
    if (conditionOperand == zc::none) return zc::none;
    conditionRvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(conditionOperand)));
  } else {
    const auto& comparisonValue = ZC_ASSERT_NONNULL(equality);
    auto leftOperand = binaryLeafOperand(hirModule, declaration, comparisonValue.left,
                                         parameterLocals, userLocals.asPtr(), bindingCount,
                                         comparisonValue.operandType, proofs, copyMarker);
    auto rightOperand = binaryLeafOperand(hirModule, declaration, comparisonValue.right,
                                          parameterLocals, userLocals.asPtr(), bindingCount,
                                          comparisonValue.operandType, proofs, copyMarker);
    if (leftOperand == zc::none || rightOperand == zc::none) return zc::none;
    // A relational comparison lowers to a comparison rvalue; a logical
    // short-circuit operator lowers to an arithmetic rvalue (BitAnd/BitOr)
    // because the admitted slice only accepts side-effect-free operands.
    conditionRvalue =
        comparison != zc::none
            ? MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison),
                                    zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                    zc::mv(ZC_ASSERT_NONNULL(rightOperand)), comparisonValue.type)
            : MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic),
                                    zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                    zc::mv(ZC_ASSERT_NONNULL(rightOperand)), comparisonValue.type);
  }

  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(conditionTemp, conditionSpan().clone()));
  zc::Vector<MirProjection> tempProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(conditionTemp, conditionType(), zc::mv(tempProjections), conditionType()),
      zc::mv(ZC_ASSERT_NONNULL(conditionRvalue)), MirInitializationKind::Initialize,
      conditionSpan().clone()));
  zc::Vector<MirProjection> discriminantProjections;
  auto discriminant = placeUse(
      proofs, copyMarker,
      MirPlace(conditionTemp, conditionType(), zc::mv(discriminantProjections), conditionType()));
  if (discriminant == zc::none) return zc::none;
  const MirBlockId thenBlock = ctx.peekBlockIdAt(0);
  const MirBlockId elseBlock = ctx.peekBlockIdAt(1);
  const MirBlockId joinBlock = ctx.peekBlockIdAt(2);
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), thenBlock});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), elseBlock});
  ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)), zc::mv(arms),
                                              elseBlock, conditionalValue.sourceSpan.clone()));
  // Resolve one arm to its MIR rvalue and source span. A literal arm lowers to
  // a constant use; a parameter arm lowers to a place-use of the parameter
  // local; a local arm lowers to a place-use of the leading user local; a
  // binary arm lowers to an arithmetic or comparison rvalue over two leaf
  // operands resolved via binaryLeafOperand.
  auto armRvalue = [&](const ArmValue& arm) -> zc::Maybe<MirRvalue> {
    switch (arm.kind) {
      case ArmValue::Kind::Literal: {
        const auto& literal = ZC_ASSERT_NONNULL(arm.literal);
        return MirRvalue::use(MirOperand::constant(literal.type, literal.value.clone()));
      }
      case ArmValue::Kind::Parameter: {
        const auto& parameter = ZC_ASSERT_NONNULL(arm.parameter);
        auto parameterIndex = parameterIndexFor(declaration, parameter.parameter);
        if (parameterIndex == zc::none) return zc::none;
        zc::Vector<MirProjection> projections;
        auto operand =
            placeUse(proofs, copyMarker,
                     MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                              declaration.resultType, zc::mv(projections), declaration.resultType));
        if (operand == zc::none) return zc::none;
        return MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      }
      case ArmValue::Kind::Local: {
        const auto& local = ZC_ASSERT_NONNULL(arm.local);
        if (local.local.ordinal() == 0 || local.local.ordinal() > bindingCount) return zc::none;
        zc::Vector<MirProjection> projections;
        auto operand =
            placeUse(proofs, copyMarker,
                     MirPlace(userLocals[local.local.ordinal() - 1], declaration.resultType,
                              zc::mv(projections), declaration.resultType));
        if (operand == zc::none) return zc::none;
        return MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      }
      case ArmValue::Kind::Binary: {
        const auto& binary = ZC_ASSERT_NONNULL(arm.binary);
        auto armArithmetic = arithmeticOperatorFor(binary.operation);
        auto armComparison = comparisonOperatorFor(binary.operation);
        if (armArithmetic == zc::none && armComparison == zc::none) return zc::none;
        auto left = binaryLeafOperand(hirModule, declaration, binary.left, parameterLocals,
                                      userLocals.asPtr(), bindingCount, binary.operandType, proofs,
                                      copyMarker);
        auto right = binaryLeafOperand(hirModule, declaration, binary.right, parameterLocals,
                                       userLocals.asPtr(), bindingCount, binary.operandType, proofs,
                                       copyMarker);
        if (left == zc::none || right == zc::none) return zc::none;
        if (armArithmetic != zc::none) {
          return MirRvalue::arithmetic(ZC_ASSERT_NONNULL(armArithmetic),
                                       zc::mv(ZC_ASSERT_NONNULL(left)),
                                       zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
        }
        return MirRvalue::comparison(ZC_ASSERT_NONNULL(armComparison),
                                     zc::mv(ZC_ASSERT_NONNULL(left)),
                                     zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
      }
      case ArmValue::Kind::ParameterFieldProjection: {
        // Enum tuple-variant destructure: extract the payload at the
        // positional field index from the scrutinee parameter.
        const auto& projection = ZC_ASSERT_NONNULL(arm.parameterFieldProjection);
        if (projection.fieldIndex == 0) return zc::none;
        auto parameterIndex = parameterIndexFor(declaration, projection.parameter);
        if (parameterIndex == zc::none) return zc::none;
        zc::Vector<MirProjection> projections;
        auto operand = placeUse(
            proofs, copyMarker,
            MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)], projection.receiverType,
                     zc::mv(projections), projection.receiverType));
        if (operand == zc::none) return zc::none;
        return MirRvalue::extractField(zc::mv(ZC_ASSERT_NONNULL(operand)), projection.fieldIndex,
                                       projection.type);
      }
    }
    return zc::none;
  };
  auto armSpan = [](const ArmValue& arm) -> const identity::SourceSpan& {
    switch (arm.kind) {
      case ArmValue::Kind::Literal:
        return ZC_ASSERT_NONNULL(arm.literal).sourceSpan;
      case ArmValue::Kind::Parameter:
        return ZC_ASSERT_NONNULL(arm.parameter).sourceSpan;
      case ArmValue::Kind::Local:
        return ZC_ASSERT_NONNULL(arm.local).sourceSpan;
      case ArmValue::Kind::Binary:
        return ZC_ASSERT_NONNULL(arm.binary).sourceSpan;
      case ArmValue::Kind::ParameterFieldProjection:
        return ZC_ASSERT_NONNULL(arm.parameterFieldProjection).sourceSpan;
    }
    ZC_UNREACHABLE
  };
  auto thenRvalue = armRvalue(ZC_ASSERT_NONNULL(thenArm));
  auto elseRvalue = armRvalue(ZC_ASSERT_NONNULL(elseArm));
  if (thenRvalue == zc::none || elseRvalue == zc::none) return zc::none;
  const auto armBlock = [&](MirRvalue rvalue, const identity::SourceSpan& span) {
    (void)ctx.beginBlock(scope);
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(projections), declaration.resultType),
        zc::mv(rvalue), MirInitializationKind::Initialize, span.clone()));
    ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, span.clone()));
  };
  armBlock(zc::mv(ZC_ASSERT_NONNULL(thenRvalue)), armSpan(ZC_ASSERT_NONNULL(thenArm)));
  armBlock(zc::mv(ZC_ASSERT_NONNULL(elseRvalue)), armSpan(ZC_ASSERT_NONNULL(elseArm)));
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// Chained conditional return: a free function whose sole statement is a
/// return of a chain of nested conditionals. Each conditional has an equality
/// comparison (parameter == literal) as its condition, a scalar literal as its
/// then-value, and either another conditional (the inner chain) or a scalar
/// literal (the final else) as its else-value. Lowers to a 2N+2 block CFG:
/// N comparison/switch blocks, N then-arm blocks, one else-arm block, and one
/// join block that returns the result.
zc::Maybe<RecursiveFunctionProduct> buildChainedConditionalReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none || declaration.receiver != zc::none) return zc::none;
  if (block.statements.size() != 1) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  auto sourceReturn = returnFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none) return zc::none;

  // Walk the nested conditional chain to extract N entries (equality + then
  // literal) and one else literal.
  // One arm value: a scalar literal, or (for a tuple-variant destructure arm)
  // a positional payload extraction off the scrutinee parameter.
  struct ChainedValue {
    const hir::HirScalarLiteralExpression* literal = nullptr;
    const hir::HirParameterFieldProjectionExpression* projection = nullptr;
  };
  struct ChainedEntry {
    const hir::HirPrimitiveBinaryExpression* equality;
    ChainedValue thenValue;
  };
  const auto resolveValue = [&](hir::HirNodeId node) -> zc::Maybe<ChainedValue> {
    if (auto expression = expressionFor(hirModule, node); expression != zc::none) {
      if (ZC_ASSERT_NONNULL(expression).type != declaration.resultType) return zc::none;
      return ChainedValue{&ZC_ASSERT_NONNULL(expression), nullptr};
    }
    if (auto projection = parameterFieldProjectionFor(hirModule, node); projection != zc::none) {
      if (ZC_ASSERT_NONNULL(projection).type != declaration.resultType ||
          ZC_ASSERT_NONNULL(projection).fieldIndex == 0) {
        return zc::none;
      }
      return ChainedValue{nullptr, &ZC_ASSERT_NONNULL(projection)};
    }
    return zc::none;
  };
  zc::Vector<ChainedEntry> entries;
  zc::Maybe<ChainedValue> elseValue;
  hir::HirNodeId currentNode = ZC_ASSERT_NONNULL(sourceReturn).value;
  while (true) {
    auto conditional = conditionalFor(hirModule, currentNode);
    if (conditional == zc::none) return zc::none;
    const auto& conditionalValue = ZC_ASSERT_NONNULL(conditional);
    if (conditionalValue.type != declaration.resultType ||
        conditionalValue.category != hir::HirValueCategory::Value) {
      return zc::none;
    }
    auto equality = primitiveBinaryFor(hirModule, conditionalValue.condition);
    if (equality == zc::none) return zc::none;
    const auto& comparisonValue = ZC_ASSERT_NONNULL(equality);
    auto comparison = comparisonOperatorFor(comparisonValue.operation);
    if (comparison == zc::none || ZC_ASSERT_NONNULL(comparison) != MirComparisonOperator::Eq) {
      return zc::none;
    }
    auto thenValue = resolveValue(conditionalValue.thenReturnValue);
    if (thenValue == zc::none) return zc::none;
    entries.add(ChainedEntry{&comparisonValue, ZC_ASSERT_NONNULL(thenValue)});
    // The else branch is either another conditional (inner chain) or a value
    // (final else).
    auto resolvedElse = resolveValue(conditionalValue.elseReturnValue);
    if (resolvedElse != zc::none) {
      elseValue = ZC_ASSERT_NONNULL(resolvedElse);
      break;
    }
    currentNode = conditionalValue.elseReturnValue;
  }
  if (entries.size() < 2 || elseValue == zc::none) return zc::none;

  const size_t armCount = entries.size();
  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());
  if (resultLocal.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 1)) {
    return zc::none;
  }
  zc::Vector<MirLocalId> conditionTemps;
  for (size_t i = 0; i < armCount; ++i) {
    conditionTemps.add(ctx.declareLocal(MirLocalKind::Temporary, entries[i].equality->type, scope,
                                        entries[i].equality->sourceSpan.clone()));
    if (conditionTemps[i].ordinal() !=
        static_cast<uint32_t>(declaration.parameters.size() + 2 + i)) {
      return zc::none;
    }
  }

  const auto armValueSpan = [&](const ChainedValue& value) -> const identity::SourceSpan& {
    return value.literal != nullptr ? value.literal->sourceSpan : value.projection->sourceSpan;
  };
  // A literal arm initializes the result from a constant; a destructure arm
  // extracts the payload at the projected field index from the scrutinee
  // parameter, exactly like the two-arm destructure carrier.
  const auto armRvalue = [&](const ChainedValue& value) -> zc::Maybe<MirRvalue> {
    if (value.literal != nullptr) {
      return MirRvalue::use(
          MirOperand::constant(value.literal->type, value.literal->value.clone()));
    }
    const auto& projection = *value.projection;
    auto parameterIndex = parameterIndexFor(declaration, projection.parameter);
    if (parameterIndex == zc::none) return zc::none;
    zc::Vector<MirProjection> projections;
    auto operand =
        placeUse(proofs, copyMarker,
                 MirPlace(parameterLocals[ZC_ASSERT_NONNULL(parameterIndex)],
                          projection.receiverType, zc::mv(projections), projection.receiverType));
    if (operand == zc::none) return zc::none;
    return MirRvalue::extractField(zc::mv(ZC_ASSERT_NONNULL(operand)), projection.fieldIndex,
                                   projection.type);
  };
  // Block layout (1-indexed ordinals):
  // Block 2k+1 (k=0..N-1): entry k — k=0 has StorageLive(result) plus
  //   StorageLive for every condition temp, then Assign(temp_k = Comparison);
  //   k>0 has just Assign(temp_k = Comparison). All entries end in SwitchInt.
  // Block 2k+2 (k=0..N-1): then arm k — Initialize resultLocal = literal_k,
  //   Goto 2N+2
  // Block 2N+1: else arm — Initialize resultLocal = else_literal, Goto 2N+2
  // Block 2N+2: join — Return resultLocal
  const uint32_t joinBlockOrdinal = static_cast<uint32_t>(2 * armCount + 2);

  for (size_t k = 0; k < armCount; ++k) {
    const auto& entry = entries[k];
    // Block 2k+1: entry k.
    (void)ctx.beginBlock(scope);
    if (k == 0) {
      ctx.appendStatement(MirStatement::storageLive(
          resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
      // StorageLive every condition temp in the entry block so that all temps
      // are live on every CFG path. Without this, a temp declared in a later
      // entry block is dead on paths that branch to the join before reaching
      // that block, producing an invalid join state (dead but may-be-initialized).
      for (size_t t = 0; t < armCount; ++t) {
        ctx.appendStatement(
            MirStatement::storageLive(conditionTemps[t], entries[t].equality->sourceSpan.clone()));
      }
    }

    auto leftOperand = binaryLeafOperand(hirModule, declaration, entry.equality->left,
                                         parameterLocals, zc::ArrayPtr<MirLocalId>{}, 0,
                                         entry.equality->operandType, proofs, copyMarker);
    auto rightOperand = binaryLeafOperand(hirModule, declaration, entry.equality->right,
                                          parameterLocals, zc::ArrayPtr<MirLocalId>{}, 0,
                                          entry.equality->operandType, proofs, copyMarker);
    if (leftOperand == zc::none || rightOperand == zc::none) { return zc::none; }

    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemps[k], entry.equality->type, zc::mv(tempProjections),
                 entry.equality->type),
        MirRvalue::comparison(MirComparisonOperator::Eq, zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                              zc::mv(ZC_ASSERT_NONNULL(rightOperand)), entry.equality->type),
        MirInitializationKind::Initialize, entry.equality->sourceSpan.clone()));

    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(proofs, copyMarker,
                                 MirPlace(conditionTemps[k], entry.equality->type,
                                          zc::mv(discriminantProjections), entry.equality->type));
    if (discriminant == zc::none) return zc::none;

    const uint32_t thenBlockOrdinal = static_cast<uint32_t>(2 * k + 2);
    const uint32_t elseBlockOrdinal = (k + 1 < armCount) ? static_cast<uint32_t>(2 * (k + 1) + 1)
                                                         : static_cast<uint32_t>(2 * armCount + 1);
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                             blockId(thenBlockOrdinal)});
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false),
                             blockId(elseBlockOrdinal)});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), blockId(elseBlockOrdinal),
                                                entry.equality->sourceSpan.clone()));

    // Block 2k+2: then arm k.
    (void)ctx.beginBlock(scope);
    auto rvalue = armRvalue(entry.thenValue);
    if (rvalue == zc::none) return zc::none;
    const auto& valueSpan = armValueSpan(entry.thenValue);
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(projections), declaration.resultType),
        zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize, valueSpan.clone()));
    ctx.terminateBlock(MirTerminator::gotoTarget(blockId(joinBlockOrdinal), valueSpan.clone()));
  }

  // Block 2N+1: else arm.
  (void)ctx.beginBlock(scope);
  {
    auto rvalue = armRvalue(ZC_ASSERT_NONNULL(elseValue));
    if (rvalue == zc::none) return zc::none;
    const auto& valueSpan = armValueSpan(ZC_ASSERT_NONNULL(elseValue));
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(projections), declaration.resultType),
        zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize, valueSpan.clone()));
    ctx.terminateBlock(MirTerminator::gotoTarget(blockId(joinBlockOrdinal), valueSpan.clone()));
  }

  // Block 2N+2: join.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// Match-guard conjunctive conditional return: a free function whose sole
/// statement is a return of a conditional whose condition is a conjunction
/// (LogicalAnd/BitAnd) of a bool parameter reference and a guard comparison.
/// The guard comparison has one parameter-reference operand and one
/// scalar-literal operand. The arms are scalar literals. Lowers to a
/// four-block diamond: the entry block evaluates the guard comparison into a
/// temporary, conjuncts it with the scrutinee into a second temporary, and
/// switches on the conjunction; the two arm blocks assign the branch literals
/// and the join block returns the result.
zc::Maybe<RecursiveFunctionProduct> buildConjunctiveConditionalReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 1) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  auto sourceReturn = returnFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none) return zc::none;

  auto conditional = conditionalFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (conditional == zc::none) return zc::none;
  const auto& conditionalValue = ZC_ASSERT_NONNULL(conditional);
  if (conditionalValue.type != declaration.resultType ||
      conditionalValue.category != hir::HirValueCategory::Value) {
    return zc::none;
  }

  // The condition must be a conjunction (LogicalAnd lowered to BitAnd).
  auto conjunction = primitiveBinaryFor(hirModule, conditionalValue.condition);
  if (conjunction == zc::none) return zc::none;
  const auto& conjunctionValue = ZC_ASSERT_NONNULL(conjunction);
  if (conjunctionValue.operation != checker::PrimitiveOperation::LogicalAnd) return zc::none;

  // The left operand is the scrutinee bool parameter reference.
  auto scrutineeRef = parameterReferenceFor(hirModule, conjunctionValue.left);
  if (scrutineeRef == zc::none) return zc::none;
  const auto& scrutinee = ZC_ASSERT_NONNULL(scrutineeRef);
  auto scrutineeIndex = parameterIndexFor(declaration, scrutinee.parameter);
  if (scrutineeIndex == zc::none) return zc::none;
  if (scrutinee.type != declaration.parameters[ZC_ASSERT_NONNULL(scrutineeIndex)].type) {
    return zc::none;
  }

  // The right operand is the guard comparison: one parameter reference and one
  // scalar literal.
  auto guardComparison = primitiveBinaryFor(hirModule, conjunctionValue.right);
  if (guardComparison == zc::none) return zc::none;
  const auto& guardValue = ZC_ASSERT_NONNULL(guardComparison);
  auto guardComparisonOp = comparisonOperatorFor(guardValue.operation);
  if (guardComparisonOp == zc::none) return zc::none;
  if (guardValue.type != scrutinee.type) return zc::none;

  auto guardLeftParam = parameterReferenceFor(hirModule, guardValue.left);
  auto guardRightParam = parameterReferenceFor(hirModule, guardValue.right);
  auto guardLeftLiteral = expressionFor(hirModule, guardValue.left);
  auto guardRightLiteral = expressionFor(hirModule, guardValue.right);
  const bool guardLeftIsParam = guardLeftParam != zc::none;
  const bool guardRightIsParam = guardRightParam != zc::none;
  if (guardLeftIsParam == guardRightIsParam) return zc::none;
  const bool guardLeftIsLiteral = guardLeftLiteral != zc::none;
  const bool guardRightIsLiteral = guardRightLiteral != zc::none;
  if (guardLeftIsLiteral == guardRightIsLiteral) return zc::none;
  if (guardLeftIsParam != guardRightIsLiteral) return zc::none;

  const auto& guardParam =
      guardLeftIsParam ? ZC_ASSERT_NONNULL(guardLeftParam) : ZC_ASSERT_NONNULL(guardRightParam);
  const auto& guardLiteral = guardLeftIsLiteral ? ZC_ASSERT_NONNULL(guardLeftLiteral)
                                                : ZC_ASSERT_NONNULL(guardRightLiteral);
  auto guardParamIndex = parameterIndexFor(declaration, guardParam.parameter);
  if (guardParamIndex == zc::none) return zc::none;
  if (guardParam.type != guardValue.operandType) return zc::none;
  if (guardLiteral.type != guardValue.operandType) return zc::none;

  // The arms are scalar literals.
  auto thenLiteral = expressionFor(hirModule, conditionalValue.thenReturnValue);
  auto elseLiteral = expressionFor(hirModule, conditionalValue.elseReturnValue);
  if (thenLiteral == zc::none || elseLiteral == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(thenLiteral).type != declaration.resultType ||
      ZC_ASSERT_NONNULL(elseLiteral).type != declaration.resultType) {
    return zc::none;
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());
  if (resultLocal.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 1)) {
    return zc::none;
  }
  const MirLocalId guardTemp = ctx.declareLocal(MirLocalKind::Temporary, guardValue.type, scope,
                                                guardValue.sourceSpan.clone());
  if (guardTemp.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 2)) {
    return zc::none;
  }
  const MirLocalId conjTemp = ctx.declareLocal(MirLocalKind::Temporary, conjunctionValue.type,
                                               scope, conjunctionValue.sourceSpan.clone());
  if (conjTemp.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 3)) {
    return zc::none;
  }

  // Block 1: StorageLive(result); StorageLive(guardTemp);
  // Assign(guardTemp = guardCmp(param, lit)); StorageLive(conjTemp);
  // Assign(conjTemp = BitAnd(scrutinee, guardTemp));
  // SwitchInt(conjTemp) { true -> 2, false -> 3 }, default 3.
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(guardTemp, guardValue.sourceSpan.clone()));

  // Guard comparison operands: parameter place-use and scalar constant.
  zc::Vector<MirProjection> guardParamProjections;
  auto guardParamOperand =
      placeUse(proofs, copyMarker,
               MirPlace(parameterLocals[ZC_ASSERT_NONNULL(guardParamIndex)], guardParam.type,
                        zc::mv(guardParamProjections), guardParam.type));
  if (guardParamOperand == zc::none) return zc::none;
  auto guardLiteralOperand = MirOperand::constant(guardLiteral.type, guardLiteral.value.clone());
  MirOperand guardLeft =
      guardLeftIsParam ? zc::mv(ZC_ASSERT_NONNULL(guardParamOperand)) : zc::mv(guardLiteralOperand);
  MirOperand guardRight =
      guardLeftIsParam ? zc::mv(guardLiteralOperand) : zc::mv(ZC_ASSERT_NONNULL(guardParamOperand));
  zc::Vector<MirProjection> guardTempProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(guardTemp, guardValue.type, zc::mv(guardTempProjections), guardValue.type),
      MirRvalue::comparison(ZC_ASSERT_NONNULL(guardComparisonOp), zc::mv(guardLeft),
                            zc::mv(guardRight), guardValue.type),
      MirInitializationKind::Initialize, guardValue.sourceSpan.clone()));

  // Conjunction: BitAnd(scrutinee, guardTemp).
  ctx.appendStatement(MirStatement::storageLive(conjTemp, conjunctionValue.sourceSpan.clone()));
  zc::Vector<MirProjection> scrutineeProjections;
  auto scrutineeOperand =
      placeUse(proofs, copyMarker,
               MirPlace(parameterLocals[ZC_ASSERT_NONNULL(scrutineeIndex)], scrutinee.type,
                        zc::mv(scrutineeProjections), scrutinee.type));
  if (scrutineeOperand == zc::none) return zc::none;
  zc::Vector<MirProjection> guardTempUseProjections;
  auto guardTempUse = placeUse(
      proofs, copyMarker,
      MirPlace(guardTemp, guardValue.type, zc::mv(guardTempUseProjections), guardValue.type));
  if (guardTempUse == zc::none) return zc::none;
  zc::Vector<MirProjection> conjTempProjections;
  ctx.appendStatement(MirStatement::assign(
      MirPlace(conjTemp, conjunctionValue.type, zc::mv(conjTempProjections), conjunctionValue.type),
      MirRvalue::arithmetic(MirArithmeticOperator::BitAnd,
                            zc::mv(ZC_ASSERT_NONNULL(scrutineeOperand)),
                            zc::mv(ZC_ASSERT_NONNULL(guardTempUse)), conjunctionValue.type),
      MirInitializationKind::Initialize, conjunctionValue.sourceSpan.clone()));

  zc::Vector<MirProjection> discriminantProjections;
  auto discriminant = placeUse(proofs, copyMarker,
                               MirPlace(conjTemp, conjunctionValue.type,
                                        zc::mv(discriminantProjections), conjunctionValue.type));
  if (discriminant == zc::none) return zc::none;
  const MirBlockId thenBlock = ctx.peekBlockIdAt(0);
  const MirBlockId elseBlock = ctx.peekBlockIdAt(1);
  const MirBlockId joinBlock = ctx.peekBlockIdAt(2);
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), thenBlock});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), elseBlock});
  ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)), zc::mv(arms),
                                              elseBlock, conditionalValue.sourceSpan.clone()));

  // Blocks 2 and 3: Initialize Assign of the arm constant then Goto block 4.
  const auto armBlock = [&](const hir::HirScalarLiteralExpression& literal) {
    (void)ctx.beginBlock(scope);
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(projections), declaration.resultType),
        MirRvalue::use(MirOperand::constant(literal.type, literal.value.clone())),
        MirInitializationKind::Initialize, literal.sourceSpan.clone()));
    ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, literal.sourceSpan.clone()));
  };
  armBlock(ZC_ASSERT_NONNULL(thenLiteral));
  armBlock(ZC_ASSERT_NONNULL(elseLiteral));

  // Block 4: Return(result).
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a call-in-condition conditional return:
/// `fn entry() -> T { if (f(args)) { return <lit>; } else { return <lit>; } }`.
/// The condition is a direct call to a free function returning bool. The MIR
/// evaluates the call into a bool temporary, then SwitchInts on it. Five
/// blocks: entry (StorageLive + Call), switch (SwitchInt), then arm
/// (Assign + Goto), else arm (Assign + Goto), join (Return).
zc::Maybe<RecursiveFunctionProduct> buildCallConditionalReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.receiver != zc::none || declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 1) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;
  auto sourceReturn = returnFor(hirModule, block.statements[0]);
  if (sourceReturn == zc::none) return zc::none;

  auto conditional = conditionalFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (conditional == zc::none) return zc::none;
  const auto& conditionalValue = ZC_ASSERT_NONNULL(conditional);
  if (conditionalValue.type != declaration.resultType ||
      conditionalValue.category != hir::HirValueCategory::Value) {
    return zc::none;
  }

  // The condition must be a direct call expression.
  auto sourceCall = callFor(hirModule, conditionalValue.condition);
  if (sourceCall == zc::none) return zc::none;
  const auto& call = ZC_ASSERT_NONNULL(sourceCall);

  // The arms are scalar literals.
  auto thenLiteral = expressionFor(hirModule, conditionalValue.thenReturnValue);
  auto elseLiteral = expressionFor(hirModule, conditionalValue.elseReturnValue);
  if (thenLiteral == zc::none || elseLiteral == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(thenLiteral).type != declaration.resultType ||
      ZC_ASSERT_NONNULL(elseLiteral).type != declaration.resultType) {
    return zc::none;
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (size_t p = 0; p < declaration.parameters.size(); ++p) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, declaration.parameters[p].type,
                                         scope, declaration.parameters[p].sourceSpan.clone()));
  }
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());
  if (resultLocal.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 1)) {
    return zc::none;
  }
  const MirLocalId callResultLocal =
      ctx.declareLocal(MirLocalKind::Temporary, call.resultType, scope, call.sourceSpan.clone());
  if (callResultLocal.ordinal() != static_cast<uint32_t>(declaration.parameters.size() + 2)) {
    return zc::none;
  }

  // Block 1: StorageLive(result); StorageLive(callResult);
  // Call(callee, args -> callResult, normalTarget=block2).
  (void)ctx.beginBlock(scope);
  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(callResultLocal, call.sourceSpan.clone()));

  zc::Vector<MirOperand> arguments;
  for (const auto& argument : call.arguments) {
    if (argument.value != zc::none) {
      arguments.add(MirOperand::constant(argument.type, ZC_ASSERT_NONNULL(argument.value).clone()));
    } else if (argument.parameter != zc::none) {
      auto paramIndex = parameterIndexFor(declaration, ZC_ASSERT_NONNULL(argument.parameter));
      if (paramIndex == zc::none) return zc::none;
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(paramIndex)],
                                       argument.type, zc::mv(projections), argument.type));
      if (operand == zc::none) return zc::none;
      arguments.add(zc::mv(ZC_ASSERT_NONNULL(operand)));
    } else {
      return zc::none;
    }
  }
  zc::Maybe<MirBlockId> noUnwind;
  zc::Vector<MirProjection> callResultProjections;
  ctx.terminateBlock(MirTerminator::call(
      ZC_ASSERT_NONNULL(callIdentityFor(call, identities)), zc::mv(arguments),
      MirCallEffect::noActivation(),
      MirPlace(callResultLocal, call.resultType, zc::mv(callResultProjections), call.resultType),
      ctx.peekBlockIdAt(0), zc::mv(noUnwind), call.sourceSpan.clone()));

  // Block 2: SwitchInt(callResult) { true -> 3, false -> 4 }, default 4.
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> discriminantProjections;
  auto discriminant = placeUse(
      proofs, copyMarker,
      MirPlace(callResultLocal, call.resultType, zc::mv(discriminantProjections), call.resultType));
  if (discriminant == zc::none) return zc::none;
  const MirBlockId thenBlock = ctx.peekBlockIdAt(0);
  const MirBlockId elseBlock = ctx.peekBlockIdAt(1);
  const MirBlockId joinBlock = ctx.peekBlockIdAt(2);
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), thenBlock});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), elseBlock});
  ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)), zc::mv(arms),
                                              elseBlock, conditionalValue.sourceSpan.clone()));

  // Blocks 3 and 4: Initialize Assign of the arm constant then Goto block 5.
  const auto armBlock = [&](const hir::HirScalarLiteralExpression& literal) {
    (void)ctx.beginBlock(scope);
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(projections), declaration.resultType),
        MirRvalue::use(MirOperand::constant(literal.type, literal.value.clone())),
        MirInitializationKind::Initialize, literal.sourceSpan.clone()));
    ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, literal.sourceSpan.clone()));
  };
  armBlock(ZC_ASSERT_NONNULL(thenLiteral));
  armBlock(ZC_ASSERT_NONNULL(elseLiteral));

  // Block 5: Return(result).
  (void)ctx.beginBlock(scope);
  zc::Vector<MirProjection> returnProjections;
  auto returnOperand = placeUse(proofs, copyMarker,
                                MirPlace(resultLocal, declaration.resultType,
                                         zc::mv(returnProjections), declaration.resultType));
  if (returnOperand == zc::none) return zc::none;
  ctx.terminateBlock(
      MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                 ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// Strategy function type: each strategy self-gates on the LoweringContext
/// and returns a product when it recognises the body shape.
using StrategyFn = zc::Maybe<RecursiveFunctionProduct> (*)(const LoweringContext&);

/// Void mutating-receiver method: a sole `this.<field> = <parameter>;`
/// statement with a Unit result.  Runs before trailing-return resolution.
zc::Maybe<RecursiveFunctionProduct> strategyVoidWrite(const LoweringContext& lctx) {
  if (lctx.statementCount != 1 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto write = parameterFieldWriteFor(lctx.hirModule, lctx.block.statements[0]);
  ZC_IF_SOME(sourceWrite, write) {
    auto writeParameter = parameterReferenceFor(lctx.hirModule, sourceWrite.value);
    ZC_IF_SOME(parameter, writeParameter) {
      return buildReceiverFieldWriteVoidReturn(lctx, sourceWrite, parameter);
    }
  }
  return zc::none;
}

/// K leading scalar user locals followed by one comparison conditional with
/// literal arms.
zc::Maybe<RecursiveFunctionProduct> strategyLeadingLocalConditional(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildLeadingLocalConditionalReturn(lctx);
}

/// Chained conditional return: nested equality conditionals with literal arms.
zc::Maybe<RecursiveFunctionProduct> strategyChainedConditional(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildChainedConditionalReturn(lctx);
}

/// Match-guard conjunctive conditional return.
zc::Maybe<RecursiveFunctionProduct> strategyConjunctiveConditional(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildConjunctiveConditionalReturn(lctx);
}

/// Call-in-condition conditional return.
zc::Maybe<RecursiveFunctionProduct> strategyCallConditional(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildCallConditionalReturn(lctx);
}

/// Receiver method conditional return: one if/else whose branches return
/// scalar literals over a bare bool ordinary-parameter condition.
zc::Maybe<RecursiveFunctionProduct> strategyMethodConditional(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto methodConditional = conditionalFor(lctx.hirModule, lctx.valueNode);
  if (methodConditional == zc::none) return zc::none;
  const auto& conditional = ZC_ASSERT_NONNULL(methodConditional);
  auto conditionReference = parameterReferenceFor(lctx.hirModule, conditional.condition);
  if (conditionReference == zc::none) return zc::none;
  if (expressionFor(lctx.hirModule, conditional.thenReturnValue) == zc::none) return zc::none;
  if (expressionFor(lctx.hirModule, conditional.elseReturnValue) == zc::none) return zc::none;
  return buildMethodConditionalReturn(lctx, conditional, ZC_ASSERT_NONNULL(conditionReference));
}

/// Dyn-field aggregate return: at least one element carries a per-field
/// concrete-to-existential erasure.
zc::Maybe<RecursiveFunctionProduct> strategyDynFieldAggregate(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasUnsafeBlock) return zc::none;
  auto aggregate = aggregateFor(lctx.hirModule, lctx.valueNode);
  if (aggregate == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(aggregate).type != lctx.declaration.resultType) return zc::none;
  bool hasDynFieldErasure = false;
  for (const auto& elem : ZC_ASSERT_NONNULL(aggregate).elements) {
    if (elem.erasure != zc::none) {
      hasDynFieldErasure = true;
      break;
    }
  }
  if (!hasDynFieldErasure) return zc::none;
  return buildDynFieldAggregateReturn(lctx, ZC_ASSERT_NONNULL(aggregate));
}

/// Direct aggregate return: `return T { ..constants.. };`.
zc::Maybe<RecursiveFunctionProduct> strategyAggregate(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasUnsafeBlock) return zc::none;
  auto aggregate = aggregateFor(lctx.hirModule, lctx.valueNode);
  if (aggregate == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(aggregate).type != lctx.declaration.resultType) return zc::none;
  for (const auto& elem : ZC_ASSERT_NONNULL(aggregate).elements) {
    if (elem.erasure != zc::none) return zc::none;
  }
  return buildAggregateReturn(lctx, ZC_ASSERT_NONNULL(aggregate));
}

/// Existential aggregate construction return:
/// `fn f() -> dyn I { return P { ..constants.. }; }`.
zc::Maybe<RecursiveFunctionProduct> strategyExistential(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasUnsafeBlock) return zc::none;
  if (lctx.declaration.returnErasure == zc::none) return zc::none;
  auto aggregate = aggregateFor(lctx.hirModule, lctx.valueNode);
  if (aggregate == zc::none) return zc::none;
  const auto& erasure = ZC_ASSERT_NONNULL(lctx.declaration.returnErasure);
  if (ZC_ASSERT_NONNULL(aggregate).type != erasure.sourceType) return zc::none;
  if (lctx.declaration.resultType != erasure.targetType) return zc::none;
  return buildExistentialReturn(lctx, ZC_ASSERT_NONNULL(aggregate), erasure);
}

/// Scalar literal return: exactly one literal expression and no direct call.
zc::Maybe<RecursiveFunctionProduct> strategyScalarLiteral(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1) return zc::none;
  auto literal = expressionFor(lctx.hirModule, lctx.valueNode);
  auto directCall = callFor(lctx.hirModule, lctx.valueNode);
  if (literal == zc::none || directCall != zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(literal).type != lctx.declaration.resultType) return zc::none;
  return buildScalarReturn(lctx, ZC_ASSERT_NONNULL(literal));
}

/// Raw-pointer dereference return: `return unsafe { *ptr };`.
zc::Maybe<RecursiveFunctionProduct> strategyRawDereference(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || !lctx.hasUnsafeBlock || lctx.hasReceiver) return zc::none;
  auto paramRef = parameterReferenceFor(lctx.hirModule, lctx.valueNode);
  if (paramRef == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(paramRef).type == lctx.declaration.resultType) return zc::none;
  if (ZC_ASSERT_NONNULL(paramRef).category != hir::HirValueCategory::Place) return zc::none;
  return buildRawDereferenceReturn(lctx, ZC_ASSERT_NONNULL(paramRef));
}

/// Receiver field read: returning this.field.
zc::Maybe<RecursiveFunctionProduct> strategyReceiverField(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto projection = parameterFieldProjectionFor(lctx.hirModule, lctx.valueNode);
  if (projection == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(projection).type != lctx.declaration.resultType) return zc::none;
  if (ZC_ASSERT_NONNULL(projection).category != hir::HirValueCategory::Place) return zc::none;
  return buildReceiverFieldReturn(lctx, ZC_ASSERT_NONNULL(projection));
}

/// By-value struct parameter field return: `parameter.field`.
zc::Maybe<RecursiveFunctionProduct> strategyByValueParameterField(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto projection = parameterFieldProjectionFor(lctx.hirModule, lctx.valueNode);
  if (projection == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(projection).type != lctx.declaration.resultType) return zc::none;
  if (ZC_ASSERT_NONNULL(projection).category != hir::HirValueCategory::Place) return zc::none;
  return buildByValueParameterFieldReturn(lctx, ZC_ASSERT_NONNULL(projection));
}

/// Receiver self-call: `return this.method();`.
zc::Maybe<RecursiveFunctionProduct> strategyReceiverSelfCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto directCall = callFor(lctx.hirModule, lctx.valueNode);
  if (directCall != zc::none) return zc::none;
  auto receiverCall = receiverCallFor(lctx.hirModule, lctx.valueNode);
  if (receiverCall == zc::none) return zc::none;
  return buildReceiverSelfCallReturn(lctx, ZC_ASSERT_NONNULL(receiverCall));
}

/// Parameter receiver call: `fn f(a: dyn Trait) -> T { return a.method(); }`.
zc::Maybe<RecursiveFunctionProduct> strategyParameterReceiverCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto directCall = callFor(lctx.hirModule, lctx.valueNode);
  if (directCall != zc::none) return zc::none;
  auto receiverCall = receiverCallFor(lctx.hirModule, lctx.valueNode);
  if (receiverCall == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(receiverCall).interface == zc::none) return zc::none;
  return buildParameterReceiverCallReturn(lctx, ZC_ASSERT_NONNULL(receiverCall));
}

/// Receiver parameter-binary return with a field projection.
zc::Maybe<RecursiveFunctionProduct> strategyReceiverFieldBinary(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto directCall = callFor(lctx.hirModule, lctx.valueNode);
  if (directCall != zc::none) return zc::none;
  auto binary = primitiveBinaryFor(lctx.hirModule, lctx.valueNode);
  if (binary == zc::none) return zc::none;
  auto fieldProjection =
      parameterFieldProjectionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binary).left);
  hir::HirNodeId literalOperandNode = ZC_ASSERT_NONNULL(binary).right;
  bool fieldIsLeft = true;
  if (fieldProjection == zc::none) {
    fieldProjection = parameterFieldProjectionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binary).right);
    literalOperandNode = ZC_ASSERT_NONNULL(binary).left;
    fieldIsLeft = false;
  }
  if (fieldProjection == zc::none) return zc::none;
  auto literalExpression = expressionFor(lctx.hirModule, literalOperandNode);
  if (literalExpression == zc::none) return zc::none;
  return buildReceiverFieldBinaryReturn(lctx, ZC_ASSERT_NONNULL(binary),
                                        ZC_ASSERT_NONNULL(fieldProjection),
                                        ZC_ASSERT_NONNULL(literalExpression).value, fieldIsLeft);
}

/// Receiver method binary return (no field projection).
zc::Maybe<RecursiveFunctionProduct> strategyMethodBinary(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto directCall = callFor(lctx.hirModule, lctx.valueNode);
  if (directCall != zc::none) return zc::none;
  auto binary = primitiveBinaryFor(lctx.hirModule, lctx.valueNode);
  if (binary == zc::none) return zc::none;
  auto leftField = parameterFieldProjectionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binary).left);
  auto rightField = parameterFieldProjectionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binary).right);
  if (leftField != zc::none || rightField != zc::none) return zc::none;
  return buildMethodBinaryReturn(lctx, ZC_ASSERT_NONNULL(binary));
}

/// Free-function parameter-binary return.
zc::Maybe<RecursiveFunctionProduct> strategyFreeBinary(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto directCall = callFor(lctx.hirModule, lctx.valueNode);
  if (directCall != zc::none) return zc::none;
  auto binary = primitiveBinaryFor(lctx.hirModule, lctx.valueNode);
  if (binary == zc::none) return zc::none;
  return buildFreeFunctionBinaryReturn(lctx, ZC_ASSERT_NONNULL(binary));
}

/// Parameter reborrow return: `fn f(p: &T) -> &T { return unsafe { &*p }; }`.
/// One-statement body whose trailing return value is a parameter reborrow
/// record. The legacy dedicated rail admits only a single-parameter signature
/// whose key and source type match the reborrow; the unsafe wrapper is
/// optional.
zc::Maybe<RecursiveFunctionProduct> strategyParameterReborrow(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1) return zc::none;
  auto reborrow = parameterReborrowFor(lctx.hirModule, lctx.valueNode);
  if (reborrow == zc::none) return zc::none;
  if (lctx.declaration.parameters.size() != 1) return zc::none;
  const auto& param = lctx.declaration.parameters[0];
  if (param.key != ZC_ASSERT_NONNULL(reborrow).parameter) return zc::none;
  if (param.type != ZC_ASSERT_NONNULL(reborrow).sourceType) return zc::none;
  if (ZC_ASSERT_NONNULL(reborrow).type != lctx.declaration.resultType) return zc::none;
  return buildParameterReborrowReturn(lctx, ZC_ASSERT_NONNULL(reborrow));
}

/// Parameter return: a bare parameter reference.
zc::Maybe<RecursiveFunctionProduct> strategyParameter(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1) return zc::none;
  auto parameterReference = parameterReferenceFor(lctx.hirModule, lctx.valueNode);
  auto parameterReborrow = parameterReborrowFor(lctx.hirModule, lctx.valueNode);
  if (parameterReference == zc::none || parameterReborrow != zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(parameterReference).type != lctx.declaration.resultType) return zc::none;
  if (ZC_ASSERT_NONNULL(parameterReference).category != hir::HirValueCategory::Place)
    return zc::none;
  return buildParameterReturn(lctx, ZC_ASSERT_NONNULL(parameterReference));
}

/// Raw-pointer write-read: `unsafe { *ptr = <lit>; }; return unsafe { *ptr };`.
zc::Maybe<RecursiveFunctionProduct> strategyRawPointerWrite(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (!lctx.hasWriteUnsafeBlock || lctx.statementCount != 2 || lctx.hasReceiver) return zc::none;
  auto write = rawPointerWriteFor(lctx.hirModule, lctx.block.statements[0]);
  auto paramRef = parameterReferenceFor(lctx.hirModule, lctx.valueNode);
  if (write == zc::none || paramRef == zc::none) return zc::none;
  auto writeLiteral = expressionFor(lctx.hirModule, ZC_ASSERT_NONNULL(write).value);
  if (writeLiteral == zc::none) return zc::none;
  return buildRawPointerWriteReturn(lctx, ZC_ASSERT_NONNULL(write), ZC_ASSERT_NONNULL(writeLiteral),
                                    ZC_ASSERT_NONNULL(paramRef));
}

/// Receiver field write-read: overwrite this.field with a literal, return it.
zc::Maybe<RecursiveFunctionProduct> strategyReceiverFieldWrite(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || !lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto write = parameterFieldWriteFor(lctx.hirModule, lctx.block.statements[0]);
  auto projection = parameterFieldProjectionFor(lctx.hirModule, lctx.valueNode);
  if (write == zc::none || projection == zc::none) return zc::none;
  auto writeLiteral = expressionFor(lctx.hirModule, ZC_ASSERT_NONNULL(write).value);
  if (writeLiteral == zc::none) return zc::none;
  return buildReceiverFieldWriteReturn(lctx, ZC_ASSERT_NONNULL(write),
                                       ZC_ASSERT_NONNULL(writeLiteral),
                                       ZC_ASSERT_NONNULL(projection));
}

/// Discarded receiver call followed by a shared trailing receiver call.
zc::Maybe<RecursiveFunctionProduct> strategyVoidCallThenReceiverCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 3 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto bindingRecord = localFor(lctx.hirModule, lctx.block.statements[0]);
  auto discardedRecord = receiverCallFor(lctx.hirModule, lctx.block.statements[1]);
  if (bindingRecord == zc::none || discardedRecord == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(bindingRecord);
  const auto& discardedCall = ZC_ASSERT_NONNULL(discardedRecord);
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto aggregateRecord = aggregateFor(lctx.hirModule, initializerNode);
  auto trailingCallRecord = receiverCallFor(lctx.hirModule, lctx.valueNode);
  auto setReceiverRecord = localReferenceFor(lctx.hirModule, discardedCall.receiver);
  if (aggregateRecord == zc::none || trailingCallRecord == zc::none ||
      setReceiverRecord == zc::none)
    return zc::none;
  const auto& aggregate = ZC_ASSERT_NONNULL(aggregateRecord);
  const auto& trailingCall = ZC_ASSERT_NONNULL(trailingCallRecord);
  const auto& setReceiver = ZC_ASSERT_NONNULL(setReceiverRecord);
  auto getReceiverRecord = localReferenceFor(lctx.hirModule, trailingCall.receiver);
  if (getReceiverRecord == zc::none) return zc::none;
  const auto& getReceiver = ZC_ASSERT_NONNULL(getReceiverRecord);
  const bool discardedMutableUnit =
      discardedCall.receiverMode == checker::checked::ReceiverMode::Mutable &&
      discardedCall.receiverAdjustments.size() == 1 &&
      discardedCall.receiverAdjustments[0] ==
          checker::checked::ReceiverAdjustmentStep::BorrowMutable &&
      isUnitSemanticType(lctx.semanticTypes, discardedCall.resultType) &&
      discardedCall.arguments.size() == 1 && discardedCall.arguments[0].value != zc::none;
  const bool discardedSharedValue =
      discardedCall.receiverMode == checker::checked::ReceiverMode::Shared &&
      discardedCall.receiverAdjustments.size() == 1 &&
      discardedCall.receiverAdjustments[0] ==
          checker::checked::ReceiverAdjustmentStep::BorrowShared &&
      discardedCall.arguments.size() == 0;
  if (binding.local.ordinal() == 1 && binding.initializer == aggregate.node &&
      binding.type == aggregate.type && binding.type == discardedCall.receiverSourceType &&
      binding.type == trailingCall.receiverSourceType &&
      aggregate.category == hir::HirValueCategory::Value &&
      discardedCall.receiver == setReceiver.node && trailingCall.receiver == getReceiver.node &&
      setReceiver.local == binding.local && getReceiver.local == binding.local &&
      setReceiver.category == hir::HirValueCategory::Place &&
      getReceiver.category == hir::HirValueCategory::Place &&
      (discardedMutableUnit || discardedSharedValue) &&
      trailingCall.receiverMode == checker::checked::ReceiverMode::Shared &&
      trailingCall.receiverAdjustments.size() == 1 &&
      trailingCall.receiverAdjustments[0] ==
          checker::checked::ReceiverAdjustmentStep::BorrowShared &&
      trailingCall.arguments.size() == 0 &&
      trailingCall.resultType == lctx.declaration.resultType) {
    return buildVoidCallThenReceiverCallReturn(lctx, binding, aggregate, setReceiver, discardedCall,
                                               getReceiver, trailingCall, discardedSharedValue);
  }
  return zc::none;
}

/// Dyn field-access consumer return.
zc::Maybe<RecursiveFunctionProduct> strategyDynFieldAccess(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 3 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  auto aggregateBindingRecord = localFor(lctx.hirModule, lctx.block.statements[0]);
  auto fieldBindingRecord = localFor(lctx.hirModule, lctx.block.statements[1]);
  if (aggregateBindingRecord == zc::none || fieldBindingRecord == zc::none) return zc::none;
  const auto& aggregateBinding = ZC_ASSERT_NONNULL(aggregateBindingRecord);
  const auto& fieldBinding = ZC_ASSERT_NONNULL(fieldBindingRecord);
  hir::HirNodeId aggregateInitNode;
  ZC_IF_SOME(init, aggregateBinding.initializer) { aggregateInitNode = init; }
  hir::HirNodeId fieldInitNode;
  ZC_IF_SOME(init, fieldBinding.initializer) { fieldInitNode = init; }
  auto aggregateRecord = aggregateFor(lctx.hirModule, aggregateInitNode);
  auto projectionRecord = localFieldProjectionFor(lctx.hirModule, fieldInitNode);
  auto trailingCallRecord = receiverCallFor(lctx.hirModule, lctx.valueNode);
  if (aggregateRecord == zc::none || projectionRecord == zc::none || trailingCallRecord == zc::none)
    return zc::none;
  const auto& aggregate = ZC_ASSERT_NONNULL(aggregateRecord);
  const auto& projection = ZC_ASSERT_NONNULL(projectionRecord);
  const auto& trailingCall = ZC_ASSERT_NONNULL(trailingCallRecord);
  auto receiverReferenceRecord = localReferenceFor(lctx.hirModule, trailingCall.receiver);
  if (receiverReferenceRecord == zc::none) return zc::none;
  const auto& receiverReference = ZC_ASSERT_NONNULL(receiverReferenceRecord);
  if (aggregateBinding.local.ordinal() == 1 && fieldBinding.local.ordinal() == 2 &&
      aggregateBinding.initializer == aggregate.node && aggregateBinding.type == aggregate.type &&
      fieldBinding.initializer == projection.node && fieldBinding.type == projection.type &&
      projection.local == aggregateBinding.local &&
      projection.type == trailingCall.receiverSourceType &&
      receiverReference.local == fieldBinding.local &&
      trailingCall.receiver == receiverReference.node && trailingCall.interface != zc::none &&
      trailingCall.resultType == lctx.declaration.resultType) {
    return buildDynFieldAccessReturn(lctx, aggregateBinding, aggregate, fieldBinding, projection,
                                     receiverReference, trailingCall);
  }
  return zc::none;
}

/// By-value aggregate caller: `let p: P = P{..}; return f(p);`.
zc::Maybe<RecursiveFunctionProduct> strategyByValueAggregateCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildByValueAggregateCallReturn(lctx);
}

/// Erased-aggregate direct-call caller.
zc::Maybe<RecursiveFunctionProduct> strategyErasedAggregateCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildErasedAggregateCallReturn(lctx);
}

/// Existential direct-call caller.
zc::Maybe<RecursiveFunctionProduct> strategyDirectExistentialCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildDirectExistentialCallReturn(lctx);
}

/// Closure-value copy-chain caller: a closure-address origin local, one or
/// more whole-local pointer copies, and a trailing indirect call through the
/// final slot.
zc::Maybe<RecursiveFunctionProduct> strategyClosureValueCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 3 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildClosureValueCallReturn(lctx);
}

/// Scalar-local direct-call caller: one or two leading literal-initialized
/// scalar locals passed by value to the returned direct call.
zc::Maybe<RecursiveFunctionProduct> strategyScalarLocalCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if ((lctx.statementCount != 2 && lctx.statementCount != 3) || lctx.hasReceiver ||
      lctx.hasUnsafeBlock) {
    return zc::none;
  }
  return buildScalarLocalCallReturn(lctx);
}

/// Direct-call-initializer caller: `fn f(...) -> T { let x = g(args...); return x; }`.
zc::Maybe<RecursiveFunctionProduct> strategyDirectCallInitializerReturn(
    const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  return buildDirectCallInitializerReturn(lctx);
}

/// Call-then-local-arithmetic caller. The guard IS
/// hir::detail::matchCallThenLocalArithmetic, the same function the HIR
/// admission gate and the HIR verifier call, so every body HIR admits is a body
/// this strategy emits. There is deliberately no second shape gate here: a
/// second predicate is exactly the drift this shared one removes.
zc::Maybe<RecursiveFunctionProduct> strategyCallThenLocalArithmetic(const LoweringContext& lctx) {
  auto parts = hir::detail::matchCallThenLocalArithmetic(
      hir::detail::CallArithmeticPools::of(lctx.hirModule), lctx.semanticTypes, lctx.declaration,
      lctx.block);
  if (parts == zc::none) return zc::none;
  auto arithmetic = arithmeticOperatorFor(ZC_ASSERT_NONNULL(parts).operation);
  if (arithmetic == zc::none) return zc::none;
  return buildCallThenLocalArithmetic(lctx, ZC_ASSERT_NONNULL(parts),
                                      ZC_ASSERT_NONNULL(arithmetic));
}

/// Single direct-call return: `fn f(...) -> T { return g(args); }` and the
/// codegen-identical error-propagate form `return g(args)?!;`.
zc::Maybe<RecursiveFunctionProduct> strategyDirectCall(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasUnsafeBlock) return zc::none;
  // The forced-unwrap (`!!`) variant shares the HIR call carrier but lowers
  // through a dedicated 4-block trap CFG; keep it on the legacy rail.
  if (lctx.declaration.returnsErrorUnwrapCall) return zc::none;
  if (lctx.declaration.returnErasure != zc::none) return zc::none;
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  if (sourceReturn.resultType != lctx.declaration.resultType) return zc::none;
  auto call = callFor(lctx.hirModule, sourceReturn.value);
  if (call == zc::none) return zc::none;
  const auto& sourceCall = ZC_ASSERT_NONNULL(call);
  if (sourceCall.resultType != lctx.declaration.resultType) return zc::none;
  // A method reaches this strategy only through the receiver-field direct-call
  // shape: every argument must be a field projection off the implicit receiver
  // parameter. Any other carrier on a receiver-bearing declaration keeps its
  // capability drain rather than lowering through the free-function rail.
  if (lctx.hasReceiver) {
    if (lctx.declaration.receiver == zc::none) { return zc::none; }
    const auto& receiverKey = ZC_ASSERT_NONNULL(lctx.declaration.receiver).key;
    if (sourceCall.arguments.size() != 1) { return zc::none; }
    for (const auto& argument : sourceCall.arguments) {
      if (argument.value != zc::none || argument.local != zc::none ||
          argument.comparisonOperation != zc::none || argument.parameter == zc::none ||
          argument.field == zc::none || ZC_ASSERT_NONNULL(argument.parameter) != receiverKey) {
        return zc::none;
      }
    }
  }
  return buildDirectCallReturn(lctx, sourceCall, sourceReturn);
}

/// Array index fold: `let a: [T; N] = [...]; return a[k];`.
zc::Maybe<RecursiveFunctionProduct> strategyArrayIndexFold(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasUnsafeBlock) return zc::none;
  auto sourceLocal = localFor(lctx.hirModule, lctx.block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto initializerLiteral = expressionFor(lctx.hirModule, initializerNode);
  auto foldLiteral = expressionFor(lctx.hirModule, lctx.valueNode);
  if (initializerLiteral != zc::none || foldLiteral == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(foldLiteral).type != lctx.declaration.resultType) return zc::none;
  return buildArrayIndexFoldReturn(lctx, binding, ZC_ASSERT_NONNULL(foldLiteral));
}

/// Single scalar-initialized user local: `let x = <literal>; return x;`.
zc::Maybe<RecursiveFunctionProduct> strategyScalarLocal(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasUnsafeBlock) return zc::none;
  auto sourceLocal = localFor(lctx.hirModule, lctx.block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto literal = expressionFor(lctx.hirModule, initializerNode);
  auto reference = localReferenceFor(lctx.hirModule, lctx.valueNode);
  auto fieldProjection = localFieldProjectionFor(lctx.hirModule, lctx.valueNode);
  auto aggregate = aggregateFor(lctx.hirModule, initializerNode);
  auto binary = primitiveBinaryFor(lctx.hirModule, initializerNode);
  if (literal == zc::none || aggregate != zc::none || binary != zc::none) return zc::none;
  if (reference == zc::none || fieldProjection != zc::none) return zc::none;
  if (binding.initializer != ZC_ASSERT_NONNULL(literal).node) return zc::none;
  if (binding.local != ZC_ASSERT_NONNULL(reference).local) return zc::none;
  if (binding.type != lctx.declaration.resultType) return zc::none;
  if (ZC_ASSERT_NONNULL(literal).type != binding.type) return zc::none;
  if (ZC_ASSERT_NONNULL(reference).type != binding.type) return zc::none;
  if (ZC_ASSERT_NONNULL(reference).category != hir::HirValueCategory::Place) return zc::none;
  if (!lctx.hasReceiver) {
    return buildScalarLocalReturn(lctx, binding, ZC_ASSERT_NONNULL(literal));
  }
  return buildMethodScalarLocalReturn(lctx, binding, ZC_ASSERT_NONNULL(literal));
}

/// Primitive-unary return: `let x: T = <lit>; return !x;`.
zc::Maybe<RecursiveFunctionProduct> strategyPrimitiveUnary(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasUnsafeBlock || lctx.hasReceiver) return zc::none;
  auto sourceLocal = localFor(lctx.hirModule, lctx.block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  hir::HirNodeId initializerNode;
  ZC_IF_SOME(initializer, binding.initializer) { initializerNode = initializer; }
  auto literal = expressionFor(lctx.hirModule, initializerNode);
  auto binary = primitiveBinaryFor(lctx.hirModule, lctx.valueNode);
  if (literal == zc::none || binary == zc::none) return zc::none;
  if (binding.initializer != ZC_ASSERT_NONNULL(literal).node) return zc::none;
  if (ZC_ASSERT_NONNULL(literal).type != binding.type) return zc::none;
  const auto& bin = ZC_ASSERT_NONNULL(binary);
  // An arithmetic operation returns the local's own type; a relational
  // comparison over the local returns bool, so only the arithmetic family is
  // constrained here. The lowering re-derives the same rule.
  if (arithmeticOperatorFor(bin.operation) != zc::none &&
      binding.type != lctx.declaration.resultType) {
    return zc::none;
  }
  if (bin.type != lctx.declaration.resultType) return zc::none;
  // Each operand is a scalar literal of the binding's type or a place use of
  // the binding itself. The desugared unary spelling pairs one of each; the
  // explicit binary spelling can name the local on both sides (`return x + x;`),
  // so admission is per operand rather than requiring a complementary split.
  auto admittedOperand = [&](hir::HirNodeId operandNode) {
    if (auto operandLiteral = expressionFor(lctx.hirModule, operandNode);
        operandLiteral != zc::none) {
      return ZC_ASSERT_NONNULL(operandLiteral).type == binding.type;
    }
    auto operandLocal = localReferenceFor(lctx.hirModule, operandNode);
    if (operandLocal == zc::none) return false;
    const auto& value = ZC_ASSERT_NONNULL(operandLocal);
    return value.local == binding.local && value.type == binding.type &&
           value.category == hir::HirValueCategory::Place;
  };
  if (!admittedOperand(bin.left) || !admittedOperand(bin.right)) return zc::none;
  return buildPrimitiveUnaryReturn(lctx, binding, ZC_ASSERT_NONNULL(literal), bin);
}

/// Single aggregate-initialized user local.
zc::Maybe<RecursiveFunctionProduct> strategyAggregateLocal(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasUnsafeBlock) return zc::none;
  return buildAggregateLocalReturn(lctx);
}

/// Multi-field struct-literal local summed over two of its fields:
/// `let p: P = P { x: 1, y: 2 }; return p.x <op> p.y;`. The recursive builder
/// and the aggregate-local strategy both reject this shape because the return
/// value is a binary over two projections rather than a bare local or one
/// projection.
zc::Maybe<RecursiveFunctionProduct> strategyLocalFieldBinary(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasUnsafeBlock || lctx.hasReceiver) return zc::none;
  return buildLocalFieldBinaryReturn(lctx);
}

/// Local-alias reborrow return: `let y = p; return &*y;` (optionally wrapped
/// in a trailing unsafe block). The sole user local copies the sole reference
/// parameter and the return reborrows through the local alias.
zc::Maybe<RecursiveFunctionProduct> strategyLocalAliasReborrowReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasReceiver) return zc::none;
  auto sourceLocal = localFor(lctx.hirModule, lctx.block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.initializer == zc::none) return zc::none;
  auto initializer = parameterReferenceFor(lctx.hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  if (initializer == zc::none) return zc::none;
  const auto& init = ZC_ASSERT_NONNULL(initializer);
  auto reborrow = parameterReborrowFor(lctx.hirModule, lctx.valueNode);
  if (reborrow == zc::none) return zc::none;
  const auto& borrow = ZC_ASSERT_NONNULL(reborrow);
  if (borrow.sourceAlias == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(borrow.sourceAlias) != binding.local) return zc::none;
  if (lctx.declaration.parameters.size() != 1) return zc::none;
  if (lctx.declaration.parameters[0].key != init.parameter) return zc::none;
  if (lctx.declaration.parameters[0].type != init.type) return zc::none;
  if (borrow.parameter != init.parameter) return zc::none;
  if (binding.type != init.type) return zc::none;
  if (borrow.sourceType != binding.type) return zc::none;
  if (borrow.type != lctx.declaration.resultType) return zc::none;
  return buildLocalAliasReborrowReturn(lctx, binding, init, borrow);
}

/// Local-borrow return: `fn f() -> &T { let x: T = <lit>; return &x; }`.
zc::Maybe<RecursiveFunctionProduct> strategyLocalBorrowReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 2 || lctx.hasReceiver) return zc::none;
  auto sourceLocal = localFor(lctx.hirModule, lctx.block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.initializer == zc::none) return zc::none;
  auto borrow = localBorrowFor(lctx.hirModule, lctx.valueNode);
  if (borrow == zc::none) return zc::none;
  const auto& localBorrow = ZC_ASSERT_NONNULL(borrow);
  if (binding.local != localBorrow.local) return zc::none;
  if (binding.type != localBorrow.sourceType) return zc::none;
  if (localBorrow.type != lctx.declaration.resultType) return zc::none;
  auto initializer = expressionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  if (initializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(initializer).type != binding.type) return zc::none;
  return buildLocalBorrowReturn(lctx, binding, ZC_ASSERT_NONNULL(initializer), localBorrow);
}

/// Local field-projection return: one user local with literal field writes
/// returning a field projection.
zc::Maybe<RecursiveFunctionProduct> strategyLocalFieldProjection(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 3 || lctx.hasUnsafeBlock) return zc::none;
  return buildLocalFieldProjectionReturn(lctx);
}

/// Forced-unwrap call return: `fn f(...) -> T { return g(args)!!; }`.
///
/// The call produces an error union; the dedicated 4-block trap CFG tests the
/// tag and either traps or extracts the payload. Distinct from the plain
/// DirectCall rail, which requires the call result type to equal the function
/// result type (here the call result is the error union and the function
/// result is its success payload).
zc::Maybe<RecursiveFunctionProduct> strategyErrorUnwrapCallReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 1 || lctx.hasReceiver || lctx.hasUnsafeBlock) return zc::none;
  if (!lctx.declaration.returnsErrorUnwrapCall) return zc::none;
  if (lctx.declaration.errorUnwrapTagType == zc::none ||
      lctx.declaration.errorUnwrapBoolType == zc::none) {
    return zc::none;
  }
  const auto& sourceReturn = ZC_ASSERT_NONNULL(lctx.sourceReturn());
  auto call = callFor(lctx.hirModule, sourceReturn.value);
  if (call == zc::none) return zc::none;
  return buildErrorUnwrapCallReturn(lctx, ZC_ASSERT_NONNULL(call), sourceReturn);
}

/// \brief Builds the loop-body write assignments shared by the parameter-condition
/// and comparison-condition loop-body-return shapes. Each write is an Overwrite
/// of the user local whose value is a literal constant, a copy place-use of a
/// parameter, or an Arithmetic/Comparison rvalue with literal/parameter/local
/// operands.
zc::Maybe<zc::Vector<MirStatement>> buildLoopBodyStatements(
    const LoweringContext& lctx, const hir::HirLocalBinding& binding,
    const hir::HirLoopStatement& loopValue, zc::ArrayPtr<MirLocalId> parameterLocals,
    MirLocalId userLocal) {
  const auto& declaration = lctx.declaration;
  const auto& hirModule = lctx.hirModule;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  auto buildOperand = [&](hir::HirNodeId operandNode,
                          identity::SemanticTypeId operandType) -> zc::Maybe<MirOperand> {
    if (auto literal = expressionFor(hirModule, operandNode); literal != zc::none) {
      if (ZC_ASSERT_NONNULL(literal).type != operandType) return zc::none;
      return MirOperand::constant(operandType, ZC_ASSERT_NONNULL(literal).value.clone());
    }
    if (auto parameter = parameterReferenceFor(hirModule, operandNode); parameter != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(parameter);
      auto index = parameterIndexFor(declaration, value.parameter);
      if (index == zc::none || value.type != operandType ||
          value.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      return placeUse(proofs, copyMarker,
                      MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], operandType,
                               zc::mv(projections), operandType));
    }
    if (auto localRef = localReferenceFor(hirModule, operandNode); localRef != zc::none) {
      const auto& value = ZC_ASSERT_NONNULL(localRef);
      if (value.local != binding.local || value.type != operandType) return zc::none;
      zc::Vector<MirProjection> projections;
      return placeUse(proofs, copyMarker,
                      MirPlace(userLocal, operandType, zc::mv(projections), operandType));
    }
    return zc::none;
  };

  zc::Vector<MirStatement> bodyStatements;
  for (size_t writeIndex = 0; writeIndex < loopValue.body.size(); ++writeIndex) {
    auto write = localWriteFor(hirModule, loopValue.body[writeIndex]);
    if (write == zc::none) return zc::none;
    const auto& w = ZC_ASSERT_NONNULL(write);
    if (w.local != binding.local || w.field != zc::none || w.type != binding.type ||
        w.kind != hir::HirLocalWriteKind::Overwrite) {
      return zc::none;
    }

    auto writeLiteral = expressionFor(hirModule, w.value);
    auto writeParameter = parameterReferenceFor(hirModule, w.value);
    auto writeBinary = primitiveBinaryFor(hirModule, w.value);

    zc::Maybe<MirRvalue> rvalue;
    if (writeLiteral != zc::none) {
      if (ZC_ASSERT_NONNULL(writeLiteral).type != binding.type) return zc::none;
      rvalue = MirRvalue::use(
          MirOperand::constant(binding.type, ZC_ASSERT_NONNULL(writeLiteral).value.clone()));
    } else if (writeParameter != zc::none) {
      const auto& parameter = ZC_ASSERT_NONNULL(writeParameter);
      auto index = parameterIndexFor(declaration, parameter.parameter);
      if (index == zc::none || parameter.type != binding.type ||
          parameter.category != hir::HirValueCategory::Place) {
        return zc::none;
      }
      zc::Vector<MirProjection> projections;
      auto operand = placeUse(proofs, copyMarker,
                              MirPlace(parameterLocals[ZC_ASSERT_NONNULL(index)], binding.type,
                                       zc::mv(projections), binding.type));
      if (operand == zc::none) return zc::none;
      rvalue = MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
    } else if (writeBinary != zc::none) {
      const auto& binary = ZC_ASSERT_NONNULL(writeBinary);
      auto comparisonOperator = comparisonOperatorFor(binary.operation);
      auto arithmeticOperator = arithmeticOperatorFor(binary.operation);
      const bool isArithmeticBinary =
          comparisonOperator == zc::none && arithmeticOperator != zc::none;
      if (binary.type != binding.type || binary.category != hir::HirValueCategory::Value ||
          (comparisonOperator == zc::none && arithmeticOperator == zc::none) ||
          (isArithmeticBinary && binary.operandType != binding.type)) {
        return zc::none;
      }
      auto leftOperand = buildOperand(binary.left, binary.operandType);
      auto rightOperand = buildOperand(binary.right, binary.operandType);
      if (leftOperand == zc::none || rightOperand == zc::none) return zc::none;
      rvalue = isArithmeticBinary
                   ? MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmeticOperator),
                                           zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                           zc::mv(ZC_ASSERT_NONNULL(rightOperand)), binary.type)
                   : MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                                           zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                           zc::mv(ZC_ASSERT_NONNULL(rightOperand)), binary.type);
    } else {
      return zc::none;
    }

    zc::Vector<MirProjection> projections;
    bodyStatements.add(MirStatement::assign(
        MirPlace(userLocal, binding.type, zc::mv(projections), binding.type),
        zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Overwrite, w.sourceSpan.clone()));
  }
  return bodyStatements;
}

/// \brief Lowers a mut-local loop-body-return body
/// (`mut x = <lit>; while (<param>) { <writes to x> } return x;`):
/// four-block reducible CFG with entry (StorageLive + Initialize + Goto),
/// header (SwitchInt on the condition parameter), body (Overwrite writes +
/// Goto), and exit (ReturnValue).
zc::Maybe<RecursiveFunctionProduct> buildLoopBodyReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 3) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1) return zc::none;
  if (binding.type != declaration.resultType) return zc::none;
  if (binding.initializer == zc::none) return zc::none;

  auto loop = loopFor(hirModule, block.statements[1]);
  if (loop == zc::none) return zc::none;
  const auto& loopValue = ZC_ASSERT_NONNULL(loop);
  if (loopValue.isDoWhile) return zc::none;
  if (loopValue.breakTargetsEnclosing || loopValue.continueTargetsEnclosing) return zc::none;

  auto sourceReturn = returnFor(hirModule, block.statements[2]);
  if (sourceReturn == zc::none) return zc::none;
  auto reference = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (reference == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(reference).local != binding.local ||
      ZC_ASSERT_NONNULL(reference).type != binding.type ||
      ZC_ASSERT_NONNULL(reference).category != hir::HirValueCategory::Place) {
    return zc::none;
  }

  // The condition must be a bare parameter reference (comparison conditions
  // are the ComparisonLoopBodyReturn shape).
  auto conditionRef = parameterReferenceFor(hirModule, loopValue.condition);
  if (conditionRef == zc::none) return zc::none;
  const auto& condition = ZC_ASSERT_NONNULL(conditionRef);
  auto conditionIndex = parameterIndexFor(declaration, condition.parameter);
  if (conditionIndex == zc::none) return zc::none;
  if (condition.type != declaration.parameters[ZC_ASSERT_NONNULL(conditionIndex)].type) {
    return zc::none;
  }

  // The initializer must be a literal.
  auto initializer = expressionFor(hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  if (initializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(initializer).type != binding.type) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (const auto& parameter : declaration.parameters) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope,
                                         parameter.sourceSpan.clone()));
  }
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());

  auto bodyStatements =
      buildLoopBodyStatements(lctx, binding, loopValue, parameterLocals, userLocal);
  if (bodyStatements == zc::none) return zc::none;

  // Four-block reducible CFG:
  //   entry  (StorageLive + Initialize + Goto header)
  //   header (SwitchInt on the condition parameter)
  //   body   (Overwrite writes + Goto header/exit)
  //   exit   (ReturnValue of the user local)
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  const MirBlockId header = ctx.peekBlockIdAt(0);
  const MirBlockId body = ctx.peekBlockIdAt(1);
  const MirBlockId exit = ctx.peekBlockIdAt(2);

  ctx.pushLoopContext(detail::LoopContext{zc::none, header, body, exit, header});

  // Entry block.
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocal, binding.type, zc::mv(projections), binding.type),
        MirRvalue::use(
            MirOperand::constant(binding.type, ZC_ASSERT_NONNULL(initializer).value.clone())),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(initializer).sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(header, loopValue.sourceSpan.clone()));

  // Header block: SwitchInt on the condition parameter.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> conditionProjections;
    auto discriminant =
        placeUse(proofs, copyMarker,
                 MirPlace(parameterLocals[ZC_ASSERT_NONNULL(conditionIndex)], condition.type,
                          zc::mv(conditionProjections), condition.type));
    if (discriminant == zc::none) return zc::none;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), body});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), exit, loopValue.sourceSpan.clone()));
  }

  // Body block: Overwrite writes + Goto(header or exit).
  ctx.beginBlock(scope);
  for (auto& statement : ZC_ASSERT_NONNULL(bodyStatements)) {
    ctx.appendStatement(zc::mv(statement));
  }
  {
    // A trailing break exits the body to the loop exit; a trailing continue
    // or a write-only body jumps back to the header (the reducible back-edge).
    const MirBlockId bodyTerminatorTarget = loopValue.breakSpan != zc::none ? exit : header;
    const identity::SourceSpan& bodyTerminatorSpan =
        loopValue.breakSpan != zc::none
            ? ZC_ASSERT_NONNULL(loopValue.breakSpan)
            : (loopValue.continueSpan != zc::none ? ZC_ASSERT_NONNULL(loopValue.continueSpan)
                                                  : loopValue.sourceSpan);
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyTerminatorTarget, bodyTerminatorSpan.clone()));
  }

  // Exit block: ReturnValue of the user local.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> returnProjections;
    auto returnOperand =
        placeUse(proofs, copyMarker,
                 MirPlace(userLocal, binding.type, zc::mv(returnProjections), binding.type));
    if (returnOperand == zc::none) return zc::none;
    ctx.terminateBlock(
        MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                   ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  }

  ctx.popLoopContext();

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a mut-local loop-body-return body with a comparison condition
/// (`mut x = <lit>; while (x <cmp> <lit>) { <writes to x> } return x;`):
/// four-block reducible CFG with entry (StorageLive + Initialize + Goto),
/// header (Comparison into temp + SwitchInt on the temp), body (Overwrite
/// writes + Goto), and exit (ReturnValue).
zc::Maybe<RecursiveFunctionProduct> buildComparisonLoopBodyReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 3) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1) return zc::none;
  if (binding.type != declaration.resultType) return zc::none;
  if (binding.initializer == zc::none) return zc::none;

  auto loop = loopFor(hirModule, block.statements[1]);
  if (loop == zc::none) return zc::none;
  const auto& loopValue = ZC_ASSERT_NONNULL(loop);
  if (loopValue.isDoWhile) return zc::none;
  if (loopValue.breakTargetsEnclosing || loopValue.continueTargetsEnclosing) return zc::none;

  auto sourceReturn = returnFor(hirModule, block.statements[2]);
  if (sourceReturn == zc::none) return zc::none;
  auto reference = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (reference == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(reference).local != binding.local ||
      ZC_ASSERT_NONNULL(reference).type != binding.type ||
      ZC_ASSERT_NONNULL(reference).category != hir::HirValueCategory::Place) {
    return zc::none;
  }

  // The condition must be a comparison binary whose left operand is a
  // reference to the user local and whose right operand is a literal.
  auto conditionBinary = primitiveBinaryFor(hirModule, loopValue.condition);
  if (conditionBinary == zc::none) return zc::none;
  const auto& condition = ZC_ASSERT_NONNULL(conditionBinary);
  auto comparisonOperator = comparisonOperatorFor(condition.operation);
  if (comparisonOperator == zc::none) return zc::none;
  if (condition.operandType != binding.type) return zc::none;

  auto conditionLeft = localReferenceFor(hirModule, condition.left);
  if (conditionLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionLeft).local != binding.local ||
      ZC_ASSERT_NONNULL(conditionLeft).type != binding.type) {
    return zc::none;
  }

  auto conditionRight = expressionFor(hirModule, condition.right);
  if (conditionRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionRight).type != binding.type) return zc::none;

  // The initializer must be a literal.
  auto initializer = expressionFor(hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  if (initializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(initializer).type != binding.type) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (const auto& parameter : declaration.parameters) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope,
                                         parameter.sourceSpan.clone()));
  }
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  const MirLocalId conditionTemp = ctx.declareLocal(MirLocalKind::Temporary, condition.type, scope,
                                                    condition.sourceSpan.clone());

  auto bodyStatements =
      buildLoopBodyStatements(lctx, binding, loopValue, parameterLocals, userLocal);
  if (bodyStatements == zc::none) return zc::none;

  // Four-block reducible CFG:
  //   entry  (StorageLive x + StorageLive temp + Initialize x + Goto header)
  //   header (Overwrite temp = Comparison + SwitchInt on temp)
  //   body   (Overwrite writes + Goto header/exit)
  //   exit   (ReturnValue of the user local)
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  const MirBlockId header = ctx.peekBlockIdAt(0);
  const MirBlockId body = ctx.peekBlockIdAt(1);
  const MirBlockId exit = ctx.peekBlockIdAt(2);

  ctx.pushLoopContext(detail::LoopContext{zc::none, header, body, exit, header});

  // Entry block.
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(conditionTemp, condition.sourceSpan.clone()));
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocal, binding.type, zc::mv(projections), binding.type),
        MirRvalue::use(
            MirOperand::constant(binding.type, ZC_ASSERT_NONNULL(initializer).value.clone())),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(initializer).sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(header, loopValue.sourceSpan.clone()));

  // Header block: evaluate the comparison into the temp, then switch on it.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(userLocal, condition.operandType,
                                             zc::mv(condLeftProjections), condition.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemp, condition.type, zc::mv(tempProjections), condition.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(conditionRight).type,
                                                   ZC_ASSERT_NONNULL(conditionRight).value.clone()),
                              condition.type),
        MirInitializationKind::Overwrite, condition.sourceSpan.clone()));
    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(
        proofs, copyMarker,
        MirPlace(conditionTemp, condition.type, zc::mv(discriminantProjections), condition.type));
    if (discriminant == zc::none) return zc::none;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), body});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), exit, loopValue.sourceSpan.clone()));
  }

  // Body block: Overwrite writes + Goto(header or exit).
  ctx.beginBlock(scope);
  for (auto& statement : ZC_ASSERT_NONNULL(bodyStatements)) {
    ctx.appendStatement(zc::mv(statement));
  }
  {
    // A trailing break exits the body to the loop exit; a trailing continue
    // or a write-only body jumps back to the header (the reducible back-edge).
    const MirBlockId bodyTerminatorTarget = loopValue.breakSpan != zc::none ? exit : header;
    const identity::SourceSpan& bodyTerminatorSpan =
        loopValue.breakSpan != zc::none
            ? ZC_ASSERT_NONNULL(loopValue.breakSpan)
            : (loopValue.continueSpan != zc::none ? ZC_ASSERT_NONNULL(loopValue.continueSpan)
                                                  : loopValue.sourceSpan);
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyTerminatorTarget, bodyTerminatorSpan.clone()));
  }

  // Exit block: ReturnValue of the user local.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> returnProjections;
    auto returnOperand =
        placeUse(proofs, copyMarker,
                 MirPlace(userLocal, binding.type, zc::mv(returnProjections), binding.type));
    if (returnOperand == zc::none) return zc::none;
    ctx.terminateBlock(
        MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                   ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  }

  ctx.popLoopContext();

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a do-while loop-body-return body
/// (`mut x = <lit>; do { <writes to x> } while (<ident> <cmp> <lit>); return
/// x;`): four-block reducible CFG with body-before-condition layout. The
/// entry initializes x then jumps to the body; the body carries the write
/// assignments (Overwrite) then jumps to the condition block; the condition
/// block evaluates the comparison into the temp and switches on it back to
/// the body (true, the reducible back-edge) or the exit (default); the exit
/// returns a place-use of x.
zc::Maybe<RecursiveFunctionProduct> buildDoWhileLoopBodyReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 3) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1) return zc::none;
  if (binding.type != declaration.resultType) return zc::none;
  if (binding.initializer == zc::none) return zc::none;

  auto loop = loopFor(hirModule, block.statements[1]);
  if (loop == zc::none) return zc::none;
  const auto& loopValue = ZC_ASSERT_NONNULL(loop);
  if (!loopValue.isDoWhile) return zc::none;
  if (loopValue.breakTargetsEnclosing || loopValue.continueTargetsEnclosing) return zc::none;

  auto sourceReturn = returnFor(hirModule, block.statements[2]);
  if (sourceReturn == zc::none) return zc::none;
  auto reference = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (reference == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(reference).local != binding.local ||
      ZC_ASSERT_NONNULL(reference).type != binding.type ||
      ZC_ASSERT_NONNULL(reference).category != hir::HirValueCategory::Place) {
    return zc::none;
  }

  // The condition must be a comparison binary whose left operand is a
  // reference to the user local and whose right operand is a literal.
  auto conditionBinary = primitiveBinaryFor(hirModule, loopValue.condition);
  if (conditionBinary == zc::none) return zc::none;
  const auto& condition = ZC_ASSERT_NONNULL(conditionBinary);
  auto comparisonOperator = comparisonOperatorFor(condition.operation);
  if (comparisonOperator == zc::none) return zc::none;
  if (condition.operandType != binding.type) return zc::none;

  auto conditionLeft = localReferenceFor(hirModule, condition.left);
  if (conditionLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionLeft).local != binding.local ||
      ZC_ASSERT_NONNULL(conditionLeft).type != binding.type) {
    return zc::none;
  }

  auto conditionRight = expressionFor(hirModule, condition.right);
  if (conditionRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionRight).type != binding.type) return zc::none;

  // The initializer must be a literal.
  auto initializer = expressionFor(hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  if (initializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(initializer).type != binding.type) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  zc::Vector<MirLocalId> parameterLocals;
  for (const auto& parameter : declaration.parameters) {
    parameterLocals.add(ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope,
                                         parameter.sourceSpan.clone()));
  }
  const MirLocalId userLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  const MirLocalId conditionTemp = ctx.declareLocal(MirLocalKind::Temporary, condition.type, scope,
                                                    condition.sourceSpan.clone());

  auto bodyStatements =
      buildLoopBodyStatements(lctx, binding, loopValue, parameterLocals, userLocal);
  if (bodyStatements == zc::none) return zc::none;

  // Four-block reducible CFG (body-before-condition layout):
  //   entry     (StorageLive x + StorageLive temp + Initialize x + Goto body)
  //   body      (Overwrite writes + Goto condition)
  //   condition (Overwrite temp = Comparison + SwitchInt on temp)
  //   exit      (ReturnValue of the user local)
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  const MirBlockId body = ctx.peekBlockIdAt(0);
  const MirBlockId conditionBlock = ctx.peekBlockIdAt(1);
  const MirBlockId exit = ctx.peekBlockIdAt(2);

  ctx.pushLoopContext(detail::LoopContext{zc::none, conditionBlock, body, exit, conditionBlock});

  // Entry block.
  ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(conditionTemp, condition.sourceSpan.clone()));
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(userLocal, binding.type, zc::mv(projections), binding.type),
        MirRvalue::use(
            MirOperand::constant(binding.type, ZC_ASSERT_NONNULL(initializer).value.clone())),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(initializer).sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(body, loopValue.sourceSpan.clone()));

  // Body block: Overwrite writes + Goto(condition).
  ctx.beginBlock(scope);
  for (auto& statement : ZC_ASSERT_NONNULL(bodyStatements)) {
    ctx.appendStatement(zc::mv(statement));
  }
  {
    // A trailing break exits the body to the loop exit; a trailing continue
    // or a write-only body jumps to the condition (the reducible back-edge).
    const MirBlockId bodyTerminatorTarget = loopValue.breakSpan != zc::none ? exit : conditionBlock;
    const identity::SourceSpan& bodyTerminatorSpan =
        loopValue.breakSpan != zc::none
            ? ZC_ASSERT_NONNULL(loopValue.breakSpan)
            : (loopValue.continueSpan != zc::none ? ZC_ASSERT_NONNULL(loopValue.continueSpan)
                                                  : loopValue.sourceSpan);
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyTerminatorTarget, bodyTerminatorSpan.clone()));
  }

  // Condition block: evaluate the comparison into the temp, then switch on it.
  // Overwrite is required because the temp may already be initialized on the
  // second and later passes through the back-edge.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(userLocal, condition.operandType,
                                             zc::mv(condLeftProjections), condition.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemp, condition.type, zc::mv(tempProjections), condition.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(conditionRight).type,
                                                   ZC_ASSERT_NONNULL(conditionRight).value.clone()),
                              condition.type),
        MirInitializationKind::Overwrite, condition.sourceSpan.clone()));
    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(
        proofs, copyMarker,
        MirPlace(conditionTemp, condition.type, zc::mv(discriminantProjections), condition.type));
    if (discriminant == zc::none) return zc::none;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), body});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), exit, loopValue.sourceSpan.clone()));
  }

  // Exit block: ReturnValue of the user local.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> returnProjections;
    auto returnOperand =
        placeUse(proofs, copyMarker,
                 MirPlace(userLocal, binding.type, zc::mv(returnProjections), binding.type));
    if (returnOperand == zc::none) return zc::none;
    ctx.terminateBlock(
        MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                   ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  }

  ctx.popLoopContext();

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a for-loop-return body
/// (`for (let i = <lit>; i < <lit>; i = i <bin> <lit>) {} return <lit>;`):
/// four-block reducible CFG with entry (StorageLive + Initialize + Goto),
/// header (SwitchInt on the condition temp), body (Overwrite update +
/// Overwrite condition recompute + Goto), and exit (Initialize result +
/// ReturnValue).
zc::Maybe<RecursiveFunctionProduct> buildForLoopReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  if (block.statements.size() != 3) return zc::none;

  auto sourceLocal = localFor(hirModule, block.statements[0]);
  if (sourceLocal == zc::none) return zc::none;
  const auto& binding = ZC_ASSERT_NONNULL(sourceLocal);
  if (binding.local.ordinal() != 1) return zc::none;
  if (binding.initializer == zc::none) return zc::none;

  auto loop = loopFor(hirModule, block.statements[1]);
  if (loop == zc::none) return zc::none;
  const auto& loopValue = ZC_ASSERT_NONNULL(loop);
  if (loopValue.isDoWhile) return zc::none;
  if (loopValue.breakTargetsEnclosing || loopValue.continueTargetsEnclosing) return zc::none;
  if (loopValue.body.size() != 1) return zc::none;

  // The return must be a literal (not a local reference).
  auto sourceReturn = returnFor(hirModule, block.statements[2]);
  if (sourceReturn == zc::none) return zc::none;
  auto returnLiteral = expressionFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (returnLiteral == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(returnLiteral).type != declaration.resultType) return zc::none;

  // The initializer must be a literal.
  auto initializer = expressionFor(hirModule, ZC_ASSERT_NONNULL(binding.initializer));
  if (initializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(initializer).type != binding.type) return zc::none;

  // The condition must be a comparison binary whose left operand is a
  // reference to the loop variable and whose right operand is a literal.
  auto conditionBinary = primitiveBinaryFor(hirModule, loopValue.condition);
  if (conditionBinary == zc::none) return zc::none;
  const auto& condition = ZC_ASSERT_NONNULL(conditionBinary);
  auto comparisonOperator = comparisonOperatorFor(condition.operation);
  if (comparisonOperator == zc::none) return zc::none;
  if (condition.operandType != binding.type) return zc::none;

  auto conditionLeft = localReferenceFor(hirModule, condition.left);
  if (conditionLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionLeft).local != binding.local ||
      ZC_ASSERT_NONNULL(conditionLeft).type != binding.type) {
    return zc::none;
  }

  auto conditionRight = expressionFor(hirModule, condition.right);
  if (conditionRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionRight).type != binding.type) return zc::none;

  // The loop body must be a single update write targeting the loop variable.
  auto updateWrite = localWriteFor(hirModule, loopValue.body[0]);
  if (updateWrite == zc::none) return zc::none;
  const auto& write = ZC_ASSERT_NONNULL(updateWrite);
  if (write.local != binding.local || write.field != zc::none || write.type != binding.type ||
      write.kind != hir::HirLocalWriteKind::Overwrite) {
    return zc::none;
  }

  // The update value must be an arithmetic binary whose left operand is a
  // reference to the loop variable and whose right operand is a literal.
  auto writeValueBinary = primitiveBinaryFor(hirModule, write.value);
  if (writeValueBinary == zc::none) return zc::none;
  const auto& writeValue = ZC_ASSERT_NONNULL(writeValueBinary);
  auto arithmeticOperator = arithmeticOperatorFor(writeValue.operation);
  if (arithmeticOperator == zc::none) return zc::none;
  if (writeValue.operandType != binding.type || writeValue.type != binding.type) return zc::none;

  auto updateLeft = localReferenceFor(hirModule, writeValue.left);
  if (updateLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(updateLeft).local != binding.local ||
      ZC_ASSERT_NONNULL(updateLeft).type != binding.type) {
    return zc::none;
  }

  auto updateRight = expressionFor(hirModule, writeValue.right);
  if (updateRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(updateRight).type != binding.type) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  for (const auto& parameter : declaration.parameters) {
    ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope, parameter.sourceSpan.clone());
  }
  const MirLocalId initLocal =
      ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
  const MirLocalId conditionTemp = ctx.declareLocal(MirLocalKind::Temporary, condition.type, scope,
                                                    condition.sourceSpan.clone());
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());

  // Four-block reducible CFG:
  //   entry  (StorageLive + Initialize + Goto header)
  //   header (SwitchInt on temp)
  //   body   (Overwrite update + Overwrite condition recompute + Goto header)
  //   exit   (Initialize result + ReturnValue)
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  const MirBlockId header = ctx.peekBlockIdAt(0);
  const MirBlockId body = ctx.peekBlockIdAt(1);
  const MirBlockId exit = ctx.peekBlockIdAt(2);

  ctx.pushLoopContext(detail::LoopContext{zc::none, header, body, exit, header});

  // Entry block.
  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(initLocal, binding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(conditionTemp, condition.sourceSpan.clone()));
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(initLocal, binding.type, zc::mv(projections), binding.type),
        MirRvalue::use(
            MirOperand::constant(binding.type, ZC_ASSERT_NONNULL(initializer).value.clone())),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(initializer).sourceSpan.clone()));
  }
  {
    // Condition comparison in the entry block (Initialize).
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(initLocal, condition.operandType,
                                             zc::mv(condLeftProjections), condition.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemp, condition.type, zc::mv(tempProjections), condition.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(conditionRight).type,
                                                   ZC_ASSERT_NONNULL(conditionRight).value.clone()),
                              condition.type),
        MirInitializationKind::Initialize, condition.sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(header, loopValue.sourceSpan.clone()));

  // Header block: SwitchInt on the condition temp.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(
        proofs, copyMarker,
        MirPlace(conditionTemp, condition.type, zc::mv(discriminantProjections), condition.type));
    if (discriminant == zc::none) return zc::none;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), body});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), exit, loopValue.sourceSpan.clone()));
  }

  // Body block: Overwrite update + Overwrite condition recompute + Goto.
  ctx.beginBlock(scope);
  {
    // Update write: i = i + 1 (Overwrite).
    zc::Vector<MirProjection> updateLeftProjections;
    auto updateLeftOperand =
        placeUse(proofs, copyMarker,
                 MirPlace(initLocal, writeValue.operandType, zc::mv(updateLeftProjections),
                          writeValue.operandType));
    if (updateLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> overwriteProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(initLocal, binding.type, zc::mv(overwriteProjections), binding.type),
        MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmeticOperator),
                              zc::mv(ZC_ASSERT_NONNULL(updateLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(updateRight).type,
                                                   ZC_ASSERT_NONNULL(updateRight).value.clone()),
                              writeValue.type),
        MirInitializationKind::Overwrite, write.sourceSpan.clone()));
  }
  {
    // Condition recompute: temp = i < 10 (Overwrite).
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(initLocal, condition.operandType,
                                             zc::mv(condLeftProjections), condition.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemp, condition.type, zc::mv(tempProjections), condition.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(conditionRight).type,
                                                   ZC_ASSERT_NONNULL(conditionRight).value.clone()),
                              condition.type),
        MirInitializationKind::Overwrite, condition.sourceSpan.clone()));
  }
  {
    // A trailing break exits the body to the loop exit; a trailing continue
    // or a write-only body jumps back to the header (the reducible back-edge).
    const MirBlockId bodyTerminatorTarget = loopValue.breakSpan != zc::none ? exit : header;
    const identity::SourceSpan& bodyTerminatorSpan =
        loopValue.breakSpan != zc::none
            ? ZC_ASSERT_NONNULL(loopValue.breakSpan)
            : (loopValue.continueSpan != zc::none ? ZC_ASSERT_NONNULL(loopValue.continueSpan)
                                                  : loopValue.sourceSpan);
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyTerminatorTarget, bodyTerminatorSpan.clone()));
  }

  // Exit block: Initialize result + ReturnValue.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> resultProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(resultProjections),
                 declaration.resultType),
        MirRvalue::use(MirOperand::constant(declaration.resultType,
                                            ZC_ASSERT_NONNULL(returnLiteral).value.clone())),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(returnLiteral).sourceSpan.clone()));
  }
  {
    zc::Vector<MirProjection> returnProjections;
    auto returnOperand = placeUse(proofs, copyMarker,
                                  MirPlace(resultLocal, declaration.resultType,
                                           zc::mv(returnProjections), declaration.resultType));
    if (returnOperand == zc::none) return zc::none;
    ctx.terminateBlock(
        MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                   ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  }

  ctx.popLoopContext();

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// \brief Lowers a for-loop-accumulator-return body
/// (`mut acc = <lit>; ...; for (let i = <lit>; i < <lit>; i = i <bin> <lit>)
/// { acc = acc <bin> i|<lit>; ...; i = i <bin> <lit>; } return acc;`):
/// four-block reducible CFG with entry (StorageLive + Initialize + Goto),
/// header (SwitchInt on the condition temp), body (N accumulator Overwrites +
/// update Overwrite + condition recompute + Goto), and exit (Initialize result
/// from accumulator copy + ReturnValue).
zc::Maybe<RecursiveFunctionProduct> buildForLoopAccumulatorReturn(const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  // N+3 statements: N accumulator locals, the init local, the loop, the return.
  if (block.statements.size() < 4) return zc::none;
  const size_t accCount = block.statements.size() - 3;

  // Resolve the N accumulator locals.
  zc::Vector<const hir::HirLocalBinding*> accLocals;
  for (size_t k = 0; k < accCount; ++k) {
    auto accLocal = localFor(hirModule, block.statements[k]);
    if (accLocal == zc::none) return zc::none;
    const auto& acc = ZC_ASSERT_NONNULL(accLocal);
    if (acc.initializer == zc::none || acc.local.ordinal() != static_cast<uint32_t>(k + 1) ||
        acc.type != declaration.resultType) {
      return zc::none;
    }
    accLocals.add(&acc);
  }

  // Resolve the init local, loop, and return.
  auto sourceInit = localFor(hirModule, block.statements[accCount]);
  if (sourceInit == zc::none) return zc::none;
  const auto& initBinding = ZC_ASSERT_NONNULL(sourceInit);
  if (initBinding.initializer == zc::none ||
      initBinding.local.ordinal() != static_cast<uint32_t>(accCount + 1)) {
    return zc::none;
  }

  auto loop = loopFor(hirModule, block.statements[accCount + 1]);
  if (loop == zc::none) return zc::none;
  const auto& loopValue = ZC_ASSERT_NONNULL(loop);
  if (loopValue.isDoWhile) return zc::none;
  if (loopValue.breakTargetsEnclosing || loopValue.continueTargetsEnclosing) return zc::none;
  if (loopValue.body.size() != accCount + 1) return zc::none;

  // The return must be a local reference to the first accumulator.
  auto sourceReturn = returnFor(hirModule, block.statements[accCount + 2]);
  if (sourceReturn == zc::none) return zc::none;
  auto returnRef = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (returnRef == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(returnRef).local != accLocals[0]->local ||
      ZC_ASSERT_NONNULL(returnRef).type != accLocals[0]->type) {
    return zc::none;
  }

  // The init initializer must be a literal.
  auto initInitializer = expressionFor(hirModule, ZC_ASSERT_NONNULL(initBinding.initializer));
  if (initInitializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(initInitializer).type != initBinding.type) return zc::none;

  // The condition must be a comparison binary whose left operand is a
  // reference to the init local and whose right operand is a literal.
  auto conditionBinary = primitiveBinaryFor(hirModule, loopValue.condition);
  if (conditionBinary == zc::none) return zc::none;
  const auto& condition = ZC_ASSERT_NONNULL(conditionBinary);
  auto comparisonOperator = comparisonOperatorFor(condition.operation);
  if (comparisonOperator == zc::none) return zc::none;
  if (condition.operandType != initBinding.type) return zc::none;

  auto conditionLeft = localReferenceFor(hirModule, condition.left);
  if (conditionLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionLeft).local != initBinding.local ||
      ZC_ASSERT_NONNULL(conditionLeft).type != initBinding.type) {
    return zc::none;
  }

  auto conditionRight = expressionFor(hirModule, condition.right);
  if (conditionRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(conditionRight).type != initBinding.type) return zc::none;

  // Resolve the if-guarded break condition when present. The guard block
  // evaluates this comparison and routes to the exit (break taken) or the
  // body (break not taken).
  const bool hasBreakCondition = loopValue.breakCondition.isValid();
  zc::Maybe<const hir::HirPrimitiveBinaryExpression&> breakCondBinary;
  zc::Maybe<MirComparisonOperator> breakCmpOp;
  zc::Maybe<const hir::HirLocalReferenceExpression&> breakCondLeft;
  zc::Maybe<const hir::HirScalarLiteralExpression&> breakCondRight;
  if (hasBreakCondition) {
    breakCondBinary = primitiveBinaryFor(hirModule, loopValue.breakCondition);
    if (breakCondBinary == zc::none) return zc::none;
    breakCmpOp = comparisonOperatorFor(ZC_ASSERT_NONNULL(breakCondBinary).operation);
    if (breakCmpOp == zc::none) return zc::none;
    breakCondLeft = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(breakCondBinary).left);
    if (breakCondLeft == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(breakCondLeft).local != initBinding.local ||
        ZC_ASSERT_NONNULL(breakCondLeft).type != initBinding.type) {
      return zc::none;
    }
    breakCondRight = expressionFor(hirModule, ZC_ASSERT_NONNULL(breakCondBinary).right);
    if (breakCondRight == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(breakCondRight).type != initBinding.type) return zc::none;
    if (ZC_ASSERT_NONNULL(breakCondBinary).operandType != initBinding.type) return zc::none;
  }

  // Resolve accumulator initializers (must all be literals).
  zc::Vector<const hir::HirScalarLiteralExpression*> accInitializers;
  for (size_t k = 0; k < accCount; ++k) {
    auto accInit = expressionFor(hirModule, ZC_ASSERT_NONNULL(accLocals[k]->initializer));
    if (accInit == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(accInit).type != accLocals[k]->type) return zc::none;
    accInitializers.add(&ZC_ASSERT_NONNULL(accInit));
  }

  // Resolve the N accumulator body writes and the update write.
  struct AccWrite {
    const hir::HirLocalWriteStatement* write;
    const hir::HirPrimitiveBinaryExpression* binary;
    const hir::HirLocalReferenceExpression* lhs;
    zc::Maybe<const hir::HirLocalReferenceExpression&> rhsRef;
    zc::Maybe<const hir::HirScalarLiteralExpression&> rhsLit;
    MirArithmeticOperator op;
    bool rhsIsLiteral;
  };
  zc::Vector<AccWrite> accWrites;
  for (size_t k = 0; k < accCount; ++k) {
    auto bw = localWriteFor(hirModule, loopValue.body[k]);
    if (bw == zc::none) return zc::none;
    const auto& write = ZC_ASSERT_NONNULL(bw);
    if (write.local != accLocals[k]->local || write.field != zc::none ||
        write.type != accLocals[k]->type || write.kind != hir::HirLocalWriteKind::Overwrite) {
      return zc::none;
    }
    auto bwBin = primitiveBinaryFor(hirModule, write.value);
    if (bwBin == zc::none) return zc::none;
    const auto& binary = ZC_ASSERT_NONNULL(bwBin);
    auto bwOp = arithmeticOperatorFor(binary.operation);
    if (bwOp == zc::none) return zc::none;
    if (binary.operandType != accLocals[k]->type || binary.type != accLocals[k]->type)
      return zc::none;
    auto bwLhs = localReferenceFor(hirModule, binary.left);
    if (bwLhs == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(bwLhs).local != accLocals[k]->local ||
        ZC_ASSERT_NONNULL(bwLhs).type != accLocals[k]->type) {
      return zc::none;
    }
    // The right operand is either a local reference to the init local or a
    // scalar literal.
    auto bwRhsRef = localReferenceFor(hirModule, binary.right);
    auto bwRhsLit = expressionFor(hirModule, binary.right);
    const bool rhsIsLit = bwRhsRef == zc::none && bwRhsLit != zc::none;
    if (bwRhsRef == zc::none && bwRhsLit == zc::none) return zc::none;
    if (!rhsIsLit) {
      if (ZC_ASSERT_NONNULL(bwRhsRef).local != initBinding.local ||
          ZC_ASSERT_NONNULL(bwRhsRef).type != initBinding.type) {
        return zc::none;
      }
    } else {
      if (ZC_ASSERT_NONNULL(bwRhsLit).type != accLocals[k]->type) return zc::none;
    }
    accWrites.add(AccWrite{&write, &binary, &ZC_ASSERT_NONNULL(bwLhs), zc::mv(bwRhsRef),
                           zc::mv(bwRhsLit), ZC_ASSERT_NONNULL(bwOp), rhsIsLit});
  }

  // Resolve the update write (i = i <bin> <lit>).
  auto updateWrite = localWriteFor(hirModule, loopValue.body[accCount]);
  if (updateWrite == zc::none) return zc::none;
  const auto& uw = ZC_ASSERT_NONNULL(updateWrite);
  if (uw.local != initBinding.local || uw.field != zc::none || uw.type != initBinding.type ||
      uw.kind != hir::HirLocalWriteKind::Overwrite) {
    return zc::none;
  }
  auto uwBinary = primitiveBinaryFor(hirModule, uw.value);
  if (uwBinary == zc::none) return zc::none;
  const auto& uwBin = ZC_ASSERT_NONNULL(uwBinary);
  auto uwOp = arithmeticOperatorFor(uwBin.operation);
  if (uwOp == zc::none) return zc::none;
  if (uwBin.operandType != initBinding.type || uwBin.type != initBinding.type) return zc::none;
  auto uwLhs = localReferenceFor(hirModule, uwBin.left);
  if (uwLhs == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(uwLhs).local != initBinding.local ||
      ZC_ASSERT_NONNULL(uwLhs).type != initBinding.type) {
    return zc::none;
  }
  auto uwRhs = expressionFor(hirModule, uwBin.right);
  if (uwRhs == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(uwRhs).type != initBinding.type) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  for (const auto& parameter : declaration.parameters) {
    ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope, parameter.sourceSpan.clone());
  }
  zc::Vector<MirLocalId> accMirLocals;
  for (size_t k = 0; k < accCount; ++k) {
    accMirLocals.add(ctx.declareLocal(MirLocalKind::UserLocal, accLocals[k]->type, scope,
                                      accLocals[k]->sourceSpan.clone()));
  }
  const MirLocalId initLocal = ctx.declareLocal(MirLocalKind::UserLocal, initBinding.type, scope,
                                                initBinding.sourceSpan.clone());
  const MirLocalId conditionTemp = ctx.declareLocal(MirLocalKind::Temporary, condition.type, scope,
                                                    condition.sourceSpan.clone());
  zc::Maybe<MirLocalId> breakTemp;
  if (hasBreakCondition) {
    breakTemp = ctx.declareLocal(MirLocalKind::Temporary, ZC_ASSERT_NONNULL(breakCondBinary).type,
                                 scope, ZC_ASSERT_NONNULL(breakCondBinary).sourceSpan.clone());
  }
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());

  // Reducible CFG: entry / header / [guard] / body / exit.
  // Without a guarded break: four blocks (entry/header/body/exit).
  // With a guarded break: five blocks (entry/header/guard/body/exit), where
  // the guard evaluates the break condition and routes to exit (taken) or
  // body (not taken).
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  const MirBlockId header = ctx.peekBlockIdAt(0);
  // Block IDs must be peeked before any further beginBlock() call: each
  // beginBlock() advances the allocator cursor, so a peek taken afterwards
  // would name the wrong block.
  zc::Maybe<MirBlockId> guard;
  if (hasBreakCondition) { guard = ctx.peekBlockIdAt(1); }
  const MirBlockId body = hasBreakCondition ? ctx.peekBlockIdAt(2) : ctx.peekBlockIdAt(1);
  const MirBlockId exit = hasBreakCondition ? ctx.peekBlockIdAt(3) : ctx.peekBlockIdAt(2);

  ctx.pushLoopContext(detail::LoopContext{zc::none, header, body, exit, header});

  // Entry block.
  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  for (size_t k = 0; k < accCount; ++k) {
    ctx.appendStatement(
        MirStatement::storageLive(accMirLocals[k], accLocals[k]->sourceSpan.clone()));
  }
  ctx.appendStatement(MirStatement::storageLive(initLocal, initBinding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(conditionTemp, condition.sourceSpan.clone()));
  if (hasBreakCondition) {
    ctx.appendStatement(MirStatement::storageLive(
        ZC_ASSERT_NONNULL(breakTemp), ZC_ASSERT_NONNULL(breakCondBinary).sourceSpan.clone()));
  }
  for (size_t k = 0; k < accCount; ++k) {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(accMirLocals[k], accLocals[k]->type, zc::mv(projections), accLocals[k]->type),
        MirRvalue::use(MirOperand::constant(accLocals[k]->type, accInitializers[k]->value.clone())),
        MirInitializationKind::Initialize, accInitializers[k]->sourceSpan.clone()));
  }
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(initLocal, initBinding.type, zc::mv(projections), initBinding.type),
        MirRvalue::use(MirOperand::constant(initBinding.type,
                                            ZC_ASSERT_NONNULL(initInitializer).value.clone())),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(initInitializer).sourceSpan.clone()));
  }
  {
    // Condition comparison in the entry block (Initialize).
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(initLocal, condition.operandType,
                                             zc::mv(condLeftProjections), condition.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemp, condition.type, zc::mv(tempProjections), condition.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(conditionRight).type,
                                                   ZC_ASSERT_NONNULL(conditionRight).value.clone()),
                              condition.type),
        MirInitializationKind::Initialize, condition.sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(header, loopValue.sourceSpan.clone()));

  // Header block: SwitchInt on the condition temp.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(
        proofs, copyMarker,
        MirPlace(conditionTemp, condition.type, zc::mv(discriminantProjections), condition.type));
    if (discriminant == zc::none) return zc::none;
    // With a guarded break, the header routes to the guard block (true) or
    // the exit (default); without, to the body (true) or the exit (default).
    const MirBlockId headerTrueTarget = hasBreakCondition ? ZC_ASSERT_NONNULL(guard) : body;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(
        MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), headerTrueTarget});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), exit, loopValue.sourceSpan.clone()));
  }

  // Guard block (if-guarded break only): evaluate the break condition and
  // route to the exit (break taken) or the body (break not taken).
  if (hasBreakCondition) {
    ctx.beginBlock(scope);
    {
      zc::Vector<MirProjection> guardLeftProjections;
      auto guardLeftOperand = placeUse(
          proofs, copyMarker,
          MirPlace(initLocal, ZC_ASSERT_NONNULL(breakCondBinary).operandType,
                   zc::mv(guardLeftProjections), ZC_ASSERT_NONNULL(breakCondBinary).operandType));
      if (guardLeftOperand == zc::none) return zc::none;
      zc::Vector<MirProjection> guardTempProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(ZC_ASSERT_NONNULL(breakTemp), ZC_ASSERT_NONNULL(breakCondBinary).type,
                   zc::mv(guardTempProjections), ZC_ASSERT_NONNULL(breakCondBinary).type),
          MirRvalue::comparison(
              ZC_ASSERT_NONNULL(breakCmpOp), zc::mv(ZC_ASSERT_NONNULL(guardLeftOperand)),
              MirOperand::constant(ZC_ASSERT_NONNULL(breakCondRight).type,
                                   ZC_ASSERT_NONNULL(breakCondRight).value.clone()),
              ZC_ASSERT_NONNULL(breakCondBinary).type),
          MirInitializationKind::Overwrite, ZC_ASSERT_NONNULL(breakCondBinary).sourceSpan.clone()));
    }
    {
      zc::Vector<MirProjection> guardDiscProjections;
      auto guardDiscriminant =
          placeUse(proofs, copyMarker,
                   MirPlace(ZC_ASSERT_NONNULL(breakTemp), ZC_ASSERT_NONNULL(breakCondBinary).type,
                            zc::mv(guardDiscProjections), ZC_ASSERT_NONNULL(breakCondBinary).type));
      if (guardDiscriminant == zc::none) return zc::none;
      zc::Vector<MirSwitchIntArm> guardArms;
      guardArms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), exit});
      ctx.terminateBlock(
          MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(guardDiscriminant)), zc::mv(guardArms),
                                   body, ZC_ASSERT_NONNULL(breakCondBinary).sourceSpan.clone()));
    }
  }

  // Body block: N accumulator Overwrites + update Overwrite + condition
  // recompute + Goto.
  ctx.beginBlock(scope);
  for (size_t k = 0; k < accCount; ++k) {
    const auto& aw = accWrites[k];
    zc::Vector<MirProjection> bwLeftProjections;
    auto bwLeftOperand = placeUse(proofs, copyMarker,
                                  MirPlace(accMirLocals[k], accLocals[k]->type,
                                           zc::mv(bwLeftProjections), accLocals[k]->type));
    if (bwLeftOperand == zc::none) return zc::none;
    zc::Maybe<MirOperand> bwRightOperand;
    if (aw.rhsIsLiteral) {
      bwRightOperand = MirOperand::constant(ZC_ASSERT_NONNULL(aw.rhsLit).type,
                                            ZC_ASSERT_NONNULL(aw.rhsLit).value.clone());
    } else {
      zc::Vector<MirProjection> bwRightProjections;
      auto bwRightPlace = placeUse(
          proofs, copyMarker,
          MirPlace(initLocal, initBinding.type, zc::mv(bwRightProjections), initBinding.type));
      if (bwRightPlace == zc::none) return zc::none;
      bwRightOperand = zc::mv(ZC_ASSERT_NONNULL(bwRightPlace));
    }
    zc::Vector<MirProjection> bwOverwriteProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(accMirLocals[k], accLocals[k]->type, zc::mv(bwOverwriteProjections),
                 accLocals[k]->type),
        MirRvalue::arithmetic(aw.op, zc::mv(ZC_ASSERT_NONNULL(bwLeftOperand)),
                              zc::mv(ZC_ASSERT_NONNULL(bwRightOperand)), aw.binary->type),
        MirInitializationKind::Overwrite, aw.write->sourceSpan.clone()));
  }
  {
    // Update write: i = i + 1 (Overwrite).
    zc::Vector<MirProjection> uwLeftProjections;
    auto uwLeftOperand = placeUse(
        proofs, copyMarker,
        MirPlace(initLocal, uwBin.operandType, zc::mv(uwLeftProjections), uwBin.operandType));
    if (uwLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> uwOverwriteProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(initLocal, initBinding.type, zc::mv(uwOverwriteProjections), initBinding.type),
        MirRvalue::arithmetic(ZC_ASSERT_NONNULL(uwOp), zc::mv(ZC_ASSERT_NONNULL(uwLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(uwRhs).type,
                                                   ZC_ASSERT_NONNULL(uwRhs).value.clone()),
                              uwBin.type),
        MirInitializationKind::Overwrite, uw.sourceSpan.clone()));
  }
  {
    // Condition recompute: temp = i < 10 (Overwrite).
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(initLocal, condition.operandType,
                                             zc::mv(condLeftProjections), condition.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(conditionTemp, condition.type, zc::mv(tempProjections), condition.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(comparisonOperator),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(conditionRight).type,
                                                   ZC_ASSERT_NONNULL(conditionRight).value.clone()),
                              condition.type),
        MirInitializationKind::Overwrite, condition.sourceSpan.clone()));
  }
  {
    // A trailing break exits the body to the loop exit; a trailing continue
    // or a write-only body jumps back to the header (the reducible back-edge).
    const MirBlockId bodyTerminatorTarget = loopValue.breakSpan != zc::none ? exit : header;
    const identity::SourceSpan& bodyTerminatorSpan =
        loopValue.breakSpan != zc::none
            ? ZC_ASSERT_NONNULL(loopValue.breakSpan)
            : (loopValue.continueSpan != zc::none ? ZC_ASSERT_NONNULL(loopValue.continueSpan)
                                                  : loopValue.sourceSpan);
    ctx.terminateBlock(MirTerminator::gotoTarget(bodyTerminatorTarget, bodyTerminatorSpan.clone()));
  }

  // Exit block: Initialize result from accumulator copy + ReturnValue.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> exitCopyProjections;
    auto exitCopyOperand = placeUse(proofs, copyMarker,
                                    MirPlace(accMirLocals[0], accLocals[0]->type,
                                             zc::mv(exitCopyProjections), accLocals[0]->type));
    if (exitCopyOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> resultProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(resultProjections),
                 declaration.resultType),
        MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(exitCopyOperand))),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(returnRef).sourceSpan.clone()));
  }
  {
    zc::Vector<MirProjection> returnProjections;
    auto returnOperand = placeUse(proofs, copyMarker,
                                  MirPlace(resultLocal, declaration.resultType,
                                           zc::mv(returnProjections), declaration.resultType));
    if (returnOperand == zc::none) return zc::none;
    ctx.terminateBlock(
        MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                   ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  }

  ctx.popLoopContext();

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// Nested for-loop accumulator return: N leading `mut` accumulator locals, an
/// outer `for (let i = <lit>; i < <lit>; i = i <bin> <lit>)` whose sole body
/// statements are an inner `let j = <lit>` binding, an inner
/// `for (let j = <lit>; j < <lit>; j = j <bin> <lit>) { acc_k = acc_k <bin>
/// j|<lit>; ... }` loop, and the outer update write, followed by a trailing
/// `return acc_0;`. Lowers to a reducible seven-block CFG.
zc::Maybe<RecursiveFunctionProduct> buildNestedForLoopAccumulatorReturn(
    const LoweringContext& lctx) {
  const auto& declaration = lctx.declaration;
  const auto& block = lctx.block;
  const auto& hirModule = lctx.hirModule;
  const auto& identities = lctx.identities;
  auto& proofs = lctx.proofs;
  auto copyMarker = lctx.copyMarker;

  if (declaration.unsafeBlock != zc::none) return zc::none;
  // N+3 statements: N accumulator locals, the outer init local, the outer
  // loop, the return.
  if (block.statements.size() < 4) return zc::none;
  const size_t accCount = block.statements.size() - 3;

  // Resolve the N accumulator locals.
  zc::Vector<const hir::HirLocalBinding*> accLocals;
  for (size_t k = 0; k < accCount; ++k) {
    auto accLocal = localFor(hirModule, block.statements[k]);
    if (accLocal == zc::none) return zc::none;
    const auto& acc = ZC_ASSERT_NONNULL(accLocal);
    if (acc.initializer == zc::none || acc.local.ordinal() != static_cast<uint32_t>(k + 1) ||
        acc.type != declaration.resultType) {
      return zc::none;
    }
    accLocals.add(&acc);
  }

  // Resolve the outer init local, outer loop, and return.
  auto sourceOuterInit = localFor(hirModule, block.statements[accCount]);
  if (sourceOuterInit == zc::none) return zc::none;
  const auto& outerInitBinding = ZC_ASSERT_NONNULL(sourceOuterInit);
  if (outerInitBinding.initializer == zc::none ||
      outerInitBinding.local.ordinal() != static_cast<uint32_t>(accCount + 1)) {
    return zc::none;
  }

  auto outerLoop = loopFor(hirModule, block.statements[accCount + 1]);
  if (outerLoop == zc::none) return zc::none;
  const auto& outerLoopValue = ZC_ASSERT_NONNULL(outerLoop);
  if (outerLoopValue.isDoWhile) return zc::none;
  if (outerLoopValue.breakCondition.isValid()) return zc::none;
  if (outerLoopValue.breakTargetsEnclosing || outerLoopValue.continueTargetsEnclosing)
    return zc::none;
  // The outer loop body must have exactly three statements: inner-init local,
  // inner loop, outer update write.
  if (outerLoopValue.body.size() != 3) return zc::none;

  // The return must be a local reference to the first accumulator.
  auto sourceReturn = returnFor(hirModule, block.statements[accCount + 2]);
  if (sourceReturn == zc::none) return zc::none;
  auto returnRef = localReferenceFor(hirModule, ZC_ASSERT_NONNULL(sourceReturn).value);
  if (returnRef == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(returnRef).local != accLocals[0]->local ||
      ZC_ASSERT_NONNULL(returnRef).type != accLocals[0]->type) {
    return zc::none;
  }

  // Resolve the inner init local, inner loop, and outer update write.
  auto sourceInnerInit = localFor(hirModule, outerLoopValue.body[0]);
  if (sourceInnerInit == zc::none) return zc::none;
  const auto& innerInitBinding = ZC_ASSERT_NONNULL(sourceInnerInit);
  if (innerInitBinding.initializer == zc::none ||
      innerInitBinding.local.ordinal() != static_cast<uint32_t>(accCount + 2)) {
    return zc::none;
  }

  auto innerLoop = loopFor(hirModule, outerLoopValue.body[1]);
  if (innerLoop == zc::none) return zc::none;
  const auto& innerLoopValue = ZC_ASSERT_NONNULL(innerLoop);
  if (innerLoopValue.isDoWhile) return zc::none;
  if (innerLoopValue.breakCondition.isValid()) return zc::none;
  // The inner loop body must have N+1 statements: N accumulator writes and
  // the inner update write.
  if (innerLoopValue.body.size() != accCount + 1) return zc::none;

  auto sourceOuterUpdate = localWriteFor(hirModule, outerLoopValue.body[2]);
  if (sourceOuterUpdate == zc::none) return zc::none;
  const auto& outerUpdate = ZC_ASSERT_NONNULL(sourceOuterUpdate);
  if (outerUpdate.local != outerInitBinding.local || outerUpdate.field != zc::none ||
      outerUpdate.type != outerInitBinding.type ||
      outerUpdate.kind != hir::HirLocalWriteKind::Overwrite) {
    return zc::none;
  }

  // Resolve and validate the outer init initializer (must be a literal).
  auto outerInitInitializer =
      expressionFor(hirModule, ZC_ASSERT_NONNULL(outerInitBinding.initializer));
  if (outerInitInitializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(outerInitInitializer).type != outerInitBinding.type) return zc::none;

  // Resolve and validate the outer condition (comparison binary).
  auto outerCondBinary = primitiveBinaryFor(hirModule, outerLoopValue.condition);
  if (outerCondBinary == zc::none) return zc::none;
  const auto& outerCond = ZC_ASSERT_NONNULL(outerCondBinary);
  auto outerCmpOp = comparisonOperatorFor(outerCond.operation);
  if (outerCmpOp == zc::none) return zc::none;
  if (outerCond.operandType != outerInitBinding.type) return zc::none;

  auto outerCondLeft = localReferenceFor(hirModule, outerCond.left);
  if (outerCondLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(outerCondLeft).local != outerInitBinding.local ||
      ZC_ASSERT_NONNULL(outerCondLeft).type != outerInitBinding.type) {
    return zc::none;
  }

  auto outerCondRight = expressionFor(hirModule, outerCond.right);
  if (outerCondRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(outerCondRight).type != outerInitBinding.type) return zc::none;

  // Resolve and validate the inner init initializer (must be a literal).
  auto innerInitInitializer =
      expressionFor(hirModule, ZC_ASSERT_NONNULL(innerInitBinding.initializer));
  if (innerInitInitializer == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(innerInitInitializer).type != innerInitBinding.type) return zc::none;

  // Resolve and validate the inner condition (comparison binary).
  auto innerCondBinary = primitiveBinaryFor(hirModule, innerLoopValue.condition);
  if (innerCondBinary == zc::none) return zc::none;
  const auto& innerCond = ZC_ASSERT_NONNULL(innerCondBinary);
  auto innerCmpOp = comparisonOperatorFor(innerCond.operation);
  if (innerCmpOp == zc::none) return zc::none;
  if (innerCond.operandType != innerInitBinding.type) return zc::none;

  auto innerCondLeft = localReferenceFor(hirModule, innerCond.left);
  if (innerCondLeft == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(innerCondLeft).local != innerInitBinding.local ||
      ZC_ASSERT_NONNULL(innerCondLeft).type != innerInitBinding.type) {
    return zc::none;
  }

  auto innerCondRight = expressionFor(hirModule, innerCond.right);
  if (innerCondRight == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(innerCondRight).type != innerInitBinding.type) return zc::none;

  // Resolve accumulator initializers (must all be literals).
  zc::Vector<const hir::HirScalarLiteralExpression*> accInitializers;
  for (size_t k = 0; k < accCount; ++k) {
    auto accInit = expressionFor(hirModule, ZC_ASSERT_NONNULL(accLocals[k]->initializer));
    if (accInit == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(accInit).type != accLocals[k]->type) return zc::none;
    accInitializers.add(&ZC_ASSERT_NONNULL(accInit));
  }

  // Resolve the N accumulator body writes (in the inner loop body).
  struct AccWrite {
    const hir::HirLocalWriteStatement* write;
    const hir::HirPrimitiveBinaryExpression* binary;
    const hir::HirLocalReferenceExpression* lhs;
    zc::Maybe<const hir::HirLocalReferenceExpression&> rhsRef;
    zc::Maybe<const hir::HirScalarLiteralExpression&> rhsLit;
    MirArithmeticOperator op;
    bool rhsIsLiteral;
  };
  zc::Vector<AccWrite> accWrites;
  for (size_t k = 0; k < accCount; ++k) {
    auto bw = localWriteFor(hirModule, innerLoopValue.body[k]);
    if (bw == zc::none) return zc::none;
    const auto& write = ZC_ASSERT_NONNULL(bw);
    if (write.local != accLocals[k]->local || write.field != zc::none ||
        write.type != accLocals[k]->type || write.kind != hir::HirLocalWriteKind::Overwrite) {
      return zc::none;
    }
    auto bwBin = primitiveBinaryFor(hirModule, write.value);
    if (bwBin == zc::none) return zc::none;
    const auto& binary = ZC_ASSERT_NONNULL(bwBin);
    auto bwOp = arithmeticOperatorFor(binary.operation);
    if (bwOp == zc::none) return zc::none;
    if (binary.operandType != accLocals[k]->type || binary.type != accLocals[k]->type)
      return zc::none;
    auto bwLhs = localReferenceFor(hirModule, binary.left);
    if (bwLhs == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(bwLhs).local != accLocals[k]->local ||
        ZC_ASSERT_NONNULL(bwLhs).type != accLocals[k]->type) {
      return zc::none;
    }
    // The right operand is either a local reference to the inner init local
    // or a scalar literal.
    auto bwRhsRef = localReferenceFor(hirModule, binary.right);
    auto bwRhsLit = expressionFor(hirModule, binary.right);
    const bool rhsIsLit = bwRhsRef == zc::none && bwRhsLit != zc::none;
    if (bwRhsRef == zc::none && bwRhsLit == zc::none) return zc::none;
    if (!rhsIsLit) {
      if (ZC_ASSERT_NONNULL(bwRhsRef).local != innerInitBinding.local ||
          ZC_ASSERT_NONNULL(bwRhsRef).type != innerInitBinding.type) {
        return zc::none;
      }
    } else {
      if (ZC_ASSERT_NONNULL(bwRhsLit).type != accLocals[k]->type) return zc::none;
    }
    accWrites.add(AccWrite{&write, &binary, &ZC_ASSERT_NONNULL(bwLhs), zc::mv(bwRhsRef),
                           zc::mv(bwRhsLit), ZC_ASSERT_NONNULL(bwOp), rhsIsLit});
  }

  // Resolve the inner update write (j = j <bin> <lit>).
  auto innerUpdateWrite = localWriteFor(hirModule, innerLoopValue.body[accCount]);
  if (innerUpdateWrite == zc::none) return zc::none;
  const auto& innerUpdate = ZC_ASSERT_NONNULL(innerUpdateWrite);
  if (innerUpdate.local != innerInitBinding.local || innerUpdate.field != zc::none ||
      innerUpdate.type != innerInitBinding.type ||
      innerUpdate.kind != hir::HirLocalWriteKind::Overwrite) {
    return zc::none;
  }
  auto innerUpdateBin = primitiveBinaryFor(hirModule, innerUpdate.value);
  if (innerUpdateBin == zc::none) return zc::none;
  const auto& innerUpdateBinary = ZC_ASSERT_NONNULL(innerUpdateBin);
  auto innerUpdateOp = arithmeticOperatorFor(innerUpdateBinary.operation);
  if (innerUpdateOp == zc::none) return zc::none;
  if (innerUpdateBinary.operandType != innerInitBinding.type ||
      innerUpdateBinary.type != innerInitBinding.type)
    return zc::none;
  auto innerUpdateLhs = localReferenceFor(hirModule, innerUpdateBinary.left);
  if (innerUpdateLhs == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(innerUpdateLhs).local != innerInitBinding.local ||
      ZC_ASSERT_NONNULL(innerUpdateLhs).type != innerInitBinding.type) {
    return zc::none;
  }
  auto innerUpdateRhs = expressionFor(hirModule, innerUpdateBinary.right);
  if (innerUpdateRhs == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(innerUpdateRhs).type != innerInitBinding.type) return zc::none;

  // Resolve the outer update write (i = i <bin> <lit>).
  auto outerUpdateBin = primitiveBinaryFor(hirModule, outerUpdate.value);
  if (outerUpdateBin == zc::none) return zc::none;
  const auto& outerUpdateBinary = ZC_ASSERT_NONNULL(outerUpdateBin);
  auto outerUpdateOp = arithmeticOperatorFor(outerUpdateBinary.operation);
  if (outerUpdateOp == zc::none) return zc::none;
  if (outerUpdateBinary.operandType != outerInitBinding.type ||
      outerUpdateBinary.type != outerInitBinding.type)
    return zc::none;
  auto outerUpdateLhs = localReferenceFor(hirModule, outerUpdateBinary.left);
  if (outerUpdateLhs == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(outerUpdateLhs).local != outerInitBinding.local ||
      ZC_ASSERT_NONNULL(outerUpdateLhs).type != outerInitBinding.type) {
    return zc::none;
  }
  auto outerUpdateRhs = expressionFor(hirModule, outerUpdateBinary.right);
  if (outerUpdateRhs == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(outerUpdateRhs).type != outerInitBinding.type) return zc::none;

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  // Build the reducible seven-block CFG.
  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan.clone());
  for (const auto& parameter : declaration.parameters) {
    ctx.declareLocal(MirLocalKind::Parameter, parameter.type, scope, parameter.sourceSpan.clone());
  }
  zc::Vector<MirLocalId> accMirLocals;
  for (size_t k = 0; k < accCount; ++k) {
    accMirLocals.add(ctx.declareLocal(MirLocalKind::UserLocal, accLocals[k]->type, scope,
                                      accLocals[k]->sourceSpan.clone()));
  }
  const MirLocalId outerInitLocal = ctx.declareLocal(MirLocalKind::UserLocal, outerInitBinding.type,
                                                     scope, outerInitBinding.sourceSpan.clone());
  const MirLocalId outerCondTemp = ctx.declareLocal(MirLocalKind::Temporary, outerCond.type, scope,
                                                    outerCond.sourceSpan.clone());
  const MirLocalId innerInitLocal = ctx.declareLocal(MirLocalKind::UserLocal, innerInitBinding.type,
                                                     scope, innerInitBinding.sourceSpan.clone());
  const MirLocalId innerCondTemp = ctx.declareLocal(MirLocalKind::Temporary, innerCond.type, scope,
                                                    innerCond.sourceSpan.clone());
  const MirLocalId resultLocal =
      ctx.declareLocal(MirLocalKind::FunctionResult, declaration.resultType, scope,
                       ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone());

  // Seven-block reducible CFG:
  //   bb1 entry        (StorageLive + Initialize + Goto bb2)
  //   bb2 outer header (SwitchInt on outer temp -> bb3 or bb7)
  //   bb3 inner entry  (Overwrite inner init + Overwrite inner temp + Goto bb4)
  //   bb4 inner header (SwitchInt on inner temp -> bb5 or bb6)
  //   bb5 inner body   (N acc Overwrites + inner update + inner temp recompute
  //                     + Goto bb4/bb6/bb7)
  //   bb6 outer cont   (outer update + outer temp recompute + Goto bb2)
  //   bb7 exit         (Initialize result from acc_0 copy + ReturnValue)
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  const MirBlockId outerHeader = ctx.peekBlockIdAt(0);
  const MirBlockId innerEntry = ctx.peekBlockIdAt(1);
  const MirBlockId innerHeader = ctx.peekBlockIdAt(2);
  const MirBlockId innerBody = ctx.peekBlockIdAt(3);
  const MirBlockId outerCont = ctx.peekBlockIdAt(4);
  const MirBlockId exit = ctx.peekBlockIdAt(5);

  // Outer loop: header=bb2, body=bb3, exit=bb7, continue=bb6.
  ctx.pushLoopContext(detail::LoopContext{zc::none, outerHeader, innerEntry, exit, outerCont});
  // Inner loop: header=bb4, body=bb5, exit=bb6, continue=bb4.
  ctx.pushLoopContext(
      detail::LoopContext{zc::none, innerHeader, innerBody, outerCont, innerHeader});

  // --- bb1: entry ---
  ctx.appendStatement(
      MirStatement::storageLive(resultLocal, ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  for (size_t k = 0; k < accCount; ++k) {
    ctx.appendStatement(
        MirStatement::storageLive(accMirLocals[k], accLocals[k]->sourceSpan.clone()));
  }
  ctx.appendStatement(
      MirStatement::storageLive(outerInitLocal, outerInitBinding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(outerCondTemp, outerCond.sourceSpan.clone()));
  ctx.appendStatement(
      MirStatement::storageLive(innerInitLocal, innerInitBinding.sourceSpan.clone()));
  ctx.appendStatement(MirStatement::storageLive(innerCondTemp, innerCond.sourceSpan.clone()));
  // Initialize accumulators.
  for (size_t k = 0; k < accCount; ++k) {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(accMirLocals[k], accLocals[k]->type, zc::mv(projections), accLocals[k]->type),
        MirRvalue::use(MirOperand::constant(accLocals[k]->type, accInitializers[k]->value.clone())),
        MirInitializationKind::Initialize, accInitializers[k]->sourceSpan.clone()));
  }
  // Initialize outer init local.
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(outerInitLocal, outerInitBinding.type, zc::mv(projections), outerInitBinding.type),
        MirRvalue::use(MirOperand::constant(outerInitBinding.type,
                                            ZC_ASSERT_NONNULL(outerInitInitializer).value.clone())),
        MirInitializationKind::Initialize,
        ZC_ASSERT_NONNULL(outerInitInitializer).sourceSpan.clone()));
  }
  // Outer condition comparison in the entry block (Initialize).
  {
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(outerInitLocal, outerCond.operandType,
                                             zc::mv(condLeftProjections), outerCond.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(outerCondTemp, outerCond.type, zc::mv(tempProjections), outerCond.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(outerCmpOp),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(outerCondRight).type,
                                                   ZC_ASSERT_NONNULL(outerCondRight).value.clone()),
                              outerCond.type),
        MirInitializationKind::Initialize, outerCond.sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(outerHeader, outerLoopValue.sourceSpan.clone()));

  // --- bb2: outer header (SwitchInt) ---
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(
        proofs, copyMarker,
        MirPlace(outerCondTemp, outerCond.type, zc::mv(discriminantProjections), outerCond.type));
    if (discriminant == zc::none) return zc::none;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), innerEntry});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), exit,
                                                outerLoopValue.sourceSpan.clone()));
  }

  // --- bb3: inner entry (Overwrite inner init + Overwrite inner temp + Goto bb4) ---
  // Overwrite (not Initialize) because the inner entry is inside the outer
  // loop and re-executed on subsequent outer iterations.
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(innerInitLocal, innerInitBinding.type, zc::mv(projections), innerInitBinding.type),
        MirRvalue::use(MirOperand::constant(innerInitBinding.type,
                                            ZC_ASSERT_NONNULL(innerInitInitializer).value.clone())),
        MirInitializationKind::Overwrite,
        ZC_ASSERT_NONNULL(innerInitInitializer).sourceSpan.clone()));
  }
  {
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(innerInitLocal, innerCond.operandType,
                                             zc::mv(condLeftProjections), innerCond.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(innerCondTemp, innerCond.type, zc::mv(tempProjections), innerCond.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(innerCmpOp),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(innerCondRight).type,
                                                   ZC_ASSERT_NONNULL(innerCondRight).value.clone()),
                              innerCond.type),
        MirInitializationKind::Overwrite, innerCond.sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(innerHeader, innerLoopValue.sourceSpan.clone()));

  // --- bb4: inner header (SwitchInt) ---
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> discriminantProjections;
    auto discriminant = placeUse(
        proofs, copyMarker,
        MirPlace(innerCondTemp, innerCond.type, zc::mv(discriminantProjections), innerCond.type));
    if (discriminant == zc::none) return zc::none;
    zc::Vector<MirSwitchIntArm> arms;
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), innerBody});
    ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                zc::mv(arms), outerCont,
                                                innerLoopValue.sourceSpan.clone()));
  }

  // --- bb5: inner body (N acc Overwrites + inner update + inner temp recompute + Goto) ---
  ctx.beginBlock(scope);
  for (size_t k = 0; k < accCount; ++k) {
    const auto& aw = accWrites[k];
    zc::Vector<MirProjection> bwLeftProjections;
    auto bwLeftOperand = placeUse(proofs, copyMarker,
                                  MirPlace(accMirLocals[k], accLocals[k]->type,
                                           zc::mv(bwLeftProjections), accLocals[k]->type));
    if (bwLeftOperand == zc::none) return zc::none;
    zc::Maybe<MirOperand> bwRightOperand;
    if (aw.rhsIsLiteral) {
      bwRightOperand = MirOperand::constant(ZC_ASSERT_NONNULL(aw.rhsLit).type,
                                            ZC_ASSERT_NONNULL(aw.rhsLit).value.clone());
    } else {
      zc::Vector<MirProjection> bwRightProjections;
      auto bwRightPlace = placeUse(proofs, copyMarker,
                                   MirPlace(innerInitLocal, innerInitBinding.type,
                                            zc::mv(bwRightProjections), innerInitBinding.type));
      if (bwRightPlace == zc::none) return zc::none;
      bwRightOperand = zc::mv(ZC_ASSERT_NONNULL(bwRightPlace));
    }
    zc::Vector<MirProjection> bwOverwriteProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(accMirLocals[k], accLocals[k]->type, zc::mv(bwOverwriteProjections),
                 accLocals[k]->type),
        MirRvalue::arithmetic(aw.op, zc::mv(ZC_ASSERT_NONNULL(bwLeftOperand)),
                              zc::mv(ZC_ASSERT_NONNULL(bwRightOperand)), aw.binary->type),
        MirInitializationKind::Overwrite, aw.write->sourceSpan.clone()));
  }
  // A labeled break/continue targeting the outer loop skips the inner update
  // write and re-compare entirely.
  const bool innerBreakTargetsOuter = innerLoopValue.breakTargetsEnclosing;
  const bool innerContinueTargetsOuter = innerLoopValue.continueTargetsEnclosing;
  if (!innerBreakTargetsOuter && !innerContinueTargetsOuter) {
    // Inner update write: j = j + 1 (Overwrite).
    {
      zc::Vector<MirProjection> uwLeftProjections;
      auto uwLeftOperand =
          placeUse(proofs, copyMarker,
                   MirPlace(innerInitLocal, innerUpdateBinary.operandType,
                            zc::mv(uwLeftProjections), innerUpdateBinary.operandType));
      if (uwLeftOperand == zc::none) return zc::none;
      zc::Vector<MirProjection> uwOverwriteProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(innerInitLocal, innerInitBinding.type, zc::mv(uwOverwriteProjections),
                   innerInitBinding.type),
          MirRvalue::arithmetic(
              ZC_ASSERT_NONNULL(innerUpdateOp), zc::mv(ZC_ASSERT_NONNULL(uwLeftOperand)),
              MirOperand::constant(ZC_ASSERT_NONNULL(innerUpdateRhs).type,
                                   ZC_ASSERT_NONNULL(innerUpdateRhs).value.clone()),
              innerUpdateBinary.type),
          MirInitializationKind::Overwrite, innerUpdate.sourceSpan.clone()));
    }
    // Recompute inner condition: temp = j < 3 (Overwrite).
    {
      zc::Vector<MirProjection> condLeftProjections;
      auto condLeftOperand = placeUse(proofs, copyMarker,
                                      MirPlace(innerInitLocal, innerCond.operandType,
                                               zc::mv(condLeftProjections), innerCond.operandType));
      if (condLeftOperand == zc::none) return zc::none;
      zc::Vector<MirProjection> tempProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(innerCondTemp, innerCond.type, zc::mv(tempProjections), innerCond.type),
          MirRvalue::comparison(
              ZC_ASSERT_NONNULL(innerCmpOp), zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
              MirOperand::constant(ZC_ASSERT_NONNULL(innerCondRight).type,
                                   ZC_ASSERT_NONNULL(innerCondRight).value.clone()),
              innerCond.type),
          MirInitializationKind::Overwrite, innerCond.sourceSpan.clone()));
    }
  }
  {
    const MirBlockId innerBodyTerminatorTarget =
        innerBreakTargetsOuter ? exit : (innerContinueTargetsOuter ? outerCont : innerHeader);
    ctx.terminateBlock(
        MirTerminator::gotoTarget(innerBodyTerminatorTarget, innerLoopValue.sourceSpan.clone()));
  }

  // --- bb6: outer continuation (outer update + outer temp recompute + Goto bb2) ---
  ctx.beginBlock(scope);
  {
    // Outer update write: i = i + 1 (Overwrite).
    zc::Vector<MirProjection> uwLeftProjections;
    auto uwLeftOperand =
        placeUse(proofs, copyMarker,
                 MirPlace(outerInitLocal, outerUpdateBinary.operandType, zc::mv(uwLeftProjections),
                          outerUpdateBinary.operandType));
    if (uwLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> uwOverwriteProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(outerInitLocal, outerInitBinding.type, zc::mv(uwOverwriteProjections),
                 outerInitBinding.type),
        MirRvalue::arithmetic(ZC_ASSERT_NONNULL(outerUpdateOp),
                              zc::mv(ZC_ASSERT_NONNULL(uwLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(outerUpdateRhs).type,
                                                   ZC_ASSERT_NONNULL(outerUpdateRhs).value.clone()),
                              outerUpdateBinary.type),
        MirInitializationKind::Overwrite, outerUpdate.sourceSpan.clone()));
  }
  {
    // Recompute outer condition: temp = i < 3 (Overwrite).
    zc::Vector<MirProjection> condLeftProjections;
    auto condLeftOperand = placeUse(proofs, copyMarker,
                                    MirPlace(outerInitLocal, outerCond.operandType,
                                             zc::mv(condLeftProjections), outerCond.operandType));
    if (condLeftOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> tempProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(outerCondTemp, outerCond.type, zc::mv(tempProjections), outerCond.type),
        MirRvalue::comparison(ZC_ASSERT_NONNULL(outerCmpOp),
                              zc::mv(ZC_ASSERT_NONNULL(condLeftOperand)),
                              MirOperand::constant(ZC_ASSERT_NONNULL(outerCondRight).type,
                                                   ZC_ASSERT_NONNULL(outerCondRight).value.clone()),
                              outerCond.type),
        MirInitializationKind::Overwrite, outerCond.sourceSpan.clone()));
  }
  ctx.terminateBlock(MirTerminator::gotoTarget(outerHeader, outerLoopValue.sourceSpan.clone()));

  // --- bb7: exit (Initialize result from acc_0 copy + ReturnValue) ---
  ctx.beginBlock(scope);
  {
    zc::Vector<MirProjection> exitCopyProjections;
    auto exitCopyOperand = placeUse(proofs, copyMarker,
                                    MirPlace(accMirLocals[0], accLocals[0]->type,
                                             zc::mv(exitCopyProjections), accLocals[0]->type));
    if (exitCopyOperand == zc::none) return zc::none;
    zc::Vector<MirProjection> resultProjections;
    ctx.appendStatement(MirStatement::assign(
        MirPlace(resultLocal, declaration.resultType, zc::mv(resultProjections),
                 declaration.resultType),
        MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(exitCopyOperand))),
        MirInitializationKind::Initialize, ZC_ASSERT_NONNULL(returnRef).sourceSpan.clone()));
  }
  {
    zc::Vector<MirProjection> returnProjections;
    auto returnOperand = placeUse(proofs, copyMarker,
                                  MirPlace(resultLocal, declaration.resultType,
                                           zc::mv(returnProjections), declaration.resultType));
    if (returnOperand == zc::none) return zc::none;
    ctx.terminateBlock(
        MirTerminator::returnValue(zc::mv(ZC_ASSERT_NONNULL(returnOperand)),
                                   ZC_ASSERT_NONNULL(sourceReturn).sourceSpan.clone()));
  }

  ctx.popLoopContext();  // inner
  ctx.popLoopContext();  // outer

  MirFunction function = ctx.finish(declaration.definition, MirFunctionKind::Function,
                                    identity::DefinitionKind::Function, declaration.resultType,
                                    declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// For-loop with a literal return (`for (let i = ...) {} return <lit>;`).
zc::Maybe<RecursiveFunctionProduct> strategyForLoopReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 3 || lctx.hasUnsafeBlock) return zc::none;
  return buildForLoopReturn(lctx);
}

/// For-loop with N accumulator locals and a local-reference return.
zc::Maybe<RecursiveFunctionProduct> strategyForLoopAccumulatorReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 4 || lctx.hasUnsafeBlock) return zc::none;
  return buildForLoopAccumulatorReturn(lctx);
}

/// Nested for-loop accumulator return with N accumulator locals.
zc::Maybe<RecursiveFunctionProduct> strategyNestedForLoopAccumulatorReturn(
    const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 4 || lctx.hasUnsafeBlock) return zc::none;
  return buildNestedForLoopAccumulatorReturn(lctx);
}

/// Do-while loop-body-return body with a comparison condition.
zc::Maybe<RecursiveFunctionProduct> strategyDoWhileLoopBodyReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 3 || lctx.hasUnsafeBlock) return zc::none;
  return buildDoWhileLoopBodyReturn(lctx);
}

/// Mut-local loop-body-return body with a bare parameter condition.
zc::Maybe<RecursiveFunctionProduct> strategyLoopBodyReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 3 || lctx.hasUnsafeBlock) return zc::none;
  return buildLoopBodyReturn(lctx);
}

/// Mut-local loop-body-return body with a comparison condition.
zc::Maybe<RecursiveFunctionProduct> strategyComparisonLoopBodyReturn(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount != 3 || lctx.hasUnsafeBlock) return zc::none;
  return buildComparisonLoopBodyReturn(lctx);
}

/// Single user-local body with one or more overwrite writes.
zc::Maybe<RecursiveFunctionProduct> strategyLocalWrite(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 3 || lctx.hasUnsafeBlock) return zc::none;
  return buildLocalWriteReturn(lctx);
}

/// Sequential N-local body with N>=1 plain initializers.
zc::Maybe<RecursiveFunctionProduct> strategySequentialLocal(const LoweringContext& lctx) {
  if (!lctx.hasTrailingReturn) return zc::none;
  if (lctx.statementCount < 2 || lctx.hasUnsafeBlock) return zc::none;
  return buildSequentialLocalReturn(lctx);
}

/// Empty-body destructor: `deinit() { }`. One block with no statements and a
/// void Return terminator. The HIR verifier admits this shape only for the
/// Unit destructor body.
zc::Maybe<RecursiveFunctionProduct> strategyDestructorEmptyBody(const LoweringContext& lctx) {
  if (lctx.statementCount != 0 || !lctx.isDestructor) return zc::none;
  auto definition = lctx.identities.definition(lctx.declaration.definition);
  if (definition == zc::none) return zc::none;

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(lctx.declaration.sourceSpan.clone());
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;
  ctx.terminateBlock(MirTerminator::returnVoid(lctx.declaration.sourceSpan.clone()));

  MirFunction function = ctx.finish(
      lctx.declaration.definition, MirFunctionKind::Function, identity::DefinitionKind::Destructor,
      lctx.declaration.resultType, lctx.declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// Void-let-body destructor: `deinit() { let x: T = <lit>; ... }`. One block
/// with N user locals each StorageLive + Initialize from a scalar literal and
/// a void Return terminator. The dead locals are folded away by the LIR
/// builder.
zc::Maybe<RecursiveFunctionProduct> strategyDestructorVoidLetBody(const LoweringContext& lctx) {
  if (lctx.statementCount < 1 || !lctx.isDestructor || lctx.hasTrailingReturn) return zc::none;
  auto definition = lctx.identities.definition(lctx.declaration.definition);
  if (definition == zc::none) return zc::none;

  // Validate: every statement is a local binding with a scalar literal
  // initializer whose type matches the binding type.
  for (size_t i = 0; i < lctx.statementCount; ++i) {
    auto local = localFor(lctx.hirModule, lctx.block.statements[i]);
    if (local == zc::none) return zc::none;
    const auto& binding = ZC_ASSERT_NONNULL(local);
    if (binding.initializer == zc::none) return zc::none;
    auto literal = expressionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binding.initializer));
    if (literal == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(literal).type != binding.type) return zc::none;
  }

  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(lctx.declaration.sourceSpan.clone());
  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  for (size_t i = 0; i < lctx.statementCount; ++i) {
    auto local = localFor(lctx.hirModule, lctx.block.statements[i]);
    const auto& binding = ZC_ASSERT_NONNULL(local);
    auto literal = expressionFor(lctx.hirModule, ZC_ASSERT_NONNULL(binding.initializer));
    const auto& lit = ZC_ASSERT_NONNULL(literal);
    const MirLocalId mirLocal =
        ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan.clone());
    ctx.appendStatement(MirStatement::storageLive(mirLocal, binding.sourceSpan.clone()));
    zc::Vector<MirProjection> projections;
    ctx.appendStatement(
        MirStatement::assign(MirPlace(mirLocal, binding.type, zc::mv(projections), binding.type),
                             MirRvalue::use(MirOperand::constant(lit.type, lit.value.clone())),
                             MirInitializationKind::Initialize, lit.sourceSpan.clone()));
  }

  ctx.terminateBlock(MirTerminator::returnVoid(lctx.declaration.sourceSpan.clone()));

  MirFunction function = ctx.finish(
      lctx.declaration.definition, MirFunctionKind::Function, identity::DefinitionKind::Destructor,
      lctx.declaration.resultType, lctx.declaration.sourceSpan.clone());
  zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
  return RecursiveFunctionProduct{zc::mv(function), zc::mv(ownerKey)};
}

/// Ordered strategy table.  The first strategy that returns a product wins.
/// Ordering encodes the priority dependencies from the former dispatch
/// cascade: more specific shapes precede the catch-all sequential arm.
struct StrategyEntry {
  const char* name;
  StrategyFn fn;
};

static constexpr StrategyEntry kStrategyTable[] = {
    {"DestructorEmptyBody", strategyDestructorEmptyBody},
    {"DestructorVoidLetBody", strategyDestructorVoidLetBody},
    {"VoidWrite", strategyVoidWrite},
    {"LeadingLocalConditional", strategyLeadingLocalConditional},
    {"ChainedConditional", strategyChainedConditional},
    {"ConjunctiveConditional", strategyConjunctiveConditional},
    {"CallConditional", strategyCallConditional},
    {"MethodConditional", strategyMethodConditional},
    {"DynFieldAggregate", strategyDynFieldAggregate},
    {"Aggregate", strategyAggregate},
    {"Existential", strategyExistential},
    {"ScalarLiteral", strategyScalarLiteral},
    {"RawDereference", strategyRawDereference},
    {"ReceiverField", strategyReceiverField},
    {"ByValueParameterField", strategyByValueParameterField},
    {"ReceiverSelfCall", strategyReceiverSelfCall},
    {"ParameterReceiverCall", strategyParameterReceiverCall},
    {"ReceiverFieldBinary", strategyReceiverFieldBinary},
    {"MethodBinary", strategyMethodBinary},
    {"FreeBinary", strategyFreeBinary},
    {"ParameterReborrow", strategyParameterReborrow},
    {"LocalAliasReborrowReturn", strategyLocalAliasReborrowReturn},
    {"Parameter", strategyParameter},
    {"RawPointerWrite", strategyRawPointerWrite},
    {"ReceiverFieldWrite", strategyReceiverFieldWrite},
    {"VoidCallThenReceiverCall", strategyVoidCallThenReceiverCall},
    {"DynFieldAccess", strategyDynFieldAccess},
    {"ByValueAggregateCall", strategyByValueAggregateCall},
    {"ErasedAggregateCall", strategyErasedAggregateCall},
    {"DirectExistentialCall", strategyDirectExistentialCall},
    {"ClosureValueCall", strategyClosureValueCall},
    {"ScalarLocalCall", strategyScalarLocalCall},
    {"ErrorUnwrapCallReturn", strategyErrorUnwrapCallReturn},
    {"DirectCallInitializerReturn", strategyDirectCallInitializerReturn},
    {"CallThenLocalArithmetic", strategyCallThenLocalArithmetic},
    {"DirectCall", strategyDirectCall},
    {"ArrayIndexFold", strategyArrayIndexFold},
    {"ScalarLocal", strategyScalarLocal},
    {"PrimitiveUnary", strategyPrimitiveUnary},
    {"AggregateLocal", strategyAggregateLocal},
    {"LocalFieldBinary", strategyLocalFieldBinary},
    {"LocalBorrowReturn", strategyLocalBorrowReturn},
    {"ForLoopReturn", strategyForLoopReturn},
    {"NestedForLoopAccumulatorReturn", strategyNestedForLoopAccumulatorReturn},
    {"ForLoopAccumulatorReturn", strategyForLoopAccumulatorReturn},
    {"LoopBodyReturn", strategyLoopBodyReturn},
    {"ComparisonLoopBodyReturn", strategyComparisonLoopBodyReturn},
    {"DoWhileLoopBodyReturn", strategyDoWhileLoopBodyReturn},
    {"LocalFieldProjection", strategyLocalFieldProjection},
    {"LocalWrite", strategyLocalWrite},
    {"SequentialLocal", strategySequentialLocal},
};

}  // namespace

zc::Maybe<RecursiveFunctionProduct> tryBuildRecursiveFunction(
    const hir::HirFunctionDeclaration& declaration, const hir::HirBlockStatement& block,
    const hir::VerifiedHirModule& hirModule, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes, checker::marker::MarkerProofEngine& proofs,
    identity::DefId copyMarker) {
  // Try the RFC 0048 Phase 3 recursive builder first. It walks the HIR tree
  // structurally and returns none for constructs it cannot yet lower.
  auto recursive = buildRecursiveFunction(hirModule, declaration, identities, proofs,
                                          zc::Maybe<identity::DefId>(copyMarker));
  if (recursive != zc::none) {
    auto definition = identities.definition(declaration.definition);
    if (definition != zc::none) {
      zc::Array<uint8_t> ownerKey = ZC_ASSERT_NONNULL(definition).key().encode();
      return RecursiveFunctionProduct{zc::mv(ZC_ASSERT_NONNULL(recursive)), zc::mv(ownerKey)};
    }
  }
  // Fall back to the shape strategy table.
  const LoweringContext lctx(declaration, block, hirModule, identities, semanticTypes, proofs,
                             copyMarker);
  for (const auto& entry : kStrategyTable) {
    auto product = entry.fn(lctx);
    if (product != zc::none) return product;
  }
  return zc::none;
  return zc::none;
}

}  // namespace zomlang::compiler::mir
