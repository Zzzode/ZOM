// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under

#pragma once

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/mir/built-mir.h"
#include "zc/core/map.h"

namespace zomlang::compiler::type::semantic {
struct ExistentialTypeData;
struct NominalTypeData;
class TypeData;
}  // namespace zomlang::compiler::type::semantic

namespace zomlang::compiler::lir {
struct ModuleLowererTestAccess;
}

namespace zomlang::compiler::lir::detail {

inline constexpr uint32_t kMaxNativeFixedArrayLength = 64;

/// \brief Physical field index marking a logical field with no stored bytes.
///
/// Zero-sized fields are omitted from physical aggregate layouts; callers that
/// resolve a logical field receive this sentinel instead of an ordinal.
inline constexpr uint32_t kZeroSizedFieldIndex = UINT32_MAX;

using checker::signature::CanonicalConstValue;
using checker::signature::SemanticSignature;
using identity::DefId;
using identity::SemanticTypeId;

inline SemanticTypeId operandType(const mir::MirOperand& operand) {
  return operand.kind() == mir::MirOperandKind::Constant ? operand.constantValue().type
                                                         : operand.place().resultType();
}

inline ValueType integerType(IntegerBitWidth width) {
  return ZC_ASSERT_NONNULL(ValueType::integer(width));
}

inline Operand integerOperand(ValueType carrier, uint64_t value) {
  return Operand::constant(ZC_ASSERT_NONNULL(IntegerConstant::from(carrier, value)));
}

struct Field final {
  DefId name;
  SemanticTypeId type;
  uint32_t logicalIndex = 0;
};

struct LayoutRecipe final {
  zc::Vector<Field> fields;
  // Each variant retains its own logical paths, including shared storage.
  zc::Vector<Field> variantFields;
  /// Every declared enum variant identity, including payload-free variants.
  zc::Vector<DefId> variants;
  bool tagged = false;
};

/// \brief Canonical error-union role: one success component of a union value.
///
/// RFC 0006 assigns tag zero to the success component and tags 1..n to the
/// residual alternatives sorted by canonical `SemanticTypeKey` byte order. The
/// residual order is fully determined by the value type and the success type,
/// so those two identities are the complete native-carrier key. Two callables
/// may use the same commutative union type with opposite roles; role keying
/// keeps their native carriers distinct in one module.
struct ErrorUnionRole final {
  SemanticTypeId valueType;
  SemanticTypeId successType;

  bool operator==(const ErrorUnionRole&) const noexcept = default;
  uint32_t hashCode() const { return zc::hashCode(valueType, successType); }
};

/// \brief One native error-union carrier in canonical tag order.
struct ErrorUnionCarrier final {
  ValueType carrier;
  /// Residual alternatives in canonical tag order: index 0 is tag 1.
  zc::Vector<SemanticTypeId> residuals;
  /// Physical payload field indexed by tag: zero is success, one is tag one.
  /// A zero-sized alternative maps to `kZeroSizedFieldIndex`.
  zc::Vector<uint32_t> payloadFields;
};

/// \brief Verified source provenance for one panic-site location.
struct PanicSourceLocation final {
  uint32_t line = 0;
  uint32_t column = 0;
  uint32_t byteStart = 0;
  uint32_t byteEnd = 0;
};

// Native metadata borrows verified MIR. Expansion owns the projected paths
// until every function has finished lowering its drop flags and actions.
struct ResolvedDrop final {
  const NativeDropAction& site;
  mir::MirPlace place;
  zc::Maybe<DefId> deinitializer = zc::none;
  zc::Maybe<InterfaceInstanceId> dynamicInterface = zc::none;
  uint32_t dynamicSlotIndex = 0;
};

/// \brief Canonical summary of one concrete type's cleanup recipe.
struct DropRecipeSummary final {
  zc::Maybe<DefId> declaredDeinitTarget = zc::none;
  zc::Vector<uint8_t> structuralPlan;
  bool trivial = true;
  bool supported = true;
};

struct Callable final {
  const mir::MirFunction& body;
  zc::String symbol;
  /// \brief The monomorphized instance identity, or none for a source function.
  zc::Maybe<ir::InstanceId> instance = zc::none;
  SemanticTypeId result;
  /// \brief The native carrier this function returns.
  ///
  /// A raising callable returns the role carrier of its own
  /// `(valueType, successType)` role; every other callable returns the carrier
  /// of its result type. Set by `discoverErrorUnionRoles` before lowering.
  zc::Maybe<ValueType> resultCarrier = zc::none;
  /// \brief The verified success component of a raising callable, or invalid.
  SemanticTypeId resultSuccess;
  bool referenced = false;
  bool taskEntry = false;
  zc::Maybe<uint32_t> taskThunkIndex = zc::none;
  /// \brief Canonical instance identity frame borrowed from the published set.
  zc::ArrayPtr<const uint8_t> identityFrame = {};
};

/// \brief Verified lowering facts for one source module global declaration.
struct SourceGlobal final {
  DefId definition{};
  SemanticTypeId type{};
  ValueType carrier;
  /// One-based module global ordinal of the read-only storage or sentinel, or
  /// zero when the binding has no physical storage (`const`, or an
  /// unaddressed zero-sized immutable `let`).
  uint32_t storageOrdinal = 0;
  bool addresslessConstant = false;
  bool zeroSized = false;
  bool addressTaken = false;
  bool external = false;
  bool writable = false;
};

struct PrincipalKey final {
  DefId definition;
  // Points to immutable storage in the type store or a cached vtable layout.
  zc::ArrayPtr<const SemanticTypeId> arguments;

  bool operator==(const PrincipalKey&) const noexcept = default;
  uint32_t hashCode() const { return zc::hashCode(definition, arguments); }
};

PrincipalKey principalKey(const type::semantic::ExistentialTypeData& existential);

struct VtableKey final {
  SemanticTypeId source;
  PrincipalKey principal;
  bool operator==(const VtableKey&) const noexcept = default;
  uint32_t hashCode() const { return zc::hashCode(source, principal); }
};

struct VtableInterface final {
  checker::signature::InterfaceInstantiation instance;
  zc::Vector<DefId> methods;
  bool markerOnly;
};

struct MachineLayout final {
  uint32_t bytes;
  uint32_t alignment;
};

class ModuleLowerer final {
  friend struct zomlang::compiler::lir::ModuleLowererTestAccess;

public:
  ModuleLowerer(const type::SemanticTypeStore& types, LoweringMetadata metadata,
                uint32_t pointerBytes);

  LoweringResult lower(zc::ArrayPtr<const mir::MirFunction> functions,
                       zc::ArrayPtr<const InstanceBody> instances,
                       zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations);
  zc::Maybe<ValueType> carrier(SemanticTypeId id);
  zc::Maybe<const type::semantic::TypeData&> typeData(SemanticTypeId id) const;
  zc::Maybe<const type::semantic::ExistentialTypeData&> existential(SemanticTypeId id) const;
  zc::Maybe<const SemanticSignature&> signature(DefId id) const;
  zc::Maybe<uint32_t> callable(DefId id) const;
  zc::Maybe<uint32_t> callable(const mir::MirCallableIdentity& id) const;
  /// \brief Resolves a named field to its physical ordinal.
  /// \return `kZeroSizedFieldIndex` when the logical field is zero-sized, or
  ///         none when the recipe does not declare the field.
  zc::Maybe<uint32_t> fieldIndex(SemanticTypeId id, DefId field);
  zc::Maybe<uint32_t> aggregateIndex(const mir::MirNominalAggregateRvalue& aggregate,
                                     uint32_t elementIndex);
  /// \brief Resolves an ordered logical element (tuple/array/object) to its
  /// compacted physical ordinal, or `kZeroSizedFieldIndex` when omitted.
  zc::Maybe<uint32_t> orderedFieldIndex(SemanticTypeId type, uint32_t index);
  /// \brief Returns the logical element count of a tuple, fixed array, or
  /// structural object, or none for other type families.
  zc::Maybe<size_t> orderedFieldCount(SemanticTypeId type);
  /// \brief Resolves the native zero-based field index an extraction reads.
  ///
  /// For a role-keyed error-union carrier the MIR logical payload index one is
  /// resolved onto the active alternative's physical field by the requested
  /// result carrier; tagged enums use `variant` when present to select the
  /// exact logical payload through `variantFields`; zero-sized fields return
  /// `kZeroSizedFieldIndex`.
  zc::Maybe<uint32_t> extractionIndex(SemanticTypeId source, SemanticTypeId success, uint32_t field,
                                      SemanticTypeId result, DefId variant = {});
  /// \brief Resolves the physical payload field for an error-union tag.
  /// \return `kZeroSizedFieldIndex` for a zero-sized payload, or none when the
  ///         role or tag is not recorded.
  zc::Maybe<uint32_t> errorUnionPayloadIndex(SemanticTypeId valueType, SemanticTypeId successType,
                                             uint32_t tag);
  /// \brief Resolves the canonical tag of one union alternative.
  ///
  /// Requires exactly one recorded success role for `unionType`; tag zero is
  /// the success alternative and positive tags follow the canonical residual
  /// order. Returns none when the role is missing, ambiguous, or the
  /// alternative is not part of the recorded shape.
  zc::Maybe<uint32_t> unionAlternativeTag(SemanticTypeId unionType,
                                          SemanticTypeId alternative) const;
  /// \brief Resolves a lone downcast's unique variant payload by type.
  zc::Maybe<uint32_t> variantPayloadIndex(SemanticTypeId enumType, DefId variant,
                                          SemanticTypeId resultType);
  /// \brief Whether `variant` is a declared variant of the tagged enum type.
  bool isVariant(SemanticTypeId enumType, DefId variant) const;
  bool isTagged(SemanticTypeId type) const;
  /// \brief Returns (interning on demand) the carrier of one canonical role.
  zc::Maybe<ValueType> errorUnionCarrierFor(SemanticTypeId valueType, SemanticTypeId successType);
  /// \brief Returns (interning on demand) the `ZomPanicInfo` ABI aggregate.
  zc::Maybe<ValueType> panicInfoCarrier();
  /// \brief Declares and caches the `__zom_panic` runtime symbol ordinal.
  uint32_t declarePanicRuntimeSymbol();
  /// \brief Derives the line, column, and byte range of a validated span.
  zc::Maybe<PanicSourceLocation> panicLocation(ir::CompactSpan span) const;
  zc::Maybe<uint32_t> methodSlot(const type::semantic::ExistentialTypeData& receiver,
                                 DefId interface, DefId method);
  zc::Maybe<uint32_t> upcastSlot(PrincipalKey source, PrincipalKey target);
  zc::Maybe<uint32_t> vtable(SemanticTypeId source, SemanticTypeId target);
  zc::Maybe<InterfaceInstanceId> interfaceInstance(
      const type::semantic::ExistentialTypeData& existential) const;
  zc::Maybe<InterfaceInstanceId> interfaceInstance(SemanticTypeId existentialId) const;
  /// \brief Resolves (and validates) the closed layout of one interface instance.
  zc::Maybe<const InterfaceVtableLayout&> interfaceLayout(const InterfaceInstanceId& interfaceId);
  /// \brief Returns the canonical drop slot index `M + A` of one interface instance.
  zc::Maybe<uint32_t> interfaceDropSlot(const InterfaceInstanceId& interfaceId);
  /// \brief Whether the receiver union of `concreteType` and `vtable` requires
  /// writable storage (`&mut` receiver anywhere).
  zc::Maybe<bool> receiverUnionWritable(SemanticTypeId concreteType, uint32_t vtableOrdinal);
  /// \brief Whether the concrete type closure is recursively drop-trivial with
  /// zero Linear obligations.
  zc::Maybe<bool> dropTrivial(SemanticTypeId type);
  /// \brief Computes the aligned sentinel geometry for one zero-sized type.
  uint32_t semanticAlignment(SemanticTypeId type);
  /// \brief Computes the target layout of one semantic type's LIR carrier.
  zc::Maybe<MachineLayout> semanticLayout(SemanticTypeId type);
  /// \brief Computes the canonical cleanup summary for one concrete type.
  zc::Maybe<DropRecipeSummary> dropRecipe(SemanticTypeId type);
  /// \brief Builds the internal drop thunk for one concrete type.
  zc::Maybe<Function> buildDropThunk(SemanticTypeId concreteType, uint32_t thunkOrdinal);
  zc::Maybe<Operand> constant(const CanonicalConstValue& value, SemanticTypeId type);
  /// \brief Returns an all-zero constant operand for one LIR carrier.
  ///
  /// Integers produce zero bits, floats produce +0.0, address-space-zero
  /// pointers produce null, and aggregates recursively zero every field.
  /// Every other carrier fails closed.
  zc::Maybe<Operand> zeroConstant(ValueType carrier);
  /// \brief Returns the private one-byte constant global ordinal used as a
  /// non-null data address for zero-sized concrete existential values.
  zc::Maybe<uint32_t> zeroSizedDataGlobal();
  /// \brief Whether a semantic type directly or structurally contains a slice
  /// or existential fat pointer.
  bool containsFatPointer(SemanticTypeId type);
  /// \brief Computes the sound LLVM pointer attributes for a safe reference
  /// type. Every other type, including raw pointers, returns empty attributes.
  PointerAttributes referenceAttributes(SemanticTypeId type);
  /// \brief Whether a semantic type directly or recursively contains a safe
  /// reference (`&T`/`&mut T`). Raw pointers and raw-pointer chains do not
  /// match; a reference hidden behind one is detected through its pointee.
  bool containsReferenceType(SemanticTypeId type);
  /// \brief Walks every reference layer (for example `&&dyn I`) and returns the
  /// terminal non-reference type. A cyclic reference chain returns none; the
  /// canonical type store cannot represent one, so this is defensive.
  zc::Maybe<SemanticTypeId> unwrapReferenceChain(SemanticTypeId type) const;
  zc::Maybe<uint64_t> switchBits(const CanonicalConstValue& value, SemanticTypeId type,
                                 ValueType scalarCarrier);
  zc::Maybe<AggregateConstant> aggregateConstant(const mir::MirNominalAggregateRvalue& value);
  zc::Maybe<uint64_t> discriminant(DefId variant) const;
  uint32_t addGlobal(Operand&& value,
                     GlobalStorageClass storageClass = GlobalStorageClass::ReadOnly,
                     uint32_t sizeBytes = 0, uint32_t alignmentBytes = 0,
                     identity::SemanticTypeId sourceType = {});
  /// \brief Returns the verified lowering facts for one source module binding.
  ZC_NODISCARD zc::Maybe<const SourceGlobal&> sourceGlobal(DefId definition) const;
  zc::Maybe<uint32_t> declareCFunction(DefId definition);
  uint32_t declareTaskRuntimeSymbol(bool spawn);
  uint32_t fieldOffset(ValueType aggregate, uint32_t index) const;
  MachineLayout layout(ValueType carrier) const;
  bool returnsExistential(SemanticTypeId type);
  bool allowsConstantData(uint32_t vtableOrdinal) const;

  const type::SemanticTypeStore& types;
  const LoweringMetadata metadata;
  const uint32_t pointerBytes;
  AggregateTypeTable layouts;
  zc::Vector<Callable> callables;
  zc::Vector<ResolvedDrop> drops;

private:
  zc::Vector<ExternalSymbol> externalSymbols;
  uint32_t taskSpawnOrdinal = 0;
  uint32_t taskJoinOrdinal = 0;

  zc::Maybe<ValueType> carrierFor(SemanticTypeId id);
  zc::Maybe<ValueType> aggregateCarrier(zc::ArrayPtr<const Field> fields, bool tagged);
  zc::Maybe<Operand> nominalConstant(const CanonicalConstValue& value, SemanticTypeId type);
  zc::Maybe<AggregateConstant> nominalAggregateConstant(const CanonicalConstValue& value,
                                                        SemanticTypeId type);
  /// Resolves one enum variant's logical payload field to its physical ordinal.
  zc::Maybe<uint32_t> variantFieldIndex(SemanticTypeId enumType, DefId variant,
                                        uint32_t logicalIndex, SemanticTypeId result);
  zc::Maybe<ValueType> pointerSizedInteger() const;
  bool generic(const mir::MirFunction& body) const;
  bool discoverTypes(const mir::MirFunction& body);
  /// Records every error-union role in the module and assigns each callable its
  /// result role carrier. Runs before any union-typed carrier is resolved.
  bool discoverErrorUnionRoles();
  bool recordAggregate(const mir::MirNominalAggregateRvalue& aggregate);
  bool resolveDrops();
  bool expandBuiltin(const NativeDropAction& drop);
  void markReferenced(DefId id);
  void markReferences();
  struct EntrySelection final {
    zc::Maybe<uint32_t> named;
    zc::Maybe<uint32_t> freeFunction;
    zc::Maybe<uint32_t> staticMethod;
    bool invalidNamed = false;
    zc::String invalidEntryName;
  };
  EntrySelection selectEntry();
  bool buildSourceGlobals(zc::ArrayPtr<const mir::MirFunction> functions,
                          zc::ArrayPtr<const InstanceBody> instances,
                          zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations,
                          bool& unsupported, zc::String& reason);
  bool buildExternalGlobals(zc::ArrayPtr<const mir::MirFunction> functions,
                            zc::ArrayPtr<const InstanceBody> instances, bool& unsupported,
                            zc::String& reason);
  zc::Maybe<zc::String> sourceGlobalSymbol(DefId definition) const;
  bool globalFallbackEligible(const mir::MirGlobalDeclaration& global);
  zc::Maybe<size_t> selectGlobalFallback(zc::ArrayPtr<const mir::MirGlobalDeclaration> globals);
  zc::OneOf<Function, UnsupportedFeature, InvalidMir> buildGlobalFallback(
      const mir::MirGlobalDeclaration& global);
  struct EntryTraceInfo final {
    uint32_t fallbackTraceKind;
    zc::String entryName;
  };
  bool planModuleInitialization(bool hasLocalDynamicInit, bool invalidNamed,
                                zc::Maybe<zc::String>& ownInitSymbol,
                                zc::Vector<ModuleInitializationTarget>& coordinatorTargets,
                                bool& emitModuleCoordinator, zc::String& reason);
  EntryTraceInfo computeEntryTrace(zc::Maybe<size_t> globalFallbackIndex,
                                   zc::Maybe<uint32_t> entryIndex,
                                   zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations);
  zc::OneOf<ModuleInitializationInfo, UnsupportedFeature, InvalidMir> appendModuleInitialization(
      zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations,
      zc::ArrayPtr<const ModuleInitializationTarget> coordinatorTargets, bool hasLocalDynamicInit,
      bool emitModuleCoordinator, zc::StringPtr ownInitSymbol, EntryTraceInfo&& entryTrace,
      bool invalidNamed, zc::StringPtr invalidEntryName, zc::Vector<Function>& lowered);
  zc::Maybe<zc::String> ownModuleInitializerSymbol() const;
  zc::Maybe<uint32_t> declareModuleInitializerSymbol(zc::StringPtr symbol);
  zc::OneOf<Function, UnsupportedFeature, InvalidMir> buildModuleInitializer(
      zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations, zc::String&& symbol);
  zc::OneOf<Function, UnsupportedFeature, InvalidMir> buildModuleCoordinator(
      zc::ArrayPtr<const ModuleInitializationTarget> targets, bool hasLocalInit,
      zc::StringPtr ownInitSymbol, zc::Maybe<uint32_t> localInitFunctionIndex,
      zc::Maybe<uint32_t> entryFunctionIndex, zc::ArrayPtr<const Function> lowered,
      zc::Vector<zc::String>& coordinatorOrder, zc::StringPtr entryTraceName,
      uint32_t fallbackTraceKind);
  uint32_t declareAbortPanicRuntimeSymbol();
  uint32_t declareTestTraceSymbol(zc::StringPtr name, zc::Vector<ValueType>&& parameters);
  zc::Maybe<Operand> testTraceStringOperand(zc::StringPtr text);
  /// \brief Counts leading MIR parameter locals of a callable body.
  uint32_t entryParameterCount(const Callable& callable) const;
  /// \brief True when the callable is the hosted main entry signature
  ///        `main(argc: i32, argv: *const *const u8, envp: *const *const u8)`.
  bool isMainArgumentEntry(const Callable& callable) const;
  /// True when the callable is a raising function whose success component is
  /// `i32`. Its canonical union carrier is decoded by the process-entry
  /// wrapper: tag zero returns the success payload, any residual returns 1.
  bool isRaisingIntEntry(const Callable& callable);
  /// True when the callable is a raising function whose success component is
  /// zero-sized (for example `unit` or an empty struct). Its process-entry
  /// wrapper returns 0 for tag zero and 1 for any residual.
  bool isRaisingUnitEntry(const Callable& callable);
  /// True for either supported raising process-entry shape.
  bool isRaisingEntry(const Callable& callable);
  zc::Maybe<zc::ArrayPtr<const VtableInterface>> vtableLayout(PrincipalKey principal);
  zc::Maybe<uint32_t> vtable(SemanticTypeId source, PrincipalKey principal);
  zc::Maybe<identity::ImplId> vtableImplementation(
      SemanticTypeId source, const checker::signature::InterfaceInstantiation& interface) const;
  zc::Maybe<uint32_t> vtableMethod(DefId method, identity::ImplId implementation) const;
  bool declareRecipe(SemanticTypeId id, const type::semantic::NominalTypeData& nominal);
  zc::Maybe<const InterfaceVtableLayout&> ensureInterfaceLayout(
      const InterfaceInstanceId& interfaceId);
  uint32_t internInterfaceId(const InterfaceInstanceId& interfaceId);
  zc::Maybe<MarkerBitmapProof> buildMarkerBitmapProof(SemanticTypeId concreteType);
  zc::Maybe<uint32_t> thunkOrdinalFor(SemanticTypeId concreteType);
  zc::Maybe<zc::Maybe<DefId>> authoritativeDeinitializer(SemanticTypeId nominalType);
  zc::Maybe<uint32_t> nominalDeinitCallable(DefId deinitializer, SemanticTypeId ownerType) const;
  bool encodePlanBytes(SemanticTypeId type, zc::Vector<uint8_t>& out,
                       zc::HashSet<SemanticTypeId>& visiting);
  zc::Vector<uint8_t> encodeDropPlan(SemanticTypeId type);
  zc::Maybe<bool> receiverUnionWritableFor(DefId deinitializer,
                                           const zc::Vector<uint32_t>& methodCallables) const;

  zc::HashMap<DefId, zc::Maybe<const SemanticSignature&>> signatures;
  zc::HashMap<DefId, uint32_t> sourceIndices;
  zc::HashMap<ir::InstanceId, uint32_t> instanceIndices;
  zc::HashMap<SemanticTypeId, ValueType> carriers;
  zc::HashSet<SemanticTypeId> resolvingTypes;
  zc::HashSet<SemanticTypeId> taskTypes;
  zc::HashMap<SemanticTypeId, LayoutRecipe> recipes;
  zc::HashMap<ErrorUnionRole, ErrorUnionCarrier> errorUnionCarriers;
  /// Every canonical success role recorded for one union value type, in
  /// insertion order. More than one entry makes the bare value type ambiguous.
  zc::HashMap<SemanticTypeId, zc::Vector<SemanticTypeId>> errorUnionSuccesses;
  zc::Maybe<ValueType> panicInfoValue = zc::none;
  uint32_t panicSymbolOrdinal = 0;
  uint32_t abortPanicSymbolOrdinal = 0;
  zc::HashMap<PrincipalKey, zc::Vector<VtableInterface>> vtableLayouts;
  zc::HashMap<VtableKey, uint32_t> vtableIndices;
  zc::HashSet<PrincipalKey> dispatchInterfaces;
  zc::HashSet<PrincipalKey> upcastSources;
  zc::Vector<Vtable> vtables;
  zc::Vector<GlobalData> globals;
  zc::Vector<ExternalGlobal> externalGlobals;
  zc::HashMap<DefId, SourceGlobal> sourceGlobals;
  zc::Maybe<uint32_t> zeroSizedGlobalOrdinal = zc::none;
  zc::Vector<InterfaceInstanceId> interfaceIds;
  zc::Vector<InterfaceVtableLayout> interfaceLayouts;
  zc::HashMap<SemanticTypeId, uint32_t> thunkOrdinals;
  zc::Vector<SemanticTypeId> thunkConcreteTypes;
  zc::HashMap<uint32_t, uint32_t> vtableThunkOrdinals;
  zc::HashMap<SemanticTypeId, DropRecipeSummary> dropRecipeCache;
  zc::HashMap<SemanticTypeId, zc::Maybe<bool>> dropTrivialCache;
  zc::Vector<size_t> dynamicGlobals;
  zc::Vector<ModuleInitializationTarget> fallbackInitializationOrder;
};

zc::OneOf<Function, UnsupportedFeature, InvalidMir> lowerFunction(
    ModuleLowerer& module, const mir::MirFunction& source, zc::String&& symbol, bool internal,
    SemanticTypeId resultType, zc::Maybe<ValueType> resultCarrier, SemanticTypeId resultSuccess,
    zc::Maybe<ir::InstanceId> instance = zc::none, zc::ArrayPtr<const uint8_t> identityFrame = {});

}  // namespace zomlang::compiler::lir::detail
