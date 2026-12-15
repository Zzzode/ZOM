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

namespace zomlang::compiler::lir::detail {

inline constexpr uint32_t kMaxNativeFixedArrayLength = 64;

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
  DefId deinitializer;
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
public:
  ModuleLowerer(const type::SemanticTypeStore& types, LoweringMetadata metadata,
                uint32_t pointerBytes);

  LoweringResult lower(zc::ArrayPtr<const mir::MirFunction> functions,
                       zc::ArrayPtr<const InstanceBody> instances);
  zc::Maybe<ValueType> carrier(SemanticTypeId id);
  zc::Maybe<const type::semantic::TypeData&> typeData(SemanticTypeId id) const;
  zc::Maybe<const type::semantic::ExistentialTypeData&> existential(SemanticTypeId id) const;
  zc::Maybe<const SemanticSignature&> signature(DefId id) const;
  zc::Maybe<uint32_t> callable(DefId id) const;
  zc::Maybe<uint32_t> callable(const mir::MirCallableIdentity& id) const;
  zc::Maybe<uint32_t> fieldIndex(SemanticTypeId id, DefId field) const;
  zc::Maybe<uint32_t> aggregateIndex(const mir::MirNominalAggregateRvalue& aggregate,
                                     uint32_t elementIndex);
  /// \brief Resolves the native zero-based field index an extraction reads.
  ///
  /// For a role-keyed error-union carrier the MIR logical payload index one is
  /// resolved onto the active alternative's physical field by the requested
  /// result carrier; tagged enums keep their logical-variant mapping.
  uint32_t extractionIndex(SemanticTypeId source, SemanticTypeId success, uint32_t field,
                           SemanticTypeId result) const;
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
  zc::Maybe<Operand> constant(const CanonicalConstValue& value, SemanticTypeId type);
  zc::Maybe<uint64_t> switchBits(const CanonicalConstValue& value, SemanticTypeId type,
                                 ValueType scalarCarrier);
  zc::Maybe<AggregateConstant> aggregateConstant(const mir::MirNominalAggregateRvalue& value);
  zc::Maybe<uint64_t> discriminant(DefId variant) const;
  uint32_t addGlobal(AggregateConstant&& constant);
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
  zc::Maybe<uint32_t> selectEntry();
  /// True when the callable is a raising function whose success component is
  /// `i32`. Its canonical union carrier is decoded by the process-entry
  /// wrapper: tag zero returns the success payload, any residual returns 1.
  bool isRaisingIntEntry(const Callable& callable) const;
  zc::Maybe<zc::ArrayPtr<const VtableInterface>> vtableLayout(PrincipalKey principal);
  zc::Maybe<uint32_t> vtable(SemanticTypeId source, PrincipalKey principal);
  zc::Maybe<identity::ImplId> vtableImplementation(
      SemanticTypeId source, const checker::signature::InterfaceInstantiation& interface) const;
  zc::Maybe<uint32_t> vtableMethod(DefId method, identity::ImplId implementation) const;
  bool declareRecipe(SemanticTypeId id, const type::semantic::NominalTypeData& nominal);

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
  zc::HashMap<PrincipalKey, zc::Vector<VtableInterface>> vtableLayouts;
  zc::HashMap<VtableKey, uint32_t> vtableIndices;
  zc::HashSet<PrincipalKey> dispatchInterfaces;
  zc::HashSet<PrincipalKey> upcastSources;
  zc::Vector<Vtable> vtables;
  zc::Vector<GlobalData> globals;
};

zc::OneOf<Function, UnsupportedFeature, InvalidMir> lowerFunction(
    ModuleLowerer& module, const mir::MirFunction& source, zc::String&& symbol, bool internal,
    SemanticTypeId resultType, zc::Maybe<ValueType> resultCarrier, SemanticTypeId resultSuccess,
    zc::Maybe<ir::InstanceId> instance = zc::none, zc::ArrayPtr<const uint8_t> identityFrame = {});

}  // namespace zomlang::compiler::lir::detail
