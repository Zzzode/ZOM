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

#include "compiler/lir/verify/lir-module-initialization-verifier.h"

#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::lir::detail {
namespace {

constexpr uint32_t kFunctionLevel = 0;

LirVerificationFinding moduleFault(LirVerificationFaultKind kind, uint32_t functionIndex,
                                   uint32_t blockOrdinal = kFunctionLevel,
                                   uint32_t statementIndex = kFunctionLevel) noexcept {
  return LirVerificationFinding{kind, functionIndex, blockOrdinal, statementIndex};
}

const ValueType* declaredSlotCarrier(const Function& function, uint32_t ordinal) noexcept {
  if (ordinal == 0) return nullptr;
  const auto parameters = function.parameters();
  if (ordinal <= parameters.size()) return &parameters[ordinal - 1].carrier();
  const auto locals = function.locals();
  const size_t localIndex = ordinal - parameters.size() - 1;
  return localIndex < locals.size() ? &locals[localIndex].carrier() : nullptr;
}

LirVerificationFinding functionFault(const Function& function, LirVerificationFaultKind kind,
                                     uint32_t functionIndex, uint32_t blockOrdinal,
                                     uint32_t statementIndex) noexcept {
  return LirVerificationFinding{
      kind,           functionIndex,       blockOrdinal,
      statementIndex, function.instance(), function.instanceIdentityFrame()};
}

}  // namespace

bool isModuleInitializerSymbolName(zc::StringPtr name) noexcept {
  constexpr auto prefix = "zom.module.init."_zc;
  if (!name.startsWith(prefix) || name.size() != prefix.size() + 64) return false;
  for (size_t index = prefix.size(); index < name.size(); ++index) {
    const char character = name[index];
    const bool digit = character >= '0' && character <= '9';
    const bool lower = character >= 'a' && character <= 'f';
    if (!digit && !lower) return false;
  }
  return true;
}

bool validGlobalGeometry(uint32_t sizeBytes, uint32_t alignmentBytes) noexcept {
  constexpr uint32_t kMaxSupportedAlignment = 1u << 20;
  if (sizeBytes == 0 || alignmentBytes == 0 || alignmentBytes > kMaxSupportedAlignment ||
      (alignmentBytes & (alignmentBytes - 1)) != 0) {
    return false;
  }
  return sizeBytes % alignmentBytes == 0;
}

bool isSourceGlobalSymbol(zc::StringPtr name) noexcept {
  constexpr auto prefix = "zom.global."_zc;
  if (!name.startsWith(prefix) || name.size() != prefix.size() + 64) return false;
  for (size_t index = prefix.size(); index < name.size(); ++index) {
    const char character = name[index];
    const bool digit = character >= '0' && character <= '9';
    const bool lower = character >= 'a' && character <= 'f';
    if (!digit && !lower) return false;
  }
  return true;
}

zc::Maybe<LirVerificationFinding> verifyModuleInitializerExternalSymbol(
    const ExternalSymbol& declaration, zc::HashSet<zc::StringPtr>& symbols) noexcept {
  const auto symbol = declaration.symbol();
  const auto i32 = ZC_ASSERT_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  if (!isModuleInitializerSymbolName(symbol) || declaration.returnCarrier() != i32 ||
      declaration.parameterCarriers().size() != 0 || declaration.isVariadic() ||
      declaration.returnInteger() != NarrowInteger::None ||
      declaration.argumentIntegers().size() != 0) {
    return moduleFault(LirVerificationFaultKind::ModuleInitializerSignatureMismatch,
                       kFunctionLevel);
  }
  if (symbols.contains(symbol)) {
    return moduleFault(LirVerificationFaultKind::EmptyOrDuplicateSymbol, kFunctionLevel);
  }
  symbols.insert(symbol);
  return zc::none;
}

zc::Maybe<LirVerificationFinding> verifyGlobalStoreStatement(
    const Function& function, const Statement& statement, zc::ArrayPtr<const GlobalData> globals,
    uint32_t functionIndex, uint32_t blockOrdinal, uint32_t statementIndex) noexcept {
  if (statement.destinationOrdinal() != 0 || statement.globalOrdinal() == 0 ||
      statement.globalOrdinal() > static_cast<uint32_t>(globals.size())) {
    return functionFault(function, LirVerificationFaultKind::GlobalOrdinalOutOfRange, functionIndex,
                         blockOrdinal, statementIndex);
  }
  if (!isModuleInitializerSymbolName(function.symbolName())) {
    return functionFault(function, LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                         functionIndex, blockOrdinal, statementIndex);
  }
  const auto& global = globals[statement.globalOrdinal() - 1];
  if (!global.isSourceBinding() || global.isZeroSizedSentinel() ||
      global.storageClass() != GlobalStorageClass::Writable || !global.value().isConstant()) {
    return functionFault(function, LirVerificationFaultKind::CarrierMismatch, functionIndex,
                         blockOrdinal, statementIndex);
  }
  const Operand& value = statement.value();
  const ValueType* valueCarrier = nullptr;
  if (value.isConstant()) {
    valueCarrier = &value.constantCarrier();
  } else {
    if (declaredSlotCarrier(function, value.localOrdinal()) == nullptr) {
      return functionFault(function, LirVerificationFaultKind::UndeclaredLocalSlot, functionIndex,
                           blockOrdinal, statementIndex);
    }
    valueCarrier = declaredSlotCarrier(function, value.localOrdinal());
  }
  if (valueCarrier == nullptr || *valueCarrier != global.value().constantCarrier()) {
    return functionFault(function, LirVerificationFaultKind::CarrierMismatch, functionIndex,
                         blockOrdinal, statementIndex);
  }
  return zc::none;
}

zc::Maybe<LirVerificationFinding> verifyModuleInitialization(const Module& module) noexcept {
  const auto functions = module.functions();
  const auto externalSymbols = module.externalSymbols();
  const auto& info = module.moduleInitialization();
  const auto i32 = ZC_ASSERT_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  const auto pointer = ValueType::pointer(0);
  zc::Maybe<uint32_t> definedIndex;
  zc::Maybe<uint32_t> coordinatorIndex;
  for (uint32_t index = 0; index < functions.size(); ++index) {
    const auto& function = functions[index];
    const auto name = function.symbolName();
    if (isModuleInitializerSymbolName(name)) {
      if (function.returnCarrier() != i32 || function.parameters().size() != 0) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerSignatureMismatch, index);
      }
      if (function.linkage() != FunctionLinkage::External ||
          function.visibility() != FunctionVisibility::Hidden) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerLinkageMismatch, index);
      }
      if (definedIndex != zc::none) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                           kFunctionLevel);
      }
      definedIndex = index;
    } else if (function.visibility() == FunctionVisibility::Hidden) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerLinkageMismatch, index);
    }
    if (name == "zom.module_init"_zc) {
      if (coordinatorIndex != zc::none) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                           kFunctionLevel);
      }
      coordinatorIndex = index;
    }
  }
  if (!info.definesModuleInit) {
    if (info.moduleInitSymbol.size() != 0 || definedIndex != zc::none) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                         kFunctionLevel);
    }
  } else {
    if (!isModuleInitializerSymbolName(info.moduleInitSymbol.asPtr()) || definedIndex == zc::none ||
        functions[ZC_ASSERT_NONNULL(definedIndex)].symbolName() != info.moduleInitSymbol.asPtr()) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                         kFunctionLevel);
    }
  }
  if (!info.emitsCoordinator) {
    if (info.coordinatorOrder.size() != 0) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                         kFunctionLevel);
    }
  } else {
    if (info.coordinatorOrder.size() == 0 || coordinatorIndex == zc::none) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                         kFunctionLevel);
    }
    const uint32_t coordinator = ZC_ASSERT_NONNULL(coordinatorIndex);
    const auto& function = functions[coordinator];
    if (function.returnCarrier().kind() != ValueTypeKind::Integer) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerSignatureMismatch, coordinator);
    }
    const auto parameters = function.parameters();
    if (parameters.size() != 0 &&
        !(parameters.size() == 3 && parameters[0].carrier() == i32 &&
          parameters[1].carrier() == pointer && parameters[2].carrier() == pointer)) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerSignatureMismatch, coordinator);
    }
    if (function.linkage() != FunctionLinkage::External ||
        function.visibility() != FunctionVisibility::Default) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerLinkageMismatch, coordinator);
    }
    zc::HashSet<zc::StringPtr> targetSymbols;
    bool localTargetSeen = false;
    for (const auto& symbol : info.coordinatorOrder) {
      if (!isModuleInitializerSymbolName(symbol.asPtr()) ||
          targetSymbols.contains(symbol.asPtr())) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                           kFunctionLevel);
      }
      targetSymbols.insert(symbol.asPtr());
      const bool local = info.definesModuleInit && symbol.asPtr() == info.moduleInitSymbol.asPtr();
      if (local) {
        if (localTargetSeen) {
          return moduleFault(LirVerificationFaultKind::ModuleInitializerDuplicateCall,
                             kFunctionLevel);
        }
        localTargetSeen = true;
        continue;
      }
      bool declared = false;
      for (const auto& symbolDeclaration : externalSymbols) {
        if (symbolDeclaration.kind() == ExternalSymbolKind::ModuleInitializer &&
            symbolDeclaration.symbol() == symbol.asPtr()) {
          declared = true;
          break;
        }
      }
      if (!declared) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                           kFunctionLevel);
      }
    }
    if (info.definesModuleInit && !localTargetSeen) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerMetadataMismatch,
                         kFunctionLevel);
    }
    const auto blocks = function.blocks();
    zc::Vector<bool> visited;
    visited.resize(blocks.size());
    for (auto& value : visited) value = false;
    zc::Vector<zc::StringPtr> initCalls;
    zc::HashSet<zc::StringPtr> seenCalls;
    bool entryCallSeen = false;
    bool terminated = false;
    uint32_t blockOrdinal = 1;
    while (true) {
      if (blockOrdinal == 0 || blockOrdinal > blocks.size()) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                           coordinator, blockOrdinal);
      }
      if (visited[blockOrdinal - 1]) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                           coordinator, blockOrdinal);
      }
      visited[blockOrdinal - 1] = true;
      const auto& block = blocks[blockOrdinal - 1];
      if (block.id().ordinal() != blockOrdinal || block.statements().size() != 0) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                           coordinator, blockOrdinal);
      }
      const auto& terminator = block.terminator();
      if (terminator.kind() == TerminatorKind::Call ||
          terminator.kind() == TerminatorKind::ExternCall) {
        zc::StringPtr symbol;
        bool isModuleInit = false;
        bool nonInitTraceHelper = false;
        if (terminator.kind() == TerminatorKind::Call) {
          const uint32_t callee = terminator.calleeIndex();
          if (callee >= functions.size() || callee == coordinator) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
          symbol = functions[callee].symbolName();
          isModuleInit = isModuleInitializerSymbolName(symbol);
        } else {
          const uint32_t ordinal = terminator.externSymbolOrdinal();
          if (ordinal == 0 || ordinal > externalSymbols.size()) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
          const auto& declaration = externalSymbols[ordinal - 1];
          symbol = declaration.symbol();
          isModuleInit = isModuleInitializerSymbolName(symbol);
          if (isModuleInit && declaration.kind() != ExternalSymbolKind::ModuleInitializer) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
          if (!isModuleInit) {
            if (declaration.kind() != ExternalSymbolKind::C) {
              return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                                 coordinator, blockOrdinal);
            }
            nonInitTraceHelper = true;
          }
        }
        if (nonInitTraceHelper) {
          blockOrdinal = terminator.callNormalTarget().ordinal();
          continue;
        }
        if (isModuleInit) {
          if (entryCallSeen) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
          if (seenCalls.contains(symbol)) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerDuplicateCall,
                               coordinator, blockOrdinal);
          }
          seenCalls.insert(symbol);
          const size_t position = initCalls.size();
          if (position >= info.coordinatorOrder.size() ||
              info.coordinatorOrder[position].asPtr() != symbol) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
          initCalls.add(symbol);
          const bool local = info.definesModuleInit && symbol == info.moduleInitSymbol.asPtr();
          if (local) {
            if (terminator.kind() != TerminatorKind::Call ||
                terminator.calleeIndex() != definedIndex) {
              return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                                 coordinator, blockOrdinal);
            }
          } else if (terminator.kind() != TerminatorKind::ExternCall ||
                     externalSymbols[terminator.externSymbolOrdinal() - 1].kind() !=
                         ExternalSymbolKind::ModuleInitializer) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
        } else {
          if (entryCallSeen || initCalls.size() != info.coordinatorOrder.size() ||
              terminator.kind() != TerminatorKind::Call ||
              functions[terminator.calleeIndex()].returnCarrier() != function.returnCarrier()) {
            return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                               coordinator, blockOrdinal);
          }
          entryCallSeen = true;
        }
        blockOrdinal = terminator.callNormalTarget().ordinal();
        continue;
      }
      if (initCalls.size() != info.coordinatorOrder.size()) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                           coordinator, blockOrdinal);
      }
      if (terminator.kind() == TerminatorKind::ReturnInteger) {
        if (entryCallSeen || terminator.returnIntegerValue().carrier() != i32 ||
            terminator.returnIntegerValue().bits() != 0) {
          return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                             coordinator, blockOrdinal);
        }
      } else if (terminator.kind() == TerminatorKind::ReturnLocal) {
        if (!entryCallSeen) {
          return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                             coordinator, blockOrdinal);
        }
      } else {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                           coordinator, blockOrdinal);
      }
      terminated = true;
      break;
    }
    if (!terminated) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch, coordinator);
    }
    for (const bool value : visited) {
      if (!value) {
        return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch,
                           coordinator);
      }
    }
    if (initCalls.size() != info.coordinatorOrder.size()) {
      return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch, coordinator);
    }
  }
  for (uint32_t index = 0; index < functions.size(); ++index) {
    if (info.emitsCoordinator && coordinatorIndex != zc::none &&
        index == ZC_ASSERT_NONNULL(coordinatorIndex)) {
      continue;
    }
    const auto& function = functions[index];
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() != StatementKind::FunctionSymbolAddr) continue;
        const uint32_t target = statement.functionSymbolOrdinal();
        if (target != 0 && target <= functions.size() &&
            isModuleInitializerSymbolName(functions[target - 1].symbolName())) {
          return moduleFault(LirVerificationFaultKind::ModuleInitializerCallOrderMismatch, index,
                             block.id().ordinal(), 0);
        }
      }
      const auto& terminator = block.terminator();
      if (terminator.kind() == TerminatorKind::Call) {
        const uint32_t callee = terminator.calleeIndex();
        if (callee < functions.size() &&
            (isModuleInitializerSymbolName(functions[callee].symbolName()) ||
             (info.emitsCoordinator && coordinatorIndex != zc::none &&
              callee == ZC_ASSERT_NONNULL(coordinatorIndex)))) {
          return moduleFault(LirVerificationFaultKind::ModuleInitializerDuplicateCall, index,
                             block.id().ordinal());
        }
      } else if (terminator.kind() == TerminatorKind::ExternCall) {
        const uint32_t ordinal = terminator.externSymbolOrdinal();
        if (ordinal != 0 && ordinal <= externalSymbols.size() &&
            externalSymbols[ordinal - 1].kind() == ExternalSymbolKind::ModuleInitializer) {
          return moduleFault(LirVerificationFaultKind::ModuleInitializerDuplicateCall, index,
                             block.id().ordinal());
        }
      }
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::lir::detail
