// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/mir/build/mir-fn-builder.h"
#include "compiler/mir/build/recursive-mir-builder.h"
#include "compiler/type/error-union-type.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir::detail {

using hir::HirNodeId;
using identity::SemanticTypeId;
using ir::CompactSpan;

MirPlace localPlace(MirLocalId local, SemanticTypeId type);
MirPlace project(const MirPlace& base, MirProjection projection);
zc::Maybe<MirOperand> placeUse(checker::marker::MarkerProofEngine& proofs, identity::DefId copy,
                               MirPlace place, bool carrierTransfer);
zc::Maybe<MirComparisonOperator> comparisonOperatorFor(
    checker::PrimitiveOperation operation) noexcept;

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

  struct PatternBinding final {
    hir::HirLocalId local;
    MirPlace source;
    CompactSpan span;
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
  bool discard(const hir::HirDiscardStatement& statement);
  bool binding(const hir::HirLocalBinding& binding);
  bool dereferenceWrite(const hir::HirDereferenceWriteStatement& write);
  bool scoped(zc::ArrayPtr<const HirNodeId> statements, CompactSpan source,
              zc::Maybe<HirNodeId> tail, zc::Maybe<MirPlace> destination,
              MirInitializationKind initialization);
  bool scopedContents(zc::ArrayPtr<const HirNodeId> statements, CompactSpan source,
                      zc::Maybe<HirNodeId> tail = zc::none,
                      zc::Maybe<MirPlace> destination = zc::none,
                      MirInitializationKind initialization = MirInitializationKind::Initialize);
  void cleanupLocals(size_t depth, CompactSpan source);
  MirSourceScopeId enterUnsafe(CompactSpan source);
  void appendUnsafeExits(size_t depth);
  void leaveUnsafe(MirSourceScopeId parent);
  zc::Maybe<MirOperand> unsafeOperand(const hir::HirUnsafeBlockExpression& block,
                                      SemanticTypeId type);
  bool isLexicalLocal(MirLocalId id) const;
  bool ret(const hir::HirReturnStatement& value);
  bool ifStatement(const hir::HirIfStatement& statement);
  bool loop(const hir::HirLoopStatement& loop);
  bool forIn(const hir::HirForInStatement& loop);
  bool forInBody(const hir::HirForInStatement& loop, const MirPlace& element, MirBlockId next,
                 MirBlockId exit, bool& hasBreak, bool& hasContinue);
  bool forInMoves(const hir::HirForInStatement& loop, const MirPlace& array, uint64_t length);
  bool loopJump(hir::HirLoopJumpKind kind, size_t depth, CompactSpan span);
  zc::Maybe<MirPlace> localReference(hir::HirLocalId local);
  zc::Maybe<MirPlace> place(HirNodeId node);
  zc::Maybe<MirPlace> placeOrTemporary(HirNodeId node, SemanticTypeId type);
  bool globalAddress(HirNodeId node, identity::DefId& global,
                     zc::Vector<MirProjection>& projections, SemanticTypeId& pointeeType);
  zc::Maybe<MirPlace> dereferenced(HirNodeId node, SemanticTypeId type, bool isRawPointer,
                                   CompactSpan access);
  bool hasRawDereference(const MirPlace& place) const;
  zc::Maybe<MirOperand> operand(HirNodeId node, SemanticTypeId expected = {},
                                bool moveMaterializedTemporary = false);
  zc::Maybe<MirOperand> capture(MirOperand operand, SemanticTypeId type, CompactSpan source);
  bool hasEvaluationEffects(HirNodeId node);
  bool into(HirNodeId node, MirPlace destination, MirInitializationKind initialization,
            CompactSpan span);
  bool binary(const hir::HirPrimitiveBinaryExpression& value, MirPlace destination,
              MirInitializationKind initialization, CompactSpan span,
              zc::Maybe<MirOperand> evaluatedLeft = zc::none);
  bool aggregate(const hir::HirNominalAggregateExpression& value, MirPlace destination,
                 MirInitializationKind initialization, CompactSpan span);
  bool tupleAggregate(const hir::HirTupleAggregateExpression& value, MirPlace destination,
                      MirInitializationKind initialization, CompactSpan source);
  bool arrayAggregate(const hir::HirArrayAggregateExpression& value, MirPlace destination,
                      MirInitializationKind initialization, CompactSpan source);
  zc::Maybe<zc::Vector<MirOperand>> orderedOperands(zc::ArrayPtr<const HirNodeId> nodes);
  bool lowerMatch(HirNodeId scrutinee, SemanticTypeId scrutineeType,
                  zc::ArrayPtr<const hir::HirMatchArm> arms, HirNodeId defaultArm,
                  zc::Maybe<MirPlace> destination, MirInitializationKind initialization,
                  CompactSpan source);
  bool matchArm(const hir::HirMatchArm& arm, const MirPlace& scrutinee, MirBlockId miss,
                zc::Maybe<const MirPlace&> destination, MirInitializationKind initialization,
                bool& guardCanFail);
  void patternTests(const hir::HirMatchPattern& pattern, const MirPlace& place, MirBlockId miss);
  void patternBindings(const hir::HirMatchPattern& pattern, const MirPlace& place,
                       zc::Vector<PatternBinding>& result);
  bool bindPattern(const PatternBinding& binding);
  bool guardedPlace(const MirPlace& place) const;
  bool tupleProjection(const hir::HirTupleProjectionExpression& value, MirPlace destination,
                       MirInitializationKind initialization, CompactSpan source);
  bool enumConstruction(const hir::HirEnumConstructionExpression& value, MirPlace destination,
                        MirInitializationKind initialization, CompactSpan source);
  bool erase(HirNodeId source, const hir::HirErasureRecord& erasure, MirPlace destination,
             MirInitializationKind initialization, CompactSpan span);
  bool errorOperator(const hir::HirErrorOperatorExpression& value, MirPlace destination,
                     MirInitializationKind initialization, CompactSpan source);
  bool errorUnionConstruction(const hir::HirErrorUnionConstructionExpression& value,
                              MirPlace destination, MirInitializationKind initialization,
                              CompactSpan source);
  bool errorReturn(const type::semantic::ErrorUnionShape& shape, uint32_t tag, MirOperand&& payload,
                   CompactSpan source);
  zc::Maybe<type::semantic::ErrorUnionShape> declarationShape() const;
  bool raiseDestination(identity::SemanticTypeId residual, MirPlace carrier, CompactSpan span);
  bool directCall(const hir::HirDirectCallExpression& call, MirPlace destination);
  bool receiverCall(const hir::HirReceiverCallExpression& call, MirPlace destination);
  bool functionValueCall(const hir::HirFunctionValueCallExpression& call, MirPlace destination);
  bool enterClosureEnvironment();
  bool closureEnvironment(const hir::HirClosureEnvironmentExpression& environment,
                          MirPlace destination, MirInitializationKind initialization);
  bool closureCall(const hir::HirClosureCallExpression& call, MirPlace destination);
  bool placeWrite(const hir::HirPlaceWriteStatement& write);
  bool codePointerCall(MirOperand callee, zc::ArrayPtr<const hir::HirDirectCallArgument> arguments,
                       MirPlace destination, CompactSpan source);
  bool appendArguments(zc::Vector<MirOperand>& operands,
                       zc::ArrayPtr<const hir::HirDirectCallArgument> arguments);
  bool borrow(MirPlace destination, MirPlace source, MirBorrowKind kind, CompactSpan span);

  struct UnsafeRegion final {
    MirSourceScopeId scope;
    CompactSpan source;
  };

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
  zc::HashMap<uint32_t, MirPlace> guardAliases;
  zc::Maybe<CompactSpan> guardSpan;
  zc::HashMap<uint32_t, bool> expressionEffects;
  zc::HashSet<uint32_t> closureEnvironmentLocals;
  zc::Maybe<MirPlace> ownedClosureEnvironment;
  bool closureBody = false;
  zc::Vector<zc::Vector<Local>> lexicalLocals;
  zc::HashSet<uint32_t> repeatedLocals;
  size_t loopDepth = 0;
  zc::Vector<UnsafeRegion> unsafeRegions;
  zc::Maybe<CompactSpan> unsupportedSpan;
  bool fallsThrough = true;
};

}  // namespace zomlang::compiler::mir::detail
