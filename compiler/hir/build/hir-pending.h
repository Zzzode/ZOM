// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/hir-module.h"

namespace zomlang::compiler::hir {

namespace detail {

struct PendingValueDeclaration final {
  identity::DefId definition;
  identity::DefinitionKind definitionKind;
  identity::SemanticTypeId declaredType;
  identity::SemanticTypeId inferredType;
  type::semantic::Mutability mutability;
  HirVisibility visibility;
  HirLinkage linkage;
  ir::CompactSpan declarationSpan;
  ir::CompactSpan patternSpan;
  ir::CompactSpan initializerSpan;
  checker::checked::CanonicalConstValue literal;
  zc::Maybe<checker::checked::CanonicalConstValue> constant;
  zc::Vector<HirConstantDependency> dependencies;
  bool runtimeInitialized = false;
  zc::Vector<checker::constant_evaluation::RuntimeInitializerNode> runtimeOperations;
  uint32_t runtimeRoot = 0;
  zc::Vector<identity::DefId> runtimeDependencies;
  uint32_t sourceOrdinal = 0;
  zc::Array<uint8_t> orderingKey;
  /// Source AST nodes threaded to the HIR side-table so the per-node
  /// correspondence validator can anchor each pooled node to its checked fact.
  ast::NodeId declarationNode;
  ast::NodeId patternNode;
  ast::NodeId initializerNode{};
};

/// RFC 0066 G4 join initializer: `let answer: i64 = __zom_task_join(handle);
/// return answer;`. The join consumes the i64 task handle named by a function
/// parameter and yields the scalar i64 result. All semantic payload is resolved
/// by the classifier; the lowering helper assigns the fixed seven-node stride
/// and replaces the placeholder node ids. The handle is materialized as its own
/// parameter-reference node rather than an inlined call argument.
struct TaskJoinInitializerReturn {
  HirTaskJoinExpression join;
  HirLocalBinding local;
  HirLocalReferenceExpression localReference;
  HirParameterReferenceExpression handle;
};

/// RFC 0066 G4 spawn initializer: `let task: Task<i64> =
/// __zom_task_spawn(entry, 21); return 0;`. The entry function is carried as a
/// DefId with no HIR node (there is no function-value argument carrier), and
/// the i64 argument is one scalar-literal node. The trailing literal is the
/// returned value; the spawned handle local is bound but not read in this
/// slice. The lowering helper assigns the fixed seven-node stride.
/// RFC 0060 R2 W6: the local-handle join half of a combined spawn-join caller.
/// The join consumes the spawn handle owner local by value and writes the i64
/// answer into its own owner local; the trailing return reads that local. The
/// handle is a local reference rather than the parameter reference the
/// standalone TaskJoinInitializerReturn uses.
struct CombinedTaskJoinPart {
  HirTaskJoinExpression join;
  HirLocalBinding answerLocal;
  HirLocalReferenceExpression joinHandle;
  HirLocalReferenceExpression answerReference;
};

struct TaskSpawnInitializerReturn {
  HirTaskSpawnExpression spawn;
  HirLocalBinding local;
  // The i64 spawn argument is one of three mutually exclusive forms:
  // a scalar literal constant, a callable parameter reference, or an owner
  // local reference. The owner-local form adds a leading seed local plus its
  // literal initializer, so it occupies a nine-node rather than seven-node
  // source-preorder stride. Exactly one argument form is set.
  zc::Maybe<HirScalarLiteralExpression> literalArgument;
  zc::Maybe<HirParameterReferenceExpression> parameterArgument;
  zc::Maybe<HirLocalReferenceExpression> ownerLocalArgument;
  zc::Maybe<HirLocalBinding> ownerLocalSeed;
  zc::Maybe<HirScalarLiteralExpression> ownerLocalSeedLiteral;
  // The standalone spawn shape returns this literal; the combined spawn-join
  // shape returns the join answer local instead and leaves it unset.
  zc::Maybe<HirScalarLiteralExpression> returnedLiteral;
  // Set only for the combined spawn-join caller. When present the materializer
  // emits the multi-block task shape (spawn then join) and a local-reference
  // return instead of the trailing literal; unset for the standalone spawn
  // shape.
  zc::Maybe<CombinedTaskJoinPart> joinPart;
};

struct PendingDynExpression final {
  ast::NodeId anchor;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
  using Payload = zc::OneOf<
      HirScalarLiteralExpression, HirLocalReferenceExpression, HirParameterReferenceExpression,
      HirNominalAggregateExpression, HirEnumConstructionExpression, HirTupleAggregateExpression,
      HirArrayAggregateExpression, HirTupleProjectionExpression, HirIndexProjectionExpression,
      HirDynUpcastExpression, HirDirectCallExpression, HirReceiverCallExpression,
      HirFieldProjectionExpression, HirPrimitiveBinaryExpression>;
  Payload payload;
  // Upcast operand, or receiver (if present) followed by explicit arguments.
  zc::Vector<PendingDynExpression> operands{};
  bool discard = false;
};

struct PendingDynLocal final {
  ast::NodeId declarator;
  HirLocalBinding binding;
  PendingDynExpression initializer;
  bool mutableBinding;
};

struct PendingDynWrite final {
  ast::NodeId anchor;
  HirLocalWriteStatement write;
  PendingDynExpression value;
};

struct PendingDynConditionalWrite final {
  ast::NodeId anchor;
  ir::CompactSpan sourceSpan;
  PendingDynExpression condition;
  PendingDynWrite thenWrite;
  zc::Maybe<PendingDynWrite> elseWrite;
};

using PendingDynStatement =
    zc::OneOf<size_t, PendingDynWrite, PendingDynConditionalWrite, PendingDynExpression>;

struct DynCarrierBody final {
  zc::Vector<PendingDynLocal> locals;
  zc::Vector<PendingDynStatement> statements;
  zc::Maybe<PendingDynExpression> result;
  zc::Maybe<HirErasureRecord> returnErasure;
};

/// A source body collected directly from frozen facts.
struct PendingRecursiveBody final {
  ast::NodeId expression{};
};

using PendingFunctionShape = zc::OneOf<PendingRecursiveBody, TaskJoinInitializerReturn,
                                       TaskSpawnInitializerReturn, DynCarrierBody>;

/// Pending callable header and construction input for its body.
struct PendingFunctionDeclaration final {
  identity::DefId definition;
  /// The AST node of the function/method declaration this pending record
  /// lowers. Threaded from the binder definition so the HIR side-table can
  /// anchor each function's node range to its source.
  ast::NodeId sourceNode{};
  identity::SemanticTypeId resultType;
  zc::Vector<HirParameter> parameters;
  // Set only for an inherent method: its implicit `this` receiver, kept
  // separate from the ordinary `parameters`.
  zc::Maybe<HirParameter> receiver;
  HirVisibility visibility;
  HirLinkage linkage;
  ir::CompactSpan declarationSpan;
  ir::CompactSpan bodySpan;
  ir::CompactSpan returnSpan;
  zc::Array<uint8_t> orderingKey;
  /// The AST BlockStmt node of the function body, threaded to the HIR
  /// side-table so the per-node correspondence validator can anchor it.
  ast::NodeId bodyNode{};
  /// The AST ReturnStmt node of the trailing return. Empty for void bodies.
  ast::NodeId returnNode{};
  /// The AST expression node of the return value. Empty for void bodies.
  ast::NodeId returnValueNode{};
  /// The body shape variant selects the lowering helper
  /// and carries only the fields that shape needs.
  PendingFunctionShape shape;
  /// Set exactly for a callable with a `raises` clause. `resultType` then
  /// holds the canonical carrier `successType | raisesType`.
  zc::Maybe<identity::SemanticTypeId> successType = zc::none;
  zc::Maybe<identity::SemanticTypeId> raisesType = zc::none;
};

}  // namespace detail
}  // namespace zomlang::compiler::hir
