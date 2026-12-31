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
// the License.

#include "compiler/lir/verify/lir-provenance.h"

#include "compiler/basic/extern-contract.h"
#include "zc/core/map.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::lir::detail {
namespace {

constexpr uint32_t kNoInterface = UINT32_MAX;
constexpr uint64_t kParameterOriginBit = uint64_t{1} << 60;
constexpr uint64_t kStorageOriginBit = uint64_t{1} << 61;
constexpr uint64_t kStatementOriginBit = uint64_t{1} << 63;
constexpr uint32_t kTerminatorStatement = UINT32_MAX;

struct Prov final {
  enum class Kind : uint8_t {
    Bottom,
    Unproven,
    Opaque,
    Conflict,
    OwnedDyn,
    RefToDyn,
    VtablePointer,
    FunctionSlot,
    AddrOf,
  };

  Kind kind = Kind::Bottom;
  uint32_t interfaceIndex = kNoInterface;
  uint64_t pairOrigin = 0;
  bool concreteKnown = false;
  identity::SemanticTypeId concreteType{};
  bool mutability = false;
  VtableSlotRole role = VtableSlotRole::Method;
  uint32_t slotIndex = 0;
  bool nullable = false;
  uint32_t vtableOrdinal = 0;
  AbiProvenanceKind storageKind = AbiProvenanceKind::Opaque;
  bool hasData = false;
  bool hasTable = false;
  bool dataConcreteKnown = false;
  identity::SemanticTypeId dataConcreteType{};
  uint64_t dataPairOrigin = 0;
  bool tableConcreteKnown = false;
  identity::SemanticTypeId tableConcreteType{};
  uint64_t tablePairOrigin = 0;
  bool receiverDerived = false;
  bool zeroSizedSentinel = false;
  bool externalReadOnly = false;

  bool operator==(const Prov& other) const noexcept {
    return kind == other.kind && interfaceIndex == other.interfaceIndex &&
           pairOrigin == other.pairOrigin && concreteKnown == other.concreteKnown &&
           concreteType == other.concreteType && mutability == other.mutability &&
           role == other.role && slotIndex == other.slotIndex && nullable == other.nullable &&
           vtableOrdinal == other.vtableOrdinal && storageKind == other.storageKind &&
           hasData == other.hasData && hasTable == other.hasTable &&
           dataConcreteKnown == other.dataConcreteKnown &&
           dataConcreteType == other.dataConcreteType && dataPairOrigin == other.dataPairOrigin &&
           tableConcreteKnown == other.tableConcreteKnown &&
           tableConcreteType == other.tableConcreteType &&
           tablePairOrigin == other.tablePairOrigin && receiverDerived == other.receiverDerived &&
           zeroSizedSentinel == other.zeroSizedSentinel &&
           externalReadOnly == other.externalReadOnly;
  }
  bool operator!=(const Prov& other) const noexcept { return !(*this == other); }
};

Prov makeProv(Prov::Kind kind) {
  Prov value;
  value.kind = kind;
  return value;
}

Prov joinProv(const Prov& left, const Prov& right) {
  if (left.kind == Prov::Kind::Bottom) return right;
  if (right.kind == Prov::Kind::Bottom) return left;
  if (left.kind == Prov::Kind::Conflict || right.kind == Prov::Kind::Conflict) {
    return makeProv(Prov::Kind::Conflict);
  }
  if (left == right) return left;
  if (left.kind == Prov::Kind::OwnedDyn && right.kind == Prov::Kind::OwnedDyn &&
      left.interfaceIndex == right.interfaceIndex && left.pairOrigin == right.pairOrigin &&
      left.hasData == right.hasData && left.hasTable == right.hasTable &&
      left.dataPairOrigin == right.dataPairOrigin &&
      left.tablePairOrigin == right.tablePairOrigin) {
    Prov merged = left;
    if (!left.dataConcreteKnown || !right.dataConcreteKnown ||
        left.dataConcreteType != right.dataConcreteType) {
      merged.dataConcreteKnown = false;
      merged.dataConcreteType = {};
    }
    if (!left.tableConcreteKnown || !right.tableConcreteKnown ||
        left.tableConcreteType != right.tableConcreteType) {
      merged.tableConcreteKnown = false;
      merged.tableConcreteType = {};
    }
    return merged;
  }
  return makeProv(Prov::Kind::Conflict);
}

struct Analysis final {
  const Module& module;
  const Function& function;
  zc::Vector<InterfaceInstanceId> interfaces;
  zc::Vector<AbiProvenanceKind> declaredKind;
  zc::Vector<uint32_t> declaredInterface;
  zc::Vector<zc::Maybe<identity::SemanticTypeId>> storageTypes;
  zc::Vector<bool> parameterLocal;
  bool authenticatedDropThunk = false;
  zc::Maybe<LirVerificationFinding> failure;

  Analysis(const Module& moduleValue, const Function& functionValue, uint32_t functionIndex)
      : module(moduleValue), function(functionValue) {
    if (functionValue.linkage() != FunctionLinkage::Internal) return;
    for (const auto& binding : moduleValue.dropRecipeBindings()) {
      if (binding.vtableOrdinal == 0 || binding.vtableOrdinal > moduleValue.vtables().size()) {
        continue;
      }
      const auto& vtable = moduleValue.vtables()[binding.vtableOrdinal - 1];
      if (vtable.dropThunkFunction() == functionIndex &&
          vtable.markerBitmapProof().concreteType == binding.concreteSourceTypeId &&
          vtable.interfaceInstance() == binding.principalInterfaceId) {
        authenticatedDropThunk = true;
        return;
      }
    }
  }

  zc::Maybe<LirVerificationFinding> fail(LirVerificationFaultKind kind, uint32_t blockOrdinal,
                                         uint32_t statementIndex) {
    if (failure == zc::none) {
      failure = LirVerificationFinding{kind, 0, blockOrdinal, statementIndex};
    }
    return failure;
  }

  uint32_t intern(const InterfaceInstanceId& id) {
    for (uint32_t index = 0; index < interfaces.size(); ++index) {
      if (interfaces[index] == id) return index;
    }
    interfaces.add(id.clone());
    return static_cast<uint32_t>(interfaces.size() - 1);
  }

  zc::Maybe<uint32_t> lookupInterface(const InterfaceInstanceId& id) const {
    for (uint32_t index = 0; index < interfaces.size(); ++index) {
      if (interfaces[index] == id) return index;
    }
    return zc::none;
  }

  zc::Maybe<const InterfaceVtableLayout&> findLayout(const InterfaceInstanceId& id) const {
    for (const auto& layout : module.interfaceVtableLayouts()) {
      if (layout.interfaceId == id) return layout;
    }
    return zc::none;
  }

  uint32_t totalSlots() const {
    return static_cast<uint32_t>(function.parameters().size() + function.locals().size());
  }

  const Local& localAt(uint32_t ordinal) const {
    const auto parameters = function.parameters();
    if (ordinal <= parameters.size()) return parameters[ordinal - 1];
    return function.locals()[ordinal - parameters.size() - 1];
  }

  uint64_t statementOrigin(uint32_t blockOrdinal, uint32_t statementIndex) const {
    return kStatementOriginBit | (static_cast<uint64_t>(blockOrdinal) << 32) |
           static_cast<uint64_t>(statementIndex);
  }

  void prepare() {
    for (const auto& layout : module.interfaceVtableLayouts()) { intern(layout.interfaceId); }
    for (const auto& vtable : module.vtables()) { intern(vtable.interfaceInstance()); }
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::VtableSlotLoad) {
          intern(statement.vtableInterfaceId());
        }
      }
    }
    const auto parameters = function.parameters();
    const auto locals = function.locals();
    for (const auto& parameter : parameters) {
      const auto& record = parameter.abiProvenance();
      declaredKind.add(record.provenance.kind());
      declaredInterface.add(record.provenance.kind() == AbiProvenanceKind::Opaque
                                ? kNoInterface
                                : intern(record.provenance.interfaceId()));
      storageTypes.add(parameter.storageType());
      parameterLocal.add(true);
    }
    for (const auto& local : locals) {
      const auto& record = local.abiProvenance();
      declaredKind.add(record.provenance.kind());
      declaredInterface.add(record.provenance.kind() == AbiProvenanceKind::Opaque
                                ? kNoInterface
                                : intern(record.provenance.interfaceId()));
      storageTypes.add(local.storageType());
      parameterLocal.add(false);
    }
  }

  zc::Vector<Prov> entryState() const {
    zc::Vector<Prov> state(totalSlots());
    const auto parameters = function.parameters();
    for (uint32_t ordinal = 1; ordinal <= totalSlots(); ++ordinal) {
      const auto kind = declaredKind[ordinal - 1];
      const uint32_t interfaceIndex = declaredInterface[ordinal - 1];
      Prov entry;
      if (ordinal <= parameters.size()) {
        const auto& record = parameters[ordinal - 1].abiProvenance();
        const uint64_t origin = kParameterOriginBit | ordinal;
        const bool hasPair = record.pairOrigin != zc::none;
        if (kind == AbiProvenanceKind::OwnedDyn) {
          entry.kind = Prov::Kind::OwnedDyn;
          entry.interfaceIndex = interfaceIndex;
          entry.hasData = true;
          entry.hasTable = true;
          entry.pairOrigin = hasPair ? origin : 0;
        } else if (kind == AbiProvenanceKind::RefToDyn) {
          entry.kind = Prov::Kind::RefToDyn;
          entry.interfaceIndex = interfaceIndex;
          entry.mutability = record.provenance.mutableReference();
          entry.pairOrigin = hasPair ? origin : 0;
        } else if (kind == AbiProvenanceKind::VtablePointer) {
          entry.kind = Prov::Kind::VtablePointer;
          entry.interfaceIndex = interfaceIndex;
          entry.pairOrigin = hasPair ? origin : 0;
        } else {
          entry.kind = Prov::Kind::Opaque;
          if (authenticatedDropThunk && ordinal == 1) entry.receiverDerived = true;
        }
      } else {
        if (kind == AbiProvenanceKind::OwnedDyn) {
          entry.kind = Prov::Kind::OwnedDyn;
          entry.interfaceIndex = interfaceIndex;
          entry.hasData = false;
          entry.hasTable = false;
        } else if (kind == AbiProvenanceKind::RefToDyn) {
          entry.kind = Prov::Kind::Unproven;
        } else if (kind == AbiProvenanceKind::VtablePointer) {
          entry.kind = Prov::Kind::Unproven;
        } else {
          entry.kind = Prov::Kind::Opaque;
        }
      }
      state.add(entry);
    }
    return state;
  }

  Prov operandProv(const Operand& operand, const zc::Vector<Prov>& state) const {
    if (operand.isConstant()) return makeProv(Prov::Kind::Opaque);
    const uint32_t ordinal = operand.localOrdinal();
    if (ordinal == 0 || ordinal > state.size()) return makeProv(Prov::Kind::Unproven);
    return state[ordinal - 1];
  }

  LirVerificationFaultKind unprovenFault(const Prov& prov,
                                         LirVerificationFaultKind mismatch) const {
    if (prov.kind == Prov::Kind::Bottom || prov.kind == Prov::Kind::Unproven) {
      return LirVerificationFaultKind::VtableProvenanceMissing;
    }
    return mismatch;
  }

  void applyStatement(uint32_t blockOrdinal, uint32_t statementIndex, const Statement& statement,
                      zc::Vector<Prov>& state, bool checkErrors) {
    const uint64_t origin = statementOrigin(blockOrdinal, statementIndex);
    const auto declared = [&](uint32_t ordinal) { return declaredKind[ordinal - 1]; };
    const auto declaredInterfaceOf = [&](uint32_t ordinal) -> uint32_t {
      return declaredInterface[ordinal - 1];
    };
    const auto setConflict = [&](uint32_t destination, LirVerificationFaultKind kind) {
      if (checkErrors) { fail(kind, blockOrdinal, statementIndex); }
      if (destination != 0 && destination <= state.size()) {
        state[destination - 1] = makeProv(Prov::Kind::Conflict);
      }
    };
    switch (statement.kind()) {
      case StatementKind::Assign: {
        const uint32_t destination = statement.destinationOrdinal();
        const Prov value = operandProv(statement.value(), state);
        const auto destinationKind = declared(destination);
        if (destinationKind == AbiProvenanceKind::OwnedDyn) {
          if (value.kind == Prov::Kind::OwnedDyn &&
              value.interfaceIndex == declaredInterfaceOf(destination)) {
            state[destination - 1] = value;
          } else {
            setConflict(destination,
                        unprovenFault(value, LirVerificationFaultKind::VtableProvenanceMismatch));
          }
        } else if (destinationKind == AbiProvenanceKind::RefToDyn ||
                   destinationKind == AbiProvenanceKind::VtablePointer) {
          const auto expectedKind = destinationKind == AbiProvenanceKind::RefToDyn
                                        ? Prov::Kind::RefToDyn
                                        : Prov::Kind::VtablePointer;
          const bool borrowedMatch = value.kind == Prov::Kind::AddrOf &&
                                     value.interfaceIndex == declaredInterfaceOf(destination) &&
                                     (destinationKind == AbiProvenanceKind::RefToDyn
                                          ? (value.storageKind == AbiProvenanceKind::OwnedDyn ||
                                             value.storageKind == AbiProvenanceKind::RefToDyn)
                                          : value.storageKind == AbiProvenanceKind::VtablePointer);
          if (value.kind == expectedKind &&
              value.interfaceIndex == declaredInterfaceOf(destination)) {
            state[destination - 1] = value;
          } else if (borrowedMatch) {
            Prov borrowed;
            borrowed.kind = expectedKind;
            borrowed.interfaceIndex = value.interfaceIndex;
            borrowed.pairOrigin = value.pairOrigin;
            borrowed.concreteKnown = value.concreteKnown;
            borrowed.concreteType = value.concreteType;
            borrowed.mutability =
                localAt(destination).abiProvenance().provenance.mutableReference();
            state[destination - 1] = borrowed;
          } else {
            setConflict(destination,
                        unprovenFault(value, LirVerificationFaultKind::VtableProvenanceMismatch));
          }
        } else {
          state[destination - 1] = value;
        }
        break;
      }
      case StatementKind::ZeroInitialize: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto destinationKind = declared(destination);
        if (destinationKind == AbiProvenanceKind::OwnedDyn) {
          Prov partial;
          partial.kind = Prov::Kind::OwnedDyn;
          partial.interfaceIndex = declaredInterfaceOf(destination);
          state[destination - 1] = partial;
        } else if (destinationKind == AbiProvenanceKind::RefToDyn ||
                   destinationKind == AbiProvenanceKind::VtablePointer) {
          state[destination - 1] = makeProv(Prov::Kind::Unproven);
        } else {
          state[destination - 1] = makeProv(Prov::Kind::Opaque);
        }
        break;
      }
      case StatementKind::TakeAddress: {
        const uint32_t destination = statement.destinationOrdinal();
        const uint32_t source = statement.sourceOrdinal();
        const auto sourceKind = declared(source);
        Prov result;
        if (sourceKind == AbiProvenanceKind::OwnedDyn ||
            sourceKind == AbiProvenanceKind::RefToDyn ||
            sourceKind == AbiProvenanceKind::VtablePointer) {
          result.kind = Prov::Kind::AddrOf;
          result.storageKind = sourceKind;
          result.interfaceIndex = declaredInterfaceOf(source);
          const Prov& sourceState = state[source - 1];
          result.pairOrigin = sourceState.pairOrigin;
          result.concreteKnown = sourceState.concreteKnown;
          result.concreteType = sourceState.concreteType;
        } else {
          result.kind = Prov::Kind::AddrOf;
          result.storageKind = sourceKind;
          ZC_IF_SOME(type, storageTypes[source - 1]) {
            result.concreteKnown = true;
            result.concreteType = type;
          }
        }
        state[destination - 1] = result;
        break;
      }
      case StatementKind::LoadField: {
        const uint32_t destination = statement.destinationOrdinal();
        const Prov base = state[statement.basePointerOrdinal() - 1];
        if (base.zeroSizedSentinel) {
          setConflict(destination, LirVerificationFaultKind::CarrierMismatch);
          break;
        }
        const auto destinationKind = declared(destination);
        if (destinationKind == AbiProvenanceKind::OwnedDyn) {
          if (base.kind == Prov::Kind::RefToDyn &&
              base.interfaceIndex == declaredInterfaceOf(destination)) {
            Prov loaded;
            loaded.kind = Prov::Kind::OwnedDyn;
            loaded.interfaceIndex = base.interfaceIndex;
            loaded.hasData = true;
            loaded.hasTable = true;
            loaded.pairOrigin = base.pairOrigin;
            state[destination - 1] = loaded;
          } else if (base.kind == Prov::Kind::Opaque && authenticatedDropThunk &&
                     base.receiverDerived) {
            Prov loaded;
            loaded.kind = Prov::Kind::OwnedDyn;
            loaded.interfaceIndex = declaredInterfaceOf(destination);
            loaded.hasData = true;
            loaded.hasTable = true;
            loaded.pairOrigin = origin;
            state[destination - 1] = loaded;
          } else if (base.kind == Prov::Kind::AddrOf) {
            Prov loaded;
            loaded.kind = Prov::Kind::OwnedDyn;
            loaded.interfaceIndex = declaredInterfaceOf(destination);
            loaded.hasData = true;
            loaded.hasTable = true;
            loaded.pairOrigin = origin;
            state[destination - 1] = loaded;
          } else if (base.kind == Prov::Kind::Opaque) {
            state[destination - 1] = makeProv(Prov::Kind::Opaque);
            if (checkErrors) {
              fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, statementIndex);
            }
          } else {
            setConflict(destination,
                        unprovenFault(base, LirVerificationFaultKind::VtableProvenanceMismatch));
          }
        } else if (destinationKind == AbiProvenanceKind::VtablePointer) {
          if (base.kind == Prov::Kind::RefToDyn &&
              base.interfaceIndex == declaredInterfaceOf(destination)) {
            Prov loaded;
            loaded.kind = Prov::Kind::VtablePointer;
            loaded.interfaceIndex = base.interfaceIndex;
            loaded.pairOrigin = base.pairOrigin;
            state[destination - 1] = loaded;
          } else if (base.kind == Prov::Kind::AddrOf &&
                     base.storageKind == AbiProvenanceKind::OwnedDyn &&
                     base.interfaceIndex == declaredInterfaceOf(destination)) {
            Prov loaded;
            loaded.kind = Prov::Kind::VtablePointer;
            loaded.interfaceIndex = base.interfaceIndex;
            loaded.pairOrigin = origin;
            state[destination - 1] = loaded;
          } else {
            setConflict(destination,
                        unprovenFault(base, LirVerificationFaultKind::VtableProvenanceMismatch));
          }
        } else if (base.kind == Prov::Kind::RefToDyn) {
          Prov loaded;
          loaded.kind = Prov::Kind::OwnedDyn;
          loaded.interfaceIndex = base.interfaceIndex;
          loaded.hasData = true;
          loaded.hasTable = true;
          loaded.pairOrigin = base.pairOrigin;
          state[destination - 1] = loaded;
        } else {
          state[destination - 1] = makeProv(Prov::Kind::Opaque);
        }
        break;
      }
      case StatementKind::StoreField: {
        const Prov base = state[statement.basePointerOrdinal() - 1];
        if (base.zeroSizedSentinel || base.externalReadOnly) {
          if (checkErrors) {
            fail(LirVerificationFaultKind::CarrierMismatch, blockOrdinal, statementIndex);
          }
          break;
        }
        const Prov value = operandProv(statement.storedValue(), state);
        if (base.kind == Prov::Kind::AddrOf) {
          if (base.storageKind == AbiProvenanceKind::VtablePointer) {
            if (value.kind != Prov::Kind::VtablePointer ||
                value.interfaceIndex != base.interfaceIndex) {
              if (checkErrors) {
                fail(unprovenFault(value, LirVerificationFaultKind::VtableProvenanceMismatch),
                     blockOrdinal, statementIndex);
              }
            }
          } else if (base.storageKind == AbiProvenanceKind::OwnedDyn) {
            if (value.kind != Prov::Kind::OwnedDyn || value.interfaceIndex != base.interfaceIndex ||
                !value.hasData || !value.hasTable) {
              if (checkErrors) {
                fail(unprovenFault(value, LirVerificationFaultKind::VtableProvenanceMismatch),
                     blockOrdinal, statementIndex);
              }
            }
          }
        }
        break;
      }
      case StatementKind::ExtractField: {
        const uint32_t destination = statement.destinationOrdinal();
        const Prov source = state[statement.sourceOrdinal() - 1];
        const uint32_t fieldIndex = statement.fieldIndex();
        if (source.kind == Prov::Kind::OwnedDyn) {
          if (!source.hasData || !source.hasTable) {
            state[destination - 1] = makeProv(Prov::Kind::Unproven);
          } else if (fieldIndex == 0) {
            Prov data = makeProv(Prov::Kind::Opaque);
            data.pairOrigin = source.pairOrigin;
            state[destination - 1] = data;
          } else if (fieldIndex == 1) {
            Prov table = makeProv(Prov::Kind::VtablePointer);
            table.interfaceIndex = source.interfaceIndex;
            table.pairOrigin = source.pairOrigin;
            state[destination - 1] = table;
          } else {
            state[destination - 1] = makeProv(Prov::Kind::Opaque);
          }
        } else if (source.kind == Prov::Kind::Bottom || source.kind == Prov::Kind::Unproven ||
                   source.kind == Prov::Kind::Conflict) {
          state[destination - 1] = makeProv(Prov::Kind::Unproven);
        } else if (declared(destination) == AbiProvenanceKind::OwnedDyn &&
                   source.kind == Prov::Kind::Opaque) {
          state[destination - 1] = makeProv(Prov::Kind::Opaque);
          if (checkErrors) {
            fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, statementIndex);
          }
        } else {
          state[destination - 1] = makeProv(Prov::Kind::Opaque);
        }
        break;
      }
      case StatementKind::InsertField: {
        const uint32_t destination = statement.destinationOrdinal();
        const uint32_t sourceOrdinal = statement.sourceOrdinal();
        const bool dynDestination = declared(destination) == AbiProvenanceKind::OwnedDyn;
        const bool dynSource = sourceOrdinal != 0 && sourceOrdinal <= totalSlots() &&
                               declared(sourceOrdinal) == AbiProvenanceKind::OwnedDyn;
        if (!dynDestination && !dynSource) {
          state[destination - 1] = makeProv(Prov::Kind::Opaque);
          break;
        }
        Prov next = state[sourceOrdinal - 1];
        if (next.kind != Prov::Kind::OwnedDyn) {
          next = Prov();
          next.kind = Prov::Kind::OwnedDyn;
          next.interfaceIndex = dynDestination ? declaredInterfaceOf(destination)
                                               : declaredInterfaceOf(sourceOrdinal);
        }
        if (dynDestination && declaredInterfaceOf(destination) != kNoInterface) {
          if (next.interfaceIndex != kNoInterface &&
              next.interfaceIndex != declaredInterfaceOf(destination)) {
            setConflict(destination, LirVerificationFaultKind::VtableProvenanceMismatch);
            break;
          }
          next.interfaceIndex = declaredInterfaceOf(destination);
        }
        const uint32_t fieldIndex = statement.fieldIndex();
        if (fieldIndex == 0) {
          const Prov value = operandProv(statement.storedValue(), state);
          if (value.kind != Prov::Kind::Opaque && value.kind != Prov::Kind::AddrOf) {
            setConflict(destination,
                        unprovenFault(value, LirVerificationFaultKind::VtableProvenanceMismatch));
            break;
          }
          next.hasData = true;
          next.dataConcreteKnown = value.concreteKnown;
          next.dataConcreteType = value.concreteType;
          next.dataPairOrigin = value.concreteKnown ? 0 : value.pairOrigin;
        } else if (fieldIndex == 1) {
          const Prov value = operandProv(statement.storedValue(), state);
          if (value.kind != Prov::Kind::VtablePointer) {
            setConflict(destination,
                        unprovenFault(value, LirVerificationFaultKind::VtableProvenanceMismatch));
            break;
          }
          if (next.interfaceIndex != kNoInterface && value.interfaceIndex != next.interfaceIndex) {
            setConflict(destination, LirVerificationFaultKind::VtableProvenanceMismatch);
            break;
          }
          if (next.interfaceIndex == kNoInterface) next.interfaceIndex = value.interfaceIndex;
          next.hasTable = true;
          next.tableConcreteKnown = value.concreteKnown;
          next.tableConcreteType = value.concreteType;
          next.tablePairOrigin = value.concreteKnown ? 0 : value.pairOrigin;
          if (!next.hasData) {
            // The pair is incomplete until the payload word is inserted.
          } else if (next.dataPairOrigin != 0 && next.tablePairOrigin != 0) {
            if (next.dataPairOrigin != next.tablePairOrigin) {
              setConflict(destination, LirVerificationFaultKind::VtableProvenanceMismatch);
              break;
            }
            next.pairOrigin = next.dataPairOrigin;
          } else if (next.dataPairOrigin != 0 || next.tablePairOrigin != 0) {
            setConflict(destination, LirVerificationFaultKind::VtableProvenanceMismatch);
            break;
          } else {
            if (!next.dataConcreteKnown || !next.tableConcreteKnown) {
              setConflict(destination, LirVerificationFaultKind::VtableProvenanceMissing);
              break;
            }
            if (next.dataConcreteType != next.tableConcreteType) {
              setConflict(destination, LirVerificationFaultKind::VtableProvenanceMismatch);
              break;
            }
            next.pairOrigin = kStorageOriginBit | static_cast<uint64_t>(destination);
          }
        } else {
          if (!dynDestination) {
            state[destination - 1] = makeProv(Prov::Kind::Opaque);
            break;
          }
        }
        state[destination - 1] = next;
        break;
      }
      case StatementKind::VtableAddr: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto ordinal = statement.vtableOrdinal();
        if (ordinal == 0 || ordinal > module.vtables().size()) {
          setConflict(destination, LirVerificationFaultKind::VtableOrdinalOutOfRange);
          break;
        }
        const auto& vtable = module.vtables()[ordinal - 1];
        Prov result;
        result.kind = Prov::Kind::VtablePointer;
        result.interfaceIndex = intern(vtable.interfaceInstance());
        result.vtableOrdinal = ordinal;
        const auto concrete = vtable.markerBitmapProof().concreteType;
        if (concrete.isValid()) {
          result.concreteKnown = true;
          result.concreteType = concrete;
        }
        state[destination - 1] = result;
        break;
      }
      case StatementKind::GlobalAddr: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto ordinal = statement.globalOrdinal();
        if (ordinal == 0 || ordinal > module.globals().size()) {
          setConflict(destination, LirVerificationFaultKind::GlobalOrdinalOutOfRange);
          break;
        }
        Prov result = makeProv(Prov::Kind::Opaque);
        ZC_IF_SOME(sourceType, module.globals()[ordinal - 1].sourceType()) {
          result.concreteKnown = true;
          result.concreteType = sourceType;
        }
        result.zeroSizedSentinel = module.globals()[ordinal - 1].isZeroSizedSentinel();
        state[destination - 1] = result;
        break;
      }
      case StatementKind::GlobalLoad: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto ordinal = statement.globalOrdinal();
        if (ordinal == 0 || ordinal > module.globals().size() ||
            module.globals()[ordinal - 1].isZeroSizedSentinel()) {
          setConflict(destination, ordinal == 0 || ordinal > module.globals().size()
                                       ? LirVerificationFaultKind::GlobalOrdinalOutOfRange
                                       : LirVerificationFaultKind::CarrierMismatch);
          break;
        }
        state[destination - 1] = makeProv(Prov::Kind::Opaque);
        break;
      }
      case StatementKind::GlobalStore:
        // GlobalStore's target global is verified before provenance analysis
        // and does not change local-slot provenance.
        break;
      case StatementKind::ExternalGlobalAddr: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto ordinal = statement.externalGlobalOrdinal();
        if (ordinal == 0 || ordinal > module.externalGlobals().size()) {
          setConflict(destination, LirVerificationFaultKind::GlobalOrdinalOutOfRange);
          break;
        }
        const auto& external = module.externalGlobals()[ordinal - 1];
        Prov result = makeProv(Prov::Kind::Opaque);
        result.concreteKnown = external.sourceType().isValid();
        result.concreteType = external.sourceType();
        result.externalReadOnly = true;
        state[destination - 1] = result;
        break;
      }
      case StatementKind::ExternalGlobalLoad: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto ordinal = statement.externalGlobalOrdinal();
        if (ordinal == 0 || ordinal > module.externalGlobals().size() ||
            module.externalGlobals()[ordinal - 1].sizeBytes() == 0) {
          setConflict(destination, LirVerificationFaultKind::GlobalOrdinalOutOfRange);
          break;
        }
        state[destination - 1] = makeProv(Prov::Kind::Opaque);
        break;
      }
      case StatementKind::FunctionSymbolAddr:
        state[statement.destinationOrdinal() - 1] = makeProv(Prov::Kind::Opaque);
        break;
      case StatementKind::FrameSentinelAddr: {
        Prov result = makeProv(Prov::Kind::Opaque);
        const uint32_t sentinelOrdinal = statement.frameSentinelOrdinal();
        if (sentinelOrdinal != 0 && sentinelOrdinal <= function.frameSentinels().size()) {
          const auto sourceType = function.frameSentinels()[sentinelOrdinal - 1].sourceType;
          if (sourceType.isValid()) {
            result.concreteKnown = true;
            result.concreteType = sourceType;
          }
        }
        state[statement.destinationOrdinal() - 1] = result;
        break;
      }
      case StatementKind::OffsetAddress: {
        Prov result = makeProv(Prov::Kind::Opaque);
        const auto& base = state[statement.basePointerOrdinal() - 1];
        result.receiverDerived = base.receiverDerived;
        result.zeroSizedSentinel = base.zeroSizedSentinel;
        result.externalReadOnly = base.externalReadOnly;
        state[statement.destinationOrdinal() - 1] = result;
        break;
      }
      case StatementKind::VtableSlotLoad: {
        const uint32_t destination = statement.destinationOrdinal();
        const auto& interfaceId = statement.vtableInterfaceId();
        const auto layout = findLayout(interfaceId);
        if (layout == zc::none) {
          setConflict(destination, LirVerificationFaultKind::VtableLayoutMismatch);
          break;
        }
        const auto& expected = ZC_ASSERT_NONNULL(layout);
        const uint32_t methods = expected.methodSlotCount;
        const uint32_t ancestors = expected.ancestorSlotCount;
        const uint32_t total = expected.totalSlotCount;
        const uint32_t slotIndex = statement.vtableSlotIndex();
        const VtableSlotRole role = statement.vtableSlotRole();
        if (slotIndex >= total) {
          setConflict(destination, LirVerificationFaultKind::VtableSlotOutOfRange);
          break;
        }
        bool roleValid = false;
        if (role == VtableSlotRole::Method) {
          roleValid = slotIndex < methods;
        } else if (role == VtableSlotRole::Ancestor) {
          roleValid = slotIndex >= methods && slotIndex < methods + ancestors;
        } else if (role == VtableSlotRole::Drop) {
          roleValid = slotIndex == methods + ancestors;
        }
        if (!roleValid) {
          setConflict(destination, LirVerificationFaultKind::VtableSlotRoleMismatch);
          break;
        }
        const Prov base = state[statement.sourceOrdinal() - 1];
        if (base.kind == Prov::Kind::Bottom || base.kind == Prov::Kind::Unproven) {
          setConflict(destination, LirVerificationFaultKind::VtableProvenanceMissing);
          break;
        }
        if (base.kind != Prov::Kind::VtablePointer || base.interfaceIndex != intern(interfaceId)) {
          setConflict(destination, LirVerificationFaultKind::VtableProvenanceMismatch);
          break;
        }
        if (role == VtableSlotRole::Method || role == VtableSlotRole::Drop) {
          Prov result;
          result.kind = Prov::Kind::FunctionSlot;
          result.interfaceIndex = base.interfaceIndex;
          result.role = role;
          result.slotIndex = slotIndex;
          result.pairOrigin = base.pairOrigin;
          if (role == VtableSlotRole::Method) {
            bool nullable = false;
            if (base.vtableOrdinal != 0) {
              const auto& table = module.vtables()[base.vtableOrdinal - 1];
              nullable = table.functionIndices()[slotIndex] == kNullVtableFunctionIndex;
            } else {
              for (const auto& table : module.vtables()) {
                if (table.interfaceInstance() == interfaceId &&
                    slotIndex < table.functionIndices().size() &&
                    table.functionIndices()[slotIndex] == kNullVtableFunctionIndex) {
                  nullable = true;
                  break;
                }
              }
            }
            result.nullable = nullable;
          } else {
            result.nullable = false;
          }
          state[destination - 1] = result;
        } else {
          Prov result;
          result.kind = Prov::Kind::VtablePointer;
          result.interfaceIndex = intern(expected.ancestorInterfaces[slotIndex - methods]);
          result.pairOrigin = base.pairOrigin;
          result.concreteKnown = base.concreteKnown;
          result.concreteType = base.concreteType;
          state[destination - 1] = result;
        }
        break;
      }
      case StatementKind::Compare:
      case StatementKind::Arithmetic:
      case StatementKind::BoundsCheck:
        if (statement.kind() != StatementKind::BoundsCheck) {
          state[statement.destinationOrdinal() - 1] = makeProv(Prov::Kind::Opaque);
        }
        break;
    }
  }

  void applyTerminator(uint32_t blockOrdinal, const Terminator& terminator, zc::Vector<Prov>& state,
                       bool checkErrors) {
    const uint64_t origin = statementOrigin(blockOrdinal, kTerminatorStatement);
    const auto setDestinationFromReturn = [&](uint32_t destination,
                                              const AbiSlotProvenance& record) {
      if (destination == 0 || destination > state.size()) return;
      const auto kind = record.provenance.kind();
      Prov result;
      if (kind == AbiProvenanceKind::OwnedDyn) {
        result.kind = Prov::Kind::OwnedDyn;
        result.interfaceIndex = intern(record.provenance.interfaceId());
        result.hasData = true;
        result.hasTable = true;
        result.pairOrigin = record.pairOrigin != zc::none ? origin : 0;
      } else if (kind == AbiProvenanceKind::RefToDyn) {
        result.kind = Prov::Kind::RefToDyn;
        result.interfaceIndex = intern(record.provenance.interfaceId());
        result.mutability = record.provenance.mutableReference();
        result.pairOrigin = record.pairOrigin != zc::none ? origin : 0;
      } else if (kind == AbiProvenanceKind::VtablePointer) {
        result.kind = Prov::Kind::VtablePointer;
        result.interfaceIndex = intern(record.provenance.interfaceId());
      } else {
        result.kind = Prov::Kind::Opaque;
      }
      state[destination - 1] = result;
    };
    switch (terminator.kind()) {
      case TerminatorKind::Call: {
        if (terminator.calleeIndex() < module.functions().size()) {
          const auto& callee = module.functions()[terminator.calleeIndex()];
          if (terminator.hasCallDestination()) {
            setDestinationFromReturn(terminator.callDestinationOrdinal(),
                                     callee.returnProvenance());
          }
        }
        break;
      }
      case TerminatorKind::IndirectCall: {
        if (terminator.hasCallDestination()) {
          const uint32_t destination = terminator.callDestinationOrdinal();
          const auto kind = declaredKind[destination - 1];
          Prov result = makeProv(Prov::Kind::Opaque);
          if (kind == AbiProvenanceKind::OwnedDyn) {
            result.kind = Prov::Kind::OwnedDyn;
            result.interfaceIndex = declaredInterface[destination - 1];
            result.hasData = true;
            result.hasTable = true;
            result.pairOrigin = origin;
          } else if (kind == AbiProvenanceKind::RefToDyn) {
            result.kind = Prov::Kind::RefToDyn;
            result.interfaceIndex = declaredInterface[destination - 1];
            result.pairOrigin = origin;
          } else if (kind == AbiProvenanceKind::VtablePointer) {
            result.kind = Prov::Kind::VtablePointer;
            result.interfaceIndex = declaredInterface[destination - 1];
          }
          state[destination - 1] = result;
        }
        break;
      }
      case TerminatorKind::ExternCall: {
        if (terminator.hasCallDestination()) {
          state[terminator.callDestinationOrdinal() - 1] = makeProv(Prov::Kind::Opaque);
        }
        break;
      }
      default:
        break;
    }
    if (!checkErrors) return;
    if (terminator.kind() == TerminatorKind::IndirectCall) {
      checkIndirectCall(blockOrdinal, terminator, state);
    } else if (terminator.kind() == TerminatorKind::Call) {
      checkDirectCall(blockOrdinal, terminator, state);
    } else if (terminator.kind() == TerminatorKind::ReturnLocal) {
      checkReturnLocal(blockOrdinal, terminator, state);
    }
  }

  void checkReturnLocal(uint32_t blockOrdinal, const Terminator& terminator,
                        const zc::Vector<Prov>& state) {
    const auto& record = function.returnProvenance();
    const auto kind = record.provenance.kind();
    if (kind == AbiProvenanceKind::Opaque) return;
    const uint32_t ordinal = terminator.returnLocalOrdinal();
    if (ordinal == 0 || ordinal > state.size()) return;
    const Prov value = state[ordinal - 1];
    const uint32_t expectedInterface = intern(record.provenance.interfaceId());
    if (value.kind == Prov::Kind::Bottom || value.kind == Prov::Kind::Unproven) {
      fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      return;
    }
    if (kind == AbiProvenanceKind::OwnedDyn) {
      if (value.kind != Prov::Kind::OwnedDyn || value.interfaceIndex != expectedInterface ||
          !value.hasData || !value.hasTable) {
        fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
        return;
      }
      if (value.pairOrigin == 0) {
        fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      }
    } else if (kind == AbiProvenanceKind::RefToDyn) {
      if (value.kind != Prov::Kind::RefToDyn || value.interfaceIndex != expectedInterface ||
          value.mutability != record.provenance.mutableReference()) {
        fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
        return;
      }
      if (value.pairOrigin == 0) {
        fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      }
    } else if (kind == AbiProvenanceKind::VtablePointer) {
      if (value.kind != Prov::Kind::VtablePointer || value.interfaceIndex != expectedInterface) {
        fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
      }
    }
  }

  void checkDirectCall(uint32_t blockOrdinal, const Terminator& terminator,
                       const zc::Vector<Prov>& state) {
    if (terminator.calleeIndex() >= module.functions().size()) return;
    const auto& callee = module.functions()[terminator.calleeIndex()];
    const auto arguments = terminator.callArguments();
    const auto parameters = callee.parameters();
    for (uint32_t index = 0; index < arguments.size() && index < parameters.size(); ++index) {
      const auto& record = parameters[index].abiProvenance();
      const auto kind = record.provenance.kind();
      if (kind == AbiProvenanceKind::Opaque) continue;
      const Prov value = operandProv(arguments[index], state);
      if (value.kind == Prov::Kind::Bottom || value.kind == Prov::Kind::Unproven) {
        fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
        return;
      }
      const uint32_t expectedInterface = intern(record.provenance.interfaceId());
      if (kind == AbiProvenanceKind::OwnedDyn) {
        if (value.kind != Prov::Kind::OwnedDyn || value.interfaceIndex != expectedInterface ||
            !value.hasData || !value.hasTable) {
          fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
          return;
        }
        if (value.pairOrigin == 0) {
          fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
          return;
        }
      } else if (kind == AbiProvenanceKind::RefToDyn) {
        if (value.kind != Prov::Kind::RefToDyn || value.interfaceIndex != expectedInterface ||
            value.mutability != record.provenance.mutableReference()) {
          fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
          return;
        }
        if (value.pairOrigin == 0) {
          fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
          return;
        }
      } else if (value.kind != Prov::Kind::VtablePointer ||
                 value.interfaceIndex != expectedInterface) {
        fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
        return;
      }
    }
  }

  void checkIndirectCall(uint32_t blockOrdinal, const Terminator& terminator,
                         const zc::Vector<Prov>& state) {
    const uint32_t calleeOrdinal = terminator.indirectCallPointerOrdinal();
    const Prov callee = state[calleeOrdinal - 1];
    if (callee.kind == Prov::Kind::Bottom || callee.kind == Prov::Kind::Unproven) {
      fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      return;
    }
    if (callee.kind == Prov::Kind::Opaque) return;
    if (callee.kind != Prov::Kind::FunctionSlot) {
      fail(LirVerificationFaultKind::VtableCallRoleMismatch, blockOrdinal, 0);
      return;
    }
    const bool dropSite = terminator.indirectReturnCarrier() == ValueType::unit() &&
                          terminator.indirectParameterCarriers().size() == 1 &&
                          terminator.indirectParameterCarriers()[0] == ValueType::pointer(0);
    if (callee.role == VtableSlotRole::Ancestor) {
      fail(LirVerificationFaultKind::VtableCallRoleMismatch, blockOrdinal, 0);
      return;
    }
    if (callee.role == VtableSlotRole::Method && dropSite) {
      fail(LirVerificationFaultKind::VtableCallRoleMismatch, blockOrdinal, 0);
      return;
    }
    if (callee.role == VtableSlotRole::Drop && !dropSite) {
      fail(LirVerificationFaultKind::VtableDropCallSignatureMismatch, blockOrdinal, 0);
      return;
    }
    if (callee.role == VtableSlotRole::Method && callee.nullable) {
      fail(LirVerificationFaultKind::VtableNullMethodCall, blockOrdinal, 0);
      return;
    }
    if (callee.pairOrigin == 0) {
      fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      return;
    }
    const auto arguments = terminator.callArguments();
    if (arguments.size() == 0) {
      fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      return;
    }
    const Prov receiver = operandProv(arguments[0], state);
    if (receiver.kind == Prov::Kind::Bottom || receiver.kind == Prov::Kind::Unproven) {
      fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      return;
    }
    if (receiver.kind != Prov::Kind::Opaque) {
      fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
      return;
    }
    if (receiver.pairOrigin == 0) {
      fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
      return;
    }
    if (receiver.pairOrigin != callee.pairOrigin) {
      fail(LirVerificationFaultKind::VtableProvenanceMismatch, blockOrdinal, 0);
    }
  }

  zc::Maybe<LirVerificationFinding> run() {
    prepare();
    const auto blocks = function.blocks();
    if (blocks.size() == 0) return zc::none;
    const size_t slots = totalSlots();
    const Prov bottom = makeProv(Prov::Kind::Bottom);
    zc::Vector<zc::Vector<Prov>> inStates;
    zc::Vector<zc::Vector<Prov>> outStates;
    for (size_t index = 0; index < blocks.size(); ++index) {
      zc::Vector<Prov> bottomState(slots);
      for (size_t slot = 0; slot < slots; ++slot) { bottomState.add(bottom); }
      inStates.add(zc::mv(bottomState));
      zc::Vector<Prov> bottomOut(slots);
      for (size_t slot = 0; slot < slots; ++slot) { bottomOut.add(bottom); }
      outStates.add(zc::mv(bottomOut));
    }
    inStates[0] = entryState();
    zc::Vector<bool> pending;
    for (size_t index = 0; index < blocks.size(); ++index) { pending.add(false); }
    pending[0] = true;
    zc::Vector<uint32_t> worklist;
    worklist.add(0);
    const auto propagate = [&](uint32_t from, const Terminator& terminator) {
      const auto addEdge = [&](LirBlockId target) {
        const uint32_t index = target.ordinal() - 1;
        if (index >= blocks.size()) return;
        zc::Vector<Prov> joined(slots);
        for (size_t slot = 0; slot < slots; ++slot) {
          joined.add(joinProv(inStates[index][slot], outStates[from][slot]));
        }
        bool changed = false;
        for (size_t slot = 0; slot < slots; ++slot) {
          if (joined[slot] != inStates[index][slot]) {
            changed = true;
            break;
          }
        }
        if (changed) {
          inStates[index] = zc::mv(joined);
          if (!pending[index]) {
            pending[index] = true;
            worklist.add(index);
          }
        }
      };
      switch (terminator.kind()) {
        case TerminatorKind::Goto:
          addEdge(terminator.gotoTarget());
          break;
        case TerminatorKind::CondBranch:
          addEdge(terminator.condTrueTarget());
          addEdge(terminator.condFalseTarget());
          break;
        case TerminatorKind::SwitchInt:
          addEdge(terminator.switchDefaultTarget());
          for (const auto& arm : terminator.switchArms()) { addEdge(arm.target); }
          break;
        case TerminatorKind::Call:
        case TerminatorKind::IndirectCall:
        case TerminatorKind::ExternCall:
          addEdge(terminator.callNormalTarget());
          break;
        default:
          break;
      }
    };
    uint32_t iterations = 0;
    const uint32_t maxIterations = static_cast<uint32_t>(blocks.size()) * 64 + 64;
    while (!worklist.empty() && iterations < maxIterations) {
      const uint32_t index = worklist.back();
      worklist.removeLast();
      pending[index] = false;
      ++iterations;
      zc::Vector<Prov> state(inStates[index].size());
      for (const auto& value : inStates[index]) { state.add(value); }
      const auto& block = blocks[index];
      const uint32_t blockOrdinal = block.id().ordinal();
      for (uint32_t s = 0; s < block.statements().size(); ++s) {
        applyStatement(blockOrdinal, s + 1, block.statements()[s], state, false);
      }
      applyTerminator(blockOrdinal, block.terminator(), state, false);
      bool unchanged = state.size() == outStates[index].size();
      if (unchanged) {
        for (size_t slot = 0; slot < state.size(); ++slot) {
          if (state[slot] != outStates[index][slot]) {
            unchanged = false;
            break;
          }
        }
      }
      if (unchanged) continue;
      outStates[index] = zc::mv(state);
      propagate(index, block.terminator());
    }
    if (!worklist.empty()) {
      const uint32_t pendingBlock = worklist.back();
      const uint32_t blockOrdinal = blocks[pendingBlock].id().ordinal();
      return fail(LirVerificationFaultKind::VtableProvenanceMissing, blockOrdinal, 0);
    }
    for (size_t index = 0; index < blocks.size(); ++index) {
      zc::Vector<Prov> state(inStates[index].size());
      for (const auto& value : inStates[index]) { state.add(value); }
      const auto& block = blocks[index];
      const uint32_t blockOrdinal = block.id().ordinal();
      for (uint32_t s = 0; s < block.statements().size(); ++s) {
        applyStatement(blockOrdinal, s + 1, block.statements()[s], state, true);
        if (failure != zc::none) return failure;
      }
      applyTerminator(blockOrdinal, block.terminator(), state, true);
      if (failure != zc::none) return failure;
    }
    return failure;
  }
};

}  // namespace

zc::Maybe<LirVerificationFinding> verifyFunctionProvenance(const Module& module,
                                                           const Function& function,
                                                           uint32_t functionIndex) {
  Analysis analysis(module, function, functionIndex);
  return analysis.run();
}

namespace {

constexpr uint32_t kModuleLevel = 0;

LirVerificationFinding vtableFault(LirVerificationFaultKind kind) noexcept {
  return LirVerificationFinding{kind, kModuleLevel, kModuleLevel, kModuleLevel};
}

bool validVtableLayoutGeometry(uint64_t sizeBytes, uint64_t alignmentBytes) noexcept {
  constexpr uint32_t kMaxSupportedAlignment = 1u << 20;
  if (alignmentBytes == 0 || alignmentBytes > kMaxSupportedAlignment ||
      (alignmentBytes & (alignmentBytes - 1)) != 0 ||
      sizeBytes > static_cast<uint64_t>(INT64_MAX)) {
    return false;
  }
  return sizeBytes % alignmentBytes == 0;
}

bool sameRevisionBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  return left == right;
}

bool lessRevisionBytes(zc::ArrayPtr<const uint8_t> left,
                       zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

}  // namespace

zc::Maybe<const InterfaceVtableLayout&> findVtableLayout(
    const Module& module, const InterfaceInstanceId& interfaceId) noexcept {
  for (const auto& layout : module.interfaceVtableLayouts()) {
    if (layout.interfaceId == interfaceId) return layout;
  }
  return zc::none;
}

zc::Maybe<LirVerificationFinding> verifyVtableMetadata(const Module& module) noexcept {
  const auto functions = module.functions();
  const auto vtables = module.vtables();
  const auto layouts = module.interfaceVtableLayouts();
  const auto bindings = module.dropRecipeBindings();
  const auto& abiMetadata = module.abiMetadata();

  for (size_t index = 0; index < layouts.size(); ++index) {
    const auto& layout = layouts[index];
    if (!layout.interfaceId.isValid()) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    if (index > 0 && !(layouts[index - 1].interfaceId < layout.interfaceId)) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    if (layout.ancestorInterfaces.size() != layout.ancestorSlotCount) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    const uint64_t total = static_cast<uint64_t>(layout.methodSlotCount) +
                           static_cast<uint64_t>(layout.ancestorSlotCount) + 1;
    if (total > UINT32_MAX || total != layout.totalSlotCount) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    for (size_t k = 0; k < layout.ancestorInterfaces.size(); ++k) {
      const auto& ancestor = layout.ancestorInterfaces[k];
      if (!ancestor.isValid() || ancestor == layout.interfaceId) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
      for (size_t prior = 0; prior < k; ++prior) {
        if (layout.ancestorInterfaces[prior] == ancestor) {
          return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
        }
      }
      if (findVtableLayout(module, ancestor) == zc::none) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
    }
  }

  for (uint32_t index = 0; index < vtables.size(); ++index) {
    const auto& vtable = vtables[index];
    if (vtable.ordinal() != index + 1) {
      return vtableFault(LirVerificationFaultKind::NonDenseVtableOrdinals);
    }
    for (const auto ordinal : vtable.superVtableOrdinals()) {
      if (ordinal == 0 || ordinal > vtables.size()) {
        return vtableFault(LirVerificationFaultKind::VtableOrdinalOutOfRange);
      }
      if (ordinal == vtable.ordinal()) {
        return vtableFault(LirVerificationFaultKind::SelfReferentialSuperVtable);
      }
    }
    const auto layout = findVtableLayout(module, vtable.interfaceInstance());
    if (layout == zc::none) { return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch); }
    const auto& expected = ZC_ASSERT_NONNULL(layout);
    if (vtable.methodSlotCount() != expected.methodSlotCount ||
        vtable.ancestorSlotCount() != expected.ancestorSlotCount ||
        vtable.functionIndices().size() != expected.methodSlotCount ||
        vtable.superVtableOrdinals().size() != expected.ancestorSlotCount) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    for (const auto fnIndex : vtable.functionIndices()) {
      if (fnIndex != kNullVtableFunctionIndex && fnIndex >= functions.size()) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
    }
    const auto& proof = vtable.markerBitmapProof();
    if (!proof.concreteType.isValid() || proof.decisions.size() != 4 ||
        proof.concreteTypeDigest.size() == 0) {
      return vtableFault(LirVerificationFaultKind::VtableProvenanceMissing);
    }
    if (proof.requester != abiMetadata.requester ||
        !sameRevisionBytes(proof.signatureFactsRevision.asPtr(),
                           abiMetadata.signatureFactsRevision.asPtr()) ||
        !sameRevisionBytes(proof.markerPolicyRevision.asPtr(),
                           abiMetadata.markerPolicyRevision.asPtr()) ||
        !sameRevisionBytes(proof.coherenceRevision.asPtr(),
                           abiMetadata.coherenceRevision.asPtr()) ||
        !sameRevisionBytes(proof.checkedFactsRevision.asPtr(),
                           abiMetadata.checkedFactsRevision.asPtr()) ||
        !sameRevisionBytes(proof.targetLayoutIdentity.asPtr(),
                           abiMetadata.targetLayoutIdentity.asPtr())) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    if (!validVtableLayoutGeometry(proof.concreteSizeBytes, proof.concreteAlignment)) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    if ((proof.markerBitmap & ~uint64_t{0x0f}) != 0) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    bool hasMarkerKeys = false;
    for (const auto& decision : proof.decisions) {
      hasMarkerKeys |= decision.markerKey.size() != 0;
    }
    for (size_t decisionIndex = 0; decisionIndex < proof.decisions.size(); ++decisionIndex) {
      const auto& decision = proof.decisions[decisionIndex];
      if ((!decision.marker.isValid() && abiMetadata.requester.isValid()) ||
          (static_cast<uint8_t>(decision.state) <
               static_cast<uint8_t>(MarkerDecisionState::Positive) ||
           static_cast<uint8_t>(decision.state) >
               static_cast<uint8_t>(MarkerDecisionState::Unsatisfied))) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
      if (abiMetadata.requester.isValid() || hasMarkerKeys) {
        if (decision.markerKey.size() == 0) {
          return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
        }
        if (decisionIndex > 0 &&
            !lessRevisionBytes(proof.decisions[decisionIndex - 1].markerKey.asPtr(),
                               decision.markerKey.asPtr())) {
          return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
        }
      }
      const bool expectedBit = decision.state == MarkerDecisionState::Positive;
      const bool actualBit = ((proof.markerBitmap >> decisionIndex) & 1u) != 0;
      if (expectedBit != actualBit) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
      const bool hasFact = decision.state != MarkerDecisionState::Unsatisfied;
      if (hasFact != (decision.digest.size() != 0)) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
      for (size_t prior = 0; abiMetadata.requester.isValid() && prior < decisionIndex; ++prior) {
        if (proof.decisions[prior].marker == decision.marker) {
          return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
        }
      }
    }
    for (size_t k = 0; k < vtable.superVtableOrdinals().size(); ++k) {
      const auto ancestorOrdinal = vtable.superVtableOrdinals()[k];
      const auto& target = vtables[ancestorOrdinal - 1];
      if (target.interfaceInstance() != expected.ancestorInterfaces[k] ||
          target.markerBitmapProof().concreteType != proof.concreteType) {
        return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
      }
    }
    const uint32_t thunk = vtable.dropThunkFunction();
    if (thunk == kNullVtableFunctionIndex || thunk >= functions.size()) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
    const auto& thunkFunction = functions[thunk];
    if (thunkFunction.linkage() != FunctionLinkage::Internal) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkLinkageMismatch);
    }
    if (thunkFunction.returnCarrier() != ValueType::unit() ||
        thunkFunction.parameters().size() != 1 ||
        thunkFunction.parameters()[0].carrier() != ValueType::pointer(0)) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkSignatureMismatch);
    }
    if (thunkFunction.symbolName().startsWith(basic::kRuntimeReferenceDomain)) {
      return vtableFault(LirVerificationFaultKind::VtableLayoutMismatch);
    }
  }

  zc::HashMap<uint32_t, uint32_t> bindingOrdinals;
  zc::HashMap<uint32_t, identity::SemanticTypeId> thunkOwners;
  zc::HashMap<identity::SemanticTypeId, uint32_t> thunkForConcrete;
  for (const auto& binding : bindings) {
    if (binding.vtableOrdinal == 0 || binding.vtableOrdinal > vtables.size() ||
        bindingOrdinals.find(binding.vtableOrdinal) != zc::none) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
    }
    bindingOrdinals.insert(binding.vtableOrdinal, binding.vtableOrdinal);
    const auto& vtable = vtables[binding.vtableOrdinal - 1];
    if (binding.concreteSourceTypeId != vtable.markerBitmapProof().concreteType ||
        binding.principalInterfaceId != vtable.interfaceInstance()) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
    }
    const auto expectedSnapshot = encodeMarkerSnapshot(vtable.markerBitmapProof());
    if (!sameRevisionBytes(binding.markerSnapshot.asPtr(), expectedSnapshot.asPtr())) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
    }
    const bool hasDeinit = binding.declaredDeinitTarget != zc::none;
    if (hasDeinit) {
      if (!ZC_ASSERT_NONNULL(binding.declaredDeinitTarget).isValid() ||
          binding.structuralComponentPlan.size() != 0) {
        return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
      }
    } else if (binding.structuralComponentPlan.size() == 0) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
    }
    const uint32_t thunk = vtable.dropThunkFunction();
    ZC_IF_SOME(owner, thunkOwners.find(thunk)) {
      if (owner != binding.concreteSourceTypeId) {
        return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
      }
    } else {
      thunkOwners.insert(thunk, binding.concreteSourceTypeId);
    }
    ZC_IF_SOME(priorThunk, thunkForConcrete.find(binding.concreteSourceTypeId)) {
      if (priorThunk != thunk) {
        return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
      }
    } else {
      thunkForConcrete.insert(binding.concreteSourceTypeId, thunk);
    }
  }
  for (uint32_t ordinal = 1; ordinal <= vtables.size(); ++ordinal) {
    if (bindingOrdinals.find(ordinal) == zc::none) {
      return vtableFault(LirVerificationFaultKind::VtableDropThunkBindingMismatch);
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::lir::detail
