// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/operator-kind.h"
#include "compiler/hir/checked-module.h"
#include "compiler/hir/hir-node-id.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/one-of.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::checker::signature {
class IntrinsicRoleRegistry;
}  // namespace zomlang::compiler::checker::signature

namespace zomlang::compiler::mir {
class BuiltMirBuilder;
class BuiltMirVerifier;
}  // namespace zomlang::compiler::mir

namespace zomlang::compiler::ownership {
class AdmittedBoundModule;
}  // namespace zomlang::compiler::ownership

namespace zomlang::compiler::hir {

/// \brief Maximum number of declared parameters admitted for a non-capturing
/// scalar closure. This mirrors the LIR scalar call ladder width
/// (`lir::kMaxCallArguments`); a closure wider than this cannot be represented
/// by the call terminator and keeps its capability drain. RFC 0059 raised both
/// bounds together from two to three. A cross-layer test asserts this never
/// exceeds the LIR bound.
inline constexpr size_t kMaxScalarClosureParameters = 3;

/// \brief Maximum number of scalar-literal arguments admitted on a closure
/// value call. Kept equal to `kMaxScalarClosureParameters` and the LIR call
/// ladder width so every admitted closure is callable end to end.
inline constexpr size_t kMaxClosureValueCallArguments = 3;

struct ModuleHirVisibility final {
  identity::ModuleId module;
};
struct ExternalHirVisibility final {};

enum class HirVisibilityKind : uint8_t { Module = 0x01, External = 0x02 };

/// \brief Closed source visibility retained without binder-owned lookup state.
class HirVisibility final {
public:
  ZC_NODISCARD static HirVisibility module(identity::ModuleId module) noexcept;
  ZC_NODISCARD static HirVisibility external() noexcept;
  HirVisibility(HirVisibility&&) noexcept = default;
  HirVisibility& operator=(HirVisibility&&) noexcept = default;
  ZC_DISALLOW_COPY(HirVisibility);

  ZC_NODISCARD HirVisibility clone() const noexcept;
  ZC_NODISCARD HirVisibilityKind kind() const noexcept;
  ZC_NODISCARD zc::Maybe<identity::ModuleId> visibleModule() const noexcept;

private:
  explicit HirVisibility(ModuleHirVisibility value) noexcept : value(value) {}
  explicit HirVisibility(ExternalHirVisibility value) noexcept : value(value) {}
  zc::OneOf<ModuleHirVisibility, ExternalHirVisibility> value;
};

enum class HirLinkage : uint8_t {
  Internal = 0x01,
  ExternalCdecl = 0x02,
  ExternalStdcall = 0x03,
  ExternalZomNative = 0x04
};

enum class HirValueCategory : uint8_t { Value = 0x01, Place = 0x02 };

/// \brief One module-owned scalar binding pattern in immutable semantic HIR.
struct HirBindingPattern final {
  HirNodeId node;
  identity::DefId binding;
  identity::SemanticTypeId type;
  identity::SemanticTypeId scrutineeType;
  bool reachable;
  identity::SourceSpan sourceSpan;
};

/// \brief One exact scalar literal expression copied from verified checked facts.
struct HirScalarLiteralExpression final {
  HirNodeId node;
  identity::SemanticTypeId type;
  checker::checked::CanonicalConstValue value;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief Records a concrete-to-existential erasure on a local binding or
/// aggregate field.
///
/// When a local binding's initializer carries a single DynErase coercion, the
/// binding stores the existential (target) type while the initializer
/// expression keeps the concrete (source) type. This record carries the
/// erasure endpoints and the impl identity so the MIR builder can emit an
/// Erase rvalue and the LIR lowering can construct the existential carrier.
struct HirErasureRecord final {
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId targetType;
  identity::ImplId impl;
  identity::DefId interface;
  /// \brief The concrete type's nominal definition, populated for aggregate
  /// field erasures so the MIR builder can construct the inner aggregate
  /// without the semantic type store.
  identity::DefId concreteDefinition{};
};

/// \brief One concrete field value inside an erased aggregate element.
///
/// When a struct literal field is erased from a concrete type to an
/// existential field type, the inner concrete aggregate's field values are
/// carried here so the MIR builder can construct the concrete temporary
/// without access to the semantic type store.
struct HirConcreteAggregateElement final {
  identity::DefId field;
  identity::SemanticTypeId type;
  checker::checked::CanonicalConstValue value;
};

/// \brief One field value admitted into a closed nominal aggregate expression.
struct HirNominalAggregateElement final {
  identity::DefId field;
  identity::SemanticTypeId type;
  checker::checked::CanonicalConstValue value;
  identity::SourceSpan sourceSpan;
  /// \brief Populated when the field value is erased from a concrete type to
  /// an existential field type. The MIR builder emits an Erase rvalue to
  /// construct the existential carrier for this field.
  zc::Maybe<HirErasureRecord> erasure{};
  /// \brief The inner concrete aggregate's field values, populated when
  /// erasure is set. Each entry is one field of the concrete value.
  zc::Vector<HirConcreteAggregateElement> concreteElements{};
};

/// \brief One verified closed nominal aggregate expression.
struct HirNominalAggregateExpression final {
  HirNodeId node;
  identity::DefId definition;
  identity::SemanticTypeId type;
  zc::Vector<HirNominalAggregateElement> elements;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One verified error-union value expression.
///
/// Represents a single error-union value as the aggregate `{ tag, payload }`
/// defined by RFC 0006. `tag` is 0 for the success arm and 1 for the residual
/// arm; `payload` references the pooled expression that produces the active
/// arm value (the success value when `tag` is 0, the residual error otherwise).
/// `successType` and `residualType` name the two arm types of the union.
struct HirErrorUnionExpression final {
  HirNodeId node;
  identity::SemanticTypeId type;
  identity::SemanticTypeId successType;
  identity::SemanticTypeId residualType;
  uint8_t tag;
  HirNodeId payload;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One function-owned local binding with a layer-local identity.
struct HirLocalBinding final {
  HirNodeId node;
  HirLocalId local;
  identity::SemanticTypeId type;
  zc::Maybe<HirNodeId> initializer;
  identity::SourceSpan sourceSpan;
  zc::Maybe<identity::SourceSpan> initializerSpan;
  /// \brief Populated when the initializer carries a single DynErase coercion
  /// and the erased local is read by a direct-call argument. The MIR builder
  /// emits an Erase rvalue to construct the existential carrier.
  zc::Maybe<HirErasureRecord> erasure{};
};

/// \brief One checked use of a function-local binding as a place expression.
struct HirLocalReferenceExpression final {
  HirNodeId node;
  HirLocalId local;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked field projection rooted at a function-local binding.
struct HirLocalFieldProjectionExpression final {
  HirNodeId node;
  HirLocalId local;
  identity::DefId field;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked field projection rooted at a function parameter.
///
/// The sole admitted root is an inherent method's implicit `this` receiver
/// parameter (a shared reference to the owner nominal); the field read
/// implicitly dereferences that reference. `receiverType` is the referent
/// owner type, not the parameter's reference type.
///
/// When `fieldIndex` is zero, `field` names a declared struct field and the
/// projection is a named field read. When `fieldIndex` is non-zero, the
/// projection is a positional aggregate extraction (e.g. enum tuple-variant
/// payload at index 1, tag at index 0) and `field` carries the enum
/// definition's DefId for fact correlation.
struct HirParameterFieldProjectionExpression final {
  HirNodeId node;
  identity::CallableParameterKey parameter;
  identity::SemanticTypeId receiverType;
  identity::DefId field;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
  uint32_t fieldIndex = 0;
};

enum class HirLocalWriteKind : uint8_t { Initialize = 0x01, Overwrite = 0x02 };

/// \brief One verified scalar Overwrite of a field reached through an inherent
/// method's mutable receiver: `this.<field> = <scalar>;`. The statement names
/// the receiver parameter and one field projection; its value is the node of a
/// pooled scalar literal expression. Receiver storage is provided initialized
/// by the caller, so the write is always an Overwrite.
struct HirParameterFieldWriteStatement final {
  HirNodeId node;
  identity::CallableParameterKey parameter;
  identity::SemanticTypeId receiverType;
  identity::DefId field;
  identity::SemanticTypeId type;
  HirNodeId value;
  identity::SourceSpan sourceSpan;
  identity::SourceSpan valueSpan;
};

/// \brief One verified scalar write through a mutable raw-pointer parameter.
///
/// Lowers `unsafe { *ptr = <literal>; }` where `ptr` is a `*mut T` parameter.
/// The MIR builder emits an Overwrite assign to a [Dereference] projection on
/// the parameter place; the LIR builder emits a StoreField at offset zero.
struct HirRawPointerWriteStatement final {
  HirNodeId node;
  identity::CallableParameterKey parameter;
  identity::SemanticTypeId pointerType;
  identity::SemanticTypeId type;
  HirNodeId value;
  identity::SourceSpan sourceSpan;
  identity::SourceSpan valueSpan;
};

/// \brief One verified scalar write to a mutable function-local place.
struct HirLocalWriteStatement final {
  HirNodeId node;
  HirLocalId local;
  zc::Maybe<identity::DefId> field;
  identity::SemanticTypeId type;
  HirNodeId value;
  HirLocalWriteKind kind;
  identity::SourceSpan sourceSpan;
  identity::SourceSpan valueSpan;
};

/// \brief One immutable function parameter retained from its checked signature.
struct HirParameter final {
  identity::CallableParameterKey key;
  identity::SemanticTypeId type;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked use of a function parameter as a place expression.
struct HirParameterReferenceExpression final {
  HirNodeId node;
  identity::CallableParameterKey parameter;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked reborrow rooted in a reference parameter.
struct HirParameterReborrowExpression final {
  HirNodeId node;
  identity::CallableParameterKey parameter;
  zc::Maybe<HirLocalId> sourceAlias;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  type::semantic::Mutability mutability;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked borrow of a function-local binding without a dereference projection.
///
/// Unlike a parameter reborrow, the borrow source is the local itself, so the MIR
/// BorrowCreation source place carries zero projections.
struct HirLocalBorrowExpression final {
  HirNodeId node;
  HirLocalId local;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  type::semantic::Mutability mutability;
  identity::SourceSpan sourceSpan;
};

/// \brief One verified argument retained by a direct or receiver call expression.
///
/// An argument is a scalar constant (`value` populated), a reference to a
/// function parameter lowered to a place operand (`parameter` populated), an
/// owner-local by-value aggregate (`local` populated, `field` unset), a
/// field projection on an owner local (`local` and `field` both populated), or
/// a field projection off an implicit method receiver (`parameter` and `field`
/// both populated, with `parameter` naming the receiver key). Exactly one
/// carrier is populated; the argument kind is discriminated by which. A
/// constant lowers to a `MirOperand::constant`; a parameter reference lowers
/// to a copy/move place-use of the caller's parameter local, optionally
/// through one field projection when `field` is set; a local carrier lowers
/// to a copy/move place-use, optionally through one field projection.
///
/// A field-comparison argument (`local`, `field`, `comparisonOperation`, and
/// `value` all populated) lowers to a runtime comparison of the field value
/// against the literal right operand: the caller materializes a bool temporary
/// holding `local.field <op> value` and passes that temporary as the call
/// argument.
struct HirDirectCallArgument final {
  identity::SemanticTypeId type;
  zc::Maybe<checker::checked::CanonicalConstValue> value;
  zc::Maybe<identity::CallableParameterKey> parameter;
  // Populated for an owner-local by-value aggregate argument or a field
  // projection on that local: the caller local whose value the call copies.
  zc::Maybe<HirLocalId> local;
  // Populated for a field-projection argument. With `local` it is a field of
  // that owner local; with `parameter` (and `local` unset) it is a field of
  // the implicit method receiver whose key `parameter` names.
  zc::Maybe<identity::DefId> field;
  // Populated for a field-comparison argument: the relational operator applied
  // to the `field` value and the `value` literal. Only populated when `local`,
  // `field`, and `value` are all set.
  zc::Maybe<checker::PrimitiveOperation> comparisonOperation;
  identity::SourceSpan sourceSpan;
};

/// \brief One verified direct call expression in semantic HIR.
///
/// The substitution/witness handles are present together exactly on a
/// checker-resolved generic call (RFC 0056); they identify the canonical
/// monomorphization evidence MIR encodes on the call edge.
struct HirDirectCallExpression final {
  HirNodeId node;
  identity::DefId callee;
  identity::SemanticTypeId calleeType;
  identity::SemanticTypeId resultType;
  zc::Vector<HirDirectCallArgument> arguments;
  zc::Maybe<checker::checked::CanonicalSubstitutionId> substitution;
  zc::Maybe<checker::checked::WitnessArgumentsId> witnesses;
  identity::SourceSpan sourceSpan;
};

/// \brief One verified materialization of a non-capturing closure's address.
///
/// The initializer of the origin local in a closure-value copy chain
/// (`let f = fn(..) { .. };`). The closure is a bare code pointer with no
/// hidden environment parameter, so the local's carrier is an opaque pointer.
/// `functionType` is the closure's structural function type; MIR lowers the
/// record to a FunctionAddress rvalue naming the anonymous closure definition.
struct HirClosureAddressExpression final {
  HirNodeId node;
  identity::DefId closure;
  identity::SemanticTypeId functionType;
  identity::SourceSpan sourceSpan;
};

/// \brief One verified call through a stored closure-value pointer.
///
/// The return value of a closure-value caller (`let f = fn(..) { .. }; let g =
/// f; return g(42);`). `function` names the pooled pointer operand: a local
/// reference to the final slot of a bounded whole-local copy chain whose
/// origin is a HirClosureAddressExpression. `callee` names the same closure
/// definition the checker call fact targets, retained for independent
/// verification; MIR lowers the record to a CodePointerCall terminator.
struct HirIndirectCallExpression final {
  HirNodeId node;
  HirNodeId function;
  identity::DefId callee;
  identity::SemanticTypeId resultType;
  zc::Vector<HirDirectCallArgument> arguments;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked receiver-call expression retained before ownership lowering.
///
/// The receiver node is evaluated before every explicit argument. Mutable receiver
/// calls retain their checker-selected adjustment sequence so MIR can create the
/// temporary borrow before recording its normal-edge activation at the call.
struct HirReceiverCallExpression final {
  HirNodeId node;
  HirNodeId receiver;
  identity::DefId callee;
  identity::SemanticTypeId calleeType;
  identity::SemanticTypeId receiverSourceType;
  identity::SemanticTypeId receiverType;
  checker::checked::ReceiverMode receiverMode;
  zc::Vector<checker::checked::ReceiverAdjustmentStep> receiverAdjustments;
  identity::SemanticTypeId resultType;
  zc::Vector<HirDirectCallArgument> arguments;
  identity::SourceSpan sourceSpan;
  /// \brief The interface DefId when this call dispatches a dyn-trait method
  /// whose concrete type is not statically known, or none for a direct or
  /// devirtualized call.
  zc::Maybe<identity::DefId> interface;
};

/// \brief One verified task_spawn intrinsic call in semantic HIR (RFC 0066 G4).
///
/// The record is the HIR projection of the checker node-keyed TaskSpawnFact.
/// `callee` is the body-less intrinsic definition, `entryCallee` is the
/// admitted same-module non-capturing entry function the spawned task runs, and
/// `argument` names the single lowered i64 argument expression node (a zero
/// argument word is represented by the caller rather than a missing node). The
/// result carries the nominal `Task<i64>` handle type; the i64 TCB address is
/// the runtime/symbol-layer ABI and never appears as this node's type. The HIR
/// verifier cross-checks this record against the frozen TaskSpawnFact rather
/// than re-deriving the spawn whitelist.
struct HirTaskSpawnExpression final {
  HirNodeId node;
  identity::DefId callee;
  identity::DefId entryCallee;
  HirNodeId argument;
  identity::SemanticTypeId resultType;
  identity::SourceSpan sourceSpan;
};

/// \brief One verified task_join intrinsic call in semantic HIR (RFC 0066 G4).
///
/// The record is the HIR projection of the checker node-keyed TaskJoinFact.
/// `callee` is the body-less intrinsic definition and `handle` names the
/// lowered expression node that yields the consumed `Task<i64>` handle; the
/// join-once obligation and non-Copy marker are already enforced upstream, so
/// this node is the single Linear consumption without re-checking them. The
/// result type is the unwrapped scalar i64. The HIR verifier cross-checks this
/// record against the frozen TaskJoinFact rather than re-running dominance.
struct HirTaskJoinExpression final {
  HirNodeId node;
  identity::DefId callee;
  HirNodeId handle;
  identity::SemanticTypeId resultType;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked unsafe block expression retained for ownership boundary lowering.
///
/// The body is the scalar expression produced by the block tail; MIR lowering wraps it in
/// Enter/Exit unsafe-scope boundary statements so the ownership overlay can acknowledge the
/// unsafe region.
struct HirUnsafeBlockExpression final {
  HirNodeId node;
  HirNodeId body;
  identity::SemanticTypeId type;
  identity::SourceSpan sourceSpan;
};

/// \brief One checked primitive binary operation over two scalar operands
/// retained as a conditional condition or a returned value.
///
/// Both operands are node ids materialized in `parameterReferences` (a parameter
/// reference) or `expressions` (a scalar literal); at least one is a parameter.
/// `operandType` is the shared scalar type of the operands. `operation`
/// distinguishes the two families: a relational comparison (`Eq`, `Ne`, `Lt`,
/// `Le`, `Gt`, `Ge`) produces a bool result, so `type` is bool; an arithmetic or
/// bitwise operator (`Add`..`BitXor`) produces the operand type, so `type` equals
/// `operandType`. A comparison result feeds a SwitchInt discriminant (condition
/// position) or a bool Return; an arithmetic result feeds a Return only, since a
/// non-bool value is rejected as a condition.
struct HirPrimitiveBinaryExpression final {
  HirNodeId node;
  HirNodeId left;
  HirNodeId right;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId type;
  HirValueCategory category;
  checker::PrimitiveOperation operation;
  identity::SourceSpan sourceSpan;
  /// True when this binary operation desugars a unary operation (`-x` -> `0 - x`,
  /// `+x` -> `x + 0`, `~x` -> `x ^ -1`, `!x` -> `x == false`). The synthetic
  /// operand has no AST node and therefore no checker-produced node-type or
  /// literal fact, so the HIR verifier subtracts one per unary desugar from its
  /// nodeTypes and literals equations.
  bool isUnaryDesugar = false;
  /// True when this binary write desugars a prefix or postfix
  /// increment/decrement (`++x` / `x++` -> `x = x + 1`). The
  /// UnaryExpression or PostfixExpression node replaces the assignment plus
  /// binary nodes (two node-type facts instead of five) and the synthetic
  /// literal 1 has no checked literal fact, so the HIR verifier subtracts
  /// three per increment write from nodeTypes and one from literals.
  bool isIncrementDesugar = false;
  /// True when this binary write desugars a compound assignment
  /// (`x += 1` -> `x = x + 1`). The AssignmentExpr node carries the target
  /// and value node-type facts (three instead of five) and the binary
  /// operation has no checked call fact, so the HIR verifier subtracts two
  /// per compound write from nodeTypes and one from calls.
  bool isCompoundAssignmentDesugar = false;
};

/// \brief One checked if/else conditional expression retained for multi-block MIR lowering.
///
/// The condition is a bool expression; each branch yields a scalar return value. The condition
/// node id resolves either to a `HirParameterReferenceExpression` (a bare bool parameter) or to a
/// `HirPrimitiveBinaryExpression` (an `a == b` comparison of two same-typed scalar parameters).
/// MIR lowering emits a SwitchInt terminator on the entry block, one block per branch, and a Return
/// terminator in each branch block.
struct HirConditionalExpression final {
  HirNodeId node;
  HirNodeId condition;
  HirNodeId thenReturnValue;
  HirNodeId elseReturnValue;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One admitted `while` loop retained for reducible multi-block MIR lowering.
///
/// The condition is a bool parameter reference. The `body` lists, in source
/// order, the node ids of the loop body's mutable-local write statements (empty
/// for an empty-body loop). MIR lowering emits a header block whose SwitchInt
/// terminator branches to the body on a true discriminant and to the exit
/// otherwise; the body block carries the write assignments then jumps back to
/// the header, forming a reducible back-edge.
///
/// A loop-body composite may end with one trailing unlabeled `break;` or
/// `continue;`. `breakSpan` is set for a trailing break: the body block exits to
/// the loop exit instead of jumping back to the header. `continueSpan` is set
/// for a trailing continue: the body block jumps back to the header, the same
/// terminator as a write-only fallthrough body (the span is retained for source
/// fidelity). At most one is set; both are none for a write-only body.
///
/// A loop-body composite may instead begin with one if-guarded break
/// (`if (<cond>) { break; }`). `breakCondition` is the condition comparison
/// node id in that case: the MIR builder lowers a guard block that evaluates
/// the comparison before the accumulator writes and exits the loop on true,
/// splitting the body into a guard block and a continuation block. Invalid
/// when the body has no guarded break. `breakSpan`/`continueSpan` stay empty
/// for a guarded-break body (the guard block owns the exit terminator).
struct HirLoopStatement final {
  HirNodeId node;
  HirNodeId condition;
  zc::Vector<HirNodeId> body;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
  zc::Maybe<identity::SourceSpan> breakSpan;
  zc::Maybe<identity::SourceSpan> continueSpan;
  HirNodeId breakCondition{};
  /// True when the trailing break targets an enclosing loop (labeled break).
  /// The MIR builder routes the body terminator to the enclosing loop's exit.
  bool breakTargetsEnclosing = false;
  /// True when the trailing continue targets an enclosing loop (labeled
  /// continue). The MIR builder routes the body terminator to the enclosing
  /// loop's header.
  bool continueTargetsEnclosing = false;
  /// True when the loop is a do-while (body-before-condition CFG); false for
  /// a while loop (condition-before-body CFG). The MIR builder uses this to
  /// select the block layout when the condition is a comparison binary.
  bool isDoWhile = false;
};

/// \brief A statement-level if/else whose two arms each write the same
/// initializer-less scalar local once (`if (c) { v = a; } else { v = b; }`).
/// Block-listed like HirLoopStatement; it is not a value-yielding
/// HirConditionalExpression because the arms are statements, not returns.
/// `thenWrite`/`elseWrite` name the per-arm HirLocalWriteStatement nodes, both
/// of which classify Initialize for the same HirLocalId. `condition` is the
/// bare bool parameter or foldable scalar comparison operand form admitted by
/// this slice.
struct HirConditionalLocalWriteStatement final {
  HirNodeId node;
  HirNodeId condition;
  HirNodeId thenWrite;
  HirNodeId elseWrite;
  identity::SemanticTypeId type;
  HirValueCategory category;
  identity::SourceSpan sourceSpan;
};

/// \brief One scalar return statement in immutable semantic HIR.
struct HirReturnStatement final {
  HirNodeId node;
  identity::SemanticTypeId resultType;
  HirNodeId value;
  identity::SourceSpan sourceSpan;
};

/// \brief One closed lexical block in immutable semantic HIR.
struct HirBlockStatement final {
  HirNodeId node;
  zc::Vector<HirNodeId> statements;
  identity::SourceSpan sourceSpan;
};

/// \brief One module-scope function, or one inherent nominal method with a
/// verified scalar return body. An ordinary function leaves `receiver` unset;
/// an inherent method sets it to its implicit `this` receiver (kept separate
/// from `parameters`, which lists only the explicit ordinary parameters).
struct HirFunctionDeclaration final {
  HirNodeId node;
  identity::DefId definition;
  identity::SemanticTypeId resultType;
  zc::Vector<HirParameter> parameters;
  zc::Maybe<HirParameter> receiver;
  HirVisibility visibility;
  HirLinkage linkage;
  identity::SourceSpan sourceSpan;
  HirNodeId body;
  zc::Maybe<HirNodeId> unsafeBlock;
  /// True when the return value is a forced-unwrap call (`return f()!!;`).
  /// The call's result type is the error union; the MIR builder constructs a
  /// multi-block CFG that tests the tag and traps on error.
  bool returnsErrorUnwrapCall = false;
  /// The i32 tag type and bool comparison-result type for the forced-unwrap
  /// CFG.  Set only when `returnsErrorUnwrapCall` is true; the HIR builder
  /// interns these primitive types so the MIR builder can construct the
  /// ExtractField and Comparison rvalues without a mutable type store.
  zc::Maybe<identity::SemanticTypeId> errorUnwrapTagType = zc::none;
  zc::Maybe<identity::SemanticTypeId> errorUnwrapBoolType = zc::none;
  /// Set when the return value is a concrete aggregate construction erased to
  /// an existential return type (`fn f() -> dyn I { return P { .. }; }`).
  /// The record carries the concrete source type, existential target type,
  /// impl, and interface so the MIR builder emits an Erase rvalue and the LIR
  /// builder constructs the fat-pointer carrier.
  zc::Maybe<HirErasureRecord> returnErasure = zc::none;
  /// Set for the raw-pointer write-read body shape
  /// (`unsafe { *ptr = <lit>; }; return unsafe { *ptr };`): the unsafe block
  /// wrapping the leading write statement. The trailing `unsafeBlock` field
  /// still carries the return's unsafe block.
  zc::Maybe<HirNodeId> writeUnsafeBlock = zc::none;
};

/// \brief One module-scope let, mut, or const declaration in semantic HIR.
struct HirValueDeclaration final {
  HirNodeId node;
  identity::DefId definition;
  identity::DefinitionKind definitionKind;
  identity::SemanticTypeId declaredType;
  identity::SemanticTypeId inferredType;
  type::semantic::Mutability mutability;
  HirVisibility visibility;
  HirLinkage linkage;
  identity::SourceSpan sourceSpan;
  HirNodeId pattern;
  HirNodeId initializer;
  zc::Maybe<checker::checked::CanonicalConstValue> constantValue;
};

/// \brief Private mutable build product admitted only by the HIR verifier.
class HirModuleCandidate final {
public:
  ~HirModuleCandidate() noexcept(false);
  HirModuleCandidate(HirModuleCandidate&&) noexcept;
  HirModuleCandidate& operator=(HirModuleCandidate&&) noexcept;
  ZC_DISALLOW_COPY(HirModuleCandidate);

private:
  struct Impl;
  explicit HirModuleCandidate(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend class HirBuilder;
  friend class HirVerifier;
};

/// \brief NodeId-free immutable semantic HIR module capability.
class VerifiedHirModule final {
public:
  ~VerifiedHirModule() noexcept(false);
  VerifiedHirModule(VerifiedHirModule&&) noexcept;
  VerifiedHirModule& operator=(VerifiedHirModule&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedHirModule);

  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& contextFingerprint() const noexcept;
  ZC_NODISCARD identity::CompilationUnitId compilationUnit() const noexcept;
  ZC_NODISCARD identity::CrateId crate() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD const identity::Sha256Digest& sourceContentDigest() const noexcept;
  ZC_NODISCARD const identity::Sha256Digest& parsedModuleReceiptDigest() const noexcept;
  ZC_NODISCARD const checker::checked::CheckedFactsRevision& checkedFactsRevision() const noexcept;
  ZC_NODISCARD const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision()
      const noexcept;
  ZC_NODISCARD const driver::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision()
      const noexcept;
  ZC_NODISCARD const ModuleInterfaceLineage& ownInterface() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const ModuleInterfaceLineage> visibleImportedInterfaces()
      const noexcept;
  ZC_NODISCARD const checker::checked::CheckedEvidenceLease& checkedEvidenceLease() const noexcept;
  ZC_NODISCARD const driver::borrow_evidence::VerifiedBorrowEvidenceLease& borrowEvidenceLease()
      const noexcept;
  /// \brief Returns the admitted checked-module capability retained by this HIR module.
  ZC_NODISCARD const VerifiedCheckedModule& admittedCheckedModule() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirValueDeclaration> declarations() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirFunctionDeclaration> functions() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirBlockStatement> blocks() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirReturnStatement> returns() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirBindingPattern> patterns() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirScalarLiteralExpression> expressions() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirNominalAggregateExpression> aggregates() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirErrorUnionExpression> errorUnions() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirLocalBinding> locals() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirLocalWriteStatement> localWrites() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirLocalReferenceExpression> localReferences() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirLocalFieldProjectionExpression> localFieldProjections()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirParameterFieldProjectionExpression> parameterFieldProjections()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirParameterFieldWriteStatement> parameterFieldWrites()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirRawPointerWriteStatement> rawPointerWrites() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirParameterReferenceExpression> parameterReferences()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirParameterReborrowExpression> parameterReborrows()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirLocalBorrowExpression> localBorrows() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirDirectCallExpression> calls() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirClosureAddressExpression> closureAddresses() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirIndirectCallExpression> indirectCalls() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirReceiverCallExpression> receiverCalls() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirTaskSpawnExpression> taskSpawns() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirTaskJoinExpression> taskJoins() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirUnsafeBlockExpression> unsafeBlocks() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirPrimitiveBinaryExpression> primitiveBinaryOperations()
      const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirConditionalExpression> conditionals() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirLoopStatement> loops() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const HirConditionalLocalWriteStatement> conditionalLocalWrites()
      const noexcept;
  ZC_NODISCARD zc::Maybe<zc::String> dump() const;

private:
  ZC_NODISCARD ownership::AdmittedBoundModule retainAdmittedBoundModule() const;
  ZC_NODISCARD checker::CheckerIdentityAuthority retainIdentityAuthority() const;
  ZC_NODISCARD driver::borrow_evidence::BorrowEvidenceRepositoryCapability
  borrowEvidenceCapability() const noexcept;
  ZC_NODISCARD const type::SemanticTypeStore& semanticTypes() const noexcept;

  struct Impl;
  explicit VerifiedHirModule(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend class HirVerifier;
  friend class mir::BuiltMirBuilder;
  friend class mir::BuiltMirVerifier;
};

/// \brief Lowers only complete verified frontend handoffs into HIR candidates.
class HirBuilder final {
public:
  ZC_NODISCARD static ir::IrOperationResult<HirModuleCandidate> build(
      VerifiedCheckedModule&& checkedModule, type::SemanticTypeStore& semanticTypes,
      const checker::signature::IntrinsicRoleRegistry* intrinsicRoleRegistry = nullptr);
};

/// \brief Sole publisher of immutable NodeId-free HIR modules.
class HirVerifier final {
public:
  ZC_NODISCARD static ir::IrOperationResult<VerifiedHirModule> verify(
      HirModuleCandidate&& candidate,
      const checker::signature::IntrinsicRoleRegistry* intrinsicRoleRegistry = nullptr);
};

}  // namespace zomlang::compiler::hir
