// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/body/body-generic-bounds.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::body::detail {

using checked::CheckedFactGroup;

enum class BodyProductionKind : uint8_t {
  ScalarLiteral = 0x01,
  DirectCall = 0x0a,
  IdentifierReference = 0x0b,
  LocalWrite = 0x0c,
  OwnerLocalFieldReference = 0x0d,
  StructLiteral = 0x0e,
  OwnerLocalFieldWrite = 0x0f,
  ReferenceDereference = 0x10,
  Borrow = 0x11,
  ErrorOperator = 0x13,
  ConcreteMethodCall = 0x14,
  OwnerLocalMethodReference = 0x15,
  ReadIndex = 0x16,
  UnsafeBlock = 0x18,
  PrimitiveBinaryOperation = 0x19,
  ReceiverFieldWrite = 0x1a,
  PrimitiveUnaryOperation = 0x1b,
  IntegerCast = 0x1c,
  PointerCast = 0x33,
  ConditionalExpression = 0x1d,
  PostfixIncrement = 0x1e,
  EnumVariantValue = 0x1f,
  EnumVariantConstruction = 0x20,
  MatchExpression = 0x21,
  DereferenceWrite = 0x25,
  ArrayLiteral = 0x26,
  TupleLiteral = 0x29,
  ArrayElementWrite = 0x2a,
  ClosureValue = 0x2d,
  ScopeValue = 0x2e,
  StaticLength = 0x2f,
  DynUpcast = 0x30,
  LateLocalDeclaration = 0x31,
  TupleProjection = 0x32,
  Unsupported = 0x17
};

enum class MatchFactProfile : uint8_t {
  RecursivePatterns,
  BooleanSelect,
  UnitEnumDispatch,
};

// The compact scalar select and tag dispatch carry their own checked evidence.
MatchFactProfile matchFactProfile(const ast::Tree& tree, ast::NodeId node);

struct BodyProductionSite final {
  ast::NodeId node;
  checked::CheckedNodeKey key;
  CheckedFactGroup primaryGroup;
  BodyProductionKind production;
};

// RFC 0055 slice 2: straight-line classification of writes to immutable
// (let) owner locals. The body checker emits no initialization state and no
// ZOM4093; this registry is a pure AST-structural pre-pass that distinguishes:
//   - FirstInitialization: the first plain Assign to an initializer-less let
//     whose RHS is a Copy integer/bool literal or a parameter (a value that
//     cannot name the target, so the uninitialized slot is never read);
//   - ImmutableReinit: a write to an already-initialized let, or any later
//     write on the same straight-line path (the second write is ZOM4024);
//   - NotClassified: a compound/self-read/binary first write to an
//     initializer-less let, which stays Unsupported and drains ZOM4099.
// Only direct statements of a function/method/destructor body block are
// scanned; a write nested in an if/loop/match/inner block is slice 3 and stays
// fail-closed.
enum class LocalWriteClass : uint8_t { NotClassified, FirstInitialization, ImmutableReinit };

struct LocalWriteEntry {
  ast::NodeId assignment;
  LocalWriteClass classification;
};

// A plain write to the diamond target inside an arm after that arm's first
// initialization. The write is immutable re-mutation (ZOM4024).
struct DiamondExtraWrite {
  identity::DefId owner;
  ast::NodeId assignment;
};

// A trailing read of the target after a bounded diamond one arm leaves
// uninitialized. The read is rejected as ZOM4093 with a ZOM4094 note at the
// binding.
struct DiamondUninitRead {
  identity::DefId owner;
  ast::NodeId read;
  ast::NodeId bindingName;
};

struct LocalWriteRegistry {
  zc::Vector<LocalWriteEntry> entries;
  zc::Vector<DiamondExtraWrite> diamondExtraWrites;
  zc::Vector<DiamondUninitRead> diamondUninitReads;

  LocalWriteClass classify(ast::NodeId assignment) const noexcept {
    for (const auto& entry : entries) {
      if (entry.assignment == assignment) return entry.classification;
    }
    return LocalWriteClass::NotClassified;
  }

  bool recognizes(ast::NodeId assignment) const noexcept {
    return classify(assignment) != LocalWriteClass::NotClassified;
  }
};

struct OwnerLocalFieldShape final {
  binder::OwnerLocalBindingId binding;
  identity::SemanticTypeId receiverType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
  bool mutablePlace;
};

struct NominalFieldShape final {
  identity::DefId definition;
  identity::SemanticTypeId type;
  bool mutableField;
};

/// \brief Shape of a qualified enum variant access such as `Color::Red`. The
/// enum type is the nominal type of the enum definition; the variant is the
/// resolved enum variant definition; the discriminant is the variant's
/// explicit integer discriminant when the variant declares one (`Red = 10`),
/// otherwise its zero-based index within the enum's variant list; the payload
/// carries the variant's declared field types (empty for unit variants).
struct EnumVariantValueShape final {
  identity::SemanticTypeId enumType;
  identity::DefId variant;
  uint64_t discriminant;
  zc::Vector<identity::SemanticTypeId> payload;
};

/// \brief Why an enum pattern did not resolve to a variant shape.
///
/// The resolver has many ways not to produce a shape. Three of them describe
/// the source and are reported, one is drained as a capability gap, and the
/// rest mean the resolved facts disagree with each other and stay on the
/// checker invariant.
enum class EnumPatternMiss : uint8_t {
  kContract = 0,
  /// Nothing in scope carries the qualifier's name.
  kUnknownQualifier = 1,
  /// The qualifier names a declaration with members but no variants, or names
  /// an enum that declares no such variant.
  kUnknownMember = 2,
  /// The qualifier names a declaration this slice cannot analyse - a type
  /// alias, a type parameter, an imported non-enum nominal. Neither "cannot
  /// find" nor "no such member" states anything true about it.
  kNonEnumQualifier = 3,
  /// The qualifier names more than one enum. The user fixes this by writing a
  /// qualified path, which the slice does not resolve yet, so it is a
  /// capability gap rather than an error the arm can describe.
  kAmbiguousQualifier = 4
};

/// \brief Outcome of resolving an enum variant pattern against checked facts.
///
/// `shape` is present exactly when the pattern names a variant the body slice
/// can lower. Otherwise `miss` says why. For the reported misses `name` carries
/// the offending source name and `enumType` the type it was looked up in: the
/// qualifier alone for `kUnknownQualifier`, the member plus the type for
/// `kUnknownMember`.
struct EnumPatternResolution final {
  zc::Maybe<EnumVariantValueShape> shape;
  EnumPatternMiss miss = EnumPatternMiss::kContract;
  zc::Maybe<identity::SemanticIdentifier> name;
  zc::Maybe<identity::SemanticTypeId> enumType;
};

/// \brief Shape of an enum tuple-variant construction such as `Result::Ok(41)`.
/// The enum definition is the resolved enum; the enum type is its nominal
/// type; the variant is the resolved tuple-variant definition; the
/// discriminant is the variant's explicit integer discriminant when declared,
/// otherwise its zero-based source index; the payload carries the variant's
/// declared field types.
struct EnumVariantConstructionShape final {
  identity::SemanticTypeId enumType;
  identity::DefId enumDefinition;
  identity::DefId variant;
  uint64_t discriminant;
  zc::Vector<identity::SemanticTypeId> payload;
};

/// \brief Shape of `parameter.<field>` where `parameter` is an ordinary by-value
/// callable parameter of closed nominal struct type. The place root is the
/// callable parameter with one field projection; unlike the receiver shape it
/// carries no dereference.
struct ParameterFieldShape final {
  identity::CallableParameterId parameter;
  identity::SemanticTypeId receiverType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
};

/// \brief The implicit receiver of the inherent method enclosing a `this`
/// expression: the receiver parameter, the method and owner definitions, the
/// owner nominal type, the receiver reference type, and the receiver mode.
struct EnclosingMethodReceiver final {
  identity::CallableParameterId receiverParameter;
  identity::DefId methodDefinition;
  identity::DefId ownerDefinition;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId receiverReferenceType;
  bool receiverMutable;
};

/// \brief Resolved field access through the implicit `this` receiver of an
/// inherent method: the receiver parameter root, the owner nominal type, and
/// the projected field. `receiverMutable` records the callable receiver mode;
/// a place derived from a shared receiver is never a mutable place.
struct ThisReceiverFieldShape final {
  identity::CallableParameterId receiverParameter;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId receiverReferenceType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
  bool receiverMutable;
};

/// \brief Resolved field access through the implicit destruction place of a
/// destructor body: the owner nominal definition, the owner nominal type, a
/// mutable reference to that type, the projected field, and the field type.
///
/// RFC 0014 designs the destructor receiver as a DestructionPlace rather than
/// an ordinary callable receiver. The minimal slice admits `this.<field> =
/// <scalar-literal>` by resolving the owner nominal from the destructor's
/// enclosed signature scope and treating the place as mutable. Live destructor
/// field writes require the full RFC 0007/RFC 0014 DestructionPlace permission
/// analysis; the HIR builder dead-folds the store when the destructor is never
/// called.
struct DestructorFieldShape final {
  identity::DefId ownerDefinition;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId receiverReferenceType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
};

/// \brief One per-field concrete-to-existential erasure recorded inside a
/// struct literal. The field value's concrete type is erased to the declared
/// existential field type at MIR level via an Erase rvalue; the HIR builder
/// consumes the endpoints to build a HirErasureRecord for the MIR builder.
struct StructLiteralFieldErasure final {
  ast::NodeId valueNode;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId targetType;
  identity::ImplId impl;
  identity::DefId interface;
};

struct StructLiteralShape final {
  identity::DefId definition;
  identity::SemanticTypeId type;
  zc::Vector<checked::AggregateElementFact> elements;
  zc::Vector<StructLiteralFieldErasure> fieldErasures;
};

/// \brief A user-level error in a struct literal, classified so the production
/// site can drain it with a registered ZOM code instead of collapsing every
/// rejected literal into a MissingRequiredFact invariant.
struct StructLiteralRejection final {
  enum class Kind : uint8_t {
    UnknownField,
    MissingField,
    DuplicateField,
    UnsupportedIntegerField,
    UnsupportedFieldValue,
    TypeMismatch
  };
  Kind kind;
  zc::Maybe<identity::SemanticIdentifier> name;
  zc::Maybe<identity::DefId> field;
  zc::Maybe<identity::SemanticTypeId> actualType;
  zc::Maybe<identity::SemanticTypeId> expectedType;
};

using StructLiteralBuildResult = zc::Maybe<zc::OneOf<StructLiteralShape, StructLiteralRejection>>;

/// \brief The checked fixed-array type and its source-ordered elements.
struct ArrayLiteralShape final {
  identity::SemanticTypeId type;
  identity::SemanticTypeId elementType;
  zc::Vector<checked::AggregateElementFact> elements;
};

struct ArrayLiteralElementMismatch final {
  ast::NodeId element;
  uint32_t index;
  identity::SemanticTypeId expected;
  identity::SemanticTypeId actual;
};

struct ArrayLiteralLengthMismatch final {
  identity::SemanticTypeId expected;
  identity::SemanticTypeId elementType;
  uint64_t expectedLength;
  uint32_t actualLength;
};

struct UnsupportedArrayLiteral final {};

using ArrayLiteralBuildResult = zc::OneOf<ArrayLiteralShape, ArrayLiteralElementMismatch,
                                          ArrayLiteralLengthMismatch, UnsupportedArrayLiteral>;

/// \brief Shape of a primitive binary operation between two same-typed scalar
/// operands.
///
/// Each operand is a callable-parameter reference or a scalar literal of the
/// same primitive scalar type, with at least one parameter. `operation` is one
/// of the six relational comparisons (result type bool) or one of the twelve
/// arithmetic/bitwise operators (result type equal to `operandType`). Anything
/// else leaves the BinaryExpr production unsupported so the existing rejection
/// stands.
struct PrimitiveBinaryOperationShape final {
  ast::NodeId leftNode;
  ast::NodeId rightNode;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId resultType;
  PrimitiveOperation operation;
};

/// \brief One admitted primitive unary operation (`+` `-` `~` `!`) on a scalar
/// operand. The operand is a value reference (parameter or owner local) or a
/// scalar literal; at least one must be a reference. The HIR builder desugars
/// each to an equivalent binary operation, reusing the comparison-return path.
struct PrimitiveUnaryOperationShape final {
  ast::NodeId operandNode;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId resultType;
  PrimitiveOperation operation;
};

/// \brief Operand types of a binary operation the shape validator refused.
struct InvalidBinaryOperandTypes final {
  identity::SemanticTypeId leftType;
  identity::SemanticTypeId rightType;
  PrimitiveOperation operation;
  bool isComparison;
};

/// \brief Operand type of a unary operation the shape validator refused.
struct InvalidUnaryOperandTypes final {
  identity::SemanticTypeId operandType;
  PrimitiveOperation operation;
};

/// \brief Declared and produced types of a binary local initializer that disagree.
struct BinaryInitializerTypeMismatch final {
  identity::SemanticTypeId declaredType;
  identity::SemanticTypeId producedType;
};

/// \brief Name and declared parameter count of a dot-method call on an owner
/// local, resolved without the lowering shape's receiver-mutability and arity
/// gates.
///
/// The lowering shape (`concreteMethodCallShape`) returns one undifferentiated
/// none for every unlowered call, so ordinary user errors -- wrong argument
/// count, an identifier argument, an unknown method -- would otherwise collapse
/// into a MissingRequiredFact invariant. This resolver returns none only for
/// sites that are not dot-method calls on a resolved owner-local receiver of a
/// non-generic nominal type. A uniquely resolved inherent method reports its
/// declared binding name and parameter count; an unknown or ambiguous member
/// name keeps the source spelling with `methodResolved == false`.
struct ReceiverMethodCallName final {
  identity::DeclaredDefinitionName name;
  bool methodResolved;
  uint32_t parameterCount;
};

struct DirectCallableShape final {
  identity::DefId callee;
  identity::SemanticTypeId calleeType;
  identity::SemanticTypeId success;
  zc::Maybe<identity::SemanticTypeId> raises;
  zc::Vector<identity::SemanticTypeId> parameters;
};

/// \brief One resolved generic direct call: the resolved parameter mapping in
/// canonical generic-parameter order plus the substituted scalar shape.
/// `carrierAdmitted` covers all type arguments, including unused ones, and
/// the result. The call checks value arguments before reporting ZOM4099.
struct GenericCallAdmission final {
  identity::DefId callee;
  checked::SubstitutionData substitution;
  identity::SemanticTypeId calleeType;
  zc::Vector<identity::SemanticTypeId> parameters;
  identity::SemanticTypeId success;
  zc::Maybe<identity::SemanticTypeId> raises;
  bool carrierAdmitted;
  checked::WitnessArgumentsData witnesses;
  GenericBoundsDisposition boundsDisposition = GenericBoundsDisposition::Unbounded;
  identity::DefId missingBound;
  identity::SemanticTypeId missingSubject;
};

/// \brief Resolved closure value: the anonymous closure definition and its
/// structural function type.
struct ClosureValueShape final {
  identity::DefId closure;
  identity::SemanticTypeId functionType;
};

struct ConcreteMethodCallShape final {
  ast::NodeId receiverNode;
  identity::DefId method;
  identity::SemanticTypeId receiverSourceType;
  identity::SemanticTypeId receiverParameterType;
  identity::SemanticTypeId calleeType;
  identity::SemanticTypeId success;
  signature::ReceiverMode receiverMode;
  zc::Vector<identity::SemanticTypeId> parameters;
  /// \brief The selected impl when this shape devirtualizes a dyn-trait call,
  /// or none for a direct concrete-method call.
  zc::Maybe<identity::ImplId> devirtualizedImpl;
  /// \brief The interface DefId when this shape dispatches a dyn-trait method
  /// call whose concrete type is not statically known, or none for a direct
  /// concrete-method or devirtualized call.
  zc::Maybe<identity::DefId> dynInterface;
  /// \brief Method-level ground substitution for a checker-admitted generic
  /// method call. Absent for every non-generic and dyn call, which keeps the
  /// call edge a Source identity and the canonical bytes unchanged.
  zc::Maybe<checked::SubstitutionData> genericSubstitution;
  /// \brief Solved bound evidence for the generic method. The canonical empty
  /// witness is used for unbounded methods; bounded methods carry one row per
  /// declared bound, including the selected impl's associated-type bindings.
  checked::WitnessArgumentsData genericWitnesses;
  /// \brief False when the substituted carrier set leaves the scalar
  /// monomorphization slice; ordinary argument diagnostics still take
  /// precedence before the capability drain.
  bool genericCarrierAdmitted = true;
  GenericBoundsDisposition genericBounds = GenericBoundsDisposition::Unbounded;
  identity::DefId genericMissingBound;
  identity::SemanticTypeId genericMissingSubject;
  /// \brief The method's declared raises type when the resolved method is a
  /// raising concrete call, or none for ordinary and still-gated method shapes.
  zc::Maybe<identity::SemanticTypeId> raises = zc::none;
};

// RFC 0066 G2b: join-once obligation. The handle behind a Move-receiver method
// call must be joined exactly once on one straight-line path that dominates
// every function exit. This is a pure AST-structural pre-pass over the bound
// module, the same architecture as the LocalWriteRegistry: it reads binder
// resolutions and published Move-receiver signatures but never a checked fact,
// and every shape the block walk cannot prove fails closed with ZOM4095 plus
// one condition-specific note. General alias tracking and the MIR-level move
// chain remain G4 ownership-overlay work.
enum class JoinOnceCondition : uint8_t {
  Conditional,
  Parameter,
  Returned,
  StoredInField,
  Repeated,
  NotDominated,
  Unjoined,
  AnonymousSpawn,
  // RFC 0062: a spawn child of a `scope` block that the scope cannot account
  // for, either because nothing joins it inside the scope or because the handle
  // leaves the scope.
  ScopeChild
};

// Shape probes use the type when it is available. Local annotations are
// checked with their diagnostics before any body facts are produced.
zc::Maybe<identity::SemanticTypeId> probeSourceType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId syntax,
    const cross_module::ImportedSignatureView* importedSignatures,
    const signature::VerifiedSignatureFacts* localSignatures = nullptr);

zc::Maybe<const signature::ValueSignature&> valueSignatureOf(
    const signature::VerifiedSignatureFacts& facts, identity::DefId definition);
zc::Maybe<const signature::ValueSignature&> valueSignatureOf(
    const signature::VerifiedSignatureFacts& facts,
    const cross_module::ImportedSignatureView* importedSignatures, identity::DefId definition);

checked::CheckedNodeKey cloneNodeKey(const checked::CheckedNodeKey& key);

checked::CheckedFactsInvariantRejected rejectInvariant(
    signature::CheckerInvariantKind kind, identity::ModuleId module, uint32_t ordinal,
    zc::Maybe<identity::DefId>&& owner = zc::none, zc::Maybe<ast::NodeId>&& node = zc::none,
    zc::Maybe<identity::SourceSpan>&& span = zc::none,
    zc::Vector<uint32_t>&& structuralFieldPath = zc::Vector<uint32_t>());

checked::CheckedFactsInvariantRejected rejectRecoveryInvariant(
    inference::InferenceRecoveryRejected&& rejection);

zc::Maybe<const binder::PatternBindingSite&> patternBindingSite(
    const binder::DefinitionInventory& inventory,
    const binder::MaterializedDefinitionInventoryEntry& definition);

zc::Maybe<identity::DefId> initializerOwner(const CheckerBoundModuleView& boundModule,
                                            ast::NodeId initializer);

bool subtreeContains(const ast::Tree& tree, ast::NodeId root, ast::NodeId target);

// RFC 0060 R2: the admitted keyword spawn is a zero-modifier, no-priority
// `spawn f(a)` whose body is an ExpressionStatement wrapping a single
// CallExpression. Returns that inner call node, or none for block/modifier
// spawns and any non-call body. Mirrors the surface-admission structural gate
// so the checker and ownership layer admit exactly the same shape.
zc::Maybe<ast::NodeId> callFormSpawnInnerCall(const ast::Tree& tree, ast::NodeId spawnNode);

// True when `callNode` is the ordinary entry call nested inside an admitted
// zero-modifier keyword spawn (`spawn f(a)`). The task whitelist pre-pass and
// the TaskSpawnFact own entry/argument validation; this recognizes only the
// structural containment so the generic direct-call rail can widen exactly the
// spawn entry's i64 argument carrier without touching unrelated callers.
bool isCallFormSpawnInnerCall(const ast::Tree& tree, ast::NodeId callNode);

bool isOwnerLocalPattern(const CheckerBoundModuleView& boundModule, ast::NodeId node);

/// \brief Returns the innermost body-owning definition whose subtree contains
/// `node`.
///
/// Depth is the definition's owner-chain length, so the deepest match wins. Two
/// distinct definitions at the same depth would make the owner ambiguous, which
/// fails closed with none rather than guessing.
///
/// This admits every kind that owns a body, not just `Function`. A source
/// diagnostic needs an owner to build its recovery root, so restricting this to
/// `Function` silently disabled every owner-scoped diagnostic inside a method,
/// constructor, or destructor -- the refusal fell through to the invariant rail
/// with a fully diagnosed user error already in hand.
zc::Maybe<identity::DefId> enclosingBodyOwner(const CheckerBoundModuleView& boundModule,
                                              ast::NodeId node);

/// \brief True when a method definition is a concrete method with a body
/// supplied by a standalone `impl Interface for Type` block (an Implementation
/// stable owner). Interface requirement declarations are not impl-owned;
/// inherent struct/class methods are owned by their nominal, not by an impl.
bool providedByImplWithBody(const CheckerBoundModuleView& boundModule,
                            const binder::MaterializedDefinitionInventoryEntry& definition);

/// \brief True when an impl method's signature declares a shared or mutable
/// borrowed receiver with no raises or ABI suffix. Mirrors the HIR builder's
/// `methodReceiverIsBorrowed` admission predicate so the two gates agree.
bool implMethodReceiverIsBorrowed(const BodyCheckingInput& input, identity::DefId method);

zc::Maybe<identity::DefId> returnValueOwner(const CheckerBoundModuleView& boundModule,
                                            ast::NodeId value);

zc::Maybe<identity::SemanticTypeId> callableSuccess(const signature::VerifiedSignatureFacts& facts,
                                                    identity::DefId callable);

zc::Maybe<identity::SemanticTypeId> callableRaises(const signature::VerifiedSignatureFacts& facts,
                                                   identity::DefId callable);

/// \brief True for a module-local function with a verified foreign C calling convention.
bool isExternCdecl(const signature::VerifiedSignatureFacts& facts, identity::DefId callable);

/// \brief Returns the intrinsic role declared on a callable definition, or
/// none when the definition is not an intrinsic or its signature is not
/// uniquely resolvable. Role identity, not spelling, selects task facts.
zc::Maybe<ast::CoreIntrinsicRole> callableIntrinsicRole(
    const signature::VerifiedSignatureFacts& facts, identity::DefId callable);

/// \brief Resolves the canonical handle type returned by the session-registered
/// task_spawn intrinsic, or none when the role is unoccupied. An unannotated
/// keyword spawn binding (`let h = spawn f(a);`) has no declared annotation,
/// and the non-exported intrinsic is absent from the importer's signature
/// view, so the ground success type (`Task<i64>` under the current role
/// contract) recorded on the registry at occupation time is the only
/// canonical source for the handle node type.
zc::Maybe<identity::SemanticTypeId> taskSpawnIntrinsicHandleType(const BodyCheckingInput& input);

/// \brief Constructs the canonical error-union type `success | raises` for a
/// raising call. Flattens nested unions, sorts alternatives by their canonical
/// key encoding, and deduplicates. Returns none when canonicalization fails.
zc::Maybe<identity::SemanticTypeId> canonicalErrorUnionType(const BodyCheckingInput& input,
                                                            identity::SemanticTypeId success,
                                                            identity::SemanticTypeId raises);

/// \brief True when the residual type is accepted by the enclosing raises
/// type: either identical, or the enclosing raises is a union containing the
/// residual as an alternative.
bool residualAcceptedByRaises(const BodyCheckingInput& input, identity::SemanticTypeId residual,
                              identity::SemanticTypeId enclosingRaises);

zc::Maybe<identity::SemanticTypeId> valueType(const signature::VerifiedSignatureFacts& facts,
                                              identity::DefId definition);

zc::Maybe<identity::DefId> resolvedDefinition(const binder::ImmutableBindingMetadata& bindings,
                                              ast::NodeId node);

zc::Maybe<binder::OwnerLocalBindingId> resolvedOwnerLocal(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node);

zc::Maybe<identity::CallableParameterId> resolvedCallableParameter(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node);

zc::Maybe<ast::NodeId> ownerLocalInitializer(const CheckerBoundModuleView& boundModule,
                                             binder::OwnerLocalBindingId binding);

bool isStaticLengthMember(const CheckerBoundModuleView& boundModule, ast::NodeId node);

zc::Maybe<identity::SemanticTypeId> ownerLocalBindingType(
    const BodyCheckingInput& input, binder::OwnerLocalBindingId binding,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);
zc::Maybe<identity::SemanticTypeId> ownerLocalReferenceType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves the type a scope expression produces without reading the
/// scope's own node-type fact: unit when the block has no trailing expression,
/// otherwise the trailing expression's type. The tail's own site may run after
/// the scope, so a missing fact is resolved structurally from the same leaves
/// the reference and binary productions use; those productions independently
/// recompute and verify the same type, so the two agree. Returns none when the
/// trailing expression's type cannot be resolved at all, which leaves the
/// consumer unproduced and drains at the capability boundary rather than
/// silently typing the scope as unit.
zc::Maybe<identity::SemanticTypeId> scopeValueType(
    const BodyCheckingInput& input, ast::NodeId scopeNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<identity::SemanticTypeId> ownerLocalInitializerDeclaredType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId initializer,
    const cross_module::ImportedSignatureView* importedSignatures);

zc::Maybe<const type::semantic::ExistentialTypeData&> existentialType(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type);

// Reads the existential payload of `type` when it is in the erasable slice.
zc::Maybe<const type::semantic::ExistentialTypeData&> erasableExistentialType(
    type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type);

zc::Maybe<const type::semantic::ExistentialTypeData&> singlePrincipalExistentialType(
    type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type);

zc::Maybe<identity::SemanticTypeId> dynLiteralOrCallInitializerTarget(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId initializer,
    const cross_module::ImportedSignatureView* importedSignatures);

zc::Maybe<identity::SemanticTypeId> dynAssignmentTarget(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId assignment,
    const cross_module::ImportedSignatureView* importedSignatures);

zc::Maybe<zc::Vector<identity::DefId>> resolveDynUpcastPath(
    const BodyCheckingInput& input, const type::semantic::ExistentialTypeData& source,
    const type::semantic::ExistentialTypeData& target);

// Resolves the return type annotation of a function definition, or none when
// the definition is not a function declaration with a return annotation.
zc::Maybe<identity::SemanticTypeId> functionReturnType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, identity::DefId function,
    const cross_module::ImportedSignatureView* importedSignatures);

// Statically decides whether an identifier initializer already carries the
// declared erasable existential, making the assignment an identity copy that
// needs no DynErase. It mirrors the producer's identifier type resolution
// without depending on facts produced later, reading every terminal type from
// its closed source annotation (the same resolver that produces `declared`,
// so equal annotations intern to equal type ids):
//   - a callable parameter contributes its parameter annotation;
//   - an annotated owner local contributes its annotation;
//   - an unannotated local transparently follows its initializer chain (a bare
//     reference, direct call, or guaranteed cast to the declared type).
// Returns true only on a proven same-existential source; every unprovable
// shape is treated as a potential erasure so the requirement never under-counts
// a coercion the producer actually records.
bool isIdentityExistentialInitializer(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId node, identity::SemanticTypeId declared,
    unsigned depth, const cross_module::ImportedSignatureView* importedSignatures);

// Statically decides whether a return expression already carries the enclosing
// function's erasable existential return type, making the return an identity
// copy that needs no DynErase. Reuses the identifier-chain identity test for
// identifier returns and extends it to direct call and guaranteed cast results.
bool isIdentityExistentialReturn(const CheckerBoundModuleView& boundModule,
                                 const CheckerIdentityAuthority& identities,
                                 type::SemanticTypeStore& semanticTypes, ast::NodeId node,
                                 identity::SemanticTypeId declared, unsigned depth,
                                 const cross_module::ImportedSignatureView* importedSignatures);

// Selects the unique non-generic impl that erases `concrete` to the
// existential's principal interface. Returns none when no impl applies; the
// frozen coherent view guarantees at most one impl for a concrete self type.
zc::Maybe<identity::ImplId> selectDynEraseImpl(
    const BodyCheckingInput& input, identity::SemanticTypeId concrete,
    const type::semantic::ExistentialTypeData& existential);

bool isMutableOwnerLocalBinding(const CheckerBoundModuleView& boundModule,
                                binder::OwnerLocalBindingId binding);
bool isMutableOwnerLocal(const CheckerBoundModuleView& boundModule, ast::NodeId reference);

// A plain local write to a mutable owner local: the structural shape plus the
// existing mutability requirement. All current scalar-write call sites keep
// this behavior; an initializer-less let write is recognized separately by the
// LocalWriteRegistry.
bool isSimpleLocalWrite(const CheckerBoundModuleView& boundModule, ast::NodeId assignment);

LocalWriteRegistry buildLocalWriteRegistry(const CheckerBoundModuleView& boundModule);

bool isSimpleOwnerLocalFieldWrite(const CheckerBoundModuleView& boundModule,
                                  ast::NodeId assignment);

/// \brief Classifies `a[<const>] = <scalar literal>` on a mutable fixed-size
/// array local inside a function body.
///
/// Structural only: the base must name a mutable owner local whose initializer
/// is an array literal, the index must be an integer literal, and the written
/// value must be a scalar literal. The element type match and index bounds are
/// validated at fact production. The write is dead when the enclosing return
/// folds from the same array: the read folds to a constant and the write
/// elides at the HIR level.
bool isSimpleArrayElementWrite(const CheckerBoundModuleView& boundModule, ast::NodeId assignment);

/// \brief Classifies `this.<field> = <scalar literal>` inside a method body.
/// Structural only: whether the enclosing method's receiver is mutable is
/// authorized against the callable signature at fact production, so a write
/// through a shared receiver drains there instead of being admitted here.
bool isSimpleReceiverFieldWrite(const CheckerBoundModuleView& boundModule, ast::NodeId assignment);

bool isDereferenceWrite(const ast::Tree& tree, ast::NodeId assignment);
bool isBorrowOperand(const ast::Tree& tree, ast::NodeId node);

zc::Maybe<NominalFieldShape> nominalFieldShape(const BodyCheckingInput& input,
                                               const type::semantic::NominalTypeData& instantiated,
                                               zc::StringPtr propertyName);

/// \brief Resolves a definition's signature from the requester's imported view.
///
/// A definition the requester imported by name belongs to the module's lookup
/// surface; a definition reached only through another published signature (an
/// enum variant, a field) belongs to its support surface. Both are published
/// facts of the imported module, so a cross-module reference must consult both
/// before concluding the definition is unpublished.
zc::Maybe<const signature::SemanticSignature&> importedDefinitionSignature(
    const BodyCheckingInput& input, identity::DefId definition);

/// \brief Resolves a qualified enum variant access `Enum::Variant`. The base
/// identifier must resolve to an enum definition and the member must name a
/// unit variant (empty payload) of that enum. The enum type is interned as a
/// closed nominal type.
zc::Maybe<EnumVariantValueShape> enumVariantValueShape(const BodyCheckingInput& input,
                                                       ast::NodeId node);

/// \brief Resolves an enum variant pattern `Enum::Variant` in a match arm.
///
/// The ModulePath must have exactly two segments: the enum name and the
/// variant name. The binder produces no node binding for those segments, so the
/// enum is resolved by name: first among this module's declarations, then among
/// the published nominal signatures of the modules this one imported. The
/// variant is resolved through the enum's nominal signature, and its
/// discriminant is the value the declaring module published with that
/// variant's signature: the written literal when declared, otherwise its
/// zero-based source index.
EnumPatternResolution resolveEnumPatternVariant(const BodyCheckingInput& input,
                                                ast::NodeId patternNode,
                                                identity::SemanticTypeId expectedType);

zc::Maybe<identity::SemanticTypeId> internEnumNominalType(const BodyCheckingInput& input,
                                                          identity::DefId enumDefinition);

zc::Maybe<const signature::SemanticSignature&> patternDefinitionSignature(
    const BodyCheckingInput& input, identity::DefId definition);

zc::Maybe<zc::Vector<identity::SemanticTypeId>> specializeEnumPatternPayload(
    const BodyCheckingInput& input, const type::semantic::NominalTypeData& subject,
    const signature::EnumVariantSignature& variant);

/// \brief Resolves an enum tuple-variant construction `Enum::Variant(args)`.
/// The node must be a CallExpression whose callee is a qualified member access
/// naming a tuple variant (non-empty payload) of an enum definition. The enum
/// type is interned as a closed nominal type.
zc::Maybe<const signature::SemanticSignature&> enumPayloadConstructor(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    zc::ArrayPtr<const signature::SemanticSignature> signatures,
    zc::Maybe<const cross_module::ImportedSignatureView&> importedSignatures, ast::NodeId call);
zc::Maybe<uint64_t> resolvedVariantDiscriminant(
    const signature::EnumVariantDiscriminant& discriminant);

zc::Maybe<EnumVariantConstructionShape> enumVariantConstructionShape(const BodyCheckingInput& input,
                                                                     ast::NodeId node);

zc::Maybe<OwnerLocalFieldShape> ownerLocalFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<ParameterFieldShape> parameterFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves the implicit receiver of the method enclosing a `this`
/// expression. Both a shared const receiver and a mutating mutable receiver are
/// accepted; the caller applies the slice-specific mode gate.
///
/// An inherent method names its owner through the member-signature scope. An
/// impl method's signature is module-scoped because its enclosing owner is an
/// impl rather than a definition, so its owner nominal is read from the self
/// type recorded on the verified impl head.
zc::Maybe<EnclosingMethodReceiver> enclosingMethodReceiver(const BodyCheckingInput& input,
                                                           ast::NodeId object);

/// \brief Resolves `this.field` inside an inherent method body to the
/// receiver parameter and field definition. Both a shared const receiver and a
/// mutating mutable receiver are accepted; the receiver source type is read from
/// the typed `this` expression and its mutability is returned to the caller.
zc::Maybe<ThisReceiverFieldShape> thisReceiverFieldShape(const BodyCheckingInput& input,
                                                         ast::NodeId node);

/// \brief Resolves the owner nominal definition of the destructor enclosing a
/// `this` expression. The destructor's signature scope is
/// ModuleDefinitionSignatureScope (the binder classifies it as a module-scope
/// callable), so the owner nominal cannot be read from the signature scope.
/// Walk the destructor's stable owners to find the enclosing nominal.
zc::Maybe<identity::DefId> destructorOwnerDefinition(const BodyCheckingInput& input,
                                                     ast::NodeId object);

/// \brief Resolves `this.field` inside a destructor body to the owner nominal
/// and field definition. The destruction place is always mutable.
zc::Maybe<DestructorFieldShape> destructorFieldShape(const BodyCheckingInput& input,
                                                     ast::NodeId node);

/// \brief The integer primitive kind of `type`, or none for non-integers.
zc::Maybe<type::semantic::PrimitiveKind> integerPrimitiveKind(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type);

StructLiteralBuildResult buildStructLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves a tuple literal against its element types and builds the
/// per-element aggregate facts. The tuple type is inferred from the element
/// types produced by the scalar-literal pre-pass. Returns none when the node
/// is not a tuple literal, any element is not a scalar literal, or an element
/// type fact is missing.

zc::Maybe<identity::SemanticTypeId> callableParameterBindingType(
    const BodyCheckingInput& input, identity::CallableParameterId parameter);
zc::Maybe<identity::SemanticTypeId> callableParameterReferenceType(const BodyCheckingInput& input,
                                                                   ast::NodeId node);

bool isUpdateOperand(const ast::Tree& tree, ast::NodeId node);
bool isIndexAssignmentTarget(const ast::Tree& tree, ast::NodeId node);
bool isProjectionBase(const ast::Tree& tree, ast::NodeId node);

zc::Maybe<checked::MarkerEvidence> copyEvidence(const BodyCheckingInput& input,
                                                identity::SemanticTypeId subject);

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the six relational comparisons of same-typed scalars.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. Strict identity (`===` / `!==`) and every arithmetic, bitwise, or
/// logical operator return none so their existing rejection stands.
zc::Maybe<PrimitiveOperation> scalarComparisonOperation(ast::BinaryOperatorKind syntax);

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the twelve arithmetic or bitwise operators of same-typed scalars, or one
/// of the two logical short-circuit operators (`&&` / `||`) on bool operands.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. The six relational comparisons (handled by
/// `scalarComparisonOperation`) and strict identity return none so their
/// existing handling stands. Unlike a comparison, the result type of the
/// arithmetic and bitwise operators is the operand type, not bool; the logical
/// operators also produce bool, but their operand type is bool too, so the
/// same contract holds.
zc::Maybe<PrimitiveOperation> scalarArithmeticOperation(ast::BinaryOperatorKind syntax);

/// \brief True when the node is the condition of an enclosing `if`, `while`,
/// or `for` statement. An arithmetic result is not bool, so it is not lowerable
/// as a condition and stays unsupported there; a comparison result is bool and
/// is lowerable in both positions.
bool isConditionPosition(const CheckerBoundModuleView& boundModule, ast::NodeId node);

/// \brief Resolves a semantic type id to its primitive kind, or none for a
/// non-primitive (nominal, structural, or unknown) type.
zc::Maybe<type::semantic::PrimitiveKind> primitiveKindOf(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id);

zc::Maybe<identity::SemanticTypeId> internPrimitiveKind(const BodyCheckingInput& input,
                                                        type::semantic::PrimitiveKind kind);

zc::Maybe<identity::SemanticTypeId> unannotatedBinaryInitializerType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes, unsigned depth);

/// \brief Classifies a refused binary operation as ill-typed, not unsupported.
///
/// `primitiveBinaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (nested operands, literal-vs-literal,
/// short-circuit operators), and operands whose types the operator is simply not
/// defined for. The first is a compiler-capability boundary and stays on the
/// invariant rail; the second is a user error and must reach the source rail as
/// `ZOM4029` for a comparison or `ZOM4028` for an arithmetic or bitwise
/// operation. Both operands must resolve to a type for the answer to be
/// trustworthy, so this returns none when either type is unknown, leaving the
/// existing fail-closed rejection in place.
///
/// An operation is ill-typed when the operand types differ, or when they agree
/// on a type the operator is not defined for (any non-scalar, including `Null`
/// and every nominal type).
zc::Maybe<InvalidBinaryOperandTypes> invalidBinaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Classifies a refused unary operation as ill-typed, not unsupported.
///
/// `primitiveUnaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (a bare literal with no reference
/// anchor, an unresolvable operand), and an operand type the operator is simply
/// not defined for. The first is a compiler-capability boundary and stays on
/// the invariant rail; the second is a user error and must reach the source
/// rail as `ZOM4132`. The operand must resolve to a type for the answer to be
/// trustworthy, so this returns none when the type is unknown, leaving the
/// existing fail-closed rejection in place.
zc::Maybe<InvalidUnaryOperandTypes> invalidUnaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<BinaryInitializerTypeMismatch> binaryInitializerTypeMismatch(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Returns the resolved method when a well-formed shared-receiver
/// inherent method call on an immutable owner local cannot be lowered yet.
///
/// This mirrors concreteMethodCallShape's gates exactly, with the two receiver
/// choices inverted: the receiver is an immutable (`let`) owner local rather
/// than a `mut` one, and the resolved method's receiver mode is Shared rather
/// than Mutable. The later HIR/MIR/LIR phases do not admit this shape, so it
/// must reach a capability rejection (ZOM4125) instead of an invariant. Returns
/// none for every shape the mutable rail accepts or for malformed input, so
/// those keep their existing diagnostics.
zc::Maybe<identity::DeclaredDefinitionName> unsupportedSharedReceiverInherentMethodCall(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode);

zc::Maybe<ReceiverMethodCallName> receiverMethodCallName(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode);

/// \brief Returns the binary operator the checker does not yet implement.
///
/// Surface admission is deliberately operator-agnostic: it admits every
/// relational, arithmetic, bitwise, and logical short-circuit `BinaryExpr` of
/// the supported shape and leaves operator support to the checker, keeping that
/// contract in one place. The checker supports the six relational, the twelve
/// arithmetic and bitwise, and the two logical short-circuit operations.
/// `===` and `!==` are specified language syntax that it does not implement
/// yet, and reporting a compiler invariant for spec'd syntax is wrong --
/// `ZOM4103` says so honestly, mirroring the `ZOM4095`-`ZOM4099` family that
/// covers unadmitted body syntax.
///
/// Returns none for a supported operator, and for a syntax that maps to no
/// primitive operation at all, so those keep their existing rejection.
zc::Maybe<PrimitiveOperation> unsupportedBinaryOperator(const BodyCheckingInput& input,
                                                        ast::NodeId node);

/// \brief True for a supported primitive comparison/arithmetic binary that has
/// no operand the local-binary slice can derive a value type from.
///
/// The shape validator resolves an operand from a callable parameter, an earlier
/// owner local, or a one-level nested binary; a scalar literal alone carries no
/// type. An identifier that resolves to neither a parameter nor a local (a
/// module-level function used as a value, `g + 1`) therefore leaves the binary
/// un-producible. Surface admission structurally lets the binary through, so the
/// checker must drain it as ZOM4099 here rather than falling to an invariant.
/// A literal-vs-literal comparison in a condition position is admitted because
/// the literal NodeType facts supply the operand type. Operands outside the
/// local-binary universe (receiver-field member reads in a method) are
/// deliberately left to their own production path.
bool primitiveBinaryLacksReferenceOperand(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<PrimitiveBinaryOperationShape> primitiveBinaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<PrimitiveUnaryOperationShape> primitiveUnaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<const signature::CallableSignature&> sameModuleCallable(const BodyCheckingInput& input,
                                                                  identity::DefId callee);

/// \brief Enumerate canonical captures needed by each closure environment.
zc::Vector<checked::CaptureFactRequirement> closureCaptureRequirements(
    const CheckerBoundModuleView& boundModule);

/// \brief Resolve a closure literal or an immutable local alias to its closure syntax.
zc::Maybe<ast::NodeId> closureInitializer(const BodyCheckingInput& input, ast::NodeId valueNode);

/// \brief Return the closest closure enclosing a body node.
zc::Maybe<identity::DefId> enclosingClosure(const BodyCheckingInput& input, ast::NodeId node);

/// \brief Resolve a fully annotated closure and its structural function type.
zc::Maybe<ClosureValueShape> closureValueShape(const BodyCheckingInput& input, ast::NodeId node);

zc::Maybe<DirectCallableShape> directCallableShape(const BodyCheckingInput& input,
                                                   ast::NodeId calleeNode);

zc::Maybe<DirectCallableShape> directCallShape(const BodyCheckingInput& input,
                                               ast::NodeId callNode);

zc::Maybe<const type::semantic::TypeData&> lookupTypeData(const BodyCheckingInput& input,
                                                          identity::SemanticTypeId id);

zc::Maybe<identity::SemanticTypeId> internTypeData(const BodyCheckingInput& input,
                                                   type::semantic::TypeData&& data);

/// \brief True when a semantic type is an admitted monomorphization carrier
/// (i32/i64/bool, optionally Unit for a result position).
bool isMonoSliceCarrier(const type::semantic::TypeData& data, bool unitResult = false);

/// \brief Resolves one call to a generic free function under the RFC 0056
/// first-slice rules. `zc::none` means the shape stays on the capability
/// drain (ZOM4099); a rejection is a precise user diagnostic.
zc::Maybe<zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>>
resolveGenericDirectCall(const BodyCheckingInput& input, const BodyProductionSite& site,
                         uint32_t ownerOrdinal,
                         zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

bool isMethodCallCallee(const ast::Tree& tree, ast::NodeId member);

/// \brief The generic function value type of an identifier that is the callee
/// of a direct generic call, or none. The callee node carries this
/// unsubstituted function type as its node fact; the call expression carries
/// the substitution evidence.
zc::Maybe<identity::SemanticTypeId> genericDirectCalleeType(const BodyCheckingInput& input,
                                                            ast::NodeId identifier);

/// \brief Resolves a nominal's signature from the module's own verified facts,
/// falling back to the imported-signature lookup view. A nominal imported by a
/// user package (for example the core `Task<i64>` handle) has no entry in the
/// local facts; its verified `SemanticSignature` rides the requester-scoped
/// imported view instead. Both surfaces carry the same payload type.
const signature::NominalSignature* lookupNominalSignature(const BodyCheckingInput& input,
                                                          identity::DefId nominalDefinition);

/// \brief Resolves a member's callable signature whose member scope is owned by
/// `owner`, from local facts first and the imported lookup view second.
const signature::CallableSignature* lookupMemberCallable(const BodyCheckingInput& input,
                                                         identity::DefId member,
                                                         identity::DefId owner);

/// \brief True when `candidate` is a method declaration carrying `memberName`.
/// A locally defined member is matched through the bound definition inventory;
/// an imported member is absent from that inventory but its canonical identity
/// record exposes the same declared name and definition kind.
bool memberIsNamedMethod(const BodyCheckingInput& input, identity::DefId candidate,
                         zc::StringPtr memberName);

zc::Maybe<ConcreteMethodCallShape> concreteMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::Maybe<ast::NodeId>* immutableReceiver = nullptr);

zc::Maybe<identity::SemanticTypeId> taskJoinInitializerType(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief True when the given implementation authority declares a method with
/// the given name. Impl methods are module-scope definitions owned by the
/// implementation, so the match walks each definition's stable owner chain.
bool implDeclaresMethod(const BodyCheckingInput& input, identity::ImplId impl,
                        zc::StringPtr memberName);

/// \brief Resolves a dot-method call on a dyn-trait owner local whose concrete
/// type is statically known from its initializer, devirtualizing the call to
/// the impl method.
///
/// The receiver local's declared type is an erasable existential (`dyn I`);
/// its initializer's node type is the concrete nominal. A unique impl of the
/// existential's principal interface for the concrete type selects the impl,
/// and the impl method matching the trait method name supplies the callable
/// signature. The returned shape mirrors `ConcreteMethodCallShape` with the
/// concrete receiver source type so the HIR builder can lower a regular
/// receiver call without an existential carrier.
zc::Maybe<ConcreteMethodCallShape> devirtualizedMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves a dot-method call on a concrete receiver type to an
/// interface method supplied by `impl I for ConcreteType`.
///
/// A nominal's own members are searched first (`concreteMethodCallShape`), so
/// an inherent struct method always wins over an interface method of the same
/// name. This resolver covers the remaining case: the method exists only in an
/// impl block. The impl head whose self type is the receiver's concrete type
/// supplies the impl; the impl's methods are matched by name inside that
/// authority. Two impls of different interfaces declaring the same method name
/// leave the call genuinely ambiguous, so it declines rather than selecting one
/// arbitrarily and keeps the site on the capability rail.
zc::Maybe<ConcreteMethodCallShape> concreteImplMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::Maybe<ast::NodeId>* immutableReceiver);

/// \brief Resolves a generic method call on a closed concrete nominal receiver
/// (`x.m<T>(...)` or inferred `x.m(...)`) supplied by an inherent or trait
/// implementation. The method's type parameters are inferred from the explicit
/// type arguments or the bare-parameter value arguments; declared bounds are
/// solved through `solveGenericCallBounds`. Returns none when the site is not an
/// admitted generic-method shape so the caller keeps its existing cascade and
/// capability drain; a rejection carries a precise user diagnostic.
zc::Maybe<zc::OneOf<ConcreteMethodCallShape, checked::CheckedFactsSourceRejected>>
resolveGenericMethodCall(const BodyCheckingInput& input, ast::NodeId callNode,
                         const BodyProductionSite& diagnosticSite, uint32_t ownerOrdinal,
                         zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                         zc::Maybe<ast::NodeId>* immutableReceiver);

/// \brief Resolves a dot-method call on a dyn-trait receiver whose concrete
/// type is not statically known (a dyn parameter or a local erased from a
/// non-nominal source). The method is resolved from the existential's
/// principal interface definition rather than an impl, and the call dispatches
/// indirectly through a vtable at runtime.
zc::Maybe<ConcreteMethodCallShape> dynMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves an authorized existential method and its instantiated signature.
/// The caller checks the supplied argument count against the resolved shape.
zc::Maybe<ConcreteMethodCallShape> resolveExtendedDynMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves a zero-argument inherent method self-call
/// (`this.method()`) inside an inherent method body.
///
/// The implicit `this` receiver is already a reference parameter, so both the
/// receiver source and the callable receiver parameter are the enclosing
/// method's receiver reference type; lowering forwards the parameter directly
/// instead of borrowing an owner local. Only a shared enclosing receiver
/// calling a shared, non-generic, zero-parameter method is admitted; every
/// other self-call shape returns none and keeps its capability rejection.
zc::Maybe<ConcreteMethodCallShape> thisReceiverMethodCallShape(const BodyCheckingInput& input,
                                                               ast::NodeId callNode);

/// \brief Resolves a zero-argument self-call (`this.<method>()`) inside a
/// destructor body. The destruction place is a mutable reference to the owner
/// nominal; the target method's shared receiver is reached through a
/// mutable-to-shared reborrow recorded by the call's receiver adjustment.
///
/// RFC 0014 designs the destructor receiver as a DestructionPlace rather than
/// an ordinary callable receiver. The minimal slice admits the self-call by
/// resolving the owner nominal from the destructor's stable owners and treating
/// the place as mutable. The HIR builder dead-folds the call when the
/// destructor is never called.
zc::Maybe<ConcreteMethodCallShape> destructorSelfCallShape(const BodyCheckingInput& input,
                                                           ast::NodeId callNode);

zc::Maybe<uint32_t> definitionPreorder(const CheckerBoundModuleView& boundModule,
                                       identity::DefId definition);

checked::CheckedFactsSourceRejected rejectTypeMismatch(const BodyProductionSite& site,
                                                       uint32_t ownerPreorder,
                                                       identity::SemanticTypeId expected,
                                                       identity::SemanticTypeId actual);

// ZOM4045: a condition position carries a non-bool type. The single display
// argument is the actual type, matching the checked-facts projector contract
// (Type).
checked::CheckedFactsSourceRejected rejectConditionMustBeBool(const BodyProductionSite& site,
                                                              uint32_t ownerPreorder,
                                                              identity::SemanticTypeId actualType);

// ZOM4030: a dereference operation's source is neither a reference nor a raw
// pointer. The single display argument is the actual source type, matching the
// checked-facts projector contract (Type, Body, Dereference, InvalidOperation).
checked::CheckedFactsSourceRejected rejectDereferenceNonReference(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId sourceType);

// ZOM4013: an integer `as` cast whose source type is not an integer primitive
// (e.g. `true as i32`). Both display arguments are types, matching the
// checked-facts projector contract (Type, Type, Body, Cast, InvalidOperation).
checked::CheckedFactsSourceRejected rejectInvalidCast(const BodyProductionSite& site,
                                                      uint32_t ownerPreorder,
                                                      identity::SemanticTypeId sourceType,
                                                      identity::SemanticTypeId targetType);

checked::CheckedFactsSourceRejected rejectInvalidDynUpcast(const BodyProductionSite& site,
                                                           uint32_t ownerOrdinal,
                                                           identity::SemanticTypeId source,
                                                           identity::SemanticTypeId target);

// ZOM4133 carries the scrutinee type and the type or shape of the pattern.
checked::CheckedFactsSourceRejected rejectMatchScrutineePatternMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId scrutineeType,
    checked::CheckerDisplayArgument&& pattern);

// ZOM4036: a call supplies a different number of arguments than the resolved
// callee declares. Both display arguments are plain counts, matching the
// projector contract (Count, Count).
checked::CheckedFactsSourceRejected rejectCallArgumentCount(const BodyProductionSite& site,
                                                            uint32_t ownerPreorder,
                                                            uint64_t expectedCount,
                                                            uint64_t actualCount);

// ZOM4035: explicit type arguments name a callee that is not generic.
checked::CheckedFactsSourceRejected rejectExplicitArgumentsRequireGeneric(
    const BodyProductionSite& site, uint32_t ownerPreorder);

// ZOM4016: wrong number of explicit type arguments.
checked::CheckedFactsSourceRejected rejectExplicitTypeArgumentCount(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    uint64_t expectedCount,
                                                                    uint64_t actualCount);

// ZOM4014: a generic parameter has no inferred type argument. The display
// argument is the parametric type itself (Kind::Type).
checked::CheckedFactsSourceRejected rejectCannotInferTypeParameter(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId parameterType);

// ZOM4010: value arguments infer conflicting types for one parameter.
checked::CheckedFactsSourceRejected rejectCannotUnifyTypes(const BodyProductionSite& site,
                                                           uint32_t ownerPreorder,
                                                           identity::SemanticTypeId first,
                                                           identity::SemanticTypeId second);

// ZOM4022: a match on a closed enum domain does not cover every variant.
// The display argument carries the missing variant patterns, matching the
// checked-facts projector contract (Patterns).
checked::CheckedFactsSourceRejected rejectNonExhaustiveMatch(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Vector<checked::PatternConstructor> missingPatterns);

// ZOM4018: a concrete value assigned to an annotated dyn existential has no
// impl of the principal interface. Argument kinds are (Type, Definition),
// matching the checked-facts projector contract.
checked::CheckedFactsSourceRejected rejectTraitNotImplemented(const BodyProductionSite& site,
                                                              uint32_t ownerPreorder,
                                                              identity::SemanticTypeId concreteType,
                                                              identity::DefId interfaceDefinition);

// ZOM4124: coherence has an impl of the principal interface for the concrete
// nominal, but the concrete type is generic (or the selected impl is), which
// the non-generic concrete-to-dyn erasure slice cannot lower. This is an
// unsupported-in-slice operation, not a missing trait obligation.
checked::CheckedFactsSourceRejected rejectGenericErasureUnsupported(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId concreteType,
    identity::DefId interfaceDefinition);

checked::CheckedFactsSourceRejected rejectInvalidBinaryOperands(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const InvalidBinaryOperandTypes& operands);

// ZOM4132: a unary operator the operand type does not support (e.g. logical
// not on an integer). The display arguments are (Operator, Type), matching the
// checked-facts projector contract.
checked::CheckedFactsSourceRejected rejectInvalidUnaryOperands(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const InvalidUnaryOperandTypes& operands);

// ZOM4031: a postfix increment/decrement on a non-numeric operand (bool, char,
// str, unit, or an aggregate). The display argument is (Type), matching the
// checked-facts projector contract. Float operands are a capability gap (the
// desugaring uses integer literal 1, not 1.0) and keep the ZOM4099 drain.
checked::CheckedFactsSourceRejected rejectPostfixUpdateRequiresNumeric(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId operandType);

checked::CheckedFactsSourceRejected rejectUnsupportedBinaryOperator(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    PrimitiveOperation operation);

/// \brief Rejects a well-typed value reference that the lowered body surface
/// cannot materialize (a module-level/imported symbol read) with ZOM4099. The
/// construct is valid source; only code generation for it is unimplemented.
checked::CheckedFactsSourceRejected rejectUnsupportedFunctionBodyConstruct(
    const BodyProductionSite& site, uint32_t ownerPreorder);

/// \brief Builds an aggregate-literal source rejection (ZOM4048 unknown field,
/// ZOM4049 missing field, or ZOM4131 duplicate field). The display argument is
/// the source property name for the identifier-arg codes and the field
/// definition for ZOM4049.
checked::CheckedFactsSourceRejected rejectAggregateLiteralField(
    const BodyProductionSite& site, uint32_t ownerPreorder, checked::CheckerErrorId diagnostic,
    zc::Vector<checked::CheckerDisplayArgument>&& arguments);

checked::CheckedFactsSourceRejected rejectArrayElementTypeMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const ArrayLiteralElementMismatch& mismatch);

checked::CheckedFactsSourceRejected rejectConstantArithmeticFailure(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    PrimitiveOperation operation);

checked::CheckedFactsSourceRejected rejectConstantArrayLengthMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder, uint64_t expectedLength,
    uint64_t actualLength);

checked::CheckedFactsSourceRejected rejectNonUnionErrorOperator(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId operandType,
    ast::PostfixOperatorKind operation);

// ZOM4025: error propagation produces a residual type that the enclosing
// raises clause does not accept. The two display arguments are the residual
// type and the enclosing raises type, matching the checked-facts projector
// contract (Type, Type).
checked::CheckedFactsSourceRejected rejectErrorPropagateOutsideRaises(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId residual,
    identity::SemanticTypeId enclosingRaises);

// ZOM4033: a postfix error operator was applied to a degenerate union with
// fewer than two alternatives. No display arguments, matching the
// checked-facts projector contract (empty).
checked::CheckedFactsSourceRejected rejectErrorUnionEmpty(const BodyProductionSite& site,
                                                          uint32_t ownerPreorder);

zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>
attachRecoveryLedger(checked::CheckedFactsSourceRejected&& rejection,
                     const BodyCheckingInput& input,
                     const identity::RegistryBrandIssuer& factStoreBrands);

zc::Maybe<checked::CheckedFactsInvariantRejected> sealBodyProjectionFailure(
    signature::SignatureSourceFailureRef& failure, ast::NodeId annotation,
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands);

/// \brief Resolves nominal aggregate locals passed by value to direct calls.
bool isByValueNominalLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                   identity::SemanticTypeId argumentType);

/// \brief True when a direct-call argument is an owner local of scalar i32 type,
/// the admitted by-value scalar-local argument carrier. Only the semantic
/// argument kind is decided here; the local's literal-only initializer shape is
/// checked by the HIR capability gate. Resolving through an owner local excludes
/// globals and imported symbols, which keep the ZOM4125 drain.
bool isScalarOwnerLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                identity::SemanticTypeId argumentType);

/// \brief True when a direct-call argument is an owner local whose declared
/// type is an existential (`dyn Trait`), the admitted stored-erase argument
/// carrier. The local's initializer shape and erasure fact are checked by the
/// HIR capability gate; here only the semantic argument kind is decided so the
/// call fact records the existential argument instead of draining the call as
/// an unlowered local read.
bool isExistentialOwnerLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                     identity::SemanticTypeId argumentType);

/// \brief Source name of a method call whose callee is a member expression, or
/// none when the callee is not one.
///
/// Two shapes reach the capability rail through this resolver. An
/// interface-qualified call `I::m(receiver, ...)` names its dispatch target
/// statically and passes the receiver as the first argument (Ch.09 Section 9.5.3). A
/// dot call on a receiver that is neither an owner local nor a callable
/// parameter - an aggregate literal, a field projection, or a call result -
/// also has no admitted lowering shape. Both are legal source the body slice
/// cannot lower, so resolving the spelled name keeps the site on the
/// ZOM4125/ZOM4099 capability rail instead of reaching the missing-fact
/// invariant.
zc::Maybe<identity::DeclaredDefinitionName> memberCallName(const BodyCheckingInput& input,
                                                           ast::NodeId callNode);

/// \brief Attaches a ZOM4125 recovery ledger for a method-call site, resolving
/// its enclosing callable owner exactly like the binary-operator rail.
///
/// The emitter ordinal must name the real enclosing body owner; hardcoding
/// ordinal zero makes the recovery issuer reject the root and collapse the
/// honest capability diagnostic back into an invariant. A site with no
/// resolvable body owner keeps its existing invariant rejection.
zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>
rejectMethodCallCapability(const BodyProductionSite& site, const BodyCheckingInput& input,
                           const identity::RegistryBrandIssuer& factStoreBrands,
                           zc::Maybe<identity::DeclaredDefinitionName>&& methodName);

/// \brief Projects an unsupported body construct to its source diagnostic.
zc::Maybe<BodyCheckingResult> drainUnsupportedBodyConstruct(
    const BodyProductionSite& site, const BodyCheckingInput& input,
    const identity::RegistryBrandIssuer& factStoreBrands);

// ZOM4024: a write targets an immutable definition. The display argument is the
// offending definition's source identifier (a local name or a struct field
// name), matching the checked-facts projector contract (Identifier, Body,
// Mutation, InvalidOperation).
checked::CheckedFactsSourceRejected rejectCannotMutateImmutableVariable(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Maybe<identity::SemanticIdentifier> immutableName);

checked::CheckedFactsSourceRejected rejectConstantAddressUnavailable(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Maybe<identity::SemanticIdentifier> constantName);

// ZOM4151: a shared read or shared borrow of an immutable module `let` in a
// task-capable crate requires the binding type to prove `Sync`.
checked::CheckedFactsSourceRejected rejectCrossTaskShareNotSync(const BodyProductionSite& site,
                                                                uint32_t ownerPreorder);

/// \brief Enforces the RFC 0070 immutable module binding `T: Sync` gate for one
/// body reference. Returns none when the access is admitted or outside scope.
zc::Maybe<BodyCheckingResult> checkImmutableModuleSyncAccess(
    const BodyCheckingInput& input, const BodyProductionSite& site, identity::DefId definition,
    const identity::RegistryBrandIssuer& factStoreBrands);

// ZOM4120 / ZOM4037: an enum pattern names nothing that exists. An unknown
// qualifier is an unresolved type name; an unknown member is a member lookup
// against the enum the qualifier resolved to, so it names both the member and
// the enum. Both are reported at the exhaustiveness stage because that is where
// the arm pattern was resolved, and both point at the pattern that named it,
// matching the checked-facts projector contract (Identifier for the qualifier,
// Identifier and Type for the member).
checked::CheckedFactsSourceRejected rejectEnumPatternName(const BodyProductionSite& site,
                                                          uint32_t ownerPreorder,
                                                          const EnumPatternResolution& resolution,
                                                          ast::NodeId patternNode,
                                                          identity::SourceSpan patternSpan);

/// \brief Rejects the bounded conditional-local-write diamond's definite
/// assignment violations in one batch: ZOM4024 for every extra immutable write
/// on an arm path, and ZOM4093 (with a ZOM4094 note at the binding) for the
/// trailing join read an empty arm leaves uninitialized. Reporting the join
/// read at this pre-pass keeps both errors in a single rejection; the MIR
/// ownership rail remains the backstop for shapes beyond the bounded slice.
zc::Maybe<BodyCheckingResult> rejectBoundedDiamondDefiniteAssignment(
    const BodyCheckingInput& input, const LocalWriteRegistry& registry,
    const identity::RegistryBrandIssuer& factStoreBrands);

zc::Maybe<binder::OwnerLocalBindingId> inventoryTaskJoinReceiver(
    const BodyFactRequirementInventoryBuildInput& buildInput, ast::NodeId callNode);

/// \brief Enforces the RFC 0066 G2b join-once obligation before any body fact
/// is produced. Each unprovable shape is one ZOM4095 failure with a
/// condition-specific note; a module without Move-self handle calls is
/// untouched.
zc::Maybe<BodyCheckingResult> rejectJoinOnceViolations(
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands);

// True when a semantic type is the i64 primitive, the single RFC 0066 task
// carrier width. Non-i64 intrinsic arguments fail closed in G3c.
bool isI64Type(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type);

// RFC 0066 G3c pre-pass: validates the temporary task spawn whitelist for every
// Spawn requirement before ordinary body facts are produced. A whitelist
// violation is bad user source, not a broken pipeline, so it returns a ZOM4095
// source rejection carrying the ZOM4147 note through the same Producer::Call +
// InvalidOperation lifecycle as the join-once pre-pass. The admitted entry must
// be same-module, non-capturing, and contain no unsafe block. The i64 carrier is
// enforced by the signature role contract and the ordinary ZOM4009 argument
// conformance, so a wrong-width argument never reaches this note. Structural
// preconditions (a missing tree node or unresolvable definition) are
// intentionally left to buildTaskIntrinsicFacts' fail-closed invariant.
zc::Maybe<BodyCheckingResult> rejectTaskIntrinsicWhitelistViolations(
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands);

// Builds the node-keyed Spawn/Join facts for every task intrinsic call whose
// requirement the inventory published. The facts ride the same CallExpression
// nodes as the ordinary Call fact; the entry callee, i64 argument/handle node,
// and result/handle type are derived from the bound tree and NodeType facts.
// Returns false (an invariant) when a required task node cannot be resolved.
bool buildTaskIntrinsicFacts(const BodyCheckingInput& input,
                             zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                             zc::Vector<checked::TaskSpawnFactMap::Entry>& taskSpawns,
                             zc::Vector<checked::TaskJoinFactMap::Entry>& taskJoins);

/// \brief Rejects a field write through a shared (immutable) method receiver
/// with ZOM4126. The offending place is the implicit receiver keyword, so the
/// diagnostic carries no display arguments.
checked::CheckedFactsSourceRejected rejectCannotMutateSharedReceiver(const BodyProductionSite& site,
                                                                     uint32_t ownerPreorder);

zc::Vector<uint32_t> factPath(CheckedFactGroup group);

bool isPattern(ast::SyntaxKind kind) noexcept;

bool isExpression(ast::SyntaxKind kind) noexcept;

bool isScalarLiteral(ast::SyntaxKind kind) noexcept;

size_t requirementCount(zc::ArrayPtr<const checked::NodeFactRequirement> requirements,
                        CheckedFactGroup group) noexcept;

bool hasDefinitionRequirement(zc::ArrayPtr<const checked::DefinitionFactRequirement> requirements,
                              identity::DefId definition) noexcept;

size_t definitionRequirementCount(
    zc::ArrayPtr<const checked::DefinitionFactRequirement> requirements,
    CheckedFactGroup group) noexcept;

zc::Maybe<checked::PatternFactMap::Entry> identifierPatternFact(
    const BodyProductionSite& site, identity::DefId definition,
    identity::SemanticTypeId semanticType);

bool hasCompleteFamilyCoverage(zc::ArrayPtr<const BodyFactFamilyCoverage> coverage);

template <typename Entry, typename Key>
zc::Maybe<const Entry&> factEntry(zc::ArrayPtr<Entry> entries, const Key& key) {
  for (const auto& entry : entries) {
    if (entry.key == key) return entry;
  }
  return zc::none;
}

using TypeHint = zc::Maybe<identity::SemanticTypeId>;

/// \brief The success/residual decomposition carried by a checked error-union
/// role. `valueType` is the canonical ordinary union `success | residual`.
struct ErrorUnionRole final {
  identity::SemanticTypeId valueType;
  identity::SemanticTypeId successType;
  identity::SemanticTypeId residualType;

  bool matches(const ErrorUnionRole& other) const noexcept {
    return valueType == other.valueType && successType == other.successType &&
           residualType == other.residualType;
  }
};

/// \brief One binding slot and its current error-union role, used for
/// control-flow snapshots and branch intersections.
struct BindingRoleEntry final {
  uint32_t slot = 0;
  ErrorUnionRole role;
};

struct Matched final {};
struct UserSourceError final {
  checked::CheckedFactsSourceRejected diagnostic;
};
struct UnsupportedFeature final {
  checked::CheckedFactsSourceRejected diagnostic;
};

class CheckOutcome final {
public:
  CheckOutcome() : value(Matched{}) {}
  CheckOutcome(BodyCheckingResult rejection);
  bool matched() const { return value.is<Matched>(); }
  BodyCheckingResult takeRejection() &&;

private:
  zc::OneOf<Matched, UserSourceError, UnsupportedFeature, checked::CheckedFactsInvariantRejected>
      value;
};

class BodyCheckingContext final {
public:
  BodyCheckingContext(const BodyCheckingInput& input,
                      const identity::RegistryBrandIssuer& factStoreBrands,
                      zc::ArrayPtr<const BodyProductionSite> productionSites);
  BodyCheckingResult check();

private:
  CheckOutcome checkNode(ast::NodeId node);
  CheckOutcome checkStmt(ast::NodeId node);
  CheckOutcome checkExpr(ast::NodeId node, TypeHint expectedType);
  CheckOutcome checkChildren(ast::NodeId node, TypeHint expectedType = zc::none);
  CheckOutcome synthesize(const BodyProductionSite& site, TypeHint expectedType,
                          TypeHint& producedType);
  CheckOutcome checkLiteral(const BodyProductionSite& site, TypeHint expectedType,
                            TypeHint& producedType);
  CheckOutcome checkReturn(const BodyProductionSite& site, const TypeHint& producedType);
  CheckOutcome checkReturnPaths();
  CheckOutcome checkWrite(const BodyProductionSite& site, const TypeHint& producedType);
  zc::Maybe<CheckOutcome> checkDynErase(const BodyProductionSite& diagnosticSite,
                                        ast::NodeId source, identity::SemanticTypeId concrete,
                                        identity::SemanticTypeId target, checked::CoercionSite site,
                                        bool diagnoseMissingImpl = true);
  CheckOutcome rejectUnsupported(const BodyProductionSite& site) const;
  TypeHint expectedChild(ast::NodeId node) const;
  TypeHint typeOf(ast::NodeId node) const;
  zc::Maybe<const checked::NodeTypeMap::Entry&> nodeTypeFact(ast::NodeId node) const;
  void recordNodeType(ast::NodeId node, identity::SemanticTypeId type);
  zc::Maybe<const BodyProductionSite&> siteFor(ast::NodeId node) const;
  BodyCheckingResult publish();
  BodyCheckingResult rejectInitializer(ast::NodeId initializer, identity::SemanticTypeId declared,
                                       TypeHint actual);

  CheckOutcome checkIdentifierReference(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkConcreteMethodCall(const BodyProductionSite& site, TypeHint& producedType);
  zc::Maybe<ConcreteMethodCallShape> unwrittenDynMethodCallShape(ast::NodeId callNode) const;
  CheckOutcome checkExtendedDynMethodCall(const BodyProductionSite& site, ast::NodeId callNode,
                                          const ConcreteMethodCallShape& shape);
  CheckOutcome checkDirectCall(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkReadIndex(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkPrimitiveBinaryOperation(const BodyProductionSite& site,
                                             TypeHint& producedType);
  bool isMutableUpdateTarget(ast::NodeId node) const;
  CheckOutcome checkPrimitiveUnaryOperation(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkPostfixIncrement(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkPointerCast(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkIntegerCast(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkDynUpcast(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkConditionalExpression(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkMatch(const BodyProductionSite& site, TypeHint expectedType,
                          TypeHint& producedType);
  CheckOutcome checkForIn(ast::NodeId node);
  CheckOutcome checkPattern(ast::NodeId node, identity::SemanticTypeId type, uint32_t ownerOrdinal,
                            bool irrefutable = false);
  CheckOutcome checkStructPattern(const BodyProductionSite& site, identity::SemanticTypeId type,
                                  uint32_t ownerOrdinal, checked::PatternConstructor& constructor);
  CheckOutcome checkMatchCoverage(const BodyProductionSite& site, identity::SemanticTypeId type,
                                  uint32_t ownerOrdinal, zc::ArrayPtr<const ast::NodeId> patterns);

  CheckOutcome checkLocalWrite(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkOwnerLocalFieldWrite(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkReceiverFieldWrite(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkDereferenceWrite(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkDereferencedField(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome rejectImmutablePlace(const BodyProductionSite& site, ast::NodeId place);
  CheckOutcome checkArrayElementWrite(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkProjectedField(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkOwnerLocalFieldReference(const BodyProductionSite& site,
                                             TypeHint& producedType);
  CheckOutcome checkOwnerLocalMethodReference(const BodyProductionSite& site,
                                              TypeHint& producedType);
  CheckOutcome checkReferenceDereference(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkBorrow(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkStructLiteral(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkArrayLiteral(const BodyProductionSite& site, TypeHint expectedType,
                                 TypeHint& producedType);
  CheckOutcome checkTupleProjection(const BodyProductionSite& site, TypeHint& producedType);
  TypeHint indirectCalleeType(ast::NodeId call) const;
  zc::Maybe<CheckOutcome> checkIndirectCall(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkExactArguments(const BodyProductionSite& site,
                                   zc::ArrayPtr<const ast::NodeId> arguments,
                                   zc::ArrayPtr<const identity::SemanticTypeId> parameters);
  CheckOutcome checkTupleLiteral(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkErrorOperator(const BodyProductionSite& site, TypeHint& producedType);
  /// \brief Propagates the Chapter 11.2 error-union role through a freshly
  /// synthesized expression: identifier reads (BindingFlow), checked casts
  /// (Coercion), and ternary/match joins (ControlFlowJoin), and maintains the
  /// straight-line binding role map used by identifier reads and assignments.
  void noteErrorUnionFlow(const BodyProductionSite& site, ast::NodeId node,
                          const TypeHint& producedType);
  /// \brief Returns the role triple published for `node`, if any.
  zc::Maybe<ErrorUnionRole> errorRoleForNode(ast::NodeId node) const;
  /// \brief Builds the declarator-to-binding index used by role flow.
  void ensureErrorFlowIndex();
  /// \brief True when a return/tail value of `actual` type is accepted by the
  /// callable's success type and optional raises contract, including a residual
  /// error value, one branch of a residual union, or a matching role-bearing
  /// error union.
  bool returnContractAccepts(identity::DefId callable, identity::SemanticTypeId actual,
                             ast::NodeId valueNode) const;
  /// \brief Validates a raises callable's block tail expression against the
  /// relaxed Chapter 11 return contract. Non-raises callables keep the
  /// pre-existing return-check behavior.
  CheckOutcome checkTailReturn(const BodyProductionSite& site, const TypeHint& producedType);
  /// \brief Snapshot the straight-line binding role map for a branch.
  zc::Vector<BindingRoleEntry> snapshotBindingRoles() const;
  /// \brief Replace the role map with a previously taken snapshot.
  void restoreBindingRoles(zc::ArrayPtr<const BindingRoleEntry> snapshot);
  /// \brief Keep only roles present in `reference` with identical triples.
  void intersectBindingRoles(zc::ArrayPtr<const BindingRoleEntry> reference);
  /// \brief Clear roles of every owner local assigned anywhere in `loopNode`.
  void clearLoopVaryingRoles(ast::NodeId loopNode);
  /// \brief Check an `if` statement with role snapshots and branch join.
  CheckOutcome checkIfStatementFlow(ast::NodeId node);
  /// \brief Check a loop with conservative role clearing and pre/post join.
  CheckOutcome checkLoopFlow(ast::NodeId node);
  /// \brief Check a ternary's condition/arms with role snapshot intersection so
  /// assignment side effects inside one arm cannot leak past the join.
  CheckOutcome checkConditionalExprFlow(ast::NodeId node, TypeHint expectedType);
  CheckOutcome checkEnumVariantValue(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkEnumVariantConstruction(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome rejectClosureArity(const BodyProductionSite& site,
                                  const DirectCallableShape& callable,
                                  zc::ArrayPtr<const ast::NodeId> arguments);
  CheckOutcome checkClosureUses();
  CheckOutcome checkCaptureMutations();
  CheckOutcome buildClosureCaptures();
  CheckOutcome checkClosureValue(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkScopeValue(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkUnsupported(const BodyProductionSite& site, TypeHint& producedType);
  CheckOutcome checkUnsafeBlock(const BodyProductionSite& site, TypeHint& producedType);

  const BodyCheckingInput& input;
  const identity::RegistryBrandIssuer& factStoreBrands;
  const zc::ArrayPtr<const BodyProductionSite> productionSites;
  const ast::Tree& syntaxTree;
  const binder::CanonicalParsedModule& parsedModule;
  const identity::SemanticContextBrand context;
  const identity::ModuleId module;
  const LocalWriteRegistry writeRegistry;
  zc::HashMap<uint32_t, size_t> siteIndexes;
  zc::HashSet<uint32_t> checkedNodes;
  struct LocalAnnotation final {
    ast::NodeId declarator;
    identity::SemanticTypeId type;
  };
  zc::Vector<LocalAnnotation> annotations;
  zc::Vector<checked::CaptureFactMap::Entry> captures;
  zc::Vector<checked::NodeTypeMap::Entry> nodeTypes;
  zc::Array<size_t> nodeTypeIndex;
  zc::Vector<checked::DefinitionTypeMap::Entry> definitionTypes;
  zc::Vector<checked::LiteralFactMap::Entry> literals;
  zc::Vector<checked::ConstantFactMap::Entry> constants;
  zc::Vector<checked::PatternFactMap::Entry> patterns;
  zc::Vector<checked::CallFactMap::Entry> calls;
  zc::Vector<checked::CastFactMap::Entry> casts;
  zc::Vector<checked::AggregateFactMap::Entry> aggregates;
  zc::Vector<checked::PlaceFactMap::Entry> places;
  zc::Vector<checked::MemberFactMap::Entry> members;
  zc::Vector<checked::IndexFactMap::Entry> indexes;
  zc::Vector<checked::MarkerObligationFactMap::Entry> markerObligations;
  zc::Vector<checked::ExhaustivenessFactMap::Entry> exhaustiveness;
  zc::Vector<checked::ErrorUnionShapeFactMap::Entry> errorUnionShapes;
  zc::Vector<checked::ErrorOperatorFactMap::Entry> errorOperators;
  // Straight-line role state for owner locals, keyed by OwnerLocalBindingId
  // slot. Absence means the binding has no unambiguous error-union role.
  zc::HashMap<uint32_t, ErrorUnionRole> bindingErrorRoles;
  // VariableDeclarator NodeId -> OwnerLocalBindingId slot for initializer
  // role association, built lazily from the bound owner-local inventory.
  zc::HashMap<uint32_t, uint32_t> declaratorBindingSlots;
  bool errorFlowIndexBuilt = false;
  zc::Vector<checked::UnsafeOperationFactMap::Entry> unsafeOperations;
  struct SelectedDynErase final {
    ast::NodeId node;
    identity::SemanticTypeId concrete;
    identity::SemanticTypeId existential;
    identity::DefId interface;
    zc::Vector<identity::SemanticTypeId> interfaceArguments;
    identity::ImplId impl;
    zc::Vector<checked::AssociatedTypeBindingData> bindings;
    checked::CoercionSite site;
  };
  zc::Vector<SelectedDynErase> dynErases;

  struct PendingGenericCall final {
    // Calls are append-only until publication freezes the call fact map.
    size_t callIndex;
    checked::FrozenSubstitutionStore::Record record;
    checked::WitnessArgumentsData witnesses;
  };
  zc::Vector<PendingGenericCall> pendingGenericCalls;
};

}  // namespace zomlang::compiler::checker::body::detail
