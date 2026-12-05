// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-builder.h"

#include "compiler/checker/body/marker-proof.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/mir/build/mir-builder.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir {

using hir::HirNodeId;
using hir::HirNodeKind;
using hir::VerifiedHirModule;

namespace {

/// Resolves a place use to a copy or move operand from the Copy marker proof.
/// Duplicated from mir-builder.cc (anonymous namespace) for the recursive builder.
zc::Maybe<MirOperand> placeUse(checker::marker::MarkerProofEngine& proofs,
                               identity::DefId copyMarker, MirPlace&& place) {
  auto result = proofs.prove(copyMarker, place.resultType());
  if (result.is<checker::marker::MarkerProofPositive>()) { return MirOperand::copy(zc::mv(place)); }
  if (result.is<checker::marker::MarkerProofNegative>() ||
      result.is<checker::marker::MarkerProofUnsatisfied>()) {
    return MirOperand::move(zc::mv(place));
  }
  return zc::none;
}

/// Finds the source index of the parameter matching a parameter-reference key.
/// Duplicated from mir-builder.cc (anonymous namespace) for the recursive builder.
zc::Maybe<size_t> parameterIndexFor(const hir::HirFunctionDeclaration& declaration,
                                    const identity::CallableParameterKey& parameter) {
  for (size_t i = 0; i < declaration.parameters.size(); ++i) {
    if (declaration.parameters[i].key == parameter) return i;
  }
  return zc::none;
}

/// Lowers a scalar literal expression to a constant operand.
zc::Maybe<MirOperand> lowerScalarLiteral(const hir::HirScalarLiteralExpression& literal,
                                         identity::SemanticTypeId resultType) {
  return MirOperand::constant(resultType, literal.value.clone());
}

/// Lowers a parameter reference to a copy/move place-use operand. The flat
/// lowerer reads the parameter itself and emits no projection: a projected
/// read (`unsafe { *ptr }`) pools a parameter reference whose HIR type is the
/// pointer type while the use site expects the pointee type, so the expected
/// type comparison declines it and the dedicated raw-deref strategy emits the
/// Dereference projection.
zc::Maybe<MirOperand> lowerParameterReference(const hir::HirParameterReferenceExpression& paramRef,
                                              const hir::HirFunctionDeclaration& declaration,
                                              bool isMethod, identity::SemanticTypeId expectedType,
                                              checker::marker::MarkerProofEngine& proofs,
                                              identity::DefId copyMarker) {
  auto paramIndex = parameterIndexFor(declaration, paramRef.parameter);
  if (paramIndex == zc::none) return zc::none;
  if (paramRef.type != expectedType) return zc::none;
  const uint32_t localOrdinal =
      static_cast<uint32_t>(ZC_ASSERT_NONNULL(paramIndex) + 1 + (isMethod ? 1 : 0));
  auto localId = MirLocalId::fromOrdinal(localOrdinal);
  if (localId == zc::none) return zc::none;
  zc::Vector<MirProjection> projections;
  return placeUse(
      proofs, copyMarker,
      MirPlace(ZC_ASSERT_NONNULL(localId), paramRef.type, zc::mv(projections), paramRef.type));
}

/// Lowers a local reference to a copy/move place-use operand. The flat lowerer
/// reads the declared local itself; a projected read carries a different HIR
/// type and is rejected through the expected use-site type so a dedicated
/// projection strategy lowers it.
zc::Maybe<MirOperand> lowerLocalReference(const hir::HirLocalReferenceExpression& localRef,
                                          MirLocalId localId, identity::SemanticTypeId expectedType,
                                          checker::marker::MarkerProofEngine& proofs,
                                          identity::DefId copyMarker) {
  if (localRef.type != expectedType) return zc::none;
  zc::Vector<MirProjection> projections;
  return placeUse(proofs, copyMarker,
                  MirPlace(localId, localRef.type, zc::mv(projections), localRef.type));
}

/// Maps a primitive operation to its MIR relational operator.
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

/// Maps a primitive operation to its Built MIR arithmetic operator. The
/// arithmetic and bitwise operators of same-typed scalars are lowerable, as
/// are the two logical short-circuit operators (they lower to bitwise
/// And/Or because the admitted slice accepts only side-effect-free operands).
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
    case checker::PrimitiveOperation::LogicalAnd:
      return MirArithmeticOperator::BitAnd;
    case checker::PrimitiveOperation::LogicalOr:
      return MirArithmeticOperator::BitOr;
    default:
      return zc::none;
  }
}

}  // namespace

zc::Maybe<MirFunction> buildRecursiveFunction(const VerifiedHirModule& hirModule,
                                              const hir::HirFunctionDeclaration& declaration,
                                              const checker::CheckerIdentityAuthority& identities,
                                              checker::marker::MarkerProofEngine& proofs,
                                              zc::Maybe<identity::DefId> copyMarker) {
  // The recursive builder walks the HIR tree structurally: function -> block
  // -> statements -> expressions. It handles:
  //   - Scalar literal return: fn f() -> T { return <literal>; }
  //   - Parameter reference return: fn f(p: T) -> T { return p; }
  //   - Local reference return: fn f() -> T { let x = <literal>; return x; }
  //   - Scalar local writes: a binding with or without an initializer followed
  //     by one or more plain writes whose value is a scalar literal or a
  //     parameter copy (`mut v: T; v = <literal/param>; ...; return v;`). The
  //     HIR write kind (Initialize/Overwrite) is transferred verbatim.
  // More families are added incrementally, each gated on corpus parity.
  //
  // Find the body block.
  const auto blockRecord = hirModule.blocks(declaration.body);
  if (blockRecord == zc::none) return zc::none;
  const auto& block = ZC_ASSERT_NONNULL(blockRecord);
  if (block.statements.size() == 0) return zc::none;
  // This builder walks statements structurally and does not model unsafe
  // operations such as a raw-pointer dereference: `return unsafe { *ptr };`
  // belongs to a shape strategy that emits the dereference projection. A
  // benign unsafe block wrapping only the trailing scalar return
  // (`...; return unsafe { local };`) is supported: the block contains no
  // modeled unsafe operation, and this builder emits the child-scope
  // Enter/Exit boundaries around the return read below. Any other use keeps
  // failing closed because the structural walk rejects the unmodeled
  // expression before this point.
  detail::MirFnCtx ctx;
  const MirSourceScopeId scope = ctx.pushRootScope(declaration.sourceSpan);

  // Declare receiver first (if method), then parameter locals. This matches
  // the shape strategy table's allocation order for byte-parity.
  const bool isMethod = declaration.receiver != zc::none;
  ZC_IF_SOME(receiver, declaration.receiver) {
    ctx.declareLocal(MirLocalKind::Parameter, receiver.type, scope, receiver.sourceSpan);
  }
  for (const auto& param : declaration.parameters) {
    ctx.declareLocal(MirLocalKind::Parameter, param.type, scope, param.sourceSpan);
  }

  const MirBlockId entry = ctx.beginBlock(scope);
  (void)entry;

  // Index user locals as their declarations are lowered.
  zc::HashMap<uint32_t, MirLocalId> userLocals;
  // Set when a LocalBinding's initializer is a task node. The terminator
  // initializes the handle/answer local on its normal edge, so no assign is
  // emitted for the binding; the pending task is consumed by the trailing
  // Return, which splits the block and emits the terminator first.
  struct PendingTask final {
    enum class Kind { Spawn, Join } kind;
    HirNodeId taskNode;
    MirLocalId destination;
    identity::SemanticTypeId destinationType;
  };
  zc::Vector<PendingTask> pendingTasks;
  bool sawReturn = false;
  // True when a leading plain local write precedes the return. The flat
  // binary-return arm is admitted only over such a body: a write-plus-binary
  // shape has no dedicated strategy. A binding-only or parameter binary
  // return keeps its existing dedicated lowering (which models a
  // FunctionResult slot), so this walker declines it and never diverts that
  // byte-tested path.
  bool sawLeadingWrite = false;
  const auto findUserLocal = [&](hir::HirLocalId id) -> zc::Maybe<MirLocalId> {
    ZC_IF_SOME(local, userLocals.find(id.ordinal())) { return local; }
    return zc::none;
  };

  // Walk statements in source order. The last statement must be a Return.
  for (size_t i = 0; i < block.statements.size(); ++i) {
    const HirNodeId stmtNode = block.statements[i];
    zc::Maybe<HirNodeKind> stmtKind = hirModule.lookupHirNodeKind(stmtNode);
    if (stmtKind == zc::none) { return zc::none; }

    if (ZC_ASSERT_NONNULL(stmtKind) == HirNodeKind::LocalBinding) {
      // Local binding: declare a UserLocal and emit StorageLive. When the
      // binding has an initializer, lower it into the local; an
      // initializer-less binding waits for its later Initialize write.
      const auto bindingRecord = hirModule.locals(stmtNode);
      if (bindingRecord == zc::none) return zc::none;
      const auto& binding = ZC_ASSERT_NONNULL(bindingRecord);

      const MirLocalId userLocal =
          ctx.declareLocal(MirLocalKind::UserLocal, binding.type, scope, binding.sourceSpan);
      userLocals.insert(binding.local.ordinal(), userLocal);

      ctx.appendStatement(MirStatement::storageLive(userLocal, binding.sourceSpan));

      if (binding.initializer == zc::none) {
        // The array-fold strategy handles bindings whose source initializer
        // was entirely folded away before HIR.
        if (binding.initializerSpan != zc::none) return zc::none;
        continue;
      }

      // Lower the initializer expression.
      const HirNodeId initNode = ZC_ASSERT_NONNULL(binding.initializer);
      zc::Maybe<HirNodeKind> initKind = hirModule.lookupHirNodeKind(initNode);
      if (initKind == zc::none) return zc::none;

      // Task initializers are not assignments: the task terminator writes the
      // handle/answer destination on its normal edge. Queue each one for the
      // trailing Return, which splits the block and emits the terminators in
      // source order, and emit only StorageLive here.
      if (ZC_ASSERT_NONNULL(initKind) == HirNodeKind::TaskSpawn) {
        if (hirModule.taskSpawns(initNode) == zc::none) return zc::none;
        pendingTasks.add(PendingTask{PendingTask::Kind::Spawn, initNode, userLocal, binding.type});
        continue;
      }
      if (ZC_ASSERT_NONNULL(initKind) == HirNodeKind::TaskJoin) {
        if (hirModule.taskJoins(initNode) == zc::none) return zc::none;
        pendingTasks.add(PendingTask{PendingTask::Kind::Join, initNode, userLocal, binding.type});
        continue;
      }

      zc::Maybe<MirOperand> initOperand;
      ir::CompactSpan initSpan = binding.sourceSpan;
      if (ZC_ASSERT_NONNULL(initKind) == HirNodeKind::ScalarLiteral) {
        const auto literal = hirModule.expressions(initNode);
        if (literal == zc::none) return zc::none;
        initOperand = lowerScalarLiteral(ZC_ASSERT_NONNULL(literal), binding.type);
        if (initOperand == zc::none) return zc::none;
        initSpan = ZC_ASSERT_NONNULL(literal).sourceSpan;
      } else if (ZC_ASSERT_NONNULL(initKind) == HirNodeKind::ParameterReference) {
        // A binding that copies a parameter (`let t = i;`).
        if (copyMarker == zc::none) return zc::none;
        const auto paramRef = hirModule.parameterReferences(initNode);
        if (paramRef == zc::none) return zc::none;
        initOperand = lowerParameterReference(ZC_ASSERT_NONNULL(paramRef), declaration, isMethod,
                                              binding.type, proofs, ZC_ASSERT_NONNULL(copyMarker));
        if (initOperand == zc::none) return zc::none;
        initSpan = ZC_ASSERT_NONNULL(paramRef).sourceSpan;
      } else if (ZC_ASSERT_NONNULL(initKind) == HirNodeKind::LocalReference) {
        // A binding that copies an earlier user local (`let t = u;`).
        if (copyMarker == zc::none) return zc::none;
        const auto localRef = hirModule.localReferences(initNode);
        if (localRef == zc::none) return zc::none;
        auto source = findUserLocal(ZC_ASSERT_NONNULL(localRef).local);
        if (source == zc::none) return zc::none;
        initOperand = lowerLocalReference(ZC_ASSERT_NONNULL(localRef), ZC_ASSERT_NONNULL(source),
                                          binding.type, proofs, ZC_ASSERT_NONNULL(copyMarker));
        if (initOperand == zc::none) return zc::none;
        initSpan = ZC_ASSERT_NONNULL(localRef).sourceSpan;
      } else {
        return zc::none;
      }

      zc::Vector<MirProjection> destProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(userLocal, binding.type, zc::mv(destProjections), binding.type),
          MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(initOperand))), MirInitializationKind::Initialize,
          zc::mv(initSpan)));
    } else if (ZC_ASSERT_NONNULL(stmtKind) == HirNodeKind::LocalWrite) {
      // Plain scalar write to a user local: `v = <literal>` or `v = p`. The
      // HIR verifier already bounded the shape (no field projection, scalar
      // value, target is a declared local); the Initialize/Overwrite kind is
      // transferred verbatim.
      const auto writeRecord = hirModule.localWrites(stmtNode);
      if (writeRecord == zc::none) return zc::none;
      const auto& write = ZC_ASSERT_NONNULL(writeRecord);
      if (write.field != zc::none) return zc::none;
      sawLeadingWrite = true;
      auto target = findUserLocal(write.local);
      if (target == zc::none) return zc::none;

      zc::Maybe<HirNodeKind> valueKind = hirModule.lookupHirNodeKind(write.value);
      if (valueKind == zc::none) return zc::none;

      zc::Maybe<MirOperand> writeOperand;
      if (ZC_ASSERT_NONNULL(valueKind) == HirNodeKind::ScalarLiteral) {
        const auto literal = hirModule.expressions(write.value);
        if (literal == zc::none) return zc::none;
        writeOperand = lowerScalarLiteral(ZC_ASSERT_NONNULL(literal), write.type);
      } else if (ZC_ASSERT_NONNULL(valueKind) == HirNodeKind::ParameterReference) {
        if (copyMarker == zc::none) return zc::none;
        const auto paramRef = hirModule.parameterReferences(write.value);
        if (paramRef == zc::none) return zc::none;
        writeOperand = lowerParameterReference(ZC_ASSERT_NONNULL(paramRef), declaration, isMethod,
                                               write.type, proofs, ZC_ASSERT_NONNULL(copyMarker));
      } else if (ZC_ASSERT_NONNULL(valueKind) == HirNodeKind::LocalReference) {
        if (copyMarker == zc::none) return zc::none;
        const auto localRef = hirModule.localReferences(write.value);
        if (localRef == zc::none) return zc::none;
        auto source = findUserLocal(ZC_ASSERT_NONNULL(localRef).local);
        if (source == zc::none) return zc::none;
        writeOperand = lowerLocalReference(ZC_ASSERT_NONNULL(localRef), ZC_ASSERT_NONNULL(source),
                                           write.type, proofs, ZC_ASSERT_NONNULL(copyMarker));
      } else {
        return zc::none;
      }
      if (writeOperand == zc::none) return zc::none;

      const MirInitializationKind initialization = write.kind == hir::HirLocalWriteKind::Initialize
                                                       ? MirInitializationKind::Initialize
                                                       : MirInitializationKind::Overwrite;
      zc::Vector<MirProjection> writeProjections;
      ctx.appendStatement(MirStatement::assign(
          MirPlace(ZC_ASSERT_NONNULL(target), write.type, zc::mv(writeProjections), write.type),
          MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(writeOperand))), initialization,
          write.sourceSpan));
    } else if (ZC_ASSERT_NONNULL(stmtKind) == HirNodeKind::ConditionalLocalWrite) {
      // Definite-assignment diamond: `if (c) { v = a; } else { v = b; }`. The
      // StorageLive for the target was already emitted by the preceding
      // LocalBinding arm in the (open) entry block. Evaluate the condition into
      // a discriminant, terminate the entry with a SwitchInt, lower each arm to
      // a per-path Initialize of the same user local followed by a Goto, then
      // open the join block so the trailing Return statement terminates it.
      const auto diamondRecord = hirModule.conditionalLocalWrites(stmtNode);
      if (diamondRecord == zc::none) return zc::none;
      const auto& diamond = ZC_ASSERT_NONNULL(diamondRecord);
      const bool thenPresent = diamond.thenWrite != HirNodeId{};
      const bool elsePresent = diamond.elseWrite != HirNodeId{};
      if (!thenPresent && !elsePresent) return zc::none;
      const auto thenWriteRecord =
          thenPresent ? hirModule.localWrites(diamond.thenWrite) : zc::none;
      const auto elseWriteRecord =
          elsePresent ? hirModule.localWrites(diamond.elseWrite) : zc::none;
      if ((thenPresent && thenWriteRecord == zc::none) ||
          (elsePresent && elseWriteRecord == zc::none)) {
        return zc::none;
      }
      // Both arms write the same local with the same kind: per-path Initialize
      // when the binding is late-initialized, per-path Overwrite when it already
      // holds a value.
      if ((thenPresent && ZC_ASSERT_NONNULL(thenWriteRecord).field != zc::none) ||
          (elsePresent && ZC_ASSERT_NONNULL(elseWriteRecord).field != zc::none)) {
        return zc::none;
      }
      zc::Maybe<hir::HirLocalWriteKind> writeKind;
      if (thenPresent) writeKind = ZC_ASSERT_NONNULL(thenWriteRecord).kind;
      if (elsePresent) {
        if (writeKind != zc::none &&
            ZC_ASSERT_NONNULL(writeKind) != ZC_ASSERT_NONNULL(elseWriteRecord).kind) {
          return zc::none;
        }
        writeKind = ZC_ASSERT_NONNULL(elseWriteRecord).kind;
      }
      if (writeKind == zc::none) return zc::none;
      // Both present arms target the same user local.
      if (thenPresent && elsePresent &&
          ZC_ASSERT_NONNULL(thenWriteRecord).local != ZC_ASSERT_NONNULL(elseWriteRecord).local) {
        return zc::none;
      }
      const auto targetHirLocal = thenPresent ? ZC_ASSERT_NONNULL(thenWriteRecord).local
                                              : ZC_ASSERT_NONNULL(elseWriteRecord).local;
      const auto armType = thenPresent ? ZC_ASSERT_NONNULL(thenWriteRecord).type
                                       : ZC_ASSERT_NONNULL(elseWriteRecord).type;
      auto target = findUserLocal(targetHirLocal);
      if (target == zc::none) return zc::none;

      // Lower one scalar arm value (literal or parameter copy) to a use rvalue.
      auto armRvalue = [&](HirNodeId valueNode,
                           identity::SemanticTypeId valueType) -> zc::Maybe<MirRvalue> {
        auto valueKind = hirModule.lookupHirNodeKind(valueNode);
        if (valueKind == zc::none) return zc::none;
        zc::Maybe<MirOperand> operand;
        if (ZC_ASSERT_NONNULL(valueKind) == HirNodeKind::ScalarLiteral) {
          const auto literal = hirModule.expressions(valueNode);
          if (literal == zc::none) return zc::none;
          operand = lowerScalarLiteral(ZC_ASSERT_NONNULL(literal), valueType);
        } else if (ZC_ASSERT_NONNULL(valueKind) == HirNodeKind::ParameterReference) {
          if (copyMarker == zc::none) return zc::none;
          const auto paramRef = hirModule.parameterReferences(valueNode);
          if (paramRef == zc::none) return zc::none;
          operand = lowerParameterReference(ZC_ASSERT_NONNULL(paramRef), declaration, isMethod,
                                            valueType, proofs, ZC_ASSERT_NONNULL(copyMarker));
        } else {
          return zc::none;
        }
        if (operand == zc::none) return zc::none;
        return MirRvalue::use(zc::mv(ZC_ASSERT_NONNULL(operand)));
      };
      zc::Maybe<MirRvalue> thenRvalue;
      zc::Maybe<MirRvalue> elseRvalue;
      if (thenPresent)
        thenRvalue = armRvalue(ZC_ASSERT_NONNULL(thenWriteRecord).value,
                               ZC_ASSERT_NONNULL(thenWriteRecord).type);
      if (elsePresent)
        elseRvalue = armRvalue(ZC_ASSERT_NONNULL(elseWriteRecord).value,
                               ZC_ASSERT_NONNULL(elseWriteRecord).type);
      if ((thenPresent && thenRvalue == zc::none) || (elsePresent && elseRvalue == zc::none)) {
        return zc::none;
      }

      // Build the bool discriminant operand in the open entry block.
      zc::Maybe<HirNodeKind> conditionKind = hirModule.lookupHirNodeKind(diamond.condition);
      if (conditionKind == zc::none) return zc::none;
      zc::Maybe<MirOperand> discriminant;
      if (ZC_ASSERT_NONNULL(conditionKind) == HirNodeKind::ParameterReference) {
        if (copyMarker == zc::none) return zc::none;
        const auto paramRef = hirModule.parameterReferences(diamond.condition);
        if (paramRef == zc::none) return zc::none;
        // The condition reads a pooled bare bool parameter directly as the
        // SwitchInt discriminant; the trailing unsafe block wraps the return,
        // never this condition, so the pooled reference carries the read type
        // itself and the use site accepts the reference's own type.
        discriminant = lowerParameterReference(ZC_ASSERT_NONNULL(paramRef), declaration, isMethod,
                                               ZC_ASSERT_NONNULL(paramRef).type, proofs,
                                               ZC_ASSERT_NONNULL(copyMarker));
      } else if (ZC_ASSERT_NONNULL(conditionKind) == HirNodeKind::PrimitiveBinary) {
        const auto comparisonRecord = hirModule.primitiveBinaryOperations(diamond.condition);
        if (comparisonRecord == zc::none) return zc::none;
        const auto& comparison = ZC_ASSERT_NONNULL(comparisonRecord);
        auto operation = comparisonOperatorFor(comparison.operation);
        if (operation == zc::none) return zc::none;
        auto leftOperand = [&] {
          const auto leftLiteral = hirModule.expressions(comparison.left);
          if (leftLiteral != zc::none)
            return lowerScalarLiteral(ZC_ASSERT_NONNULL(leftLiteral), comparison.operandType);
          const auto leftParam = hirModule.parameterReferences(comparison.left);
          if (leftParam != zc::none && copyMarker != zc::none)
            return lowerParameterReference(ZC_ASSERT_NONNULL(leftParam), declaration, isMethod,
                                           comparison.operandType, proofs,
                                           ZC_ASSERT_NONNULL(copyMarker));
          // A condition leaf may read the diamond's own target local
          // (`if (s < 20)`), which the arm writes.
          const auto leftLocal = hirModule.localReferences(comparison.left);
          if (leftLocal == zc::none || copyMarker == zc::none)
            return zc::Maybe<MirOperand>{zc::none};
          return lowerLocalReference(ZC_ASSERT_NONNULL(leftLocal), ZC_ASSERT_NONNULL(target),
                                     comparison.operandType, proofs, ZC_ASSERT_NONNULL(copyMarker));
        }();
        auto rightOperand = [&] {
          const auto rightLiteral = hirModule.expressions(comparison.right);
          if (rightLiteral != zc::none)
            return lowerScalarLiteral(ZC_ASSERT_NONNULL(rightLiteral), comparison.operandType);
          const auto rightParam = hirModule.parameterReferences(comparison.right);
          if (rightParam != zc::none && copyMarker != zc::none)
            return lowerParameterReference(ZC_ASSERT_NONNULL(rightParam), declaration, isMethod,
                                           comparison.operandType, proofs,
                                           ZC_ASSERT_NONNULL(copyMarker));
          const auto rightLocal = hirModule.localReferences(comparison.right);
          if (rightLocal == zc::none || copyMarker == zc::none)
            return zc::Maybe<MirOperand>{zc::none};
          return lowerLocalReference(ZC_ASSERT_NONNULL(rightLocal), ZC_ASSERT_NONNULL(target),
                                     comparison.operandType, proofs, ZC_ASSERT_NONNULL(copyMarker));
        }();
        if (leftOperand == zc::none || rightOperand == zc::none) return zc::none;
        const MirLocalId conditionTemp = ctx.declareLocal(MirLocalKind::Temporary, comparison.type,
                                                          scope, comparison.sourceSpan);
        ctx.appendStatement(MirStatement::storageLive(conditionTemp, comparison.sourceSpan));
        zc::Vector<MirProjection> tempProjections;
        ctx.appendStatement(MirStatement::assign(
            MirPlace(conditionTemp, comparison.type, zc::mv(tempProjections), comparison.type),
            MirRvalue::comparison(ZC_ASSERT_NONNULL(operation),
                                  zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                  zc::mv(ZC_ASSERT_NONNULL(rightOperand)), comparison.type),
            MirInitializationKind::Initialize, comparison.sourceSpan));
        if (copyMarker == zc::none) return zc::none;
        zc::Vector<MirProjection> discriminantProjections;
        discriminant = placeUse(proofs, ZC_ASSERT_NONNULL(copyMarker),
                                MirPlace(conditionTemp, comparison.type,
                                         zc::mv(discriminantProjections), comparison.type));
      } else {
        return zc::none;
      }
      if (discriminant == zc::none) return zc::none;

      const MirBlockId thenBlock = ctx.peekBlockIdAt(0);
      const MirBlockId elseBlock = ctx.peekBlockIdAt(1);
      const MirBlockId joinBlock = ctx.peekBlockIdAt(2);
      zc::Vector<MirSwitchIntArm> switchArms;
      switchArms.add(
          MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), thenBlock});
      switchArms.add(
          MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), elseBlock});
      ctx.terminateBlock(MirTerminator::switchInt(zc::mv(ZC_ASSERT_NONNULL(discriminant)),
                                                  zc::mv(switchArms), elseBlock,
                                                  diamond.sourceSpan));

      const auto emitArmBlock =
          [&](const zc::Maybe<const hir::HirLocalWriteStatement&>& writeRecord,
              zc::Maybe<MirRvalue> rvalue) {
            (void)ctx.beginBlock(scope);
            ZC_IF_SOME(write, writeRecord) {
              zc::Vector<MirProjection> projections;
              ctx.appendStatement(MirStatement::assign(
                  MirPlace(ZC_ASSERT_NONNULL(target), armType, zc::mv(projections), armType),
                  zc::mv(ZC_ASSERT_NONNULL(rvalue)),
                  ZC_ASSERT_NONNULL(writeKind) == hir::HirLocalWriteKind::Overwrite
                      ? MirInitializationKind::Overwrite
                      : MirInitializationKind::Initialize,
                  write.sourceSpan));
              ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, write.sourceSpan));
            } else {
              // Missing arm: the target stays uninitialized on this path. The
              // block only joins; the ownership rail reports ZOM4093 at the read.
              ctx.terminateBlock(MirTerminator::gotoTarget(joinBlock, diamond.sourceSpan));
            }
          };
      emitArmBlock(thenWriteRecord, zc::mv(thenRvalue));
      emitArmBlock(elseWriteRecord, zc::mv(elseRvalue));

      // Open the join block; the trailing Return statement terminates it.
      (void)ctx.beginBlock(scope);
    } else if (ZC_ASSERT_NONNULL(stmtKind) == HirNodeKind::Return) {
      // Return statement: lower the return value expression and emit a Return
      // terminator. This must be the last statement.
      if (i != block.statements.size() - 1) return zc::none;
      const auto returnStmtRecord = hirModule.returns(stmtNode);
      if (returnStmtRecord == zc::none) return zc::none;
      const auto& returnStmt = ZC_ASSERT_NONNULL(returnStmtRecord);

      // Each queued task initializer splits the CFG: the current block ends in
      // the task terminator, which writes the destination on its normal edge,
      // and the continuation block is opened for the next terminator or the
      // trailing Return. A spawn-join caller therefore becomes a three-block
      // CFG (spawn, join, return); a single-task body stays two blocks.
      for (size_t taskIndex = 0; taskIndex < pendingTasks.size(); ++taskIndex) {
        const auto& task = pendingTasks[taskIndex];
        const MirBlockId continuation = ctx.peekBlockIdAt(0);
        zc::Vector<MirProjection> destinationProjections;
        MirPlace destination(task.destination, task.destinationType, zc::mv(destinationProjections),
                             task.destinationType);
        if (task.kind == PendingTask::Kind::Spawn) {
          const auto spawnRecord = hirModule.taskSpawns(task.taskNode);
          if (spawnRecord == zc::none) return zc::none;
          const auto& spawn = ZC_ASSERT_NONNULL(spawnRecord);
          // The i64 spawn argument is a parameter reference, an owner-local
          // reference (a Copy/Move place-use), or a scalar literal constant.
          // The LIR task-spawn slice admits every place form; a projected or
          // otherwise unsupported place fails closed through the lowerer
          // returning none.
          zc::Maybe<MirOperand> argumentOperand;
          const auto paramArgument = hirModule.parameterReferences(spawn.argument);
          const auto localArgument = hirModule.localReferences(spawn.argument);
          if (paramArgument != zc::none) {
            if (copyMarker == zc::none) { return zc::none; }
            argumentOperand = lowerParameterReference(
                ZC_ASSERT_NONNULL(paramArgument), declaration, isMethod,
                ZC_ASSERT_NONNULL(paramArgument).type, proofs, ZC_ASSERT_NONNULL(copyMarker));
          } else if (localArgument != zc::none) {
            if (copyMarker == zc::none) { return zc::none; }
            auto sourceLocal = findUserLocal(ZC_ASSERT_NONNULL(localArgument).local);
            if (sourceLocal == zc::none) { return zc::none; }
            argumentOperand = lowerLocalReference(
                ZC_ASSERT_NONNULL(localArgument), ZC_ASSERT_NONNULL(sourceLocal),
                ZC_ASSERT_NONNULL(localArgument).type, proofs, ZC_ASSERT_NONNULL(copyMarker));
          } else {
            const auto argument = hirModule.expressions(spawn.argument);
            if (argument == zc::none) { return zc::none; }
            argumentOperand =
                lowerScalarLiteral(ZC_ASSERT_NONNULL(argument), ZC_ASSERT_NONNULL(argument).type);
          }
          if (argumentOperand == zc::none) { return zc::none; }
          ctx.terminateBlock(
              MirTerminator::taskSpawn(MirCallableIdentity::source(spawn.entryCallee),
                                       zc::mv(ZC_ASSERT_NONNULL(argumentOperand)),
                                       zc::mv(destination), continuation, spawn.sourceSpan));
        } else {
          const auto joinRecord = hirModule.taskJoins(task.taskNode);
          if (joinRecord == zc::none) return zc::none;
          const auto& join = ZC_ASSERT_NONNULL(joinRecord);
          // The handle is either a function parameter (the standalone
          // __zom_task_join shape) or an owner local (the combined spawn-join
          // shape). The Move operand is the single Linear consumption of the
          // handle, so an owner local is consumed by value rather than copied.
          const auto paramRef = hirModule.parameterReferences(join.handle);
          const auto handleLocalRef = hirModule.localReferences(join.handle);
          zc::Maybe<MirLocalId> handleLocal;
          identity::SemanticTypeId handleType = join.resultType;
          if (paramRef != zc::none) {
            auto paramIndex = parameterIndexFor(declaration, ZC_ASSERT_NONNULL(paramRef).parameter);
            if (paramIndex == zc::none) { return zc::none; }
            const uint32_t handleOrdinal =
                static_cast<uint32_t>(ZC_ASSERT_NONNULL(paramIndex) + 1 + (isMethod ? 1 : 0));
            handleLocal = MirLocalId::fromOrdinal(handleOrdinal);
            handleType = ZC_ASSERT_NONNULL(paramRef).type;
          } else if (handleLocalRef != zc::none) {
            handleLocal = findUserLocal(ZC_ASSERT_NONNULL(handleLocalRef).local);
            handleType = ZC_ASSERT_NONNULL(handleLocalRef).type;
          }
          if (handleLocal == zc::none) { return zc::none; }
          zc::Vector<MirProjection> handleProjections;
          MirOperand handle = MirOperand::move(MirPlace(ZC_ASSERT_NONNULL(handleLocal), handleType,
                                                        zc::mv(handleProjections), handleType));
          ctx.terminateBlock(MirTerminator::taskJoin(zc::mv(handle), zc::mv(destination),
                                                     continuation, join.sourceSpan));
        }
        (void)ctx.beginBlock(scope);
      }
      pendingTasks.clear();

      const HirNodeId valueNode = returnStmt.value;
      zc::Maybe<HirNodeKind> valueKind = hirModule.lookupHirNodeKind(valueNode);
      if (valueKind == zc::none) return zc::none;

      MirOperand returnOperand = MirOperand::constant(
          declaration.resultType, checker::checked::CanonicalConstValue::unit());
      bool handled = false;

      switch (ZC_ASSERT_NONNULL(valueKind)) {
        case HirNodeKind::ScalarLiteral: {
          const auto literal = hirModule.expressions(valueNode);
          if (literal == zc::none) return zc::none;
          auto operand = lowerScalarLiteral(ZC_ASSERT_NONNULL(literal), declaration.resultType);
          if (operand == zc::none) return zc::none;
          returnOperand = zc::mv(ZC_ASSERT_NONNULL(operand));
          handled = true;
          break;
        }
        case HirNodeKind::ParameterReference: {
          if (copyMarker == zc::none) return zc::none;
          const auto paramRef = hirModule.parameterReferences(valueNode);
          if (paramRef == zc::none) return zc::none;
          // A projected read (the raw-pointer dereference `return unsafe
          // { *ptr }`) pools a parameter reference whose type is the pointer,
          // not the result type. lowerParameterReference declines it so the
          // dedicated dereference strategy emits the projection.
          auto operand = lowerParameterReference(ZC_ASSERT_NONNULL(paramRef), declaration, isMethod,
                                                 declaration.resultType, proofs,
                                                 ZC_ASSERT_NONNULL(copyMarker));
          if (operand == zc::none) return zc::none;
          returnOperand = zc::mv(ZC_ASSERT_NONNULL(operand));
          handled = true;
          break;
        }
        case HirNodeKind::LocalReference: {
          if (copyMarker == zc::none) return zc::none;
          const auto localRef = hirModule.localReferences(valueNode);
          if (localRef == zc::none) return zc::none;
          // A projected read (`unsafe { *ptr_local }`) carries a type other
          // than the result type and needs a projection this walker omits;
          // lowerLocalReference declines it and a dedicated strategy lowers
          // the projection.
          auto mirLocal = findUserLocal(ZC_ASSERT_NONNULL(localRef).local);
          if (mirLocal == zc::none) return zc::none;
          auto operand =
              lowerLocalReference(ZC_ASSERT_NONNULL(localRef), ZC_ASSERT_NONNULL(mirLocal),
                                  declaration.resultType, proofs, ZC_ASSERT_NONNULL(copyMarker));
          if (operand == zc::none) return zc::none;
          returnOperand = zc::mv(ZC_ASSERT_NONNULL(operand));
          handled = true;
          break;
        }
        case HirNodeKind::PrimitiveBinary: {
          // A flat primitive binary over scalar leaves after a leading write
          // (`s = 2; return 3 + s;`): evaluate the two operands into a
          // temporary and return a copy/move place-use of that temporary.
          // The leading-write guard keeps this walker off the binding-only
          // and parameter binary returns that own dedicated strategies, and a
          // nested binary operand stays on the fail-closed capability drain.
          if (!sawLeadingWrite || copyMarker == zc::none) return zc::none;
          const auto binaryRecord = hirModule.primitiveBinaryOperations(valueNode);
          if (binaryRecord == zc::none) return zc::none;
          const auto& binary = ZC_ASSERT_NONNULL(binaryRecord);
          auto leftKind = hirModule.lookupHirNodeKind(binary.left);
          auto rightKind = hirModule.lookupHirNodeKind(binary.right);
          if (leftKind == zc::none || rightKind == zc::none) return zc::none;
          if (ZC_ASSERT_NONNULL(leftKind) == HirNodeKind::PrimitiveBinary ||
              ZC_ASSERT_NONNULL(rightKind) == HirNodeKind::PrimitiveBinary) {
            return zc::none;
          }
          const auto arithmetic = arithmeticOperatorFor(binary.operation);
          const auto comparison = comparisonOperatorFor(binary.operation);
          if (arithmetic == zc::none && comparison == zc::none) return zc::none;
          if (binary.category != hir::HirValueCategory::Value ||
              binary.type != declaration.resultType) {
            return zc::none;
          }
          if (arithmetic != zc::none && binary.type != binary.operandType) { return zc::none; }
          auto lowerLeaf = [&](HirNodeId leafNode, HirNodeKind kind) -> zc::Maybe<MirOperand> {
            if (kind == HirNodeKind::ScalarLiteral) {
              const auto literal = hirModule.expressions(leafNode);
              if (literal == zc::none || ZC_ASSERT_NONNULL(literal).type != binary.operandType)
                return zc::none;
              return lowerScalarLiteral(ZC_ASSERT_NONNULL(literal), binary.operandType);
            }
            if (kind == HirNodeKind::ParameterReference) {
              const auto paramRef = hirModule.parameterReferences(leafNode);
              if (paramRef == zc::none || ZC_ASSERT_NONNULL(paramRef).type != binary.operandType)
                return zc::none;
              return lowerParameterReference(ZC_ASSERT_NONNULL(paramRef), declaration, isMethod,
                                             binary.operandType, proofs,
                                             ZC_ASSERT_NONNULL(copyMarker));
            }
            if (kind == HirNodeKind::LocalReference) {
              const auto localRef = hirModule.localReferences(leafNode);
              if (localRef == zc::none || ZC_ASSERT_NONNULL(localRef).type != binary.operandType)
                return zc::none;
              auto mirLocal = findUserLocal(ZC_ASSERT_NONNULL(localRef).local);
              if (mirLocal == zc::none) return zc::none;
              return lowerLocalReference(ZC_ASSERT_NONNULL(localRef), ZC_ASSERT_NONNULL(mirLocal),
                                         binary.operandType, proofs, ZC_ASSERT_NONNULL(copyMarker));
            }
            return zc::none;
          };
          auto left = lowerLeaf(binary.left, ZC_ASSERT_NONNULL(leftKind));
          auto right = lowerLeaf(binary.right, ZC_ASSERT_NONNULL(rightKind));
          if (left == zc::none || right == zc::none) return zc::none;
          const MirLocalId binaryTemp =
              ctx.declareLocal(MirLocalKind::Temporary, binary.type, scope, binary.sourceSpan);
          ctx.appendStatement(MirStatement::storageLive(binaryTemp, binary.sourceSpan));
          zc::Maybe<MirRvalue> rvalue;
          if (arithmetic != zc::none) {
            rvalue = MirRvalue::arithmetic(ZC_ASSERT_NONNULL(arithmetic),
                                           zc::mv(ZC_ASSERT_NONNULL(left)),
                                           zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
          } else {
            rvalue = MirRvalue::comparison(ZC_ASSERT_NONNULL(comparison),
                                           zc::mv(ZC_ASSERT_NONNULL(left)),
                                           zc::mv(ZC_ASSERT_NONNULL(right)), binary.type);
          }
          zc::Vector<MirProjection> tempProjections;
          ctx.appendStatement(MirStatement::assign(
              MirPlace(binaryTemp, binary.type, zc::mv(tempProjections), binary.type),
              zc::mv(ZC_ASSERT_NONNULL(rvalue)), MirInitializationKind::Initialize,
              binary.sourceSpan));
          zc::Vector<MirProjection> resultProjections;
          auto result =
              placeUse(proofs, ZC_ASSERT_NONNULL(copyMarker),
                       MirPlace(binaryTemp, binary.type, zc::mv(resultProjections), binary.type));
          if (result == zc::none) return zc::none;
          returnOperand = zc::mv(ZC_ASSERT_NONNULL(result));
          handled = true;
          break;
        }
        default:
          break;
      }

      if (!handled) return zc::none;

      // A benign unsafe block wrapping only the trailing return: delimit the
      // return read with Enter/Exit boundaries on a child source scope. The
      // pending function pools exactly one HirUnsafeBlockExpression record
      // keyed by the declaration's unsafe-block node.
      if (declaration.unsafeBlock != zc::none) {
        const auto unsafe = hirModule.unsafeBlocks(ZC_ASSERT_NONNULL(declaration.unsafeBlock));
        if (unsafe == zc::none) return zc::none;
        const auto& unsafeBlock = ZC_ASSERT_NONNULL(unsafe);
        const MirSourceScopeId unsafeScope = ctx.pushScope(scope, unsafeBlock.sourceSpan);
        ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                              unsafeScope, unsafeBlock.sourceSpan));
        ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                              unsafeScope, unsafeBlock.sourceSpan));
      }

      ctx.terminateBlock(MirTerminator::returnValue(zc::mv(returnOperand), returnStmt.sourceSpan));
      sawReturn = true;
    } else {
      // Unsupported statement kind.
      return zc::none;
    }
  }

  auto definition = identities.definition(declaration.definition);
  if (definition == zc::none) return zc::none;

  // A void-returning body (destructor, module initializer) ends without a
  // Return statement: the statement loop lowers its bindings and leaves the
  // entry block open. `finish` requires a terminator in every block, so this
  // builder must decline the shape and let the strategy table's void-body
  // strategies close the block with an explicit ReturnVoid.
  if (!sawReturn) { return zc::none; }
  // Every queued task binding must be paired with the trailing Return that
  // emits its terminator; an unconsumed task would leave the destination
  // uninitialized, so fail closed rather than finish silently.
  if (!pendingTasks.empty()) { return zc::none; }

  return ctx.finish(
      declaration.definition, MirFunctionKind::Function,
      isMethod ? identity::DefinitionKind::Method : identity::DefinitionKind::Function,
      declaration.resultType, declaration.sourceSpan);
}

}  // namespace zomlang::compiler::mir
