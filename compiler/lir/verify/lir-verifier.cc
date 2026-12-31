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
// See the License for the specific language governing permissions and limitations
// under the License.

#include "compiler/lir/verify/lir-verifier.h"

#include "compiler/basic/extern-contract.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/verify/lir-module-initialization-verifier.h"
#include "compiler/lir/verify/lir-provenance.h"
#include "zc/core/map.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::lir {
namespace {

constexpr uint32_t kFunctionLevel = 0;

bool matchesInteger(ValueType type, NarrowInteger integer) {
  const bool narrow =
      type.kind() == ValueTypeKind::Integer && (type.integerWidth() == IntegerBitWidth::Bit8 ||
                                                type.integerWidth() == IntegerBitWidth::Bit16);
  if (!narrow) return integer == NarrowInteger::None;
  return integer == NarrowInteger::Signed || integer == NarrowInteger::Unsigned;
}

/// \brief Validates the RFC 0006 panic entry ABI: `void __zom_panic(ptr)`.
///
/// The argument is the address of a `ZomPanicInfo` aggregate; a lowered module
/// may declare the entry only with the unit result and one opaque pointer
/// argument. `__zom_abort_panic` shares the same shape.
bool matchesPanicRuntimeSignature(const ExternalSymbol& declaration) noexcept {
  const auto symbol = declaration.symbol();
  if (symbol != "__zom_panic"_zc && symbol != "__zom_abort_panic"_zc) return true;
  const auto parameters = declaration.parameterCarriers();
  return declaration.returnCarrier().kind() == ValueTypeKind::Unit && parameters.size() == 1 &&
         parameters[0] == ValueType::pointer(0);
}

bool matchesTaskRuntimeSignature(const ExternalSymbol& declaration) noexcept {
  const auto symbol = declaration.symbol();
  const bool spawn = symbol == "__zom_task_spawn"_zc;
  if (!spawn && symbol != "__zom_task_join"_zc) return true;
  const auto i64 = ZC_ASSERT_NONNULL(ValueType::integer(IntegerBitWidth::Bit64));
  const auto parameters = declaration.parameterCarriers();
  if (declaration.returnCarrier() != i64) return false;
  if (spawn) {
    return parameters.size() == 2 && parameters[0] == ValueType::pointer(0) && parameters[1] == i64;
  }
  return parameters.size() == 1 && parameters[0] == i64;
}

/// \brief Recognizes the closed runtime symbol set that LIR may declare.
///
/// Runtime symbols live behind the `__zom_` domain and may only be emitted
/// from an authenticated LIR declaration. An unknown runtime name fails closed
/// instead of leaking into object emission and linker discovery.
bool isKnownRuntimeSymbol(const ExternalSymbol& declaration) noexcept {
  if (declaration.kind() != ExternalSymbolKind::Runtime) return true;
  const auto symbol = declaration.symbol();
  return symbol == "__zom_panic"_zc || symbol == "__zom_abort_panic"_zc ||
         symbol == "__zom_task_spawn"_zc || symbol == "__zom_task_join"_zc ||
         symbol == "__zom_alloc"_zc || symbol == "__zom_free"_zc ||
         symbol == "__zom_heap_alloc"_zc || symbol == "__zom_heap_alloc_zeroed"_zc ||
         symbol == "__zom_heap_realloc"_zc || symbol == "__zom_heap_dealloc"_zc ||
         symbol == "__zom_runtime_exit"_zc;
}

/// \brief Validates the allocator runtime ABI.
///
/// The RFC 0063 freestanding allocator entries take an explicit byte size and
/// return an opaque address-space-zero pointer or unit. The hosted
/// `__zom_heap_*` family carries explicit byte sizes and alignments as i64
/// values; `__zom_heap_dealloc` returns unit.
bool matchesAllocatorRuntimeSignature(const ExternalSymbol& declaration) noexcept {
  const auto symbol = declaration.symbol();
  const auto i64 = ZC_ASSERT_NONNULL(ValueType::integer(IntegerBitWidth::Bit64));
  const auto pointer = ValueType::pointer(0);
  const auto parameters = declaration.parameterCarriers();
  if (symbol == "__zom_alloc"_zc) {
    return declaration.returnCarrier() == pointer && parameters.size() == 1 && parameters[0] == i64;
  }
  if (symbol == "__zom_free"_zc) {
    return declaration.returnCarrier() == ValueType::unit() && parameters.size() == 2 &&
           parameters[0] == pointer && parameters[1] == i64;
  }
  if (symbol == "__zom_heap_alloc"_zc || symbol == "__zom_heap_alloc_zeroed"_zc) {
    return declaration.returnCarrier() == pointer && parameters.size() == 2 &&
           parameters[0] == i64 && parameters[1] == i64;
  }
  if (symbol == "__zom_heap_realloc"_zc) {
    return declaration.returnCarrier() == pointer && parameters.size() == 4 &&
           parameters[0] == pointer && parameters[1] == i64 && parameters[2] == i64 &&
           parameters[3] == i64;
  }
  if (symbol == "__zom_heap_dealloc"_zc) {
    return declaration.returnCarrier() == ValueType::unit() && parameters.size() == 3 &&
           parameters[0] == pointer && parameters[1] == i64 && parameters[2] == i64;
  }
  return true;
}

bool matchesRuntimeUtilitySignature(const ExternalSymbol& declaration) noexcept {
  const auto symbol = declaration.symbol();
  const auto parameters = declaration.parameterCarriers();
  if (symbol == "__zom_runtime_exit"_zc) {
    const auto i32 = ZC_ASSERT_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
    return declaration.returnCarrier() == ValueType::unit() && parameters.size() == 1 &&
           parameters[0] == i32;
  }
  return true;
}

LirVerificationFinding fault(LirVerificationFaultKind kind, uint32_t functionIndex,
                             uint32_t blockOrdinal = kFunctionLevel,
                             uint32_t statementIndex = kFunctionLevel) noexcept {
  return LirVerificationFinding{kind, functionIndex, blockOrdinal, statementIndex};
}

// Function symbols cross into LLVM and the platform object format unchanged.
// Restrict them to a conservative ASCII identifier-plus-dot spelling so no
// control character, NUL, whitespace, or escaping syntax can alter the final
// ELF/Mach-O symbol projection (LLVM treats a leading 0x01 as pre-mangled and
// strips it, which would otherwise let a name bypass the reserved domain).
bool isSafeFunctionSymbol(zc::StringPtr name) noexcept {
  if (name.size() == 0) return false;
  const auto first = static_cast<unsigned char>(name[0]);
  const bool firstValid =
      (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || first == '_';
  if (!firstValid) return false;
  for (size_t index = 1; index < name.size(); ++index) {
    const auto character = static_cast<unsigned char>(name[index]);
    const bool valid =
        (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
        (character >= '0' && character <= '9') || character == '_' || character == '.';
    if (!valid) return false;
  }
  return true;
}

/// \brief Carrier of a declared slot, or none when the ordinal is undeclared.
const ValueType* declaredSlotCarrier(const Function& function, uint32_t ordinal) noexcept {
  if (ordinal == 0) return nullptr;
  const auto parameters = function.parameters();
  if (ordinal <= parameters.size()) return &parameters[ordinal - 1].carrier();
  const auto locals = function.locals();
  const size_t localIndex = ordinal - parameters.size() - 1;
  return localIndex < locals.size() ? &locals[localIndex].carrier() : nullptr;
}

/// \brief Carriers of one local-use operand slot, or none when undeclared.
const ValueType* operandSlotCarrier(const Function& function, const Operand& operand) noexcept {
  if (operand.isConstant()) return nullptr;
  return declaredSlotCarrier(function, operand.localOrdinal());
}

constexpr uint32_t kMaxSupportedAlignment = 1u << 20;

bool isPowerOfTwo(uint32_t value) noexcept { return value != 0 && (value & (value - 1)) == 0; }

bool validGeometry(uint32_t sizeBytes, uint32_t alignmentBytes, bool requireNonZeroSize) noexcept {
  if (requireNonZeroSize && sizeBytes == 0) return false;
  return isPowerOfTwo(alignmentBytes) && alignmentBytes <= kMaxSupportedAlignment &&
         sizeBytes % alignmentBytes == 0;
}

bool validStorageGeometry(uint32_t sizeBytes, uint32_t alignmentBytes) noexcept {
  return validGeometry(sizeBytes, alignmentBytes, true);
}

}  // namespace

zc::Maybe<LirVerificationFinding> LirStructuralVerifier::verify(const Module& module) noexcept {
  const auto functions = module.functions();
  const auto vtables = module.vtables();
  const auto globals = module.globals();
  const auto externalGlobals = module.externalGlobals();
  const auto& aggregateTypes = module.aggregateTypes();
  const auto containsOperandCarrier = [&](const Operand& operand) {
    return !operand.isAggregateConstant() || aggregateTypes.contains(operand.constantCarrier());
  };
  const auto externalSymbols = module.externalSymbols();

  // Function symbols are non-empty, well-formed, and unique within the module.
  zc::HashSet<zc::StringPtr> symbols;
  for (uint32_t i = 0; i < functions.size(); ++i) {
    const auto name = functions[i].symbolName();
    if (!isSafeFunctionSymbol(name) || symbols.contains(name)) {
      return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, i);
    }
    // The runtime reference domain is reserved for authenticated runtime
    // declarations; a module-defined function may not emit a symbol there
    // under any linkage.
    if (name.startsWith(basic::kRuntimeReferenceDomain)) {
      return fault(LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain, i);
    }
    symbols.insert(name);
  }

  auto metadataFault = detail::verifyVtableMetadata(module);
  if (metadataFault != zc::none) { return metadataFault; }

  for (const auto& declaration : externalSymbols) {
    const auto symbol = declaration.symbol();
    if (declaration.kind() == ExternalSymbolKind::ModuleInitializer) {
      ZC_IF_SOME(finding, detail::verifyModuleInitializerExternalSymbol(declaration, symbols)) {
        return finding;
      }
      continue;
    }
    if (detail::isModuleInitializerSymbolName(symbol)) {
      return fault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch, kFunctionLevel);
    }
    if (!basic::isCIdentifier(symbol) || symbol.startsWith(basic::kRuntimeReferenceDomain) !=
                                             (declaration.kind() == ExternalSymbolKind::Runtime)) {
      return fault(LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain, kFunctionLevel);
    }
    if (!matchesPanicRuntimeSignature(declaration)) {
      return fault(LirVerificationFaultKind::RuntimePanicSignatureMismatch, kFunctionLevel);
    }
    if (declaration.kind() == ExternalSymbolKind::Runtime && declaration.isVariadic()) {
      return fault(LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain, kFunctionLevel);
    }
    if (declaration.kind() == ExternalSymbolKind::C && declaration.isVariadic() &&
        declaration.parameterCarriers().size() < 1) {
      return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
    }
    if (!isKnownRuntimeSymbol(declaration)) {
      return fault(LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain, kFunctionLevel);
    }
    if (!matchesTaskRuntimeSignature(declaration) ||
        !matchesAllocatorRuntimeSignature(declaration) ||
        !matchesRuntimeUtilitySignature(declaration) ||
        !matchesInteger(declaration.returnCarrier(), declaration.returnInteger()) ||
        (declaration.argumentIntegers().size() != 0 &&
         declaration.argumentIntegers().size() != declaration.parameterCarriers().size())) {
      return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
    }
    if (symbols.contains(symbol)) {
      return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
    }
    symbols.insert(symbol);
    if (!aggregateTypes.contains(declaration.returnCarrier())) {
      return fault(LirVerificationFaultKind::ReturnCarrierMismatch, kFunctionLevel);
    }
    if (declaration.parameterCarriers().size() > kMaxExternCallArguments) {
      return fault(LirVerificationFaultKind::TerminatorArity, kFunctionLevel);
    }
    size_t index = 0;
    for (const auto carrier : declaration.parameterCarriers()) {
      if (carrier.kind() == ValueTypeKind::Unit || !aggregateTypes.contains(carrier) ||
          !matchesInteger(carrier, declaration.argumentInteger(index++))) {
        return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
      }
    }
  }

  // A function-, block-, or statement-level finding carries the owning
  // function's instance identity and canonical frame. Module-level findings
  // never reach this lambda and keep both fields empty.
  zc::HashSet<ir::InstanceId> instanceIdentities;
  for (uint32_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex) {
    const Function& function = functions[functionIndex];
    const auto functionFault =
        [&](LirVerificationFaultKind kind, uint32_t, uint32_t blockOrdinal = kFunctionLevel,
            uint32_t statementIndex = kFunctionLevel) noexcept -> LirVerificationFinding {
      return LirVerificationFinding{
          kind,           functionIndex,       blockOrdinal,
          statementIndex, function.instance(), function.instanceIdentityFrame()};
    };
    const auto instance = function.instance();
    if (instance != zc::none) {
      const auto identity = ZC_ASSERT_NONNULL(instance);
      if (!identity.isValid()) {
        return functionFault(LirVerificationFaultKind::InvalidInstanceId, functionIndex);
      }
      if (instanceIdentities.contains(identity)) {
        return functionFault(LirVerificationFaultKind::DuplicateInstanceId, functionIndex);
      }
      instanceIdentities.insert(identity);
      if (!ir::isMonoInstanceSymbol(function.symbolName())) {
        return functionFault(LirVerificationFaultKind::MonoInstanceSymbolMismatch, functionIndex);
      }
      if (identity.definition() != function.owner()) {
        return functionFault(LirVerificationFaultKind::InstanceOwnerMismatch, functionIndex);
      }
    } else if (ir::isMonoInstanceSymbol(function.symbolName())) {
      return functionFault(LirVerificationFaultKind::MonoInstanceSymbolMismatch, functionIndex);
    }
    // Pointer attributes are sound only on an address-space-zero pointer
    // carrier. Alignment must be a power of two, and a dereferenceable range
    // implies the pointer is non-null. Empty attributes are always valid.
    auto checkPointerAttributes =
        [&](const PointerAttributes& attributes, const ValueType& carrier,
            uint32_t blockOrdinal = kFunctionLevel,
            uint32_t statementIndex =
                kFunctionLevel) noexcept -> zc::Maybe<LirVerificationFinding> {
      if (attributes.empty()) { return zc::none; }
      if (carrier.kind() != ValueTypeKind::Pointer || carrier.pointerAddressSpace() != 0) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex, blockOrdinal,
                             statementIndex);
      }
      if (attributes.alignBytes != 0 &&
          (attributes.alignBytes & (attributes.alignBytes - 1)) != 0) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex, blockOrdinal,
                             statementIndex);
      }
      if (attributes.dereferenceableBytes > 0 && !attributes.nonNull) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex, blockOrdinal,
                             statementIndex);
      }
      return zc::none;
    };
    if (!aggregateTypes.contains(function.returnCarrier())) {
      return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex);
    }
    ZC_IF_SOME(attributeFault, checkPointerAttributes(function.returnPointerAttributes(),
                                                      function.returnCarrier())) {
      return attributeFault;
    }
    const auto blocks = function.blocks();

    // Block ordinals exist, start at one, and are dense and unique.
    if (blocks.size() == 0 || blocks[0].id().ordinal() != 1) {
      return functionFault(LirVerificationFaultKind::MissingEntryBlock, functionIndex);
    }
    for (uint32_t i = 1; i < blocks.size(); ++i) {
      const uint32_t expected = i + 1;
      if (blocks[i].id().ordinal() == blocks[i - 1].id().ordinal()) {
        return functionFault(LirVerificationFaultKind::DuplicateBlockOrdinal, functionIndex,
                             expected);
      }
      if (blocks[i].id().ordinal() != expected) {
        return functionFault(LirVerificationFaultKind::NonDenseBlockOrdinals, functionIndex,
                             expected);
      }
    }

    // Declared terminator targets must name a block of this function.
    for (const auto& block : blocks) {
      const Terminator& terminator = block.terminator();
      const auto targetDeclared = [&](LirBlockId target) {
        return target.isValid() && target.ordinal() <= blocks.size();
      };
      switch (terminator.kind()) {
        case TerminatorKind::Goto:
          if (!targetDeclared(terminator.gotoTarget())) {
            return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                 block.id().ordinal());
          }
          break;
        case TerminatorKind::CondBranch:
          if (!targetDeclared(terminator.condTrueTarget()) ||
              !targetDeclared(terminator.condFalseTarget())) {
            return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                 block.id().ordinal());
          }
          break;
        case TerminatorKind::SwitchInt:
          if (!targetDeclared(terminator.switchDefaultTarget())) {
            return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                 block.id().ordinal());
          }
          for (const auto& arm : terminator.switchArms()) {
            if (!targetDeclared(arm.target)) {
              return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                   block.id().ordinal());
            }
          }
          break;
        case TerminatorKind::Call:
          if (!targetDeclared(terminator.callNormalTarget())) {
            return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                 block.id().ordinal());
          }
          break;
        case TerminatorKind::IndirectCall:
          if (!targetDeclared(terminator.callNormalTarget())) {
            return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                 block.id().ordinal());
          }
          break;
        case TerminatorKind::ExternCall:
          if (!targetDeclared(terminator.callNormalTarget())) {
            return functionFault(LirVerificationFaultKind::DanglingBlockTarget, functionIndex,
                                 block.id().ordinal());
          }
          break;
        case TerminatorKind::ReturnInteger:
        case TerminatorKind::ReturnFloat:
        case TerminatorKind::ReturnLocal:
        case TerminatorKind::ReturnAggregate:
        case TerminatorKind::ReturnString:
        case TerminatorKind::ReturnVoid:
        case TerminatorKind::Unreachable:
          break;
      }
    }

    // Every block is reachable from the entry block through terminator edges.
    auto reached = zc::heapArray<bool>(blocks.size());
    for (auto& visited : reached) { visited = false; }
    zc::Vector<uint32_t> pending;
    pending.add(0);
    reached[0] = true;
    const auto mark = [&](LirBlockId target) {
      const uint32_t index = target.ordinal() - 1;
      if (!reached[index]) {
        reached[index] = true;
        pending.add(index);
      }
    };
    while (!pending.empty()) {
      const uint32_t index = pending.back();
      pending.removeLast();
      const Terminator& terminator = blocks[index].terminator();
      switch (terminator.kind()) {
        case TerminatorKind::Goto:
          mark(terminator.gotoTarget());
          break;
        case TerminatorKind::CondBranch:
          mark(terminator.condTrueTarget());
          mark(terminator.condFalseTarget());
          break;
        case TerminatorKind::SwitchInt:
          mark(terminator.switchDefaultTarget());
          for (const auto& arm : terminator.switchArms()) { mark(arm.target); }
          break;
        case TerminatorKind::Call:
        case TerminatorKind::IndirectCall:
        case TerminatorKind::ExternCall:
          mark(terminator.callNormalTarget());
          break;
        case TerminatorKind::ReturnInteger:
        case TerminatorKind::ReturnFloat:
        case TerminatorKind::ReturnLocal:
        case TerminatorKind::ReturnAggregate:
        case TerminatorKind::ReturnString:
        case TerminatorKind::ReturnVoid:
        case TerminatorKind::Unreachable:
          break;
      }
    }
    for (uint32_t i = 0; i < blocks.size(); ++i) {
      if (!reached[i]) {
        return functionFault(LirVerificationFaultKind::UnreachableBlock, functionIndex,
                             blocks[i].id().ordinal());
      }
    }

    // Parameter ordinals are dense 1..P; body locals follow densely P+1..P+L;
    // declaration order matches ordinal order and the ranges do not overlap.
    const auto parameters = function.parameters();
    const auto locals = function.locals();
    for (uint32_t i = 0; i < parameters.size(); ++i) {
      if (parameters[i].ordinal() != i + 1) {
        return functionFault(LirVerificationFaultKind::NonDenseLocalSlots, functionIndex);
      }
      if (!aggregateTypes.contains(parameters[i].carrier())) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex);
      }
      ZC_IF_SOME(attributeFault, checkPointerAttributes(parameters[i].pointerAttributes(),
                                                        parameters[i].carrier())) {
        return attributeFault;
      }
    }
    for (uint32_t i = 0; i < locals.size(); ++i) {
      if (locals[i].ordinal() != static_cast<uint32_t>(parameters.size()) + i + 1) {
        return functionFault(LirVerificationFaultKind::NonDenseLocalSlots, functionIndex);
      }
      if (!aggregateTypes.contains(locals[i].carrier())) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex);
      }
      // Pointer attributes describe function parameters/returns only. A body
      // local is an alloca slot and must never carry them; otherwise the
      // translator would silently ignore a malformed attribute record.
      if (!locals[i].pointerAttributes().empty()) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex);
      }
    }

    const auto checkSlotProvenance =
        [&](const Local& slot, bool parameter,
            const ValueType& carrier) noexcept -> zc::Maybe<LirVerificationFinding> {
      const auto& record = slot.abiProvenance();
      const auto& provenance = record.provenance;
      if (!provenance.isValid()) {
        return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
      }
      if (provenance.kind() == AbiProvenanceKind::Opaque) {
        if (record.pairOrigin != zc::none) {
          return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
        }
        return zc::none;
      }
      if (detail::findVtableLayout(module, provenance.interfaceId()) == zc::none) {
        return functionFault(LirVerificationFaultKind::VtableLayoutMismatch, functionIndex);
      }
      if (provenance.kind() == AbiProvenanceKind::OwnedDyn) {
        const auto fields = aggregateTypes.fields(carrier);
        if (carrier.kind() != ValueTypeKind::Aggregate || fields.size() != 2 ||
            fields[0].type.kind() != ValueTypeKind::Pointer ||
            fields[1].type.kind() != ValueTypeKind::Pointer) {
          return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
        }
        if (parameter) {
          if (record.pairOrigin == zc::none) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMissing, functionIndex);
          }
          if (ZC_ASSERT_NONNULL(record.pairOrigin) != provenance.interfaceId()) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
          }
        }
        return zc::none;
      }
      if (provenance.kind() == AbiProvenanceKind::RefToDyn) {
        if (carrier.kind() != ValueTypeKind::Pointer) {
          return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
        }
        if (parameter) {
          if (record.pairOrigin == zc::none) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMissing, functionIndex);
          }
          if (ZC_ASSERT_NONNULL(record.pairOrigin) != provenance.interfaceId()) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
          }
        }
        return zc::none;
      }
      if (carrier.kind() != ValueTypeKind::Pointer) {
        return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
      }
      if (record.pairOrigin != zc::none &&
          ZC_ASSERT_NONNULL(record.pairOrigin) != provenance.interfaceId()) {
        return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
      }
      return zc::none;
    };
    for (const auto& parameter : parameters) {
      ZC_IF_SOME(provenanceFault, checkSlotProvenance(parameter, true, parameter.carrier())) {
        return provenanceFault;
      }
    }
    for (const auto& local : locals) {
      ZC_IF_SOME(provenanceFault, checkSlotProvenance(local, false, local.carrier())) {
        return provenanceFault;
      }
    }
    {
      const auto& returnRecord = function.returnProvenance();
      const auto& returnProvenance = returnRecord.provenance;
      if (!returnProvenance.isValid()) {
        return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
      }
      if (returnProvenance.kind() != AbiProvenanceKind::Opaque) {
        if (detail::findVtableLayout(module, returnProvenance.interfaceId()) == zc::none) {
          return functionFault(LirVerificationFaultKind::VtableLayoutMismatch, functionIndex);
        }
        if ((returnProvenance.kind() == AbiProvenanceKind::OwnedDyn ||
             returnProvenance.kind() == AbiProvenanceKind::RefToDyn)) {
          if (returnRecord.pairOrigin == zc::none) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMissing, functionIndex);
          }
          if (ZC_ASSERT_NONNULL(returnRecord.pairOrigin) != returnProvenance.interfaceId()) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
          }
        }
        if (returnProvenance.kind() == AbiProvenanceKind::OwnedDyn) {
          const auto fields = aggregateTypes.fields(function.returnCarrier());
          if (function.returnCarrier().kind() != ValueTypeKind::Aggregate || fields.size() != 2 ||
              fields[0].type.kind() != ValueTypeKind::Pointer ||
              fields[1].type.kind() != ValueTypeKind::Pointer) {
            return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
          }
        } else if (function.returnCarrier().kind() != ValueTypeKind::Pointer) {
          return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
        }
      } else if (returnRecord.pairOrigin != zc::none) {
        return functionFault(LirVerificationFaultKind::VtableProvenanceMismatch, functionIndex);
      }
    }
    const auto sentinels = function.frameSentinels();
    for (size_t i = 0; i < sentinels.size(); ++i) {
      if (sentinels[i].storageOrdinal != i + 1 ||
          !validStorageGeometry(sentinels[i].sizeBytes, sentinels[i].alignmentBytes)) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex);
      }
    }

    auto requireSlot = [&](uint32_t ordinal, uint32_t blockOrdinal,
                           uint32_t statementIndex) noexcept -> zc::Maybe<LirVerificationFinding> {
      if (declaredSlotCarrier(function, ordinal) == nullptr) {
        return functionFault(LirVerificationFaultKind::UndeclaredLocalSlot, functionIndex,
                             blockOrdinal, statementIndex);
      }
      return zc::none;
    };
    auto requireCarrier =
        [&](const ValueType& actual, const ValueType& expected, uint32_t blockOrdinal,
            uint32_t statementIndex) noexcept -> zc::Maybe<LirVerificationFinding> {
      if (actual != expected) {
        return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex, blockOrdinal,
                             statementIndex);
      }
      return zc::none;
    };

    for (const auto& block : blocks) {
      const uint32_t blockOrdinal = block.id().ordinal();

      for (uint32_t s = 0; s < block.statements().size(); ++s) {
        const Statement& statement = block.statements()[s];
        const uint32_t statementIndex = s + 1;
        if (!containsOperandCarrier(statement.left()) ||
            !containsOperandCarrier(statement.right())) {
          return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                               blockOrdinal, statementIndex);
        }
        if (statement.kind() == StatementKind::StoreField) {
          // A field write names a base pointer slot and a stored value but no
          // destination slot, so it is validated separately from the
          // destination-oriented statements.
          const Operand& base = statement.source();
          if (base.isConstant()) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal, statementIndex);
          }
          auto baseSlotFinding = requireSlot(base.localOrdinal(), blockOrdinal, statementIndex);
          if (baseSlotFinding != zc::none) return baseSlotFinding;
          const ValueType* baseCarrier = declaredSlotCarrier(function, base.localOrdinal());
          if (baseCarrier == nullptr || baseCarrier->kind() != ValueTypeKind::Pointer) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal, statementIndex);
          }
          const Operand& stored = statement.storedValue();
          if (!stored.isConstant()) {
            auto storedSlotFinding =
                requireSlot(stored.localOrdinal(), blockOrdinal, statementIndex);
            if (storedSlotFinding != zc::none) return storedSlotFinding;
          }
          const auto* storedCarrier = stored.isConstant()
                                          ? &stored.constantCarrier()
                                          : declaredSlotCarrier(function, stored.localOrdinal());
          if (storedCarrier == nullptr || storedCarrier->kind() == ValueTypeKind::Unit) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal, statementIndex);
          }
          continue;
        }
        if (statement.kind() == StatementKind::BoundsCheck) {
          // A bounds check names no destination slot and no branch target: its
          // transient failure branch traps inside translation and cannot reach
          // any declared LIR block. Both compared values must be unsigned
          // integer slots or constants, and the comparison is closed to ULt and
          // ULe.
          if (statement.destinationOrdinal() != 0) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal, statementIndex);
          }
          const auto op = statement.comparisonOp();
          if (op != ComparisonOp::ULt && op != ComparisonOp::ULe) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal, statementIndex);
          }
          const auto checkOperand =
              [&](const Operand& operand) noexcept -> zc::Maybe<LirVerificationFinding> {
            const ValueType* carrier = nullptr;
            if (operand.isConstant()) {
              carrier = &operand.constantCarrier();
            } else {
              auto slotFinding = requireSlot(operand.localOrdinal(), blockOrdinal, statementIndex);
              if (slotFinding != zc::none) return slotFinding;
              carrier = declaredSlotCarrier(function, operand.localOrdinal());
            }
            if (carrier == nullptr || carrier->kind() != ValueTypeKind::Integer ||
                carrier->integerWidth() == IntegerBitWidth::Bit1) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            return zc::none;
          };
          ZC_IF_SOME(leftFinding, checkOperand(statement.left())) { return leftFinding; }
          ZC_IF_SOME(rightFinding, checkOperand(statement.right())) { return rightFinding; }
          continue;
        }
        if (statement.kind() == StatementKind::GlobalStore) {
          ZC_IF_SOME(finding,
                     detail::verifyGlobalStoreStatement(function, statement, globals, functionIndex,
                                                        blockOrdinal, statementIndex)) {
            return finding;
          }
          continue;
        }
        auto destinationFinding =
            requireSlot(statement.destinationOrdinal(), blockOrdinal, statementIndex);
        if (destinationFinding != zc::none) return destinationFinding;
        const ValueType& destinationCarrier =
            *declaredSlotCarrier(function, statement.destinationOrdinal());

        switch (statement.kind()) {
          case StatementKind::Assign: {
            const Operand& value = statement.value();
            if (value.isConstant()) {
              auto carrierFinding = requireCarrier(value.constantCarrier(), destinationCarrier,
                                                   blockOrdinal, statementIndex);
              if (carrierFinding != zc::none) return carrierFinding;
            } else {
              auto slotFinding = requireSlot(value.localOrdinal(), blockOrdinal, statementIndex);
              if (slotFinding != zc::none) return slotFinding;
              auto carrierFinding =
                  requireCarrier(*operandSlotCarrier(function, value), destinationCarrier,
                                 blockOrdinal, statementIndex);
              if (carrierFinding != zc::none) return carrierFinding;
            }
            break;
          }
          case StatementKind::Compare: {
            // The destination holds the one-bit comparison result.
            if (destinationCarrier.kind() != ValueTypeKind::Integer ||
                destinationCarrier.integerWidth() != IntegerBitWidth::Bit1) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const Operand& left = statement.left();
            const Operand& right = statement.right();
            const ValueType* leftCarrier = nullptr;
            const ValueType* rightCarrier = nullptr;
            if (left.isConstant()) {
              leftCarrier = &left.constantCarrier();
            } else {
              auto slotFinding = requireSlot(left.localOrdinal(), blockOrdinal, statementIndex);
              if (slotFinding != zc::none) return slotFinding;
              leftCarrier = operandSlotCarrier(function, left);
            }
            if (right.isConstant()) {
              rightCarrier = &right.constantCarrier();
            } else {
              auto slotFinding = requireSlot(right.localOrdinal(), blockOrdinal, statementIndex);
              if (slotFinding != zc::none) return slotFinding;
              rightCarrier = operandSlotCarrier(function, right);
            }
            const auto op = statement.comparisonOp();
            if (*leftCarrier != *rightCarrier) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            // Closed comparison carrier matrix:
            //  - wide integers admit all ten predicates;
            //  - one-bit integers admit only equality;
            //  - floats admit equality and signed/ordered predicates;
            //  - pointers admit equality and the unsigned address predicates;
            //  - aggregates and units admit no comparison.
            const bool isEquality = op == ComparisonOp::Eq || op == ComparisonOp::Ne;
            const bool isSignedOrder = op == ComparisonOp::Lt || op == ComparisonOp::Le ||
                                       op == ComparisonOp::Gt || op == ComparisonOp::Ge;
            const bool isUnsignedOrder = op == ComparisonOp::ULt || op == ComparisonOp::ULe ||
                                         op == ComparisonOp::UGt || op == ComparisonOp::UGe;
            bool comparisonAdmitted = false;
            switch (leftCarrier->kind()) {
              case ValueTypeKind::Integer:
                comparisonAdmitted = leftCarrier->integerWidth() == IntegerBitWidth::Bit1
                                         ? isEquality
                                         : (isEquality || isSignedOrder || isUnsignedOrder);
                break;
              case ValueTypeKind::Float:
                comparisonAdmitted = isEquality || isSignedOrder;
                break;
              case ValueTypeKind::Pointer:
                comparisonAdmitted = isEquality || isUnsignedOrder;
                break;
              case ValueTypeKind::Aggregate:
              case ValueTypeKind::Unit:
                comparisonAdmitted = false;
                break;
            }
            if (!comparisonAdmitted) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::Arithmetic: {
            // The destination and both operands share one carrier; the
            // arithmetic result is the same width as its operands, unlike a
            // comparison's one-bit result. BitAnd and BitOr admit a one-bit
            // integer destination because the logical short-circuit operators
            // (`&&`, `||`) lower to them on bool operands; every other
            // arithmetic operation stays outside the one-bit subset. Float
            // carriers admit only the five IEEE-754 arithmetic operations
            // (Add, Sub, Mul, Div, Rem); bitwise and shift operations have no
            // float semantics.
            const bool admitsBit1 = statement.arithmeticOp() == ArithmeticOp::BitAnd ||
                                    statement.arithmeticOp() == ArithmeticOp::BitOr;
            const bool admitsFloat = statement.arithmeticOp() == ArithmeticOp::Add ||
                                     statement.arithmeticOp() == ArithmeticOp::Sub ||
                                     statement.arithmeticOp() == ArithmeticOp::Mul ||
                                     statement.arithmeticOp() == ArithmeticOp::Div ||
                                     statement.arithmeticOp() == ArithmeticOp::Rem;
            if (destinationCarrier.kind() == ValueTypeKind::Float) {
              if (!admitsFloat) {
                return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                     blockOrdinal, statementIndex);
              }
            } else if (destinationCarrier.kind() != ValueTypeKind::Integer ||
                       (destinationCarrier.integerWidth() == IntegerBitWidth::Bit1 &&
                        !admitsBit1)) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const Operand& left = statement.left();
            const Operand& right = statement.right();
            const ValueType* leftCarrier = nullptr;
            const ValueType* rightCarrier = nullptr;
            if (left.isConstant()) {
              leftCarrier = &left.constantCarrier();
            } else {
              auto slotFinding = requireSlot(left.localOrdinal(), blockOrdinal, statementIndex);
              if (slotFinding != zc::none) return slotFinding;
              leftCarrier = operandSlotCarrier(function, left);
            }
            if (right.isConstant()) {
              rightCarrier = &right.constantCarrier();
            } else {
              auto slotFinding = requireSlot(right.localOrdinal(), blockOrdinal, statementIndex);
              if (slotFinding != zc::none) return slotFinding;
              rightCarrier = operandSlotCarrier(function, right);
            }
            if (*leftCarrier != destinationCarrier || *rightCarrier != destinationCarrier) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::TakeAddress: {
            // The destination is an opaque pointer holding the address of a
            // whole declared slot; the source cannot be a constant (its address
            // is unrepresentable) and its carrier intentionally differs.
            if (destinationCarrier.kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const Operand& source = statement.source();
            if (source.isConstant()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            auto slotFinding = requireSlot(source.localOrdinal(), blockOrdinal, statementIndex);
            if (slotFinding != zc::none) return slotFinding;
            break;
          }
          case StatementKind::ZeroInitialize:
            if (destinationCarrier.kind() == ValueTypeKind::Unit) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          case StatementKind::OffsetAddress: {
            const auto base = statement.basePointerOrdinal();
            auto baseFinding = requireSlot(base, blockOrdinal, statementIndex);
            if (baseFinding != zc::none) return baseFinding;
            const auto& index = statement.right();
            if (!index.isConstant()) {
              auto indexFinding = requireSlot(index.localOrdinal(), blockOrdinal, statementIndex);
              if (indexFinding != zc::none) return indexFinding;
            }
            const auto* indexCarrier = index.isConstant()
                                           ? &index.constantCarrier()
                                           : declaredSlotCarrier(function, index.localOrdinal());
            const auto* baseCarrier = declaredSlotCarrier(function, base);
            if (destinationCarrier.kind() != ValueTypeKind::Pointer || baseCarrier == nullptr ||
                *baseCarrier != destinationCarrier || indexCarrier == nullptr ||
                indexCarrier->kind() != ValueTypeKind::Integer ||
                (statement.fieldOffsetBytes() == 0 && statement.addressIndexUpperBound() == 0)) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::LoadField: {
            if (destinationCarrier.kind() == ValueTypeKind::Unit) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const Operand& base = statement.source();
            if (base.isConstant()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            auto baseSlotFinding = requireSlot(base.localOrdinal(), blockOrdinal, statementIndex);
            if (baseSlotFinding != zc::none) return baseSlotFinding;
            const ValueType* baseCarrier = declaredSlotCarrier(function, base.localOrdinal());
            if (baseCarrier == nullptr || baseCarrier->kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::ExtractField: {
            // The destination holds the extracted field's carrier; the source
            // must be a declared aggregate local and the field index must be
            // in range.
            const Operand& source = statement.source();
            if (source.isConstant()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            auto sourceSlotFinding =
                requireSlot(source.localOrdinal(), blockOrdinal, statementIndex);
            if (sourceSlotFinding != zc::none) return sourceSlotFinding;
            const ValueType* sourceCarrier = declaredSlotCarrier(function, source.localOrdinal());
            if (sourceCarrier == nullptr || sourceCarrier->kind() != ValueTypeKind::Aggregate) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const auto fields = aggregateTypes.fields(*sourceCarrier);
            if (statement.fieldIndex() >= fields.size()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            if (destinationCarrier != fields[statement.fieldIndex()].type) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::InsertField: {
            // The destination and the aggregate operand must share one
            // aggregate carrier; the inserted value's carrier must match the
            // named field's type.
            const Operand& aggregate = statement.source();
            if (aggregate.isConstant()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            auto aggregateSlotFinding =
                requireSlot(aggregate.localOrdinal(), blockOrdinal, statementIndex);
            if (aggregateSlotFinding != zc::none) return aggregateSlotFinding;
            const ValueType* aggregateCarrier =
                declaredSlotCarrier(function, aggregate.localOrdinal());
            if (aggregateCarrier == nullptr || *aggregateCarrier != destinationCarrier ||
                destinationCarrier.kind() != ValueTypeKind::Aggregate) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const auto fields = aggregateTypes.fields(destinationCarrier);
            if (statement.fieldIndex() >= fields.size()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const Operand& value = statement.storedValue();
            const ValueType* valueCarrier = nullptr;
            if (value.isConstant()) {
              valueCarrier = &value.constantCarrier();
            } else {
              auto valueSlotFinding =
                  requireSlot(value.localOrdinal(), blockOrdinal, statementIndex);
              if (valueSlotFinding != zc::none) return valueSlotFinding;
              valueCarrier = operandSlotCarrier(function, value);
            }
            if (valueCarrier == nullptr || *valueCarrier != fields[statement.fieldIndex()].type) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::StoreField:
          case StatementKind::BoundsCheck:
          case StatementKind::GlobalStore:
            // Validated before the destination-oriented switch; unreachable here.
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal, statementIndex);
          case StatementKind::VtableAddr: {
            // The destination holds an opaque pointer to the vtable global.
            if (destinationCarrier.kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            // Vtable ordinals are one-based dense into the module's vtable vector.
            if (statement.vtableOrdinal() == 0 ||
                statement.vtableOrdinal() > static_cast<uint32_t>(vtables.size())) {
              return functionFault(LirVerificationFaultKind::VtableOrdinalOutOfRange, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::VtableSlotLoad: {
            // Both the loaded entry and the vtable base are opaque pointers.
            if (destinationCarrier.kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const Operand& base = statement.source();
            if (base.isConstant()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            auto baseSlotFinding = requireSlot(base.localOrdinal(), blockOrdinal, statementIndex);
            if (baseSlotFinding != zc::none) return baseSlotFinding;
            const ValueType* baseCarrier = declaredSlotCarrier(function, base.localOrdinal());
            if (baseCarrier == nullptr || baseCarrier->kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::GlobalAddr: {
            // The destination holds an opaque pointer to the global data.
            if (destinationCarrier.kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            // Global ordinals are one-based dense into the module's global vector.
            if (statement.globalOrdinal() == 0 ||
                statement.globalOrdinal() > static_cast<uint32_t>(globals.size())) {
              return functionFault(LirVerificationFaultKind::GlobalOrdinalOutOfRange, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            if (globals[statement.globalOrdinal() - 1].storageClass() ==
                GlobalStorageClass::Writable) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::GlobalLoad: {
            if (statement.globalOrdinal() == 0 ||
                statement.globalOrdinal() > static_cast<uint32_t>(globals.size())) {
              return functionFault(LirVerificationFaultKind::GlobalOrdinalOutOfRange, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const auto& global = globals[statement.globalOrdinal() - 1];
            if (global.isZeroSizedSentinel() || !global.value().isConstant() ||
                destinationCarrier.kind() == ValueTypeKind::Unit ||
                global.value().constantCarrier() != destinationCarrier) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::ExternalGlobalAddr: {
            if (destinationCarrier.kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            if (statement.externalGlobalOrdinal() == 0 ||
                statement.externalGlobalOrdinal() > static_cast<uint32_t>(externalGlobals.size())) {
              return functionFault(LirVerificationFaultKind::GlobalOrdinalOutOfRange, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const auto& global = externalGlobals[statement.externalGlobalOrdinal() - 1];
            if (global.carrier().kind() == ValueTypeKind::Unit || global.sizeBytes() == 0) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::ExternalGlobalLoad: {
            if (statement.externalGlobalOrdinal() == 0 ||
                statement.externalGlobalOrdinal() > static_cast<uint32_t>(externalGlobals.size())) {
              return functionFault(LirVerificationFaultKind::GlobalOrdinalOutOfRange, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            const auto& global = externalGlobals[statement.externalGlobalOrdinal() - 1];
            if (destinationCarrier.kind() == ValueTypeKind::Unit || global.sizeBytes() == 0 ||
                global.carrier() != destinationCarrier) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::FunctionSymbolAddr: {
            // The destination holds an opaque pointer to a module function.
            if (destinationCarrier.kind() != ValueTypeKind::Pointer) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            // Function ordinals are one-based dense into the module's function
            // vector.
            if (statement.functionSymbolOrdinal() == 0 ||
                statement.functionSymbolOrdinal() > static_cast<uint32_t>(functions.size())) {
              return functionFault(LirVerificationFaultKind::FunctionSymbolOrdinalOutOfRange,
                                   functionIndex, blockOrdinal, statementIndex);
            }
            break;
          }
          case StatementKind::FrameSentinelAddr: {
            if (destinationCarrier.kind() != ValueTypeKind::Pointer ||
                statement.frameSentinelOrdinal() == 0 ||
                statement.frameSentinelOrdinal() > function.frameSentinels().size()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal, statementIndex);
            }
            break;
          }
        }
      }

      const Terminator& terminator = block.terminator();
      switch (terminator.kind()) {
        case TerminatorKind::ReturnInteger:
          if (terminator.returnIntegerValue().carrier() != function.returnCarrier()) {
            return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          break;
        case TerminatorKind::ReturnFloat:
          if (terminator.returnFloatValue().carrier() != function.returnCarrier()) {
            return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          break;
        case TerminatorKind::ReturnString:
          if (terminator.returnStringValue().carrier() != function.returnCarrier()) {
            return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          break;
        case TerminatorKind::ReturnLocal: {
          const uint32_t ordinal = terminator.returnLocalOrdinal();
          auto returnSlotFinding = requireSlot(ordinal, blockOrdinal, kFunctionLevel);
          if (returnSlotFinding != zc::none) return returnSlotFinding;
          if (*declaredSlotCarrier(function, ordinal) != function.returnCarrier()) {
            return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          break;
        }
        case TerminatorKind::ReturnAggregate: {
          const auto slots = terminator.returnAggregateSlots();
          const auto fields = aggregateTypes.fields(function.returnCarrier());
          if (slots.size() == 0 || slots.size() != fields.size()) {
            return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          for (size_t i = 0; i < slots.size(); ++i) {
            if (slots[i].carrier() != fields[i].type) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          break;
        }
        case TerminatorKind::CondBranch: {
          const uint32_t ordinal = terminator.conditionOrdinal();
          auto returnSlotFinding = requireSlot(ordinal, blockOrdinal, kFunctionLevel);
          if (returnSlotFinding != zc::none) return returnSlotFinding;
          const ValueType& carrier = *declaredSlotCarrier(function, ordinal);
          if (carrier.kind() != ValueTypeKind::Integer ||
              carrier.integerWidth() != IntegerBitWidth::Bit1) {
            return functionFault(LirVerificationFaultKind::ConditionNotBit1, functionIndex,
                                 blockOrdinal);
          }
          break;
        }
        case TerminatorKind::SwitchInt: {
          const auto ordinal = terminator.switchDiscriminantOrdinal();
          auto slot = requireSlot(ordinal, blockOrdinal, kFunctionLevel);
          if (slot != zc::none) { return slot; }
          const auto& carrier = *declaredSlotCarrier(function, ordinal);
          if (carrier.kind() != ValueTypeKind::Integer) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          const auto width = static_cast<unsigned>(carrier.integerWidth());
          zc::HashSet<uint64_t> values;
          for (const auto& arm : terminator.switchArms()) {
            if ((width < 64 && (arm.bits >> width) != 0) || values.contains(arm.bits)) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
            values.insert(arm.bits);
          }
          break;
        }
        case TerminatorKind::Call: {
          const uint32_t calleeIndex = terminator.calleeIndex();
          if (calleeIndex >= functions.size()) {
            return functionFault(LirVerificationFaultKind::CalleeIndexOutOfRange, functionIndex,
                                 blockOrdinal);
          }
          const Function& callee = functions[calleeIndex];
          // A void call stores no result and its callee must return unit; a
          // value-producing call's destination slot must match the callee
          // carrier.
          if (!terminator.hasCallDestination()) {
            if (callee.returnCarrier().kind() != ValueTypeKind::Unit) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          } else {
            const uint32_t destinationOrdinal = terminator.callDestinationOrdinal();
            auto destinationSlotFinding =
                requireSlot(destinationOrdinal, blockOrdinal, kFunctionLevel);
            if (destinationSlotFinding != zc::none) return destinationSlotFinding;
            if (*declaredSlotCarrier(function, destinationOrdinal) != callee.returnCarrier()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          // The ordered argument vector matches the callee parameters in count
          // and carrier. A constant argument carries its own carrier; a
          // local-use argument must name a declared slot whose carrier matches
          // the callee parameter.
          const auto arguments = terminator.callArguments();
          if (arguments.size() != callee.parameters().size()) {
            return functionFault(LirVerificationFaultKind::TerminatorArity, functionIndex,
                                 blockOrdinal);
          }
          for (uint32_t a = 0; a < arguments.size(); ++a) {
            const Operand& argument = arguments[a];
            const ValueType& expectedCarrier = callee.parameters()[a].carrier();
            if (!argument.isConstant()) {
              auto slotFinding = requireSlot(argument.localOrdinal(), blockOrdinal, kFunctionLevel);
              if (slotFinding != zc::none) return slotFinding;
              if (*declaredSlotCarrier(function, argument.localOrdinal()) != expectedCarrier) {
                return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                     blockOrdinal);
              }
              continue;
            }
            if (argument.constantCarrier() != expectedCarrier) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          break;
        }
        case TerminatorKind::ReturnVoid:
          if (function.returnCarrier().kind() != ValueTypeKind::Unit) {
            return functionFault(LirVerificationFaultKind::ReturnCarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          break;
        case TerminatorKind::IndirectCall: {
          // The function-pointer slot must carry a pointer.
          const uint32_t fnPtrOrdinal = terminator.indirectCallPointerOrdinal();
          auto fnPtrSlotFinding = requireSlot(fnPtrOrdinal, blockOrdinal, kFunctionLevel);
          if (fnPtrSlotFinding != zc::none) return fnPtrSlotFinding;
          const ValueType* fnPtrCarrier = declaredSlotCarrier(function, fnPtrOrdinal);
          if (fnPtrCarrier == nullptr || fnPtrCarrier->kind() != ValueTypeKind::Pointer) {
            return functionFault(LirVerificationFaultKind::IndirectCallTargetNotPointer,
                                 functionIndex, blockOrdinal);
          }
          // The destination carrier must match the indirect return carrier.
          if (terminator.hasCallDestination()) {
            const uint32_t destinationOrdinal = terminator.callDestinationOrdinal();
            auto destSlotFinding = requireSlot(destinationOrdinal, blockOrdinal, kFunctionLevel);
            if (destSlotFinding != zc::none) return destSlotFinding;
            if (*declaredSlotCarrier(function, destinationOrdinal) !=
                terminator.indirectReturnCarrier()) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          if ((!terminator.hasCallDestination()) !=
              (terminator.indirectReturnCarrier().kind() == ValueTypeKind::Unit)) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          // Argument carriers must match the indirect parameter carriers.
          const auto arguments = terminator.callArguments();
          const auto paramCarriers = terminator.indirectParameterCarriers();
          for (const auto carrier : paramCarriers) {
            if (!aggregateTypes.contains(carrier)) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          if (arguments.size() != paramCarriers.size()) {
            return functionFault(LirVerificationFaultKind::TerminatorArity, functionIndex,
                                 blockOrdinal);
          }
          for (uint32_t a = 0; a < arguments.size(); ++a) {
            const Operand& argument = arguments[a];
            if (!argument.isConstant()) {
              auto slotFinding = requireSlot(argument.localOrdinal(), blockOrdinal, kFunctionLevel);
              if (slotFinding != zc::none) return slotFinding;
              if (*declaredSlotCarrier(function, argument.localOrdinal()) != paramCarriers[a]) {
                return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                     blockOrdinal);
              }
              continue;
            }
            if (argument.constantCarrier() != paramCarriers[a]) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          break;
        }
        case TerminatorKind::ExternCall: {
          const auto ordinal = terminator.externSymbolOrdinal();
          if (ordinal == 0 || ordinal > externalSymbols.size()) {
            return functionFault(LirVerificationFaultKind::ExternSymbolOrdinalOutOfRange,
                                 functionIndex, blockOrdinal);
          }
          const auto& declaration = externalSymbols[ordinal - 1];
          const auto returnCarrier = declaration.returnCarrier();
          if (terminator.hasCallDestination() == (returnCarrier.kind() == ValueTypeKind::Unit)) {
            return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                 blockOrdinal);
          }
          if (terminator.hasCallDestination()) {
            const auto destinationOrdinal = terminator.callDestinationOrdinal();
            auto destFinding = requireSlot(destinationOrdinal, blockOrdinal, kFunctionLevel);
            if (destFinding != zc::none) return destFinding;
            if (*declaredSlotCarrier(function, destinationOrdinal) != returnCarrier) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          const auto arguments = terminator.callArguments();
          const auto paramCarriers = declaration.parameterCarriers();
          const auto variadicAnnotations = terminator.variadicIntegers();
          const auto fixedCount = static_cast<uint32_t>(paramCarriers.size());
          if (!declaration.isVariadic()) {
            if (arguments.size() != paramCarriers.size()) {
              return functionFault(LirVerificationFaultKind::TerminatorArity, functionIndex,
                                   blockOrdinal);
            }
            if (variadicAnnotations.size() != 0) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          } else if (arguments.size() < fixedCount || arguments.size() > kMaxExternCallArguments) {
            return functionFault(LirVerificationFaultKind::TerminatorArity, functionIndex,
                                 blockOrdinal);
          }
          for (uint32_t a = 0; a < fixedCount; ++a) {
            const Operand& argument = arguments[a];
            if (!argument.isConstant()) {
              auto slotFinding = requireSlot(argument.localOrdinal(), blockOrdinal, kFunctionLevel);
              if (slotFinding != zc::none) { return slotFinding; }
              if (*declaredSlotCarrier(function, argument.localOrdinal()) != paramCarriers[a]) {
                return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                     blockOrdinal);
              }
              continue;
            }
            if (argument.constantCarrier() != paramCarriers[a]) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
          }
          if (!declaration.isVariadic()) break;
          const size_t variadicCount = arguments.size() - fixedCount;
          bool requiresAnnotations = variadicAnnotations.size() != 0;
          for (size_t a = 0; a < variadicCount; ++a) {
            const Operand& argument = arguments[fixedCount + a];
            const ValueType* argumentCarrier = nullptr;
            if (argument.isConstant()) {
              argumentCarrier = &argument.constantCarrier();
            } else {
              auto slotFinding = requireSlot(argument.localOrdinal(), blockOrdinal, kFunctionLevel);
              if (slotFinding != zc::none) { return slotFinding; }
              argumentCarrier = declaredSlotCarrier(function, argument.localOrdinal());
            }
            if (argumentCarrier == nullptr || argumentCarrier->kind() == ValueTypeKind::Unit ||
                !aggregateTypes.contains(*argumentCarrier)) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
            if (argumentCarrier->kind() == ValueTypeKind::Integer &&
                (argumentCarrier->integerWidth() == IntegerBitWidth::Bit8 ||
                 argumentCarrier->integerWidth() == IntegerBitWidth::Bit16)) {
              requiresAnnotations = true;
            }
          }
          if (requiresAnnotations) {
            if (variadicAnnotations.size() != variadicCount) {
              return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                   blockOrdinal);
            }
            for (size_t a = 0; a < variadicCount; ++a) {
              const Operand& argument = arguments[fixedCount + a];
              const ValueType* argumentCarrier =
                  argument.isConstant() ? &argument.constantCarrier()
                                        : declaredSlotCarrier(function, argument.localOrdinal());
              if (argumentCarrier == nullptr ||
                  !matchesInteger(*argumentCarrier, variadicAnnotations[a])) {
                return functionFault(LirVerificationFaultKind::CarrierMismatch, functionIndex,
                                     blockOrdinal);
              }
            }
          }
          break;
        }
        case TerminatorKind::Goto:
          break;
        case TerminatorKind::Unreachable:
          break;
      }
    }
    ZC_IF_SOME(provenanceFault, detail::verifyFunctionProvenance(module, function, functionIndex)) {
      return functionFault(provenanceFault.fault, functionIndex, provenanceFault.blockOrdinal,
                           provenanceFault.statementIndex);
    }
  }

  zc::HashSet<identity::DefId> sourceDefinitions;
  for (uint32_t index = 0; index < globals.size(); ++index) {
    const auto& global = globals[index];
    if (global.ordinal() != index + 1 || !global.value().isConstant()) {
      return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
    }
    const auto& valueCarrier = global.value().constantCarrier();
    if (valueCarrier.kind() == ValueTypeKind::Unit || !aggregateTypes.contains(valueCarrier) ||
        !detail::validGlobalGeometry(global.sizeBytes(), global.alignmentBytes())) {
      return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
    }
    if (!isSafeFunctionSymbol(global.symbol()) || symbols.contains(global.symbol())) {
      return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
    }
    if (global.symbol().startsWith(basic::kRuntimeReferenceDomain)) {
      return fault(LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain, kFunctionLevel);
    }
    symbols.insert(global.symbol());
    const auto storageClass = global.storageClass();
    if (storageClass != GlobalStorageClass::ReadOnly &&
        storageClass != GlobalStorageClass::Writable) {
      return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
    }
    if (global.isSourceBinding()) {
      if (sourceDefinitions.contains(global.definition())) {
        return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
      }
      sourceDefinitions.insert(global.definition());
      if (global.sourceType() == zc::none || !detail::isSourceGlobalSymbol(global.symbol()) ||
          !((global.linkage() == GlobalLinkage::Internal &&
             global.visibility() == GlobalVisibility::Module) ||
            (global.linkage() == GlobalLinkage::External &&
             global.visibility() == GlobalVisibility::External))) {
        return fault(
            global.sourceType() == zc::none || !detail::isSourceGlobalSymbol(global.symbol())
                ? LirVerificationFaultKind::EmptyOrDuplicateSymbol
                : LirVerificationFaultKind::CarrierMismatch,
            kFunctionLevel);
      }
      if (global.isZeroSizedSentinel()) {
        if (global.sizeBytes() != 1 || global.alignmentBytes() != 1 ||
            storageClass != GlobalStorageClass::ReadOnly) {
          return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
        }
      }
    } else {
      if (global.isZeroSizedSentinel() || storageClass != GlobalStorageClass::ReadOnly) {
        return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
      }
      if (global.symbol().startsWith("zom.global."_zc)) {
        return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
      }
    }
    ZC_IF_SOME(sourceType, global.sourceType()) {
      if (!sourceType.isValid()) {
        return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
      }
    }
  }
  for (uint32_t index = 0; index < externalGlobals.size(); ++index) {
    const auto& global = externalGlobals[index];
    if (global.ordinal() != index + 1 || !global.definition().isValid() ||
        !global.sourceType().isValid() || global.carrier().kind() == ValueTypeKind::Unit ||
        !aggregateTypes.contains(global.carrier()) ||
        !detail::validGlobalGeometry(global.sizeBytes(), global.alignmentBytes())) {
      return fault(LirVerificationFaultKind::CarrierMismatch, kFunctionLevel);
    }
    if (!detail::isSourceGlobalSymbol(global.symbol()) || symbols.contains(global.symbol())) {
      return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
    }
    if (sourceDefinitions.contains(global.definition())) {
      return fault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
    }
    sourceDefinitions.insert(global.definition());
    symbols.insert(global.symbol());
  }
  ZC_IF_SOME(initializationFault, detail::verifyModuleInitialization(module)) {
    return initializationFault;
  }

  return zc::none;
}

}  // namespace zomlang::compiler::lir
