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

#include "compiler/basic/crypto/sha256.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/type/semantic-type-data.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::lir::detail {

using type::semantic::PrimitiveKind;

zc::Maybe<zc::String> ModuleLowerer::sourceGlobalSymbol(DefId definition) const {
  if (metadata.identities == zc::none) return zc::none;
  const auto& identities = ZC_ASSERT_NONNULL(metadata.identities);
  auto found = identities.definition(definition);
  if (found == zc::none) return zc::none;
  const auto& entry = ZC_ASSERT_NONNULL(found);
  const auto encodedKey = entry.key().encode();
  if (encodedKey.size() != 32) return zc::none;
  zc::Vector<uint8_t> preimage;
  preimage.addAll("zom.global"_zc.asBytes());
  preimage.add(0x00);
  preimage.addAll(encodedKey.asPtr());
  auto digest = identity::sha256(preimage.asPtr());
  if (digest == zc::none) return zc::none;
  auto hex = zc::encodeHex(ZC_ASSERT_NONNULL(digest).bytes());
  if (hex.size() != 64) return zc::none;
  return zc::str("zom.global."_zc, hex.asPtr());
}

bool ModuleLowerer::globalFallbackEligible(const mir::MirGlobalDeclaration& global) {
  const auto carrierOpt = carrier(global.type);
  if (carrierOpt == zc::none) return false;
  const auto valueCarrier = ZC_ASSERT_NONNULL(carrierOpt);
  if (valueCarrier.kind() == ValueTypeKind::Integer || valueCarrier.kind() == ValueTypeKind::Unit) {
    return true;
  }
  ZC_IF_SOME(data, typeData(global.type)) {
    ZC_IF_SOME(primitive, data.primitiveKind()) {
      if (primitive == PrimitiveKind::Str) return true;
    }
  }
  if (valueCarrier.kind() != ValueTypeKind::Aggregate) return false;
  ZC_IF_SOME(successes, errorUnionSuccesses.find(global.type)) {
    if (successes.size() != 1) return false;
    const auto successCarrier = carrier(successes[0]);
    if (successCarrier == zc::none) return false;
    if (ZC_ASSERT_NONNULL(successCarrier).kind() == ValueTypeKind::Unit) return true;
    ZC_IF_SOME(data, typeData(successes[0])) {
      ZC_IF_SOME(primitive, data.primitiveKind()) { return primitive == PrimitiveKind::I32; }
    }
  }
  return false;
}

zc::Maybe<size_t> ModuleLowerer::selectGlobalFallback(
    zc::ArrayPtr<const mir::MirGlobalDeclaration> globals) {
  for (size_t index = 0; index < globals.size(); ++index) {
    if (globalFallbackEligible(globals[index])) return index;
  }
  return zc::none;
}

bool ModuleLowerer::buildSourceGlobals(zc::ArrayPtr<const mir::MirFunction> functions,
                                       zc::ArrayPtr<const InstanceBody> instances,
                                       zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations,
                                       bool& unsupported, zc::String& reason) {
  if (declarations.size() == 0) return true;
  zc::HashSet<DefId> addressTaken;
  const auto scan = [&](const mir::MirFunction& body) {
    for (const auto& block : body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() == mir::MirRvalueKind::GlobalAddr) {
          addressTaken.insert(rvalue.globalAddrValue().global);
        }
      }
    }
  };
  for (const auto& function : functions) scan(function);
  for (const auto& instance : instances) scan(instance.body);

  const auto fail = [&](bool isUnsupported, zc::String&& message) {
    unsupported = isUnsupported;
    reason = zc::mv(message);
    return false;
  };
  for (size_t index = 0; index < declarations.size(); ++index) {
    const auto& global = declarations[index];
    if (global.sourceOrdinal != index) {
      return fail(false, zc::str("module global source ordinals must be dense"));
    }
    if (!global.definition.isValid()) {
      return fail(false, zc::str("module global has no valid definition identity"));
    }
    if (sourceGlobals.find(global.definition) != zc::none) {
      return fail(false, zc::str("duplicate module global definition identity"));
    }
    const bool mutableBinding = global.mutability == type::semantic::Mutability::Mutable;
    const bool constantBinding = global.definitionKind == identity::DefinitionKind::Constant;
    const bool immutableLet = global.definitionKind == identity::DefinitionKind::Static;
    if (!constantBinding && !immutableLet) {
      return fail(true, zc::str("unsupported module binding kind"));
    }
    if (mutableBinding) {
      if (!immutableLet) {
        return fail(true, zc::str("mutable module bindings must be static declarations"));
      }
      if (global.linkage != mir::MirGlobalLinkage::Internal ||
          global.visibility != mir::MirGlobalVisibility::Module) {
        return fail(true, zc::str("exported mutable module bindings are not supported"));
      }
      if (!global.runtimeInitialized || global.runtimeOperations.size() < 2 ||
          global.runtimeRoot >= global.runtimeOperations.size() - 1 ||
          global.runtimeOperations[global.runtimeOperations.size() - 1].kind !=
              mir::MirRuntimeInitializerOpKind::GlobalStore ||
          global.runtimeOperations[global.runtimeOperations.size() - 1].definition !=
              global.definition ||
          global.runtimeOperations[global.runtimeOperations.size() - 1].operandA !=
              global.runtimeRoot) {
        return fail(false, zc::str("mutable module binding has no valid initialization action"));
      }
    } else if (global.runtimeInitialized) {
      return fail(false, zc::str("immutable module binding unexpectedly carries runtime actions"));
    }
    const auto carrierOpt = carrier(global.type);
    if (carrierOpt == zc::none) {
      return fail(true, zc::str("module binding type has no native carrier"));
    }
    const auto valueCarrier = ZC_ASSERT_NONNULL(carrierOpt);
    const auto layoutOpt = semanticLayout(global.type);
    if (layoutOpt == zc::none) {
      return fail(true, zc::str("module binding type has no verified native layout"));
    }
    const auto geometry = ZC_ASSERT_NONNULL(layoutOpt);
    const bool zeroSized = geometry.bytes == 0;
    const bool dynamicImage = mutableBinding && global.constantValue == zc::none;
    if (mutableBinding && zeroSized) {
      return fail(true, zc::str("zero-sized mutable module bindings are not supported"));
    }
    zc::Maybe<Operand> valueOpt;
    if (dynamicImage) {
      valueOpt = zeroConstant(valueCarrier);
    } else {
      if (global.constantValue == zc::none) {
        return fail(true, zc::str("module binding has no static storage image"));
      }
      valueOpt = constant(ZC_ASSERT_NONNULL(global.constantValue), global.type);
    }
    if (valueOpt == zc::none) {
      return fail(true, zc::str("module binding constant has no native representation"));
    }
    if (!zeroSized && ZC_ASSERT_NONNULL(valueOpt).constantCarrier() != valueCarrier) {
      return fail(false, zc::str("module binding constant carrier does not match its type"));
    }
    SourceGlobal info;
    info.definition = global.definition;
    info.type = global.type;
    info.carrier = valueCarrier;
    info.zeroSized = zeroSized;
    info.addressTaken = addressTaken.contains(global.definition);
    info.writable = mutableBinding;
    if (constantBinding) {
      info.addresslessConstant = true;
      sourceGlobals.insert(global.definition, zc::mv(info));
      continue;
    }
    const bool externalLinkage = global.linkage == mir::MirGlobalLinkage::External;
    const bool internalLinkage = global.linkage == mir::MirGlobalLinkage::Internal;
    if ((!externalLinkage && !internalLinkage) ||
        (externalLinkage ? global.visibility != mir::MirGlobalVisibility::External
                         : global.visibility != mir::MirGlobalVisibility::Module)) {
      return fail(false, zc::str("module binding linkage and visibility disagree"));
    }
    const auto linkage = externalLinkage ? GlobalLinkage::External : GlobalLinkage::Internal;
    const auto visibility = externalLinkage ? GlobalVisibility::External : GlobalVisibility::Module;
    auto symbolOpt = sourceGlobalSymbol(global.definition);
    if (symbolOpt == zc::none) {
      return fail(false, zc::str("missing or ambiguous module binding identity"));
    }
    auto symbol = zc::mv(ZC_ASSERT_NONNULL(symbolOpt));
    for (const auto& existing : this->globals) {
      if (existing.symbol() == symbol.asPtr()) {
        return fail(false, zc::str("duplicate module binding symbol"));
      }
    }
    if (zeroSized) {
      if (info.addressTaken) {
        const auto ordinal = static_cast<uint32_t>(globals.size() + 1);
        auto sentinel = integerOperand(integerType(IntegerBitWidth::Bit8), 0);
        this->globals.add(GlobalData(ordinal, zc::mv(sentinel), zc::mv(symbol),
                                     GlobalStorageClass::ReadOnly, 1, 1, global.type, linkage,
                                     visibility, global.definition, true));
        info.storageOrdinal = ordinal;
      }
      sourceGlobals.insert(global.definition, zc::mv(info));
      continue;
    }
    if (geometry.alignment == 0 || (geometry.alignment & (geometry.alignment - 1)) != 0 ||
        geometry.bytes % geometry.alignment != 0) {
      return fail(false, zc::str("module binding has an invalid natural layout"));
    }
    const auto ordinal = static_cast<uint32_t>(globals.size() + 1);
    auto value = zc::mv(ZC_ASSERT_NONNULL(valueOpt));
    const auto storageClass =
        mutableBinding ? GlobalStorageClass::Writable : GlobalStorageClass::ReadOnly;
    this->globals.add(GlobalData(ordinal, zc::mv(value), zc::mv(symbol), storageClass,
                                 geometry.bytes, geometry.alignment, global.type, linkage,
                                 visibility, global.definition, false));
    info.storageOrdinal = ordinal;
    if (dynamicImage) dynamicGlobals.add(index);
    sourceGlobals.insert(global.definition, zc::mv(info));
  }
  return true;
}

bool ModuleLowerer::buildExternalGlobals(zc::ArrayPtr<const mir::MirFunction> functions,
                                         zc::ArrayPtr<const InstanceBody> instances,
                                         bool& unsupported, zc::String& reason) {
  const auto fail = [&](bool isUnsupported, zc::String&& message) {
    unsupported = isUnsupported;
    reason = zc::mv(message);
    return false;
  };
  zc::Vector<DefId> referenced;
  const auto addReference = [&](DefId definition) {
    if (sourceGlobals.find(definition) != zc::none) return;
    for (const auto& existing : referenced) {
      if (existing == definition) return;
    }
    referenced.add(definition);
  };
  const auto scan = [&](const mir::MirFunction& body) {
    for (const auto& block : body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() == mir::MirRvalueKind::GlobalLoad) {
          addReference(rvalue.globalLoadValue().global);
        } else if (rvalue.kind() == mir::MirRvalueKind::GlobalAddr) {
          addReference(rvalue.globalAddrValue().global);
        }
      }
    }
  };
  for (const auto& function : functions) scan(function);
  for (const auto& instance : instances) scan(instance.body);
  if (referenced.empty()) return true;
  if (metadata.identities == zc::none) {
    return fail(false, zc::str("imported module bindings have no identity authority"));
  }
  const auto& identities = ZC_ASSERT_NONNULL(metadata.identities);
  struct PendingExternal final {
    DefId definition;
    zc::Array<uint8_t> keyBytes;
  };
  zc::Vector<PendingExternal> pending(referenced.size());
  for (const auto definition : referenced) {
    auto entry = identities.definition(definition);
    ZC_IF_SOME(value, entry) { pending.add(PendingExternal{definition, value.key().encode()}); }
  }
  basic::stableSort(pending.asPtr(), [](const auto& left, const auto& right) {
    return left.keyBytes.asPtr() < right.keyBytes.asPtr();
  });
  const auto importedSignature =
      [&](DefId definition) -> zc::Maybe<const checker::signature::SemanticSignature*> {
    for (const auto& view : metadata.imports) {
      ZC_IF_SOME(found, view.lookupDefinition(definition)) { return &found; }
      ZC_IF_SOME(found, view.supportDefinition(definition)) { return &found; }
    }
    return zc::none;
  };
  for (const auto& candidate : pending) {
    const auto definition = candidate.definition;
    if (sourceGlobals.find(definition) != zc::none) continue;
    auto imported = importedSignature(definition);
    if (imported == zc::none) {
      return fail(false, zc::str("global reference has no declared or imported binding"));
    }
    const auto& signature = *ZC_ASSERT_NONNULL(imported);
    if (signature.definitionKind != identity::DefinitionKind::Static) {
      return fail(false, zc::str("global reference is not a storage-backed module let"));
    }
    const auto& payload = signature.payload.variant();
    if (!payload.is<checker::signature::ValueSignature>()) {
      return fail(false, zc::str("global reference has a non-value signature"));
    }
    const auto& value = payload.get<checker::signature::ValueSignature>();
    if (value.mutability != type::semantic::Mutability::Const) {
      return fail(true, zc::str("mutable module bindings are not supported"));
    }
    if (!value.type.isValid()) {
      return fail(false, zc::str("imported module binding type is invalid"));
    }
    auto carrierOpt = carrier(value.type);
    if (carrierOpt == zc::none) {
      return fail(true, zc::str("imported module binding type has no native carrier"));
    }
    const auto valueCarrier = ZC_ASSERT_NONNULL(carrierOpt);
    auto layoutOpt = semanticLayout(value.type);
    if (layoutOpt == zc::none) {
      return fail(true, zc::str("imported module binding type has no verified native layout"));
    }
    const auto geometry = ZC_ASSERT_NONNULL(layoutOpt);
    if (valueCarrier.kind() == ValueTypeKind::Unit || geometry.bytes == 0) {
      return fail(true, zc::str("zero-sized imported module bindings are not supported"));
    }
    if (geometry.alignment == 0 || (geometry.alignment & (geometry.alignment - 1)) != 0 ||
        geometry.bytes % geometry.alignment != 0) {
      return fail(false, zc::str("imported module binding has an invalid natural layout"));
    }
    auto symbolOpt = sourceGlobalSymbol(definition);
    if (symbolOpt == zc::none) {
      return fail(false, zc::str("missing or ambiguous imported module binding identity"));
    }
    auto symbol = zc::mv(ZC_ASSERT_NONNULL(symbolOpt));
    for (const auto& existing : globals) {
      if (existing.symbol() == symbol.asPtr()) {
        return fail(false, zc::str("imported module binding symbol duplicates a local global"));
      }
    }
    for (const auto& existing : externalGlobals) {
      if (existing.symbol() == symbol.asPtr() || existing.definition() == definition) {
        return fail(false, zc::str("duplicate external module binding symbol or definition"));
      }
    }
    const auto ordinal = static_cast<uint32_t>(externalGlobals.size() + 1);
    SourceGlobal info;
    info.definition = definition;
    info.type = value.type;
    info.carrier = valueCarrier;
    info.storageOrdinal = ordinal;
    info.external = true;
    externalGlobals.add(ExternalGlobal(ordinal, zc::mv(symbol), valueCarrier, geometry.bytes,
                                       geometry.alignment, value.type, definition));
    sourceGlobals.insert(definition, zc::mv(info));
  }
  return true;
}

zc::OneOf<Function, UnsupportedFeature, InvalidMir> ModuleLowerer::buildGlobalFallback(
    const mir::MirGlobalDeclaration& global) {
  auto found = sourceGlobals.find(global.definition);
  if (found == zc::none) {
    return InvalidMir{zc::str("missing source global facts for process fallback")};
  }
  const auto& info = ZC_ASSERT_NONNULL(found);
  const auto valueCarrier = info.carrier;
  const auto status = integerType(IntegerBitWidth::Bit32);
  const auto bodyId = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(1));
  zc::Maybe<PrimitiveKind> primitiveKind;
  ZC_IF_SOME(data, typeData(global.type)) { primitiveKind = data.primitiveKind(); }
  const bool isString =
      primitiveKind != zc::none && ZC_ASSERT_NONNULL(primitiveKind) == PrimitiveKind::Str;
  const bool isUnit = valueCarrier.kind() == ValueTypeKind::Unit;
  const bool isInteger = valueCarrier.kind() == ValueTypeKind::Integer;

  if (isInteger) {
    zc::Vector<Local> locals;
    zc::Vector<BasicBlock> blocks;
    if (info.addresslessConstant) {
      auto valueOpt = constant(ZC_ASSERT_NONNULL(global.constantValue), global.type);
      if (valueOpt == zc::none) {
        return UnsupportedFeature{zc::str("module fallback constant has no native representation")};
      }
      auto& value = ZC_ASSERT_NONNULL(valueOpt);
      if (!value.isConstant() || value.isAggregateConstant() || value.isFloatConstant() ||
          value.isStringConstant() || value.isNullPointerConstant() ||
          value.constantCarrier() != valueCarrier) {
        return InvalidMir{zc::str("module fallback integer constant has an invalid carrier")};
      }
      blocks.add(BasicBlock(bodyId, Terminator::returnInteger(value.constantValue())));
    } else {
      if (info.storageOrdinal == 0) {
        return InvalidMir{zc::str("module fallback binding has no read-only storage")};
      }
      locals.add(Local(1, valueCarrier));
      zc::Vector<Statement> statements;
      statements.add(Statement::globalLoad(1, info.storageOrdinal));
      blocks.add(BasicBlock(bodyId, zc::mv(statements), Terminator::returnLocal(1)));
    }
    return Function(global.definition, zc::str("zom.module_init"), valueCarrier,
                    zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks));
  }

  if (isString) {
    const auto pointer = ValueType::pointer(0);
    if (valueCarrier != pointer) {
      return InvalidMir{zc::str("string fallback does not have a pointer carrier")};
    }
    zc::Vector<Local> locals;
    locals.add(Local(1, pointer));
    zc::Vector<Statement> statements;
    if (info.addresslessConstant) {
      auto valueOpt = constant(ZC_ASSERT_NONNULL(global.constantValue), global.type);
      if (valueOpt == zc::none) {
        return UnsupportedFeature{zc::str("module fallback constant has no native representation")};
      }
      auto& value = ZC_ASSERT_NONNULL(valueOpt);
      if (!value.isConstant() || value.constantCarrier() != pointer) {
        return InvalidMir{zc::str("string fallback constant has an invalid carrier")};
      }
      statements.add(Statement::assign(1, zc::mv(value)));
    } else {
      if (info.storageOrdinal == 0) {
        return InvalidMir{zc::str("module fallback binding has no read-only storage")};
      }
      statements.add(Statement::globalLoad(1, info.storageOrdinal));
    }
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(bodyId, zc::mv(statements),
                   Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0)))));
    return Function(global.definition, zc::str("zom.module_init"), status, zc::Vector<Local>(),
                    zc::mv(locals), zc::mv(blocks));
  }

  if (isUnit) {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(
        bodyId, Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0)))));
    return Function(global.definition, zc::str("zom.module_init"), status, zc::Vector<Local>(),
                    zc::Vector<Local>(), zc::mv(blocks));
  }

  ZC_IF_SOME(successes, errorUnionSuccesses.find(global.type)) {
    if (successes.size() != 1) {
      return UnsupportedFeature{zc::str("raising module fallback role is ambiguous")};
    }
    const auto successType = successes[0];
    const auto successCarrier = carrier(successType);
    if (successCarrier == zc::none) {
      return UnsupportedFeature{zc::str("raising module fallback success has no carrier")};
    }
    const bool successUnit = ZC_ASSERT_NONNULL(successCarrier).kind() == ValueTypeKind::Unit;
    bool successI32 = false;
    ZC_IF_SOME(data, typeData(successType)) {
      ZC_IF_SOME(primitive, data.primitiveKind()) { successI32 = primitive == PrimitiveKind::I32; }
    }
    if (!successUnit && !successI32) {
      return UnsupportedFeature{
          zc::str("raising module fallback success type is not i32 or zero-sized")};
    }
    if (valueCarrier.kind() != ValueTypeKind::Aggregate) {
      return InvalidMir{zc::str("raising module fallback has no aggregate carrier")};
    }
    zc::Vector<Local> locals;
    zc::Vector<Statement> probe;
    locals.add(Local(1, valueCarrier));
    if (info.addresslessConstant) {
      auto valueOpt = constant(ZC_ASSERT_NONNULL(global.constantValue), global.type);
      if (valueOpt == zc::none) {
        return UnsupportedFeature{zc::str("module fallback constant has no native representation")};
      }
      auto& value = ZC_ASSERT_NONNULL(valueOpt);
      if (!value.isConstant() || !value.isAggregateConstant() ||
          value.constantCarrier() != valueCarrier) {
        return InvalidMir{zc::str("raising fallback constant has an invalid carrier")};
      }
      probe.add(Statement::assign(1, zc::mv(value)));
    } else {
      if (info.storageOrdinal == 0) {
        return InvalidMir{zc::str("module fallback binding has no read-only storage")};
      }
      probe.add(Statement::globalLoad(1, info.storageOrdinal));
    }
    const auto boolean = integerType(IntegerBitWidth::Bit1);
    locals.add(Local(2, status));
    probe.add(Statement::extractField(2, 1, 0));
    locals.add(Local(3, boolean));
    probe.add(
        Statement::compare(3, ComparisonOp::Eq, Operand::localUse(2), integerOperand(status, 0)));
    const auto successBlock = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(2));
    const auto errorBlock = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(3));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(bodyId, zc::mv(probe), Terminator::condBranch(3, successBlock, errorBlock)));
    if (successI32) {
      const auto payloadIndex = errorUnionPayloadIndex(global.type, successType, 0);
      if (payloadIndex == zc::none || ZC_ASSERT_NONNULL(payloadIndex) == kZeroSizedFieldIndex) {
        return InvalidMir{zc::str("raising fallback has no integer success payload field")};
      }
      locals.add(Local(4, status));
      zc::Vector<Statement> payload;
      payload.add(Statement::extractField(4, 1, ZC_ASSERT_NONNULL(payloadIndex)));
      blocks.add(BasicBlock(successBlock, zc::mv(payload), Terminator::returnLocal(4)));
    } else {
      blocks.add(BasicBlock(successBlock, Terminator::returnInteger(ZC_ASSERT_NONNULL(
                                              IntegerConstant::from(status, 0)))));
    }
    blocks.add(BasicBlock(errorBlock, Terminator::returnInteger(
                                          ZC_ASSERT_NONNULL(IntegerConstant::from(status, 1)))));
    return Function(global.definition, zc::str("zom.module_init"), status, zc::Vector<Local>(),
                    zc::mv(locals), zc::mv(blocks));
  }
  return UnsupportedFeature{zc::str("module fallback type is not status-eligible")};
}

}  // namespace zomlang::compiler::lir::detail
