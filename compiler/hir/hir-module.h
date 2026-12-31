// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/facts/constant-evaluation.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/hir/checked-module.h"
#include "compiler/ir/hir-node-id.h"
#include "compiler/ir/source-file-table.h"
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

namespace test {
struct HirCandidateTestAccess;
}

/// \brief Maximum number of parameters currently collected in HIR for a
/// non-capturing scalar closure. LIR supports a wider call representation.
inline constexpr size_t kMaxScalarClosureParameters = 3;

/// \brief Maximum number of scalar-literal arguments admitted on a closure
/// value call. This matches the limit for scalar closure declarations.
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
  ir::CompactSpan sourceSpan;
};

/// \brief A canonical literal, including a fixed array of checked literal elements.
struct HirScalarLiteralExpression final {
  HirNodeId node;
  identity::SemanticTypeId type;
  checker::checked::CanonicalConstValue value;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
};

/// \brief An explicit projection from one owned existential view to another.
struct HirDynUpcastExpression final {
  HirNodeId node;
  HirNodeId operand;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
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
  checker::checked::CoercionSite site = checker::checked::CoercionSite::AnnotatedInitializer;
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
  ir::CompactSpan sourceSpan;
  /// \brief Populated when the field value is erased from a concrete type to
  /// an existential field type. The MIR builder emits an Erase rvalue to
  /// construct the existential carrier for this field.
  zc::Maybe<HirErasureRecord> erasure{};
  /// \brief The inner concrete aggregate's field values, populated when
  /// erasure is set. Each entry is one field of the concrete value.
  zc::Vector<HirConcreteAggregateElement> concreteElements{};
};

/// \brief One runtime field initializer in a nominal aggregate expression.
struct HirEvaluatedAggregateElement final {
  identity::DefId field;
  identity::SemanticTypeId type;
  HirNodeId expression;
  ir::CompactSpan sourceSpan;
};

/// \brief One verified closed nominal aggregate expression.
struct HirNominalAggregateExpression final {
  HirNodeId node;
  identity::DefId definition;
  identity::SemanticTypeId type;
  zc::Vector<HirNominalAggregateElement> elements;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
  /// Field initializers evaluated in source order. Exclusive with constant elements.
  zc::Vector<HirEvaluatedAggregateElement> evaluatedElements{};
};

/// \brief One structural tuple whose elements are evaluated in source order.
struct HirTupleAggregateExpression final {
  HirNodeId node;
  identity::SemanticTypeId type;
  zc::Vector<HirNodeId> elements;
  ir::CompactSpan sourceSpan;
};

/// \brief A fixed array whose element expressions are evaluated in source order.
struct HirArrayAggregateExpression final {
  HirNodeId node;
  identity::SemanticTypeId type;
  zc::Vector<HirNodeId> elements;
  ir::CompactSpan sourceSpan;
};

enum class HirMatchPatternKind : uint8_t { Wildcard, Binding, Literal, Tuple, Struct, Enum };

/// \brief One checked constructor, test, or local binding in a recursive pattern.
struct HirMatchPattern final {
  HirMatchPatternKind kind;
  identity::SemanticTypeId type;
  HirLocalId local{};
  bool mutableBinding = false;
  zc::Maybe<checker::checked::CanonicalConstValue> value{};
  identity::SemanticTypeId tagType{};
  identity::DefId definition{};
  identity::DefId variant{};
  /// Projection from the parent's constructor. A variant's index follows its tag.
  uint32_t index = 0;
  identity::DefId field{};
  zc::Vector<HirMatchPattern> children{};
  ir::CompactSpan sourceSpan;
};

struct HirMatchArm final {
  HirMatchPattern pattern;
  HirNodeId guard;
  HirNodeId body;
};

/// \brief A match whose selected arm executes a statement block.
struct HirMatchStatement final {
  HirNodeId node;
  HirNodeId scrutinee;
  identity::SemanticTypeId scrutineeType;
  zc::Vector<HirMatchArm> arms;
  HirNodeId defaultArm;
  ir::CompactSpan sourceSpan;
};

/// \brief A match whose selected arm supplies an expression result.
struct HirMatchExpression final {
  HirNodeId node;
  HirNodeId scrutinee;
  identity::SemanticTypeId scrutineeType;
  zc::Vector<HirMatchArm> arms;
  HirNodeId defaultArm;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief Evaluate a fixed array once and execute the body for each element.
struct HirForInStatement final {
  HirNodeId node;
  HirNodeId collection;
  identity::SemanticTypeId arrayType;
  identity::SemanticTypeId indexType;
  identity::SemanticTypeId boolType;
  HirMatchPattern pattern;
  HirNodeId body;
  ir::CompactSpan sourceSpan;
};

/// \brief An element of an evaluated tuple value.
struct HirTupleProjectionExpression final {
  HirNodeId node;
  HirNodeId object;
  uint32_t index;
  identity::SemanticTypeId tupleType;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief A variant tag and its payload initializers in source order.
struct HirEnumConstructionExpression final {
  HirNodeId node;
  identity::DefId definition;
  identity::DefId variant;
  identity::SemanticTypeId type;
  zc::Vector<HirEvaluatedAggregateElement> elements;
  identity::SemanticTypeId tagType;
  checker::checked::CanonicalConstValue tag;
  ir::CompactSpan sourceSpan;
};

/// \brief One function-owned local binding with a layer-local identity.
struct HirLocalBinding final {
  HirNodeId node;
  HirLocalId local;
  identity::SemanticTypeId type;
  zc::Maybe<HirNodeId> initializer;
  ir::CompactSpan sourceSpan;
  /// The source initializer span survives compile-time folding even when no
  /// runtime initializer expression is emitted.
  zc::Maybe<ir::CompactSpan> initializerSpan;
  /// \brief Populated when the initializer carries a single DynErase coercion
  /// and a call reads the erased local as an argument or receiver. The MIR builder
  /// emits an Erase rvalue to construct the existential carrier.
  zc::Maybe<HirErasureRecord> erasure{};
  /// Whether this local provides mutable storage for a place borrow.
  bool mutableBinding = false;
  /// Whether a checked closure moves ownership from this storage.
  bool moveCaptured = false;
};

/// \brief One checked use of a function-local binding as a place expression.
struct HirLocalReferenceExpression final {
  HirNodeId node;
  HirLocalId local;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
};

/// \brief A read-only reference to an immutable module-scope `let` binding.
///
/// The node denotes the module's read-only global storage. Function bodies
/// read it as a value (`GlobalLoad`) and take its address on demand
/// (`GlobalAddr`); it is never a function-local place root.
struct HirGlobalReferenceExpression final {
  HirNodeId node;
  identity::DefId definition;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
};

/// \brief A fixed-array element projected from a local binding.
struct HirLocalIndexExpression final {
  HirNodeId node;
  HirLocalId local;
  HirNodeId index;
  identity::SemanticTypeId arrayType;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief One checked field projection rooted at a function-local binding.
struct HirLocalFieldProjectionExpression final {
  HirNodeId node;
  HirLocalId local;
  identity::DefId field;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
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
  ir::CompactSpan sourceSpan;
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
  ir::CompactSpan sourceSpan;
  ir::CompactSpan valueSpan;
};

/// \brief One verified write to a mutable function-local place.
struct HirLocalWriteStatement final {
  HirNodeId node;
  HirLocalId local;
  zc::Maybe<identity::DefId> field;
  identity::SemanticTypeId type;
  HirNodeId value;
  HirLocalWriteKind kind;
  ir::CompactSpan sourceSpan;
  ir::CompactSpan valueSpan;
  /// A checked element index when the destination is an array projection.
  HirNodeId index{};
  /// The checked erasure applied to the value of a whole-local write.
  zc::Maybe<HirErasureRecord> erasure{};
};

/// \brief One immutable function parameter retained from its checked signature.
struct HirParameter final {
  identity::CallableParameterKey key;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief One checked use of a function parameter as a place expression.
struct HirParameterReferenceExpression final {
  HirNodeId node;
  identity::CallableParameterKey parameter;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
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
  ir::CompactSpan sourceSpan;
  /// Shared field and literal type for the bool-producing comparison.
  identity::SemanticTypeId comparisonOperandType{};
  /// An evaluated argument expression, exclusive with the inline carriers.
  zc::Maybe<HirNodeId> expression{};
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
  ir::CompactSpan sourceSpan;
  HirLinkage linkage = HirLinkage::Internal;
};

/// \brief The address of a named function with a structural function type.
struct HirFunctionAddressExpression final {
  HirNodeId node;
  identity::DefId function;
  identity::SemanticTypeId functionType;
  ir::CompactSpan sourceSpan;
};

/// \brief A call through a function value evaluated before the arguments.
struct HirFunctionValueCallExpression final {
  HirNodeId node;
  HirNodeId function;
  identity::SemanticTypeId functionType;
  identity::SemanticTypeId resultType;
  zc::Vector<HirDirectCallArgument> arguments;
  ir::CompactSpan sourceSpan;
};

/// \brief A place captured in the canonical environment tuple field order.
struct HirClosureCapture final {
  HirNodeId place;
  identity::SemanticTypeId type;
  identity::SemanticTypeId fieldType;
  checker::checked::CaptureMode mode;
};

/// \brief Construction of a frame-local environment for one closure definition.
struct HirClosureEnvironmentExpression final {
  HirNodeId node;
  identity::DefId closure;
  identity::SemanticTypeId type;
  zc::Vector<HirClosureCapture> captures;
  ir::CompactSpan sourceSpan;
};

/// \brief Invocation of a known closure with its frame-local environment.
struct HirClosureCallExpression final {
  HirNodeId node;
  identity::DefId closure;
  HirNodeId environment;
  identity::SemanticTypeId environmentType;
  identity::SemanticTypeId environmentPointerType;
  identity::SemanticTypeId resultType;
  zc::Vector<HirDirectCallArgument> arguments;
  ir::CompactSpan sourceSpan;
  bool consumesEnvironment;
};

/// \brief Overwrite of a recursively lowered mutable place.
struct HirPlaceWriteStatement final {
  HirNodeId node;
  HirNodeId place;
  identity::SemanticTypeId type;
  HirNodeId value;
  ir::CompactSpan sourceSpan;
  ir::CompactSpan valueSpan;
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
  ir::CompactSpan sourceSpan;
  /// \brief The interface DefId when this call dispatches a dyn-trait method
  /// whose concrete type is not statically known, or none for a direct or
  /// devirtualized call.
  zc::Maybe<identity::DefId> interface;
  /// \brief Checker-resolved method-level monomorphization evidence, present
  /// together exactly for a generic direct/impl method call on a concrete
  /// receiver. Dyn and non-generic calls leave both absent so their identity
  /// and encoded bytes are unchanged.
  zc::Maybe<checker::checked::CanonicalSubstitutionId> substitution;
  zc::Maybe<checker::checked::WitnessArgumentsId> witnesses;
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
/// verifier checks the target identities and the enclosed argument reference.
struct HirTaskSpawnExpression final {
  HirNodeId node;
  identity::DefId callee;
  identity::DefId entryCallee;
  HirNodeId argument;
  identity::SemanticTypeId resultType;
  ir::CompactSpan sourceSpan;
};

/// \brief One verified task_join intrinsic call in semantic HIR (RFC 0066 G4).
///
/// The record is the HIR projection of the checker node-keyed TaskJoinFact.
/// `callee` is the body-less intrinsic definition and `handle` names the
/// lowered expression node that yields the consumed `Task<i64>` handle; the
/// join-once obligation and non-Copy marker are already enforced upstream, so
/// this node is the single Linear consumption. The result type is the unwrapped
/// scalar i64.
struct HirTaskJoinExpression final {
  HirNodeId node;
  identity::DefId callee;
  HirNodeId handle;
  identity::SemanticTypeId resultType;
  ir::CompactSpan sourceSpan;
};

/// \brief One checked unsafe block expression retained for ownership boundary lowering.
///
/// The body is the tail expression when present. A statement-only body yields Unit.
struct HirUnsafeBlockExpression final {
  HirNodeId node;
  HirNodeId body;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
  zc::Vector<HirNodeId> statements{};
};

/// \brief A lexical block that acknowledges unsafe operations in its statements.
struct HirUnsafeStatement final {
  HirNodeId node;
  zc::Vector<HirNodeId> statements;
  ir::CompactSpan sourceSpan;
};

/// \brief A reference created from the storage denoted by a place.
struct HirBorrowExpression final {
  HirNodeId node;
  HirNodeId place;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  type::semantic::Mutability mutability;
  ir::CompactSpan sourceSpan;
};

/// \brief A checked address-preserving conversion to a raw pointer.
struct HirPointerCastExpression final {
  HirNodeId node;
  HirNodeId operand;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  checker::checked::CastKind kind;
  ir::CompactSpan sourceSpan;
};

/// \brief The place reached through a reference or raw pointer.
struct HirDereferenceExpression final {
  HirNodeId node;
  HirNodeId operand;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  bool isRawPointer;
  ir::CompactSpan sourceSpan;
};

/// \brief An overwrite of a dereferenced place or one of its fields.
struct HirDereferenceWriteStatement final {
  HirNodeId node;
  HirNodeId target;
  zc::Maybe<identity::DefId> field;
  identity::SemanticTypeId targetType;
  identity::SemanticTypeId type;
  HirNodeId value;
  bool isRawPointer;
  ir::CompactSpan sourceSpan;
  ir::CompactSpan valueSpan;
  ir::CompactSpan targetSpan{};
};

/// \brief A field selected from a recursively lowered place.
struct HirFieldProjectionExpression final {
  HirNodeId node;
  HirNodeId object;
  identity::DefId field;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief A fixed-array element selected from a recursively lowered place.
struct HirIndexProjectionExpression final {
  HirNodeId node;
  HirNodeId object;
  HirNodeId index;
  identity::SemanticTypeId arrayType;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief A lexical scope whose last expression supplies its result.
struct HirScopeExpression final {
  HirNodeId node;
  zc::Vector<HirNodeId> statements;
  HirNodeId value;
  identity::SemanticTypeId type;
  ir::CompactSpan sourceSpan;
};

/// \brief A lexical scope whose enclosed statements execute for effects.
struct HirScopeStatement final {
  HirNodeId node;
  zc::Vector<HirNodeId> statements;
  ir::CompactSpan sourceSpan;
};

/// \brief Evaluate an expression and discard its result at the statement boundary.
struct HirDiscardStatement final {
  HirNodeId node;
  HirNodeId value;
  ir::CompactSpan sourceSpan;
};

/// \brief One checked primitive binary operation over two scalar expressions.
///
/// The operands share `operandType`. A comparison produces bool. An
/// arithmetic or bitwise operation produces a value of the operand type.
struct HirPrimitiveBinaryExpression final {
  HirNodeId node;
  HirNodeId left;
  HirNodeId right;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId type;
  HirValueCategory category;
  checker::PrimitiveOperation operation;
  ir::CompactSpan sourceSpan;
  /// True when this binary operation desugars a unary operation (`-x` -> `0 - x`,
  /// `+x` -> `x + 0`, `~x` -> `x ^ -1`, `!x` -> `x == false`). The synthetic
  /// operand has no AST node or checker-produced source fact.
  bool isUnaryDesugar = false;
  /// True when this binary write desugars a prefix or postfix
  /// increment/decrement (`++x` / `x++` -> `x = x + 1`).
  bool isIncrementDesugar = false;
  /// True when this binary write desugars a compound assignment
  /// (`x += 1` -> `x = x + 1`).
  bool isCompoundAssignmentDesugar = false;
};

/// \brief A checked boolean condition selecting one of two value expressions.
struct HirConditionalExpression final {
  HirNodeId node;
  HirNodeId condition;
  HirNodeId thenReturnValue;
  HirNodeId elseReturnValue;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
};

/// \brief A loop with an optional boolean condition and a source-ordered body.
struct HirLoopStatement final {
  HirNodeId node;
  /// Invalid for an unconditional loop.
  HirNodeId condition;
  zc::Vector<HirNodeId> body;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
  /// Source span of a trailing break or continue represented on this loop.
  zc::Maybe<ir::CompactSpan> breakSpan;
  zc::Maybe<ir::CompactSpan> continueSpan;
  /// Optional guard evaluated before the body, exiting the loop on true.
  HirNodeId breakCondition{};
  /// True when the trailing break targets an enclosing loop (labeled break).
  /// The MIR builder routes the body terminator to the enclosing loop's exit.
  bool breakTargetsEnclosing = false;
  /// True when the trailing continue targets an enclosing loop (labeled
  /// continue). The MIR builder routes the body terminator to the enclosing
  /// loop's header.
  bool continueTargetsEnclosing = false;
  /// True when the condition is evaluated after the body.
  bool isDoWhile = false;
  /// The for-loop update executed after the body and on continue.
  HirNodeId update{};
};

/// \brief A statement-level if/else with a local write on each arm.
///
/// Each write carries its own initialization or overwrite kind and optional
/// place projection. The condition evaluates to bool before selecting the arm.
struct HirConditionalLocalWriteStatement final {
  HirNodeId node;
  HirNodeId condition;
  HirNodeId thenWrite;
  /// Invalid when the false branch leaves the local unchanged.
  HirNodeId elseWrite;
  identity::SemanticTypeId type;
  HirValueCategory category;
  ir::CompactSpan sourceSpan;
};

/// \brief A statement-level conditional with lexical blocks for its arms.
struct HirIfStatement final {
  HirNodeId node;
  HirNodeId condition;
  HirNodeId thenBlock;
  HirNodeId elseBlock;
  ir::CompactSpan sourceSpan;
};

enum class HirLoopJumpKind : uint8_t { Break, Continue };

/// \brief A jump relative to its enclosing control targets.
struct HirLoopJumpStatement final {
  HirNodeId node;
  HirLoopJumpKind kind;
  /// Break counts loops and match statements. Continue counts loops.
  /// Zero names the innermost applicable target.
  uint32_t targetDepth;
  ir::CompactSpan sourceSpan;
};

/// \brief A return statement whose value may be absent for a Unit function.
struct HirReturnStatement final {
  HirNodeId node;
  identity::SemanticTypeId resultType;
  HirNodeId value;
  ir::CompactSpan sourceSpan;
};

/// \brief A checked postfix error operator (`?!` or `!!`).
///
/// `operandType` is the operand's canonical error-union value type. `type` is
/// the produced success component: `expr?!` and `expr!!` both yield the
/// success type. `residualType` is the operand shape's declared raises
/// component, which may itself be a union.
struct HirErrorOperatorExpression final {
  HirNodeId node;
  HirNodeId operand;
  checker::checked::ErrorOperatorKind kind;
  identity::SemanticTypeId type;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId residualType;
  /// The canonical i32 tag type and bool comparison-result type for the tag
  /// test. The HIR builder interns them so MIR can construct the Discriminant
  /// and Comparison rvalues without mutable store access.
  identity::SemanticTypeId tagType;
  identity::SemanticTypeId predicateType;
  ir::CompactSpan sourceSpan;
};

/// \brief Construction of the enclosing canonical error-union value.
///
/// The value may be the success component, one residual alternative, a subset
/// error union whose alternatives are contained in `type`, or `type` itself.
/// `type` is the canonical destination union; `successType` and
/// `residualType` are the enclosing callable's success and raises components.
struct HirErrorUnionConstructionExpression final {
  HirNodeId node;
  HirNodeId value;
  identity::SemanticTypeId type;
  identity::SemanticTypeId valueType;
  identity::SemanticTypeId successType;
  identity::SemanticTypeId residualType;
  /// The canonical i32 tag type and bool comparison-result type used when a
  /// subset union value is re-tagged into the destination.
  identity::SemanticTypeId tagType;
  identity::SemanticTypeId predicateType;
  ir::CompactSpan sourceSpan;
};

/// \brief One closed lexical block in immutable semantic HIR.
struct HirBlockStatement final {
  HirNodeId node;
  zc::Vector<HirNodeId> statements;
  ir::CompactSpan sourceSpan;
};

/// \brief One module-scope function or nominal method with a verified body.
/// An ordinary function leaves `receiver` unset;
/// an inherent method or invoked destructor sets its implicit `this` receiver (kept separate
/// from `parameters`, which lists only the explicit ordinary parameters).
struct HirFunctionDeclaration final {
  HirNodeId node;
  identity::DefId definition;
  identity::SemanticTypeId resultType;
  zc::Vector<HirParameter> parameters;
  zc::Maybe<HirParameter> receiver;
  HirVisibility visibility;
  HirLinkage linkage;
  ir::CompactSpan sourceSpan;
  HirNodeId body;
  zc::Maybe<HirNodeId> unsafeBlock;
  /// The checked erasure applied to a concrete value returned as an existential.
  zc::Maybe<HirErasureRecord> returnErasure = zc::none;
  /// Environment tuple transferred from the leading parameter upon a consuming call.
  zc::Maybe<identity::SemanticTypeId> ownedClosureEnvironment = zc::none;
  /// Set exactly for a callable with a `raises` clause. `resultType` is then
  /// the canonical error-union carrier `successType | raisesType`; `successType`
  /// and `raisesType` retain the verified contract components.
  zc::Maybe<identity::SemanticTypeId> successType = zc::none;
  zc::Maybe<identity::SemanticTypeId> raisesType = zc::none;
};

/// \brief One constant dependency retained on a module value declaration.
struct HirConstantDependency final {
  identity::DefId definition;
  identity::Sha256Digest digest;
};

/// \brief One restricted runtime initializer action body attached to a mutable
/// module binding declaration. The operations form a canonical acyclic
/// operation list whose root produces the binding value; nothing is inferred
/// from function vector order.
struct HirRuntimeInitializerExpression final {
  HirNodeId node;
  identity::SemanticTypeId type;
  zc::Vector<checker::constant_evaluation::RuntimeInitializerNode> operations;
  uint32_t root = 0;
  zc::Vector<identity::DefId> dependencies;
  ir::CompactSpan sourceSpan;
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
  ir::CompactSpan sourceSpan;
  HirNodeId pattern;
  HirNodeId initializer;
  zc::Maybe<checker::checked::CanonicalConstValue> constantValue;
  zc::Vector<HirConstantDependency> dependencies;
  uint32_t sourceOrdinal = 0;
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
  friend struct test::HirCandidateTestAccess;
};

/// \brief The payload kind stored in the dense, module-local node index.
enum class HirNodeKind : uint8_t {
  Invalid,
#define ZOM_HIR_NODE(kind, record, accessor) kind,
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE
};

/// \brief Immutable semantic HIR with module-local node identities.
class VerifiedHirModule final {
public:
  ~VerifiedHirModule() noexcept(false);
  VerifiedHirModule(VerifiedHirModule&&) noexcept;
  VerifiedHirModule& operator=(VerifiedHirModule&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedHirModule);

  /// \brief Return the immutable source provenance for this module's compact spans.
  ZC_NODISCARD const ir::SourceFileTable& sourceFiles() const noexcept;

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
  ZC_NODISCARD const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision()
      const noexcept;
  ZC_NODISCARD const ModuleInterfaceLineage& ownInterface() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const ModuleInterfaceLineage> visibleImportedInterfaces()
      const noexcept;
  ZC_NODISCARD const checker::checked::CheckedEvidenceLease& checkedEvidenceLease() const noexcept;
  ZC_NODISCARD const interface::borrow_evidence::VerifiedBorrowEvidenceLease& borrowEvidenceLease()
      const noexcept;
  /// \brief Returns the admitted checked-module capability retained by this HIR module.
  ZC_NODISCARD const VerifiedCheckedModule& admittedCheckedModule() const noexcept;
  ZC_NODISCARD zc::Maybe<HirNodeKind> lookupHirNodeKind(HirNodeId node) const noexcept;
#define ZOM_HIR_NODE(kind, record, accessor)                         \
  ZC_NODISCARD zc::ArrayPtr<const record> accessor() const noexcept; \
  ZC_NODISCARD zc::Maybe<const record&> accessor(HirNodeId node) const noexcept;
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE
  ZC_NODISCARD zc::Maybe<zc::String> dump() const;

private:
  ZC_NODISCARD ownership::AdmittedBoundModule retainAdmittedBoundModule() const;
  ZC_NODISCARD checker::CheckerIdentityAuthority retainIdentityAuthority() const;
  ZC_NODISCARD interface::borrow_evidence::BorrowEvidenceRepositoryCapability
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
      HirModuleCandidate&& candidate);
};

}  // namespace zomlang::compiler::hir
