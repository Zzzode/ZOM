// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/hir-module.h"
#include "compiler/identity/initialization-plan.h"
#include "compiler/identity/semantic/context-fingerprint.h"
#include "compiler/ir/diagnostics/ir-failure-fwd.h"
#include "compiler/ir/ir-identity.h"
#include "compiler/mir/built-mir-fwd.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/memory.h"
#include "zc/core/one-of.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::ownership {
class AdmittedBoundModule;
class EventOverlayBuilder;
class EventOverlayVerifier;
class Finalizer;
class DropElaborator;
namespace facts {
class FlowBuilder;
class InitializationBuilder;
class InitializationSourceVerifier;
class BorrowSourceVerifier;
class LoanBuilder;
class MovePathBuilder;
class InputVerifier;
class ResourceBuilder;
class LinearSourceVerifier;
class ReborrowRegionBuilder;
class ReborrowStateBuilder;
class ReferenceDefinitionBuilder;
class RegionMembershipBuilder;
class EscapeBuilder;
class CaptureBuilder;
class RegionOutlivesBuilder;
}  // namespace facts
}  // namespace zomlang::compiler::ownership

namespace zomlang::compiler::mir {

namespace detail {
class MirFnCtx;
}

/// \brief Call-duration authority required to lower and validate value-transfer operands.
struct BuiltMirInput final {
  const hir::VerifiedHirModule& hir;
  const checker::body::BodyCheckingInput& body;
  /// Frozen checked record bytes for encoding Instance call edges. None when
  /// the module contains no checked evidence lease (tests, pre-RFC-0056 callers);
  /// Source-only modules encode no Instance edges in that case.
  zc::Maybe<checker::checked::CheckedFactsRecordView> records;
  /// Immutable crate-wide initialization plan; null synthesizes the module-local
  /// fixture plan for unit callers that do not publish a session plan.
  const identity::InitializationPlan* initializationPlan = nullptr;
};

/// \brief Deterministic one-based identity of a local in one MIR body.
class MirLocalId final {
public:
  constexpr MirLocalId() noexcept = default;
  ZC_NODISCARD static zc::Maybe<MirLocalId> fromOrdinal(uint32_t ordinal) noexcept;
  ZC_NODISCARD constexpr bool isValid() const noexcept { return value != 0; }
  ZC_NODISCARD constexpr uint32_t ordinal() const noexcept { return value; }
  constexpr bool operator==(MirLocalId other) const noexcept { return value == other.value; }
  constexpr bool operator!=(MirLocalId other) const noexcept { return !(*this == other); }

private:
  explicit constexpr MirLocalId(uint32_t ordinal) noexcept : value(ordinal) {}
  uint32_t value = 0;
};

/// \brief Deterministic one-based identity of a lexical source scope in one MIR body.
class MirSourceScopeId final {
public:
  constexpr MirSourceScopeId() noexcept = default;
  ZC_NODISCARD static zc::Maybe<MirSourceScopeId> fromOrdinal(uint32_t ordinal) noexcept;
  ZC_NODISCARD constexpr bool isValid() const noexcept { return value != 0; }
  ZC_NODISCARD constexpr uint32_t ordinal() const noexcept { return value; }
  constexpr bool operator==(MirSourceScopeId other) const noexcept { return value == other.value; }
  constexpr bool operator!=(MirSourceScopeId other) const noexcept { return !(*this == other); }

private:
  explicit constexpr MirSourceScopeId(uint32_t ordinal) noexcept : value(ordinal) {}
  uint32_t value = 0;
};

enum class MirProjectionKind : uint8_t {
  Field = 0x01,
  Index = 0x02,
  Dereference = 0x03,
  Downcast = 0x04,
  Subslice = 0x05,
  PositionalField = 0x06,
};

struct MirFieldProjection final {
  identity::DefId field;
  identity::SemanticTypeId inputType;
  identity::SemanticTypeId resultType;
};
struct MirIndexProjection final {
  MirLocalId index;
  identity::SemanticTypeId inputType;
  identity::SemanticTypeId resultType;
};
struct MirDereferenceProjection final {
  identity::SemanticTypeId inputType;
  identity::SemanticTypeId resultType;
  // Source identity for an explicit raw access. It does not participate in
  // storage identity: two reads at different sites can denote the same place.
  zc::Maybe<ir::CompactSpan> rawAccess;
};
struct MirDowncastProjection final {
  identity::DefId variant;
  identity::SemanticTypeId inputType;
  identity::SemanticTypeId resultType;
};
struct MirSubsliceProjection final {
  uint32_t first;
  uint32_t pastLast;
  identity::SemanticTypeId inputType;
  identity::SemanticTypeId resultType;
};

/// \brief An addressable tuple field or enum payload field.
struct MirPositionalFieldProjection final {
  uint32_t index;
  identity::SemanticTypeId inputType;
  identity::SemanticTypeId resultType;
  identity::DefId variant;

  bool operator==(const MirPositionalFieldProjection&) const noexcept = default;
};

/// \brief Closed target-independent place projection algebra.
class MirProjection final {
public:
  MirProjection(MirProjection&&) noexcept = default;
  MirProjection& operator=(MirProjection&&) noexcept = default;
  ZC_DISALLOW_COPY(MirProjection);

  ZC_NODISCARD static MirProjection field(identity::DefId field, identity::SemanticTypeId inputType,
                                          identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirProjection index(MirLocalId index, identity::SemanticTypeId inputType,
                                          identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirProjection dereference(
      identity::SemanticTypeId inputType, identity::SemanticTypeId resultType,
      zc::Maybe<ir::CompactSpan> rawAccess = zc::none) noexcept;
  ZC_NODISCARD static MirProjection downcast(identity::DefId variant,
                                             identity::SemanticTypeId inputType,
                                             identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static zc::Maybe<MirProjection> subslice(
      uint32_t first, uint32_t pastLast, identity::SemanticTypeId inputType,
      identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirProjection positionalField(uint32_t index,
                                                    identity::SemanticTypeId inputType,
                                                    identity::SemanticTypeId resultType,
                                                    identity::DefId variant = {}) noexcept;
  ZC_NODISCARD MirProjection clone() const noexcept;
  ZC_NODISCARD MirProjectionKind kind() const noexcept;
  ZC_NODISCARD bool isStructurallyValid() const noexcept;
  ZC_NODISCARD identity::SemanticTypeId inputType() const noexcept;
  ZC_NODISCARD identity::SemanticTypeId resultType() const noexcept;
  ZC_NODISCARD const MirFieldProjection& fieldValue() const;
  ZC_NODISCARD const MirIndexProjection& indexValue() const;
  ZC_NODISCARD const MirDereferenceProjection& dereferenceValue() const;
  ZC_NODISCARD const MirDowncastProjection& downcastValue() const;
  ZC_NODISCARD const MirSubsliceProjection& subsliceValue() const;
  ZC_NODISCARD const MirPositionalFieldProjection& positionalFieldValue() const;

private:
  explicit MirProjection(MirFieldProjection value) noexcept;
  explicit MirProjection(MirIndexProjection value) noexcept;
  explicit MirProjection(MirDereferenceProjection value) noexcept;
  explicit MirProjection(MirDowncastProjection value) noexcept;
  explicit MirProjection(MirSubsliceProjection value) noexcept;
  explicit MirProjection(MirPositionalFieldProjection value) noexcept;
  zc::OneOf<MirFieldProjection, MirIndexProjection, MirDereferenceProjection, MirDowncastProjection,
            MirSubsliceProjection, MirPositionalFieldProjection>
      value;
};

/// \brief One typed storage location and its logical projection path.
class MirPlace final {
public:
  MirPlace(MirLocalId local, identity::SemanticTypeId rootType,
           zc::Vector<MirProjection>&& projections, identity::SemanticTypeId resultType) noexcept;
  MirPlace(MirPlace&&) noexcept;
  MirPlace& operator=(MirPlace&&) noexcept;
  ZC_DISALLOW_COPY(MirPlace);

  ZC_NODISCARD MirPlace clone() const;
  ZC_NODISCARD MirLocalId local() const noexcept;
  ZC_NODISCARD identity::SemanticTypeId rootType() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MirProjection> projections() const noexcept;
  ZC_NODISCARD identity::SemanticTypeId resultType() const noexcept;
  ZC_NODISCARD bool hasConsistentTypeChain() const noexcept;

private:
  zc::Vector<MirProjection> projectionPath;
  identity::SemanticTypeId rootTypeId;
  identity::SemanticTypeId resultTypeId;
  MirLocalId localId;
};

static_assert(sizeof(MirPlace) <= 88);

enum class MirOperandKind : uint8_t { Copy = 0x01, Move = 0x02, Constant = 0x03 };

struct MirCopyOperand final {
  MirPlace place;
};
struct MirMoveOperand final {
  MirPlace place;
};
struct MirConstantOperand final {
  identity::SemanticTypeId type;
  checker::checked::CanonicalConstValue value;
};

/// \brief Closed affine operand algebra; copy and move remain explicit uses.
class MirOperand final {
public:
  MirOperand(MirOperand&&) noexcept = default;
  MirOperand& operator=(MirOperand&&) noexcept = default;
  ZC_DISALLOW_COPY(MirOperand);

  ZC_NODISCARD static MirOperand copy(MirPlace&& place) noexcept;
  ZC_NODISCARD static MirOperand move(MirPlace&& place) noexcept;
  ZC_NODISCARD static MirOperand constant(identity::SemanticTypeId type,
                                          checker::checked::CanonicalConstValue&& value) noexcept;
  ZC_NODISCARD MirOperand clone() const;
  ZC_NODISCARD MirOperandKind kind() const noexcept;
  ZC_NODISCARD const MirPlace& place() const;
  ZC_NODISCARD const MirConstantOperand& constantValue() const;

private:
  explicit MirOperand(MirCopyOperand&& value) noexcept;
  explicit MirOperand(MirMoveOperand&& value) noexcept;
  explicit MirOperand(MirConstantOperand&& value) noexcept;
  zc::OneOf<MirCopyOperand, MirMoveOperand, MirConstantOperand> value;
};

enum class MirBorrowKind : uint8_t { Shared = 0x01, Mutable = 0x02 };
enum class MirRvalueKind : uint8_t {
  Use = 0x01,
  NominalAggregate = 0x02,
  Comparison = 0x03,
  Arithmetic = 0x04,
  Erase = 0x05,
  ErrorUnion = 0x06,
  ExtractField = 0x07,
  FunctionAddress = 0x08,
  Discriminant = 0x09,
  TupleAggregate = 0x0a,
  ArrayAggregate = 0x0b,
  ClosureEnvironment = 0x0c,
  TakeClosureEnvironment = 0x0d,
  PointerCast = 0x0e,
  GlobalLoad = 0x0f,
  GlobalAddr = 0x10,
};

/// \brief Closed comparison operator produced by primitive comparison lowering.
///
/// Covers the six relational comparisons of same-typed primitive scalars. The
/// field is modeled as an operator rather than a boolean so the encoded byte is
/// self-describing and each comparison kind is distinguishable in the canonical
/// stream. These bytes flow through `encodeRvalue`; changing a tag is a codec
/// change.
enum class MirComparisonOperator : uint8_t {
  Eq = 0x01,
  Ne = 0x02,
  Lt = 0x03,
  Le = 0x04,
  Gt = 0x05,
  Ge = 0x06
};

/// \brief Closed arithmetic and bitwise operator produced by primitive
/// non-comparison binary lowering.
///
/// Covers the twelve arithmetic and bitwise binary operators of same-typed
/// primitive scalars. Unlike a comparison, the result is the shared operand type
/// rather than bool. The operator is modeled as a self-describing byte so each
/// kind is distinguishable in the canonical stream. Logical `&&`/`||` lower to
/// `BitAnd`/`BitOr` because the admitted slice only accepts side-effect-free
/// operands, making short-circuit and bitwise evaluation equivalent. These
/// bytes flow through `encodeRvalue`; changing a tag is a codec change.
enum class MirArithmeticOperator : uint8_t {
  Add = 0x01,
  Sub = 0x02,
  Mul = 0x03,
  Div = 0x04,
  Rem = 0x05,
  Pow = 0x06,
  Shl = 0x07,
  Shr = 0x08,
  UShr = 0x09,
  BitAnd = 0x0a,
  BitOr = 0x0b,
  BitXor = 0x0c
};

struct MirUseRvalue final {
  MirOperand operand;
};
struct MirNominalAggregateElement final {
  identity::DefId field;
  MirOperand operand;
};
struct MirNominalAggregateRvalue final {
  identity::DefId definition;
  identity::SemanticTypeId type;
  zc::Vector<MirNominalAggregateElement> elements;
};

/// \brief Structural tuple construction in element order.
struct MirTupleAggregateRvalue final {
  identity::SemanticTypeId type;
  zc::Vector<MirOperand> elements;
};

/// \brief A fixed-size array constructed from evaluated, ordered operands.
struct MirArrayAggregateRvalue final {
  identity::SemanticTypeId type;
  zc::Vector<MirOperand> elements;
};

/// \brief The concrete frame storage for a closure's canonical capture set.
struct MirClosureEnvironment final {
  identity::DefId closure;
  identity::SemanticTypeId resultType;
  zc::Vector<MirOperand> elements;
  zc::Vector<checker::checked::CaptureMode> modes;
};

/// \brief Receives the tuple transferred through a consuming closure's entry pointer.
struct MirTakeClosureEnvironment final {
  MirPlace source;
  identity::SemanticTypeId resultType;
};
struct MirComparisonRvalue final {
  MirComparisonOperator op;
  MirOperand left;
  MirOperand right;
  identity::SemanticTypeId resultType;
};
struct MirArithmeticRvalue final {
  MirArithmeticOperator op;
  MirOperand left;
  MirOperand right;
  identity::SemanticTypeId resultType;
};

/// \brief A guaranteed pointer conversion with its checked safety classification.
struct MirPointerCastRvalue final {
  MirOperand source;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId targetType;
  checker::checked::CastKind kind;
};

/// \brief Concrete erasure or explicit existential upcast.
///
/// The target is an existential (dyn) type. A concrete source is erased to that
/// type. An existential source transfers its owned carrier and is upcast to the
/// target. The semantic endpoints guide verification and downstream lowering.
/// LIR determines the data pointer and vtable representation. Both operations
/// use the same `encodeRvalue` fields.
struct MirEraseRvalue final {
  MirOperand source;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId targetType;
  zc::Maybe<checker::checked::CoercionSite> coercionSite = zc::none;
};

/// \brief Error-union value construction rvalue (RFC 0006).
///
/// Constructs an error-union value from a tag constant and a payload operand.
/// Tag 0 is the verified success alternative; tag 1 is the residual
/// alternative. The union, success, and residual semantic types record the
/// error-union layout for verification and downstream lowering; the payload
/// carries the active alternative's value. The aggregate representation
/// (tag slot plus payload slot) is a LIR/LLVM concern, not a MIR concern:
/// MIR only records that an error-union value was constructed and which types
/// it connects. These bytes flow through `encodeRvalue`; changing a field is
/// a codec change.
struct MirErrorUnionRvalue final {
  identity::SemanticTypeId unionType;
  identity::SemanticTypeId successType;
  identity::SemanticTypeId residualType;
  uint8_t tag;
  MirOperand payload;
};

/// \brief Field extraction rvalue for aggregate-typed operands.
///
/// Extracts one field from an aggregate-typed source operand by zero-based
/// field index. This is used for error-union and enum downcast payload
/// extraction. The source must carry an aggregate type; the result type is
/// the semantic type of the extracted field. These bytes flow through
/// `encodeRvalue`; changing a field is a codec change.
struct MirExtractFieldRvalue final {
  MirOperand source;
  uint32_t fieldIndex;
  identity::SemanticTypeId resultType;
};

/// \brief Reads the tag of a union place without consuming its payload.
struct MirDiscriminantRvalue final {
  MirPlace source;
  identity::SemanticTypeId resultType;
};

/// \brief Function-address rvalue for a bare callable value.
///
/// Materializes the address of a module-local function definition as a bare
/// code pointer. The result is the callable's structural function type and
/// lowers to an opaque pointer carrier without an environment parameter.
/// These bytes flow through `encodeRvalue`; changing a field is a codec change.
struct MirFunctionAddressRvalue final {
  identity::DefId function;
  identity::SemanticTypeId resultType;
};

/// \brief Value-semantics read from one module-scope read-only global.
struct MirGlobalLoadRvalue final {
  identity::DefId global;
  identity::SemanticTypeId resultType;
};

/// \brief Address derivation from one module-scope read-only global.
///
/// `projections` starts at the global's declared type and ends at the
/// referent of `resultType`, which is a shared reference type. The chain is
/// used only for address-taking borrows, never for writable storage.
struct MirGlobalAddrRvalue final {
  identity::DefId global;
  zc::Vector<MirProjection> projections;
  identity::SemanticTypeId resultType;
};

/// \brief Canonical target-independent assignment value for the Built MIR boundary.
class MirRvalue final {
public:
  MirRvalue(MirRvalue&&) noexcept = default;
  MirRvalue& operator=(MirRvalue&&) noexcept = default;
  ZC_DISALLOW_COPY(MirRvalue);

  ZC_NODISCARD static MirRvalue use(MirOperand&& operand) noexcept;
  ZC_NODISCARD static MirRvalue nominalAggregate(
      identity::DefId definition, identity::SemanticTypeId type,
      zc::Vector<MirNominalAggregateElement>&& elements) noexcept;
  ZC_NODISCARD static MirRvalue tupleAggregate(identity::SemanticTypeId type,
                                               zc::Vector<MirOperand>&& elements) noexcept;
  ZC_NODISCARD static MirRvalue arrayAggregate(identity::SemanticTypeId type,
                                               zc::Vector<MirOperand>&& elements) noexcept;
  ZC_NODISCARD static MirRvalue closureEnvironment(
      identity::DefId closure, zc::Vector<MirOperand>&& elements,
      zc::Vector<checker::checked::CaptureMode>&& modes,
      identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue takeClosureEnvironment(MirPlace&& source) noexcept;
  ZC_NODISCARD static MirRvalue comparison(MirComparisonOperator op, MirOperand&& left,
                                           MirOperand&& right,
                                           identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue arithmetic(MirArithmeticOperator op, MirOperand&& left,
                                           MirOperand&& right,
                                           identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue pointerCast(MirOperand&& source,
                                            identity::SemanticTypeId sourceType,
                                            identity::SemanticTypeId targetType,
                                            checker::checked::CastKind kind) noexcept;
  ZC_NODISCARD static MirRvalue erase(
      MirOperand&& source, identity::SemanticTypeId sourceType, identity::SemanticTypeId targetType,
      zc::Maybe<checker::checked::CoercionSite> coercionSite = zc::none) noexcept;
  ZC_NODISCARD static MirRvalue errorUnion(identity::SemanticTypeId unionType,
                                           identity::SemanticTypeId successType,
                                           identity::SemanticTypeId residualType, uint8_t tag,
                                           MirOperand&& payload) noexcept;
  ZC_NODISCARD static MirRvalue extractField(MirOperand&& source, uint32_t fieldIndex,
                                             identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue discriminant(MirPlace&& source,
                                             identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue functionAddress(identity::DefId function,
                                                identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue globalLoad(identity::DefId global,
                                           identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD static MirRvalue globalAddr(identity::DefId global,
                                           zc::Vector<MirProjection>&& projections,
                                           identity::SemanticTypeId resultType) noexcept;
  ZC_NODISCARD MirRvalue clone() const;
  ZC_NODISCARD MirRvalueKind kind() const noexcept;
  ZC_NODISCARD const MirUseRvalue& useValue() const;
  ZC_NODISCARD const MirNominalAggregateRvalue& nominalAggregateValue() const;
  ZC_NODISCARD const MirTupleAggregateRvalue& tupleAggregateValue() const;
  ZC_NODISCARD const MirArrayAggregateRvalue& arrayAggregateValue() const;
  ZC_NODISCARD const MirClosureEnvironment& closureEnvironmentValue() const;
  ZC_NODISCARD const MirTakeClosureEnvironment& takeClosureEnvironmentValue() const;
  ZC_NODISCARD const MirComparisonRvalue& comparisonValue() const;
  ZC_NODISCARD const MirArithmeticRvalue& arithmeticValue() const;
  ZC_NODISCARD const MirPointerCastRvalue& pointerCastValue() const;
  ZC_NODISCARD const MirEraseRvalue& eraseValue() const;
  ZC_NODISCARD const MirErrorUnionRvalue& errorUnionValue() const;
  ZC_NODISCARD const MirExtractFieldRvalue& extractFieldValue() const;
  ZC_NODISCARD const MirDiscriminantRvalue& discriminantValue() const;
  ZC_NODISCARD const MirFunctionAddressRvalue& functionAddressValue() const;
  ZC_NODISCARD const MirGlobalLoadRvalue& globalLoadValue() const;
  ZC_NODISCARD const MirGlobalAddrRvalue& globalAddrValue() const;

private:
  explicit MirRvalue(MirUseRvalue&& value) noexcept;
  explicit MirRvalue(MirNominalAggregateRvalue&& value) noexcept;
  explicit MirRvalue(MirTupleAggregateRvalue&& value) noexcept;
  explicit MirRvalue(MirArrayAggregateRvalue&& value) noexcept;
  explicit MirRvalue(MirClosureEnvironment&& value) noexcept;
  explicit MirRvalue(MirTakeClosureEnvironment&& value) noexcept;
  explicit MirRvalue(MirComparisonRvalue&& value) noexcept;
  explicit MirRvalue(MirArithmeticRvalue&& value) noexcept;
  explicit MirRvalue(MirPointerCastRvalue&& value) noexcept;
  explicit MirRvalue(MirEraseRvalue&& value) noexcept;
  explicit MirRvalue(MirErrorUnionRvalue&& value) noexcept;
  explicit MirRvalue(MirExtractFieldRvalue&& value) noexcept;
  explicit MirRvalue(MirDiscriminantRvalue&& value) noexcept;
  explicit MirRvalue(MirFunctionAddressRvalue&& value) noexcept;
  explicit MirRvalue(MirGlobalLoadRvalue&& value) noexcept;
  explicit MirRvalue(MirGlobalAddrRvalue&& value) noexcept;
  zc::OneOf<MirUseRvalue, MirNominalAggregateRvalue, MirComparisonRvalue, MirArithmeticRvalue,
            MirEraseRvalue, MirErrorUnionRvalue, MirExtractFieldRvalue, MirFunctionAddressRvalue,
            MirDiscriminantRvalue, MirTupleAggregateRvalue, MirArrayAggregateRvalue,
            MirClosureEnvironment, MirTakeClosureEnvironment, MirPointerCastRvalue,
            MirGlobalLoadRvalue, MirGlobalAddrRvalue>
      value;
};

enum class MirInitializationKind : uint8_t { Initialize = 0x01, Overwrite = 0x02 };
enum class MirStatementKind : uint8_t {
  Assign = 0x01,
  StorageLive = 0x02,
  StorageDead = 0x03,
  BorrowCreation = 0x04,
  SetDiscriminant = 0x05,
  Deinitialize = 0x06,
  UnsafeScopeBoundary = 0x07,
};

/// \brief Direction of one unsafe-scope boundary marker.
enum class MirUnsafeScopeBoundaryKind : uint8_t { Enter = 0x01, Exit = 0x02 };

struct MirAssignmentStatement final {
  MirPlace destination;
  MirRvalue value;
  MirInitializationKind initialization;
};
struct MirStorageLiveStatement final {
  MirLocalId local;
};
struct MirStorageDeadStatement final {
  MirLocalId local;
};
struct MirBorrowCreationStatement final {
  MirPlace destination;
  MirBorrowKind kind;
  MirPlace source;
};
struct MirSetDiscriminantStatement final {
  MirPlace destination;
  identity::DefId variant;
};
struct MirDeinitializeStatement final {
  MirPlace destination;
};
struct MirUnsafeScopeBoundaryStatement final {
  MirUnsafeScopeBoundaryKind kind;
  MirSourceScopeId scope;
};

/// \brief Closed statement algebra retaining explicit storage and initialization state.
class MirStatement final {
public:
  MirStatement(MirStatement&&) noexcept = default;
  MirStatement& operator=(MirStatement&&) noexcept = default;
  ZC_DISALLOW_COPY(MirStatement);

  ZC_NODISCARD static MirStatement assign(MirPlace&& destination, MirRvalue&& value,
                                          MirInitializationKind initialization,
                                          ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirStatement storageLive(MirLocalId local,
                                               ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirStatement storageDead(MirLocalId local,
                                               ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirStatement borrowCreation(MirPlace&& destination, MirBorrowKind kind,
                                                  MirPlace&& source,
                                                  ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirStatement setDiscriminant(MirPlace&& destination, identity::DefId variant,
                                                   ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirStatement deinitialize(MirPlace&& destination,
                                                ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirStatement unsafeScopeBoundary(MirUnsafeScopeBoundaryKind kind,
                                                       MirSourceScopeId scope,
                                                       ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD MirStatement clone() const;
  ZC_NODISCARD MirStatementKind kind() const noexcept;
  /// \brief Returns presentation-only source ownership for this MIR operation.
  ZC_NODISCARD ir::CompactSpan sourceSpan() const noexcept;
  ZC_NODISCARD const MirAssignmentStatement& assignmentValue() const;
  ZC_NODISCARD MirLocalId storageLocal() const;
  ZC_NODISCARD const MirBorrowCreationStatement& borrowCreationValue() const;
  ZC_NODISCARD const MirSetDiscriminantStatement& setDiscriminantValue() const;
  ZC_NODISCARD const MirDeinitializeStatement& deinitializeValue() const;
  ZC_NODISCARD const MirUnsafeScopeBoundaryStatement& unsafeScopeBoundaryValue() const;

private:
  MirStatement(MirAssignmentStatement&& value, ir::CompactSpan sourceSpan) noexcept;
  MirStatement(MirStorageLiveStatement value, ir::CompactSpan sourceSpan) noexcept;
  MirStatement(MirStorageDeadStatement value, ir::CompactSpan sourceSpan) noexcept;
  MirStatement(MirBorrowCreationStatement&& value, ir::CompactSpan sourceSpan) noexcept;
  MirStatement(MirSetDiscriminantStatement&& value, ir::CompactSpan sourceSpan) noexcept;
  MirStatement(MirDeinitializeStatement&& value, ir::CompactSpan sourceSpan) noexcept;
  MirStatement(MirUnsafeScopeBoundaryStatement value, ir::CompactSpan sourceSpan) noexcept;
  zc::OneOf<MirAssignmentStatement, MirStorageLiveStatement, MirStorageDeadStatement,
            MirBorrowCreationStatement, MirSetDiscriminantStatement, MirDeinitializeStatement,
            MirUnsafeScopeBoundaryStatement>
      value;
  ir::CompactSpan sourceSpanValue;
};

enum class MirTerminatorKind : uint8_t {
  Return = 0x01,
  Unreachable = 0x02,
  Call = 0x03,
  Goto = 0x04,
  SwitchInt = 0x05,
  IndirectCall = 0x06,
  CodePointerCall = 0x07,
  TaskSpawn = 0x08,
  TaskJoin = 0x09,
};

struct MirReturnTerminator final {
  zc::Maybe<MirOperand> value;
};

/// \brief Why a region of control flow is unreachable.
///
/// `Unreachable` is a verified-impossible edge with no runtime action.
/// `ForcedUnwrapPanic` is the `!!` error edge: it must lower to the RFC 0006
/// runtime panic entry with the operator's source location and then terminate.
/// The distinction is part of the canonical record so a consumer cannot
/// silently downgrade a panic site to a bare trap.
enum class MirUnreachableKind : uint8_t {
  Unreachable = 0x01,
  ForcedUnwrapPanic = 0x02,
};

struct MirUnreachableTerminator final {
  MirUnreachableKind kind = MirUnreachableKind::Unreachable;
};

enum class MirCallEffectKind : uint8_t {
  NoActivation = 0x01,
  ActivateMutableReceiver = 0x02,
  ConsumeClosureEnvironment = 0x03,
};

struct MirNoActivationCallEffect final {};
struct MirActivateMutableReceiverCallEffect final {
  MirLocalId temporary;
};
struct MirConsumeClosureEnvironmentCallEffect final {
  MirLocalId environment;
};

enum class MirCallableIdentityKind : uint8_t {
  Source = 0x01,
  Instance = 0x02,
  ExternalCdecl = 0x03,
};

struct MirExternalCallableIdentity final {
  identity::DefId definition;
};

struct MirSourceCallableIdentity final {
  identity::DefId definition;
};

struct MirInstanceCallableIdentity final {
  ir::InstanceId instance;
};

/// \brief Identity carried by a direct-call terminator edge.
///
/// A Source edge names a verified Source definition in the module's Built MIR.
/// An Instance edge names a monomorphized instance produced after executable-MIR
/// verification. Only the call terminator edge is instance-capable; function
/// owners stay plain DefIds and ownership keys gain no instance dimension.
class MirCallableIdentity final {
public:
  MirCallableIdentity(MirCallableIdentity&&) noexcept = default;
  MirCallableIdentity& operator=(MirCallableIdentity&&) noexcept = default;
  ZC_DISALLOW_COPY(MirCallableIdentity);

  ZC_NODISCARD static MirCallableIdentity externalCdecl(identity::DefId definition) noexcept;
  ZC_NODISCARD identity::DefId externalDefinition() const;
  ZC_NODISCARD static MirCallableIdentity source(identity::DefId definition) noexcept;
  ZC_NODISCARD static MirCallableIdentity instance(ir::InstanceId instance) noexcept;
  ZC_NODISCARD MirCallableIdentity clone() const noexcept;
  ZC_NODISCARD MirCallableIdentityKind kind() const noexcept;
  ZC_NODISCARD identity::DefId sourceValue() const;
  ZC_NODISCARD ir::InstanceId instanceValue() const;
  /// \brief Returns true exactly when this is a Source edge naming the given definition.
  ///
  /// Single identity-matching predicate used at every MIR/LIR callee comparison;
  /// Instance edges never match a Source-owner lookup before the instance-aware
  /// lowering branch lands.
  ZC_NODISCARD bool isSourceFor(identity::DefId definition) const noexcept;
  ZC_NODISCARD bool operator==(const MirCallableIdentity& other) const noexcept;
  ZC_NODISCARD bool operator!=(const MirCallableIdentity& other) const noexcept;

private:
  explicit MirCallableIdentity(MirSourceCallableIdentity value) noexcept;
  explicit MirCallableIdentity(MirInstanceCallableIdentity value) noexcept;
  explicit MirCallableIdentity(MirExternalCallableIdentity value) noexcept;
  zc::OneOf<MirSourceCallableIdentity, MirInstanceCallableIdentity, MirExternalCallableIdentity>
      value;
};

/// \brief Ownership-relevant effect committed only when a call reaches its normal edge.
class MirCallEffect final {
public:
  MirCallEffect(MirCallEffect&&) noexcept = default;
  MirCallEffect& operator=(MirCallEffect&&) noexcept = default;
  ZC_DISALLOW_COPY(MirCallEffect);

  ZC_NODISCARD static MirCallEffect noActivation() noexcept;
  ZC_NODISCARD static MirCallEffect activateMutableReceiver(MirLocalId temporary) noexcept;
  ZC_NODISCARD static MirCallEffect consumeClosureEnvironment(MirLocalId environment) noexcept;
  ZC_NODISCARD MirCallEffect clone() const noexcept;
  ZC_NODISCARD MirCallEffectKind kind() const noexcept;
  ZC_NODISCARD bool commitsOnNormalEdge() const noexcept;
  ZC_NODISCARD zc::Maybe<MirLocalId> activatedMutableReceiver() const noexcept;
  ZC_NODISCARD zc::Maybe<MirLocalId> consumedClosureEnvironment() const noexcept;

private:
  explicit MirCallEffect(MirNoActivationCallEffect value) noexcept;
  explicit MirCallEffect(MirActivateMutableReceiverCallEffect value) noexcept;
  explicit MirCallEffect(MirConsumeClosureEnvironmentCallEffect value) noexcept;
  zc::OneOf<MirNoActivationCallEffect, MirActivateMutableReceiverCallEffect,
            MirConsumeClosureEnvironmentCallEffect>
      value;
};

struct MirCallTerminator final {
  MirCallableIdentity callee;
  zc::Vector<MirOperand> arguments;
  MirCallEffect effect;
  MirPlace destination;
  MirBlockId normalTarget;
  zc::Maybe<MirBlockId> unwindTarget;
};
struct MirGotoTerminator final {
  MirBlockId target;
};
struct MirSwitchIntArm final {
  checker::checked::CanonicalConstValue value;
  MirBlockId target;
};
struct MirSwitchIntTerminator final {
  MirOperand discriminant;
  zc::Vector<MirSwitchIntArm> arms;
  MirBlockId defaultTarget;
};

/// \brief One indirect method call through a dyn-trait vtable.
///
/// The receiver is a dyn-trait value (existential carrier). The interface and
/// method DefIds identify the vtable slot to load; the receiver and explicit
/// arguments are forwarded to the indirect call.
struct MirIndirectCallTerminator final {
  identity::DefId interface;
  identity::DefId method;
  MirOperand receiver;
  zc::Vector<MirOperand> arguments;
  MirCallEffect effect;
  MirPlace destination;
  MirBlockId normalTarget;
  zc::Maybe<MirBlockId> unwindTarget;
};

/// \brief One call through a bare code-pointer operand.
///
/// The structural type of the function operand specifies the call signature,
/// including when the operand was passed across a function boundary.
struct MirCodePointerCallTerminator final {
  MirOperand function;
  zc::Vector<MirOperand> arguments;
  MirCallEffect effect;
  MirPlace destination;
  MirBlockId normalTarget;
  zc::Maybe<MirBlockId> unwindTarget;
};

/// \brief One RFC 0060 task spawn terminator calling the freestanding
/// `__zom_task_spawn` runtime entry.
///
/// `entry` names the admitted same-module non-capturing thunk function; the
/// LIR layer turns the identity into a function-address rvalue rather than
/// carrying a pointer operand here. `argument` is the single i64 user value
/// passed to the thunk. `destination` is the Linear task-handle local
/// initialized on the normal edge; its declared nominal `Task<i64>` type is
/// carried by the place while the runtime ABI stays an i64 TCB address.
struct MirTaskSpawnTerminator final {
  MirCallableIdentity entry;
  MirOperand argument;
  MirPlace destination;
  MirBlockId normalTarget;
};

/// \brief One RFC 0060 task join terminator calling the freestanding
/// `__zom_task_join` runtime entry.
///
/// `handle` is a Move operand over the i64 TCB address and is the single
/// Linear consumption of the task handle; `destination` receives the
/// unwrapped scalar i64 result on the normal edge. The join-once obligation
/// and non-Copy marker are enforced upstream and never re-derived here.
struct MirTaskJoinTerminator final {
  MirOperand handle;
  MirPlace destination;
  MirBlockId normalTarget;
};

/// \brief Closed terminator algebra for the currently supported Built MIR subset.
class MirTerminator final {
public:
  MirTerminator(MirTerminator&&) noexcept = default;
  MirTerminator& operator=(MirTerminator&&) noexcept = default;
  ZC_DISALLOW_COPY(MirTerminator);

  ZC_NODISCARD static MirTerminator returnValue(MirOperand&& value,
                                                ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator returnVoid(ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator unreachable(ir::CompactSpan sourceSpan) noexcept;
  /// \brief Builds the forced-unwrap error edge that calls `__zom_panic`.
  ZC_NODISCARD static MirTerminator forcedUnwrapPanic(ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator call(MirCallableIdentity&& callee,
                                         zc::Vector<MirOperand>&& arguments, MirCallEffect&& effect,
                                         MirPlace&& destination, MirBlockId normalTarget,
                                         zc::Maybe<MirBlockId>&& unwindTarget,
                                         ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator gotoTarget(MirBlockId target,
                                               ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator switchInt(MirOperand&& discriminant,
                                              zc::Vector<MirSwitchIntArm>&& arms,
                                              MirBlockId defaultTarget,
                                              ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator indirectCall(identity::DefId interface, identity::DefId method,
                                                 MirOperand&& receiver,
                                                 zc::Vector<MirOperand>&& arguments,
                                                 MirCallEffect&& effect, MirPlace&& destination,
                                                 MirBlockId normalTarget,
                                                 zc::Maybe<MirBlockId>&& unwindTarget,
                                                 ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator codePointerCall(MirOperand&& function,
                                                    zc::Vector<MirOperand>&& arguments,
                                                    MirCallEffect&& effect, MirPlace&& destination,
                                                    MirBlockId normalTarget,
                                                    zc::Maybe<MirBlockId>&& unwindTarget,
                                                    ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator taskSpawn(MirCallableIdentity&& entry, MirOperand&& argument,
                                              MirPlace&& destination, MirBlockId normalTarget,
                                              ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD static MirTerminator taskJoin(MirOperand&& handle, MirPlace&& destination,
                                             MirBlockId normalTarget,
                                             ir::CompactSpan sourceSpan) noexcept;
  ZC_NODISCARD MirTerminator clone() const;
  ZC_NODISCARD MirTerminatorKind kind() const noexcept;
  /// \brief Returns the source span, also encoded for runtime panic sites.
  ZC_NODISCARD ir::CompactSpan sourceSpan() const noexcept;
  ZC_NODISCARD const MirReturnTerminator& returnValue() const;
  ZC_NODISCARD const MirUnreachableTerminator& unreachableValue() const;
  ZC_NODISCARD const MirCallTerminator& callValue() const;
  ZC_NODISCARD const MirGotoTerminator& gotoValue() const;
  ZC_NODISCARD const MirSwitchIntTerminator& switchIntValue() const;
  ZC_NODISCARD const MirIndirectCallTerminator& indirectCallValue() const;
  ZC_NODISCARD const MirCodePointerCallTerminator& codePointerCallValue() const;
  ZC_NODISCARD const MirTaskSpawnTerminator& taskSpawnValue() const;
  ZC_NODISCARD const MirTaskJoinTerminator& taskJoinValue() const;

private:
  friend class detail::MirFnCtx;

  MirTerminator(MirReturnTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirUnreachableTerminator value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirCallTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirGotoTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirSwitchIntTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirIndirectCallTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirCodePointerCallTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirTaskSpawnTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  MirTerminator(MirTaskJoinTerminator&& value, ir::CompactSpan sourceSpan) noexcept;
  zc::OneOf<MirReturnTerminator, MirUnreachableTerminator, MirCallTerminator, MirGotoTerminator,
            MirSwitchIntTerminator, MirIndirectCallTerminator, MirCodePointerCallTerminator,
            MirTaskSpawnTerminator, MirTaskJoinTerminator>
      value;
  ir::CompactSpan sourceSpanValue;
};

enum class MirLocalKind : uint8_t {
  Temporary = 0x01,
  FunctionResult = 0x02,
  UserLocal = 0x03,
  Parameter = 0x04,
};
enum class MirFunctionKind : uint8_t { Function = 0x01 };

struct MirSourceScope final {
  MirSourceScopeId id;
  zc::Maybe<MirSourceScopeId> parent;
  ir::CompactSpan sourceSpan;
};

struct MirLocalDeclaration final {
  MirLocalId id;
  MirLocalKind kind;
  identity::SemanticTypeId type;
  MirSourceScopeId sourceScope;
  ir::CompactSpan sourceSpan;
};

struct MirBasicBlock final {
  MirBlockId id;
  MirSourceScopeId sourceScope;
  zc::Vector<MirStatement> statements;
  MirTerminator terminator;
};

/// \brief One verified source-owned body in Built MIR.
struct MirFunction final {
  identity::DefId owner;
  MirFunctionKind kind;
  identity::DefinitionKind sourceDefinitionKind;
  identity::SemanticTypeId resultType;
  ir::CompactSpan sourceSpan;
  zc::Vector<MirSourceScope> sourceScopes;
  zc::Vector<MirLocalDeclaration> locals;
  zc::Vector<MirBasicBlock> blocks;
};

enum class MirGlobalLinkage : uint8_t { Internal = 0x01, External = 0x02 };
enum class MirGlobalVisibility : uint8_t { Module = 0x01, External = 0x02 };

/// \brief One canonical constant dependency retained by a module global.
struct MirGlobalDependency final {
  identity::DefId definition;
  identity::Sha256Digest digest;
};

/// \brief Operation kind of one canonical runtime initializer node.
enum class MirRuntimeInitializerOpKind : uint8_t {
  Literal = 0x01,
  GlobalLoad = 0x02,
  Unary = 0x03,
  Binary = 0x04,
  ArrayAggregate = 0x05,
  StructAggregate = 0x06,
  EnumVariant = 0x07,
  GlobalStore = 0x08,
};

/// \brief One canonical operation of a module mutable binding runtime initializer.
struct MirRuntimeInitializerNode final {
  MirRuntimeInitializerOpKind kind = MirRuntimeInitializerOpKind::Literal;
  identity::SemanticTypeId type{};
  identity::DefId definition{};
  checker::PrimitiveOperation operation = checker::PrimitiveOperation::Add;
  uint32_t operandA = 0;
  uint32_t operandB = 0;
  zc::Vector<uint32_t> operands;
  zc::Vector<identity::DefId> fields;
  zc::Maybe<checker::checked::CanonicalConstValue> constant;

  MirRuntimeInitializerNode() = default;
  MirRuntimeInitializerNode(MirRuntimeInitializerNode&&) noexcept = default;
  MirRuntimeInitializerNode& operator=(MirRuntimeInitializerNode&&) noexcept = default;
  ZC_DISALLOW_COPY(MirRuntimeInitializerNode);
};

/// \brief One module-scope immutable or controlled mutable global declaration.
///
/// Constants are addressless and only carried for revision and fallback entry
/// materialization; immutable `let` declarations also lower to read-only
/// storage in LIR. Mutable `mut` declarations lower to writable storage and
/// retain their explicit initialization action body in canonical operation
/// order instead of inferring actions from function vector order. The table is
/// canonical and participates in the revision.
struct MirGlobalDeclaration final {
  identity::DefId definition;
  identity::DefinitionKind definitionKind;
  type::semantic::Mutability mutability;
  identity::SemanticTypeId type;
  /// Static storage image. Absent for dynamic mutable initializers.
  zc::Maybe<checker::checked::CanonicalConstValue> constantValue;
  zc::Vector<MirGlobalDependency> dependencies;
  uint32_t sourceOrdinal = 0;
  MirGlobalLinkage linkage;
  MirGlobalVisibility visibility;
  bool runtimeInitialized = false;
  uint32_t runtimeRoot = 0;
  zc::Vector<MirRuntimeInitializerNode> runtimeOperations;
  zc::Vector<identity::DefId> runtimeDependencies;
};

/// \brief Whether one Built MIR function is a standalone subject of the
/// ownership fact and event-overlay analysis. Destructor bodies are excluded:
/// their cleanup is referenced declaratively through each type's drop plan
/// (the declared deinitializer action) and discharged by drop elaboration,
/// rather than analyzed as an ordinary function body.
constexpr bool isOwnershipAnalyzedFunction(const MirFunction& function) noexcept {
  return function.sourceDefinitionKind != identity::DefinitionKind::Destructor;
}

/// \brief Type and signature context available for structural verification.
struct MirStructureTypes final {
  MirStructureTypes() = default;
  MirStructureTypes(const type::SemanticTypeStore& store) : store(store) {}
  MirStructureTypes(const type::SemanticTypeStore& store,
                    const checker::body::BodyCheckingInput& checkerInput)
      : store(store), checkerInput(checkerInput) {}

  zc::Maybe<const type::SemanticTypeStore&> store;
  zc::Maybe<const checker::body::BodyCheckingInput&> checkerInput;
};

/// \brief Validates structural well-formedness of one MIR function independent
/// of its source shape. Checks dense contiguous ordinals, valid scope/local/
/// block references, reachable CFG from the entry block, parameter-local
/// ordering, StorageLive-before-use for non-parameter locals, rvalue and
/// terminator operand liveness, return type agreement, assignment type
/// agreement, and comparison/arithmetic operand type symmetry. This is the
/// RFC 0048 structural verifier.
ZC_NODISCARD bool verifyMirStructure(const MirFunction& function,
                                     MirStructureTypes semanticTypes = {});

/// \brief Domain-separated immutable revision of one complete MIR module.
class MirRevisionId final {
public:
  constexpr MirRevisionId() noexcept = default;

  ZC_NODISCARD static MirRevisionId fromDigest(const identity::Sha256Digest& digest) noexcept;
  ZC_NODISCARD const identity::Sha256Digest& digest() const noexcept { return digestValue; }

private:
  explicit MirRevisionId(const identity::Sha256Digest& digest) noexcept : digestValue(digest) {}

  identity::Sha256Digest digestValue;
};

/// \brief Exact canonical MIR revision framing codec.
class MirRevisionCodec final {
public:
  ZC_NODISCARD static zc::Maybe<zc::Array<uint8_t>> encodeBuiltFramed(
      const identity::Sha256Digest& contextFingerprint,
      zc::ArrayPtr<const uint8_t> expandedModuleKey,
      const identity::Sha256Digest& checkedFactsRevision,
      const identity::Sha256Digest& dispatchFactsRevision,
      const identity::Sha256Digest& borrowEvidenceRevision,
      zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions,
      zc::ArrayPtr<const zc::Array<uint8_t>> canonicalGlobals,
      zc::ArrayPtr<const uint8_t> initializationPlan = {});
  ZC_NODISCARD static zc::Maybe<zc::Array<uint8_t>> encodeBuilt(
      const identity::ContextFingerprint& contextFingerprint,
      zc::ArrayPtr<const uint8_t> expandedModuleKey,
      const checker::checked::CheckedFactsRevision& checkedFactsRevision,
      const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
      const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
      zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions,
      zc::ArrayPtr<const zc::Array<uint8_t>> canonicalGlobals,
      zc::ArrayPtr<const uint8_t> initializationPlan = {});
  ZC_NODISCARD static zc::Maybe<MirRevisionId> computeBuilt(
      const identity::ContextFingerprint& contextFingerprint,
      zc::ArrayPtr<const uint8_t> expandedModuleKey,
      const checker::checked::CheckedFactsRevision& checkedFactsRevision,
      const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
      const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
      zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions,
      zc::ArrayPtr<const zc::Array<uint8_t>> canonicalGlobals,
      zc::ArrayPtr<const uint8_t> initializationPlan = {});
};

/// \brief Builder-owned MIR and lineage awaiting structural verification.
class BuiltMirCandidate final {
public:
  BuiltMirCandidate(BuiltMirCandidate&&) noexcept = default;
  BuiltMirCandidate& operator=(BuiltMirCandidate&&) noexcept = delete;
  ZC_DISALLOW_COPY(BuiltMirCandidate);

  ZC_NODISCARD zc::ArrayPtr<const MirFunction> functions() const noexcept {
    return builtFunctions.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const MirGlobalDeclaration> globals() const noexcept {
    return builtGlobals.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> initializationPlanRecord() const noexcept {
    return initializationPlanBytes.asPtr();
  }

private:
  BuiltMirCandidate(const hir::VerifiedHirModule& sourceHir, zc::Vector<MirFunction>&& functions,
                    zc::Vector<MirGlobalDeclaration>&& globals,
                    zc::Array<uint8_t>&& initializationPlanBytes, MirRevisionId revision) noexcept;

  const hir::VerifiedHirModule& sourceHir;
  zc::Vector<MirFunction> builtFunctions;
  zc::Vector<MirGlobalDeclaration> builtGlobals;
  zc::Array<uint8_t> initializationPlanBytes;
  MirRevisionId revision;

  friend class BuiltMirBuilder;
  friend class BuiltMirVerifier;
  friend struct BuiltMirTestAccess;
};

/// \brief Immutable target-independent Built MIR capability with exact frontend lineage.
class VerifiedBuiltMir final {
public:
  ~VerifiedBuiltMir() noexcept(false);
  VerifiedBuiltMir(VerifiedBuiltMir&&) noexcept;
  VerifiedBuiltMir& operator=(VerifiedBuiltMir&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedBuiltMir);

  /// \brief Return the immutable source provenance for this module's compact spans.
  ZC_NODISCARD const ir::SourceFileTable& sourceFiles() const noexcept;

  ZC_NODISCARD identity::SemanticContextBrand semanticContext() const noexcept;
  ZC_NODISCARD const identity::ContextFingerprint& contextFingerprint() const noexcept;
  ZC_NODISCARD identity::CompilationUnitId compilationUnit() const noexcept;
  ZC_NODISCARD identity::CrateId crate() const noexcept;
  ZC_NODISCARD identity::ModuleId module() const noexcept;
  ZC_NODISCARD const checker::checked::CheckedFactsRevision& checkedFactsRevision() const noexcept;
  ZC_NODISCARD const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision()
      const noexcept;
  ZC_NODISCARD const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision()
      const noexcept;
  ZC_NODISCARD const interface::borrow_evidence::VerifiedBorrowEvidenceLease& borrowEvidenceLease()
      const noexcept;
  ZC_NODISCARD const MirRevisionId& revision() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MirFunction> functions() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const MirGlobalDeclaration> globals() const noexcept;
  /// \brief Canonical initialization-plan manifest bytes for this module's crate.
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> initializationPlanRecord() const noexcept;
  /// \brief Encodes a body for an explicit MIR dump.
  ZC_NODISCARD zc::Maybe<zc::Array<uint8_t>> encodeFunctionRecord(
      const MirFunction& function, const type::SemanticTypeStore& semanticTypes,
      zc::Maybe<checker::checked::CheckedFactsRecordView> records = zc::none) const;
  /// \brief Encodes one module global declaration for an explicit MIR dump.
  ZC_NODISCARD zc::Maybe<zc::Array<uint8_t>> encodeGlobalRecord(
      const MirGlobalDeclaration& global, const type::SemanticTypeStore& semanticTypes) const;

private:
  ZC_NODISCARD ownership::AdmittedBoundModule retainAdmittedBoundModule() const;
  ZC_NODISCARD checker::CheckerIdentityAuthority retainIdentityAuthority() const;
  ZC_NODISCARD interface::borrow_evidence::VerifiedBorrowEvidenceLease retainBorrowEvidenceLease()
      const;
  ZC_NODISCARD interface::borrow_evidence::BorrowEvidenceRepositoryCapability
  retainBorrowEvidenceCapability() const;
  ZC_NODISCARD bool matchesBorrowEvidenceInput(
      const interface::borrow_evidence::VerifiedBorrowEvidenceLease& lease,
      const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& capability)
      const noexcept;
  ZC_NODISCARD interface::borrow_evidence::BorrowEvidenceLookupResult borrowEvidence()
      const noexcept;
  struct Impl;
  explicit VerifiedBuiltMir(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;

  friend class BuiltMirVerifier;
  friend class ownership::EventOverlayBuilder;
  friend class ownership::EventOverlayVerifier;
  friend class ownership::facts::InitializationSourceVerifier;
  friend class ownership::facts::BorrowSourceVerifier;
  friend class ownership::facts::FlowBuilder;
  friend class ownership::facts::InitializationBuilder;
  friend class ownership::facts::LoanBuilder;
  friend class ownership::facts::MovePathBuilder;
  friend class ownership::facts::InputVerifier;
  friend class ownership::facts::ResourceBuilder;
  friend class ownership::facts::LinearSourceVerifier;
  friend class ownership::facts::ReborrowRegionBuilder;
  friend class ownership::facts::ReborrowStateBuilder;
  friend class ownership::facts::ReferenceDefinitionBuilder;
  friend class ownership::facts::RegionMembershipBuilder;
  friend class ownership::facts::EscapeBuilder;
  friend class ownership::facts::CaptureBuilder;
  friend class ownership::facts::RegionOutlivesBuilder;
  friend class ownership::DropElaborator;
  friend class ownership::Finalizer;
};

/// \brief Lowers the complete currently supported HIR expression slice into Built MIR.
class BuiltMirBuilder final {
public:
  ZC_NODISCARD static ir::IrOperationResult<BuiltMirCandidate> build(const BuiltMirInput& input);
};

/// \brief Sole publisher of immutable revision-checked Built MIR modules.
class BuiltMirVerifier final {
public:
  ZC_NODISCARD static ir::IrOperationResult<VerifiedBuiltMir> verify(BuiltMirCandidate&& candidate,
                                                                     const BuiltMirInput& input);
};

}  // namespace zomlang::compiler::mir
