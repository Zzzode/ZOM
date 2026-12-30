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
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/closed-interface-hierarchy.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CanonicalConstValueTag;
using checker::signature::CanonicalInteger;
using type::semantic::PrimitiveKind;

zc::Maybe<uint64_t> integerBits(const CanonicalInteger& integer, ValueType carrier) {
  if (carrier.kind() != ValueTypeKind::Integer || integer.magnitude.size() > sizeof(uint64_t)) {
    return zc::none;
  }
  uint64_t value = 0;
  for (const auto byte : integer.magnitude.asPtr()) { value = (value << 8) | byte; }
  const auto width = static_cast<unsigned>(carrier.integerWidth());
  const uint64_t mask = width == 64 ? UINT64_MAX : (uint64_t{1} << width) - 1;
  if (integer.sign == checker::signature::IntegerSign::Negative) {
    if (value == 0 || value > (uint64_t{1} << (width - 1))) { return zc::none; }
    return (uint64_t{0} - value) & mask;
  }
  if (value > mask) { return zc::none; }
  return value;
}

zc::Maybe<Operand> scalarConstant(const CanonicalConstValue& constant, ValueType carrier) {
  switch (constant.tag()) {
    case CanonicalConstValueTag::Integer:
      ZC_IF_SOME(bits, integerBits(ZC_ASSERT_NONNULL(constant.integerValue()), carrier)) {
        return integerOperand(carrier, bits);
      }
      break;
    case CanonicalConstValueTag::Bool:
      if (carrier == integerType(IntegerBitWidth::Bit1)) {
        return integerOperand(carrier, ZC_ASSERT_NONNULL(constant.booleanValue()) ? 1 : 0);
      }
      break;
    case CanonicalConstValueTag::Char:
      if (carrier == integerType(IntegerBitWidth::Bit32)) {
        return integerOperand(carrier, ZC_ASSERT_NONNULL(constant.characterValue()));
      }
      break;
    case CanonicalConstValueTag::Float: {
      const auto value = ZC_ASSERT_NONNULL(constant.floatValue());
      if (carrier.kind() == ValueTypeKind::Float &&
          (carrier.floatFormat() == FloatFormat::Binary32) ==
              (value.width == checker::signature::CanonicalFloatWidth::Bits32)) {
        return Operand::constant(ZC_ASSERT_NONNULL(FloatConstant::from(carrier, value.bits)));
      }
      break;
    }
    case CanonicalConstValueTag::Null:
      ZC_IF_SOME(pointer, NullPointerConstant::from(carrier)) { return Operand::constant(pointer); }
      break;
    default:
      break;
  }
  return zc::none;
}

uint32_t alignTo(uint32_t offset, uint32_t alignment) {
  return (offset + alignment - 1) & ~(alignment - 1);
}

PrincipalKey principalKey(const checker::signature::InterfaceInstantiation& instance) {
  return {instance.interface, instance.arguments.asPtr()};
}

}  // namespace

PrincipalKey principalKey(const type::semantic::ExistentialTypeData& existential) {
  return {existential.principal.definition, existential.principal.arguments.asPtr()};
}

ModuleLowerer::ModuleLowerer(const type::SemanticTypeStore& types, LoweringMetadata metadata,
                             uint32_t pointerBytes)
    : types(types), metadata(metadata), pointerBytes(pointerBytes) {
  const auto index = [&](const SemanticSignature& signature) {
    signatures.findOrCreate(signature.definition, [&]() {
      return decltype(signatures)::Entry{signature.definition, signature};
    });
  };
  for (const auto& module : metadata.signatures) {
    for (const auto& signature : module.signatures()) { index(signature); }
  }
  for (const auto& view : metadata.imports) {
    for (const auto& module : view.modules()) {
      for (const auto& signature : module.lookupDefinitions()) { index(signature); }
      for (const auto& signature : module.supportDefinitions()) { index(signature); }
    }
  }
}

zc::Maybe<uint32_t> ModuleLowerer::callable(DefId id) const {
  ZC_IF_SOME(found, sourceIndices.find(id)) { return found; }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::callable(const mir::MirCallableIdentity& id) const {
  if (id.kind() == mir::MirCallableIdentityKind::Source) { return callable(id.sourceValue()); }
  if (id.kind() != mir::MirCallableIdentityKind::Instance) return zc::none;
  ZC_IF_SOME(found, instanceIndices.find(id.instanceValue())) { return found; }
  return zc::none;
}

uint32_t ModuleLowerer::addGlobal(Operand&& value, GlobalStorageClass storageClass,
                                  uint32_t sizeBytes, uint32_t alignmentBytes,
                                  SemanticTypeId sourceType) {
  if (sizeBytes == 0) sizeBytes = 1;
  if (alignmentBytes == 0) alignmentBytes = 1;
  const auto ordinal = static_cast<uint32_t>(globals.size() + 1);
  globals.add(GlobalData(ordinal, zc::mv(value), zc::str("zom.internal.global.", ordinal),
                         storageClass, sizeBytes, alignmentBytes, sourceType));
  return ordinal;
}

zc::Maybe<const SourceGlobal&> ModuleLowerer::sourceGlobal(DefId definition) const {
  ZC_IF_SOME(found, sourceGlobals.find(definition)) { return found; }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::declareCFunction(DefId definition) {
  using checker::signature::CallableSignature;
  const auto declaration = signature(definition);
  if (metadata.identities == zc::none || declaration == zc::none) return zc::none;
  const auto identity = ZC_ASSERT_NONNULL(metadata.identities).definition(definition);
  const auto callable =
      ZC_ASSERT_NONNULL(declaration).payload.variant().tryGet<CallableSignature>();
  if (identity == zc::none || callable == zc::none) return zc::none;
  const auto& contract = ZC_ASSERT_NONNULL(callable);
  if (contract.abi != checker::signature::ExternAbi::Cdecl || contract.raises != zc::none ||
      contract.receiver != zc::none || !contract.genericParameters.empty())
    return zc::none;
  const auto name = ZC_ASSERT_NONNULL(identity).record().name();
  if (containsFatPointer(contract.success) || containsReferenceType(contract.success))
    return zc::none;
  const auto result = carrier(contract.success);
  if (result == zc::none) return zc::none;
  const auto narrow = [&](SemanticTypeId type) {
    ZC_IF_SOME(data, typeData(type)) {
      ZC_IF_SOME(primitive, data.primitiveKind()) {
        if (primitive == PrimitiveKind::I8 || primitive == PrimitiveKind::I16)
          return NarrowInteger::Signed;
        if (primitive == PrimitiveKind::U8 || primitive == PrimitiveKind::U16)
          return NarrowInteger::Unsigned;
      }
    }
    return NarrowInteger::None;
  };
  const auto resultInteger = narrow(contract.success);
  zc::Vector<NarrowInteger> integers(contract.parameters.size());
  zc::Vector<ValueType> parameters(contract.parameters.size());
  for (const auto& parameter : contract.parameters) {
    if (containsFatPointer(parameter.type) || containsReferenceType(parameter.type))
      return zc::none;
    const auto type = carrier(parameter.type);
    if (type == zc::none || ZC_ASSERT_NONNULL(type).kind() == ValueTypeKind::Unit) return zc::none;
    parameters.add(ZC_ASSERT_NONNULL(type));
    integers.add(narrow(parameter.type));
  }
  for (size_t index = 0; index < externalSymbols.size(); ++index) {
    const auto& symbol = externalSymbols[index];
    if (symbol.symbol() != name) continue;
    if (symbol.kind() != ExternalSymbolKind::C || symbol.returnCarrier() != result ||
        symbol.parameterCarriers() != parameters.asPtr() ||
        symbol.returnInteger() != resultInteger || symbol.argumentIntegers() != integers.asPtr())
      return zc::none;
    return static_cast<uint32_t>(index + 1);
  }
  externalSymbols.add(ExternalSymbol(ExternalSymbolKind::C, zc::str(name),
                                     ZC_ASSERT_NONNULL(result), zc::mv(parameters), resultInteger,
                                     zc::mv(integers)));
  return static_cast<uint32_t>(externalSymbols.size());
}

uint32_t ModuleLowerer::declareTaskRuntimeSymbol(bool spawn) {
  auto& ordinal = spawn ? taskSpawnOrdinal : taskJoinOrdinal;
  if (ordinal != 0) return ordinal;
  const auto i64 = integerType(IntegerBitWidth::Bit64);
  zc::Vector<ValueType> parameters;
  if (spawn) parameters.add(ValueType::pointer(0));
  parameters.add(i64);
  externalSymbols.add(ExternalSymbol(ExternalSymbolKind::Runtime,
                                     zc::str(spawn ? "__zom_task_spawn" : "__zom_task_join"), i64,
                                     zc::mv(parameters)));
  ordinal = static_cast<uint32_t>(externalSymbols.size());
  return ordinal;
}

zc::Maybe<const type::semantic::TypeData&> ModuleLowerer::typeData(SemanticTypeId id) const {
  auto lookup = types.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  return lookup.get<type::SemanticTypeLookup>().data();
}

zc::Maybe<const type::semantic::ExistentialTypeData&> ModuleLowerer::existential(
    SemanticTypeId id) const {
  using type::semantic::ExistentialTypeData;
  ZC_IF_SOME(data, typeData(id)) {
    if (data.is<ExistentialTypeData>()) return data.get<ExistentialTypeData>();
  }
  return zc::none;
}

zc::Maybe<const SemanticSignature&> ModuleLowerer::signature(DefId id) const {
  ZC_IF_SOME(found, signatures.find(id)) { return found; }
  return zc::none;
}

zc::Maybe<ValueType> ModuleLowerer::pointerSizedInteger() const {
  return ValueType::integer(pointerBytes == 8 ? IntegerBitWidth::Bit64 : IntegerBitWidth::Bit32);
}

zc::Maybe<ValueType> ModuleLowerer::carrier(SemanticTypeId id) {
  ZC_IF_SOME(cached, carriers.find(id)) { return cached; }
  if (resolvingTypes.contains(id)) { return zc::none; }
  resolvingTypes.insert(id);
  auto result = carrierFor(id);
  resolvingTypes.erase(ZC_ASSERT_NONNULL(resolvingTypes.find(id)));
  ZC_IF_SOME(value, result) { carriers.insert(id, value); }
  return result;
}

zc::Maybe<ValueType> ModuleLowerer::aggregateCarrier(zc::ArrayPtr<const Field> fields,
                                                     bool tagged) {
  // Resolving one field can discover another recipe and grow its index.
  zc::Vector<Field> ordered(fields.size());
  for (const auto& field : fields) { ordered.add(field); }
  zc::Vector<AggregateField> members;
  if (tagged) { members.add(AggregateField(zc::str("tag"), integerType(IntegerBitWidth::Bit32))); }
  for (const auto& field : ordered) {
    auto type = carrier(field.type);
    if (type == zc::none) { return zc::none; }
    // Zero-sized fields occupy no storage and are omitted from the physical
    // layout; a tagged aggregate always keeps its discriminant field.
    if (ZC_ASSERT_NONNULL(type).kind() == ValueTypeKind::Unit) { continue; }
    members.add(AggregateField(zc::str("field", members.size()), ZC_ASSERT_NONNULL(type)));
  }
  if (members.empty()) { return ValueType::unit(); }
  return layouts.intern(zc::mv(members));
}

bool ModuleLowerer::declareRecipe(SemanticTypeId id,
                                  const type::semantic::NominalTypeData& nominal) {
  ZC_IF_SOME(declaration, signature(nominal.definition)) {
    using checker::signature::EnumVariantSignature;
    using checker::signature::NominalSignature;
    using checker::signature::ValueSignature;
    if (!declaration.payload.variant().is<NominalSignature>()) { return false; }
    const auto& payload = declaration.payload.variant().get<NominalSignature>();
    if (payload.genericParameters.size() != nominal.arguments.size()) { return false; }
    zc::Vector<type::semantic::TypeSubstitution> substitutions(payload.genericParameters.size());
    for (size_t index = 0; index < payload.genericParameters.size(); ++index) {
      substitutions.add(type::semantic::TypeSubstitution{
          payload.genericParameters[index].parameter.clone(), nominal.arguments[index]});
    }
    const auto specialize = [&](SemanticTypeId type) -> zc::Maybe<SemanticTypeId> {
      if (substitutions.empty()) return type;
      return type::semantic::findSubstitutedType(types, type, substitutions.asPtr());
    };
    LayoutRecipe recipe;
    if (declaration.definitionKind == identity::DefinitionKind::Enum) {
      recipe.tagged = true;
      for (const auto variantId : payload.variants) {
        const auto variant = signature(variantId);
        if (variant == zc::none ||
            !ZC_ASSERT_NONNULL(variant).payload.variant().is<EnumVariantSignature>()) {
          return false;
        }
        recipe.variants.add(variantId);
        const auto& branch =
            ZC_ASSERT_NONNULL(variant).payload.variant().get<EnumVariantSignature>();
        for (uint32_t index = 0; index < branch.payload.size(); ++index) {
          const auto type = specialize(branch.payload[index]);
          if (type == zc::none) return false;
          recipe.variantFields.add(Field{variantId, ZC_ASSERT_NONNULL(type), index});
          bool present = false;
          for (const auto& field : recipe.fields) {
            if (field.logicalIndex == index && field.type == type) { present = true; }
          }
          if (!present) { recipe.fields.add(Field{{}, ZC_ASSERT_NONNULL(type), index}); }
        }
      }
    } else {
      const auto declared =
          payload.declaredFields.empty() ? payload.fields.asPtr() : payload.declaredFields.asPtr();
      for (const auto field : declared) {
        const auto member = signature(field);
        if (member == zc::none ||
            !ZC_ASSERT_NONNULL(member).payload.variant().is<ValueSignature>()) {
          return false;
        }
        const auto fieldType =
            specialize(ZC_ASSERT_NONNULL(member).payload.variant().get<ValueSignature>().type);
        if (fieldType == zc::none) return false;
        recipe.fields.add(Field{field, ZC_ASSERT_NONNULL(fieldType)});
      }
    }
    recipes.upsert(id, zc::mv(recipe), [](LayoutRecipe& old, LayoutRecipe&& current) {
      if (current.tagged || !current.fields.empty()) { old = zc::mv(current); }
    });
    return true;
  }
  return false;
}

zc::Maybe<ValueType> ModuleLowerer::carrierFor(SemanticTypeId id) {
  if (taskTypes.contains(id)) { return integerType(IntegerBitWidth::Bit64); }
  const auto stored = typeData(id);
  if (stored == zc::none) { return zc::none; }
  const auto& data = ZC_ASSERT_NONNULL(stored);
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    switch (primitive) {
      case PrimitiveKind::Bool:
        return integerType(IntegerBitWidth::Bit1);
      case PrimitiveKind::I8:
      case PrimitiveKind::U8:
        return integerType(IntegerBitWidth::Bit8);
      case PrimitiveKind::I16:
      case PrimitiveKind::U16:
        return integerType(IntegerBitWidth::Bit16);
      case PrimitiveKind::I32:
      case PrimitiveKind::U32:
      case PrimitiveKind::Char:
        return integerType(IntegerBitWidth::Bit32);
      case PrimitiveKind::I64:
      case PrimitiveKind::U64:
        return integerType(IntegerBitWidth::Bit64);
      case PrimitiveKind::Isize:
      case PrimitiveKind::Usize:
        return pointerSizedInteger();
      case PrimitiveKind::F32:
        return ValueType::floating(FloatFormat::Binary32);
      case PrimitiveKind::F64:
        return ValueType::floating(FloatFormat::Binary64);
      case PrimitiveKind::Str:
      case PrimitiveKind::Null:
        return ValueType::pointer(0);
      case PrimitiveKind::Never:
      case PrimitiveKind::Unit:
        return ValueType::unit();
      case PrimitiveKind::Any:
        return zc::none;
    }
  }
  using namespace type::semantic;
  switch (data.tag()) {
    case TypeDataTag::Reference:
    case TypeDataTag::RawPointer:
    case TypeDataTag::Function:
      return ValueType::pointer(0);
    case TypeDataTag::Existential: {
      zc::Vector<AggregateField> fields;
      fields.add(AggregateField(zc::str("data"), ValueType::pointer(0)));
      fields.add(AggregateField(zc::str("vtable"), ValueType::pointer(0)));
      return layouts.intern(zc::mv(fields));
    }
    case TypeDataTag::Slice: {
      const auto element = carrier(data.get<SliceTypeData>().element);
      if (element == zc::none) { return zc::none; }
      const auto length = pointerSizedInteger();
      if (length == zc::none) { return zc::none; }
      zc::Vector<AggregateField> fields;
      fields.add(AggregateField(zc::str("data"), ValueType::pointer(0)));
      fields.add(AggregateField(zc::str("length"), ZC_ASSERT_NONNULL(length)));
      return layouts.intern(zc::mv(fields));
    }
    case TypeDataTag::Nominal:
      if (signature(data.get<NominalTypeData>().definition) != zc::none &&
          !declareRecipe(id, data.get<NominalTypeData>())) {
        return zc::none;
      }
      ZC_IF_SOME(recipe, recipes.find(id)) {
        if (!recipe.fields.empty()) {
          return aggregateCarrier(recipe.fields.asPtr(), recipe.tagged);
        }
        if (recipe.tagged) { return integerType(IntegerBitWidth::Bit32); }
        return ValueType::unit();
      }
      return zc::none;
    case TypeDataTag::Tuple: {
      zc::Vector<Field> fields;
      for (const auto type : data.get<TupleTypeData>().elements) { fields.add(Field{{}, type}); }
      return aggregateCarrier(fields.asPtr(), false);
    }
    case TypeDataTag::Object: {
      zc::Vector<Field> fields;
      for (const auto& field : data.get<ObjectTypeData>().fields) {
        if (field.presence != FieldPresence::Required) { return zc::none; }
        fields.add(Field{{}, field.type});
      }
      return aggregateCarrier(fields.asPtr(), false);
    }
    case TypeDataTag::FixedArray: {
      const auto& array = data.get<FixedArrayTypeData>();
      if (array.length == 0) { return ValueType::unit(); }
      auto element = carrier(array.element);
      if (element == zc::none) { return zc::none; }
      if (ZC_ASSERT_NONNULL(element).kind() == ValueTypeKind::Unit) { return ValueType::unit(); }
      if (array.length > kMaxNativeFixedArrayLength) { return zc::none; }
      zc::Vector<Field> fields;
      for (uint64_t i = 0; i < array.length; ++i) { fields.add(Field{{}, array.element}); }
      return aggregateCarrier(fields.asPtr(), false);
    }
    case TypeDataTag::Union:
      // A union value has no native carrier of its own. Error unions lower
      // through their canonical role; a bare type is usable only when exactly
      // one role was recorded for it in this module.
      ZC_IF_SOME(successes, errorUnionSuccesses.find(id)) {
        if (successes.size() == 1) { return errorUnionCarrierFor(id, successes[0]); }
      }
      break;
    default:
      break;
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::aggregateIndex(const mir::MirNominalAggregateRvalue& aggregate,
                                                  uint32_t elementIndex) {
  const auto& element = aggregate.elements[elementIndex];
  if (!isTagged(aggregate.type)) { return fieldIndex(aggregate.type, element.field); }
  // Enum constructions carry the variant identity on the tag and the enum
  // identity on each ordered payload element.
  if (elementIndex == 0) {
    const auto tag = discriminant(element.field);
    if (tag == zc::none || element.operand.kind() != mir::MirOperandKind::Constant) {
      return zc::none;
    }
    const auto actual = element.operand.constantValue().value.integerValue();
    if (actual == zc::none ||
        integerBits(ZC_ASSERT_NONNULL(actual), integerType(IntegerBitWidth::Bit32)) != tag) {
      return zc::none;
    }
    return 0u;
  }
  if (element.field != aggregate.definition) { return zc::none; }
  DefId variant;
  if (aggregate.elements.size() != 0 && aggregate.elements[0].field.isValid()) {
    variant = aggregate.elements[0].field;
  }
  return extractionIndex(aggregate.type, {}, elementIndex, operandType(element.operand), variant);
}

bool ModuleLowerer::isTagged(SemanticTypeId type) const {
  if (errorUnionSuccesses.find(type) != zc::none) { return true; }
  ZC_IF_SOME(recipe, recipes.find(type)) { return recipe.tagged; }
  return false;
}

MachineLayout ModuleLowerer::layout(ValueType carrier) const {
  switch (carrier.kind()) {
    case ValueTypeKind::Integer: {
      const uint32_t size = (static_cast<unsigned>(carrier.integerWidth()) + 7) / 8;
      return {size, size > pointerBytes ? pointerBytes : size};
    }
    case ValueTypeKind::Float: {
      const uint32_t size = carrier.floatFormat() == FloatFormat::Binary32 ? 4 : 8;
      return {size, size > pointerBytes ? pointerBytes : size};
    }
    case ValueTypeKind::Pointer:
      return {pointerBytes, pointerBytes};
    case ValueTypeKind::Unit:
      return {0, 1};
    case ValueTypeKind::Aggregate: {
      uint32_t size = 0;
      uint32_t alignment = 1;
      for (const auto& field : layouts.fields(carrier)) {
        const auto member = layout(field.type);
        size = alignTo(size, member.alignment) + member.bytes;
        if (member.alignment > alignment) { alignment = member.alignment; }
      }
      return {alignTo(size, alignment), alignment};
    }
  }
  ZC_UNREACHABLE;
}

uint32_t ModuleLowerer::fieldOffset(ValueType aggregate, uint32_t index) const {
  const auto fields = layouts.fields(aggregate);
  uint32_t offset = 0;
  for (uint32_t i = 0; i < index; ++i) {
    const auto member = layout(fields[i].type);
    offset = alignTo(offset, member.alignment) + member.bytes;
  }
  return alignTo(offset, layout(fields[index].type).alignment);
}

zc::Maybe<uint64_t> ModuleLowerer::discriminant(DefId variant) const {
  using checker::signature::EnumVariantSignature;
  ZC_IF_SOME(value, signature(variant)) {
    if (value.payload.variant().is<EnumVariantSignature>()) {
      return integerBits(value.payload.variant().get<EnumVariantSignature>().discriminant.value,
                         integerType(IntegerBitWidth::Bit32));
    }
  }
  return zc::none;
}

zc::Maybe<uint64_t> ModuleLowerer::switchBits(const CanonicalConstValue& value, SemanticTypeId type,
                                              ValueType scalarCarrier) {
  ZC_IF_SOME(enumeration, value.enumerationValue()) { return discriminant(enumeration.variant); }
  ZC_IF_SOME(scalar, scalarConstant(value, scalarCarrier)) {
    if (!scalar.isFloatConstant()) { return scalar.constantValue().bits(); }
  }
  // A payload enum's switch reads the tag rather than the aggregate carrier.
  ZC_IF_SOME(recipe, recipes.find(type)) {
    if (recipe.tagged) {
      ZC_IF_SOME(tag, scalarConstant(value, integerType(IntegerBitWidth::Bit32))) {
        return tag.constantValue().bits();
      }
    }
  }
  return zc::none;
}

zc::Maybe<Operand> ModuleLowerer::constant(const CanonicalConstValue& value, SemanticTypeId type) {
  const auto resolved = carrier(type);
  if (resolved == zc::none) { return zc::none; }
  const auto valueCarrier = ZC_ASSERT_NONNULL(resolved);
  if (value.tag() == CanonicalConstValueTag::Null) {
    // The canonical null is only a representable null value for the null
    // primitive or a raw pointer. Safe references and function pointers are
    // non-null carriers, so a null constant for them fails closed instead of
    // producing an invalid null pointer operand.
    bool allowed = false;
    ZC_IF_SOME(data, typeData(type)) {
      if (data.is<type::semantic::RawPointerTypeData>()) { allowed = true; }
      ZC_IF_SOME(primitive, data.primitiveKind()) {
        if (primitive == PrimitiveKind::Null) { allowed = true; }
      }
    }
    if (!allowed) { return zc::none; }
  }
  ZC_IF_SOME(data, typeData(type)) {
    using namespace type::semantic;
    if (data.is<NominalTypeData>() && valueCarrier.kind() != ValueTypeKind::Integer) {
      return nominalConstant(value, type);
    }
  }
  if (valueCarrier.kind() == ValueTypeKind::Unit) {
    if (value.tag() == CanonicalConstValueTag::Unit) {
      return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
    }
    ZC_IF_SOME(data, typeData(type)) {
      using namespace type::semantic;
      if (data.is<FixedArrayTypeData>()) {
        const auto& array = data.get<FixedArrayTypeData>();
        if (array.length != 0) {
          auto element = carrier(array.element);
          if (element == zc::none || ZC_ASSERT_NONNULL(element).kind() != ValueTypeKind::Unit) {
            return zc::none;
          }
        }
        ZC_IF_SOME(elements, value.elements()) {
          if (elements.size() == array.length) {
            return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
          }
        }
        return zc::none;
      }
      zc::Vector<SemanticTypeId> types;
      if (data.is<TupleTypeData>()) {
        for (const auto element : data.get<TupleTypeData>().elements) { types.add(element); }
      } else if (data.is<ObjectTypeData>()) {
        for (const auto& field : data.get<ObjectTypeData>().fields) { types.add(field.type); }
      } else {
        return zc::none;
      }
      ZC_IF_SOME(elements, value.elements()) {
        if (elements.size() != types.size()) { return zc::none; }
        for (size_t i = 0; i < types.size(); ++i) {
          if (constant(elements[i], types[i]) == zc::none) { return zc::none; }
        }
        return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
      }
    }
    return zc::none;
  }
  ZC_IF_SOME(bytes, value.stringValue()) {
    zc::Vector<uint8_t> owned(bytes.size());
    for (const auto byte : bytes) { owned.add(byte); }
    ZC_IF_SOME(string, StringConstant::from(valueCarrier, zc::mv(owned))) {
      return Operand::constant(zc::mv(string));
    }
    return zc::none;
  }
  if (valueCarrier.kind() == ValueTypeKind::Integer) {
    ZC_IF_SOME(enumeration, value.enumerationValue()) {
      ZC_IF_SOME(tag, discriminant(enumeration.variant)) {
        if (enumeration.payload.size() == 0) { return integerOperand(valueCarrier, tag); }
      }
      return zc::none;
    }
  }
  ZC_IF_SOME(scalar, scalarConstant(value, valueCarrier)) { return zc::mv(scalar); }
  if (valueCarrier.kind() != ValueTypeKind::Aggregate) { return zc::none; }

  zc::Vector<SemanticTypeId> types;
  ZC_IF_SOME(data, typeData(type)) {
    using namespace type::semantic;
    if (data.is<TupleTypeData>()) {
      for (const auto element : data.get<TupleTypeData>().elements) { types.add(element); }
    } else if (data.is<FixedArrayTypeData>()) {
      const auto& array = data.get<FixedArrayTypeData>();
      for (uint64_t i = 0; i < array.length; ++i) { types.add(array.element); }
    } else if (data.is<ObjectTypeData>()) {
      for (const auto& field : data.get<ObjectTypeData>().fields) { types.add(field.type); }
    }
  }
  ZC_IF_SOME(elements, value.elements()) {
    if (elements.size() != types.size()) { return zc::none; }
    zc::Vector<Operand> fields;
    for (size_t i = 0; i < types.size(); ++i) {
      auto field = constant(elements[i], types[i]);
      if (field == zc::none) { return zc::none; }
      auto member = carrier(types[i]);
      if (member == zc::none) { return zc::none; }
      if (ZC_ASSERT_NONNULL(member).kind() == ValueTypeKind::Unit) { continue; }
      fields.add(zc::mv(ZC_ASSERT_NONNULL(field)));
    }
    ZC_IF_SOME(aggregate, AggregateConstant::from(layouts, valueCarrier, zc::mv(fields))) {
      return Operand::constant(zc::mv(aggregate));
    }
  }
  return zc::none;
}

bool ModuleLowerer::recordAggregate(const mir::MirNominalAggregateRvalue& aggregate) {
  ZC_IF_SOME(declaration, signature(aggregate.definition)) {
    if (declaration.definitionKind == identity::DefinitionKind::Enum) { return true; }
  }
  auto& recipe = recipes.findOrCreate(
      aggregate.type, [&]() { return decltype(recipes)::Entry{aggregate.type, LayoutRecipe{}}; });
  for (const auto& element : aggregate.elements) {
    const auto type = operandType(element.operand);
    bool found = false;
    for (const auto& field : recipe.fields) {
      if (field.name != element.field) { continue; }
      if (field.type != type) { return false; }
      found = true;
      break;
    }
    if (!found) { recipe.fields.add(Field{element.field, type}); }
  }
  return true;
}

zc::Maybe<AggregateConstant> ModuleLowerer::aggregateConstant(
    const mir::MirNominalAggregateRvalue& value) {
  const auto aggregate = carrier(value.type);
  if (aggregate == zc::none || ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) {
    return zc::none;
  }
  const auto fieldTypes = layouts.fields(ZC_ASSERT_NONNULL(aggregate));
  const auto fieldCount = fieldTypes.size();
  zc::Vector<Operand> members;
  zc::Vector<zc::Maybe<Operand>> ordered;
  for (size_t i = 0; i < fieldCount; ++i) { ordered.add(zc::none); }
  for (uint32_t i = 0; i < value.elements.size(); ++i) {
    const auto& element = value.elements[i];
    if (element.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    const auto index = aggregateIndex(value, i);
    if (index == zc::none) { return zc::none; }
    if (ZC_ASSERT_NONNULL(index) == kZeroSizedFieldIndex) {
      const auto& operand = element.operand.constantValue();
      if (constant(operand.value, operand.type) == zc::none) { return zc::none; }
      continue;
    }
    if (ZC_ASSERT_NONNULL(index) >= ordered.size() ||
        ordered[ZC_ASSERT_NONNULL(index)] != zc::none) {
      return zc::none;
    }
    const auto& operand = element.operand.constantValue();
    ordered[ZC_ASSERT_NONNULL(index)] = constant(operand.value, operand.type);
  }
  // A tagged enum construction supplies only its active variant payload.
  // Physical slots reserved for other variants stay valid zero constants.
  const bool tagged = isTagged(value.type);
  for (size_t i = 0; i < ordered.size(); ++i) {
    if (ordered[i] == zc::none) {
      if (!tagged || i == 0) { return zc::none; }
      auto zero = zeroConstant(fieldTypes[i].type);
      if (zero == zc::none) { return zc::none; }
      ordered[i] = zc::mv(ZC_ASSERT_NONNULL(zero));
    }
    members.add(zc::mv(ZC_ASSERT_NONNULL(ordered[i])));
  }
  return AggregateConstant::from(layouts, ZC_ASSERT_NONNULL(aggregate), zc::mv(members));
}

bool ModuleLowerer::discoverTypes(const mir::MirFunction& body) {
  for (const auto& block : body.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
      const auto& value = statement.assignmentValue().value;
      switch (value.kind()) {
        case mir::MirRvalueKind::NominalAggregate:
          if (!recordAggregate(value.nominalAggregateValue())) { return false; }
          break;
        default:
          break;
      }
    }
    const auto& terminator = block.terminator;
    if (terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
      const auto id = terminator.taskSpawnValue().destination.resultType();
      if (!taskTypes.contains(id)) { taskTypes.insert(id); }
    } else if (terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
      const auto id = operandType(terminator.taskJoinValue().handle);
      if (!taskTypes.contains(id)) { taskTypes.insert(id); }
    }
  }
  return true;
}

bool ModuleLowerer::generic(const mir::MirFunction& body) const {
  ZC_IF_SOME(value, signature(body.owner)) {
    using checker::signature::CallableSignature;
    if (value.payload.variant().is<CallableSignature>() &&
        !value.payload.variant().get<CallableSignature>().genericParameters.empty()) {
      return true;
    }
  }
  auto isParameter = [&](SemanticTypeId id) {
    ZC_IF_SOME(data, typeData(id)) { return data.is<type::semantic::TypeParameterTypeData>(); }
    return false;
  };
  if (isParameter(body.resultType)) { return true; }
  for (const auto& local : body.locals) {
    if (local.kind != mir::MirLocalKind::Parameter) { break; }
    if (isParameter(local.type)) { return true; }
  }
  return false;
}

void ModuleLowerer::markReferenced(DefId id) {
  ZC_IF_SOME(index, callable(id)) { callables[index].referenced = true; }
}

void ModuleLowerer::markReferences() {
  for (const auto& drop : drops) {
    ZC_IF_SOME(deinitializer, drop.deinitializer) markReferenced(deinitializer);
  }
  zc::HashMap<PrincipalKey, zc::Vector<PrincipalKey>> upcastInputs;
  for (const auto& callable : callables) {
    for (const auto& block : callable.body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
        const auto& value = statement.assignmentValue().value;
        if (value.kind() == mir::MirRvalueKind::FunctionAddress) {
          markReferenced(value.functionAddressValue().function);
        } else if (value.kind() == mir::MirRvalueKind::Erase) {
          const auto& cast = value.eraseValue();
          const auto source = existential(cast.sourceType);
          const auto target = existential(cast.targetType);
          if (source == zc::none || target == zc::none) continue;
          const auto from = principalKey(ZC_ASSERT_NONNULL(source));
          const auto to = principalKey(ZC_ASSERT_NONNULL(target));
          if (from == to) continue;
          if (!upcastSources.contains(from)) upcastSources.insert(from);
          upcastInputs.findOrCreate(to, [&] { return decltype(upcastInputs)::Entry{to, {}}; })
              .add(from);
        }
      }
      const auto& terminator = block.terminator;
      switch (terminator.kind()) {
        case mir::MirTerminatorKind::Call: {
          const auto& callee = terminator.callValue().callee;
          if (callee.kind() == mir::MirCallableIdentityKind::Source &&
              callee.sourceValue() != callable.body.owner) {
            markReferenced(callee.sourceValue());
          }
          break;
        }
        case mir::MirTerminatorKind::TaskSpawn: {
          const auto& entry = terminator.taskSpawnValue().entry;
          ZC_IF_SOME(index, this->callable(entry)) {
            callables[index].referenced = true;
            callables[index].taskEntry = true;
          }
          break;
        }
        case mir::MirTerminatorKind::IndirectCall: {
          using namespace type::semantic;
          // Unwrap every reference layer (for example `&&dyn I`) via the
          // visited-bounded chain helper until the existential receiver.
          const auto terminalId =
              unwrapReferenceChain(operandType(terminator.indirectCallValue().receiver));
          if (terminalId != zc::none) {
            ZC_IF_SOME(terminal, typeData(ZC_ASSERT_NONNULL(terminalId))) {
              if (terminal.is<ExistentialTypeData>()) {
                const auto key = principalKey(terminal.get<ExistentialTypeData>());
                if (!dispatchInterfaces.contains(key)) dispatchInterfaces.insert(key);
              }
            }
          }
          break;
        }
        default:
          break;
      }
    }
  }

  // Every route to a dispatched principal must retain complete method tables.
  if (upcastInputs.size() == 0) return;
  zc::Vector<PrincipalKey> pending;
  for (const auto key : dispatchInterfaces) pending.add(key);
  while (!pending.empty()) {
    const auto target = pending.back();
    pending.removeLast();
    ZC_IF_SOME(inputs, upcastInputs.find(target)) {
      for (const auto source : inputs) {
        if (dispatchInterfaces.contains(source)) continue;
        dispatchInterfaces.insert(source);
        pending.add(source);
      }
    }
  }
}

uint32_t ModuleLowerer::entryParameterCount(const Callable& callable) const {
  uint32_t count = 0;
  for (const auto& local : callable.body.locals) {
    if (local.kind != mir::MirLocalKind::Parameter) { break; }
    ++count;
  }
  return count;
}

bool ModuleLowerer::isMainArgumentEntry(const Callable& callable) const {
  if (entryParameterCount(callable) != 3) { return false; }
  const auto primitive = [&](SemanticTypeId id) -> zc::Maybe<PrimitiveKind> {
    ZC_IF_SOME(data, typeData(id)) { return data.primitiveKind(); }
    return zc::none;
  };
  const auto argc = primitive(callable.body.locals[0].type);
  if (argc == zc::none || ZC_ASSERT_NONNULL(argc) != PrimitiveKind::I32) { return false; }
  const auto constPointerTo = [&](SemanticTypeId id) -> zc::Maybe<SemanticTypeId> {
    using namespace type::semantic;
    ZC_IF_SOME(data, typeData(id)) {
      if (!data.is<RawPointerTypeData>()) { return zc::none; }
      const auto& pointer = data.get<RawPointerTypeData>();
      if (pointer.mutability != Mutability::Const) { return zc::none; }
      return pointer.pointee;
    }
    return zc::none;
  };
  const auto isBytePointer = [&](SemanticTypeId id) {
    const auto inner = constPointerTo(id);
    if (inner == zc::none) { return false; }
    const auto byte = constPointerTo(ZC_ASSERT_NONNULL(inner));
    if (byte == zc::none) { return false; }
    const auto kind = primitive(ZC_ASSERT_NONNULL(byte));
    return kind != zc::none && ZC_ASSERT_NONNULL(kind) == PrimitiveKind::U8;
  };
  return isBytePointer(callable.body.locals[1].type) && isBytePointer(callable.body.locals[2].type);
}

ModuleLowerer::EntrySelection ModuleLowerer::selectEntry() {
  EntrySelection selection;
  for (uint32_t i = 0; i < callables.size(); ++i) {
    const auto& candidate = callables[i];
    if (candidate.instance != zc::none) { continue; }
    const bool isFunction =
        candidate.body.sourceDefinitionKind == identity::DefinitionKind::Function;
    zc::StringPtr name = ""_zc;
    if (isFunction) {
      ZC_IF_SOME(identities, metadata.identities) {
        ZC_IF_SOME(definition, identities.definition(candidate.body.owner)) {
          name = definition.record().name();
        }
      }
    }
    const bool namedProcessEntry = isFunction &&
                                   candidate.body.kind == mir::MirFunctionKind::Function &&
                                   (name == "entry"_zc || name == "main"_zc);
    const auto result = candidate.resultCarrier;
    const auto semantic = typeData(candidate.result);
    const bool stringResult =
        semantic != zc::none && ZC_ASSERT_NONNULL(semantic).primitiveKind() == PrimitiveKind::Str;
    const auto resultKind =
        result == zc::none ? ValueTypeKind::Unit : ZC_ASSERT_NONNULL(result).kind();
    const bool raisingResult =
        result != zc::none && resultKind == ValueTypeKind::Aggregate && isRaisingEntry(candidate);
    const bool unitResult = result != zc::none && resultKind == ValueTypeKind::Unit;
    if (result == zc::none ||
        (resultKind != ValueTypeKind::Integer && !stringResult && !raisingResult && !unitResult)) {
      if (namedProcessEntry) { selection.invalidNamed = true; }
      continue;
    }
    const uint32_t parameters = entryParameterCount(candidate);
    if (parameters != 0) {
      if (parameters != 3 || !isMainArgumentEntry(candidate) || !isFunction) {
        if (namedProcessEntry) { selection.invalidNamed = true; }
        continue;
      }
      if (namedProcessEntry) {
        if (name == "entry"_zc || (selection.named == zc::none && name == "main"_zc)) {
          selection.named = i;
        }
      }
      continue;
    }
    if (isFunction && namedProcessEntry) {
      if (name == "entry"_zc || (selection.named == zc::none && name == "main"_zc)) {
        selection.named = i;
      }
    }
    if (candidate.referenced) { continue; }
    if (isFunction) {
      if (selection.freeFunction == zc::none) { selection.freeFunction = i; }
    } else if (candidate.body.sourceDefinitionKind == identity::DefinitionKind::Method &&
               selection.staticMethod == zc::none) {
      selection.staticMethod = i;
    }
  }
  return selection;
}

zc::Maybe<zc::ArrayPtr<const VtableInterface>> ModuleLowerer::vtableLayout(PrincipalKey key) {
  using namespace checker::signature;
  ZC_IF_SOME(cached, vtableLayouts.find(key)) { return cached.asPtr().asConst(); }
  auto lookup = [&](DefId interface) -> zc::Maybe<const InterfaceSignature&> {
    ZC_IF_SOME(declaration, signature(interface)) {
      const auto& payload = declaration.payload.variant();
      if (payload.is<InterfaceSignature>()) return payload.get<InterfaceSignature>();
    }
    return zc::none;
  };
  type::semantic::ExistentialInterfaceData principal{key.definition, {}};
  principal.arguments.addAll(key.arguments);
  auto hierarchy = closedInterfaceHierarchy(types, principal, lookup);
  if (hierarchy == zc::none) return zc::none;
  zc::Vector<VtableInterface> layout;
  for (auto& instance : ZC_ASSERT_NONNULL(hierarchy)) {
    zc::Vector<DefId> methods;
    const auto& declaration = ZC_ASSERT_NONNULL(lookup(instance.interface));
    for (const auto member : declaration.members) {
      const auto method = signature(member);
      if (method == zc::none) return zc::none;
      const auto& payload = ZC_ASSERT_NONNULL(method).payload.variant();
      if (payload.is<CallableSignature>() &&
          payload.get<CallableSignature>().receiver != zc::none) {
        methods.add(member);
      }
    }
    layout.add(VtableInterface{zc::mv(instance), zc::mv(methods), declaration.markerOnly});
  }
  return vtableLayouts.insert(key, zc::mv(layout)).value.asPtr().asConst();
}

zc::Maybe<uint32_t> ModuleLowerer::methodSlot(const type::semantic::ExistentialTypeData& receiver,
                                              DefId interface, DefId method) {
  if (!receiver.additionalInterfaces.empty()) return zc::none;
  const auto layout = vtableLayout(principalKey(receiver));
  if (layout == zc::none) return zc::none;
  zc::Maybe<uint32_t> selected;
  uint32_t index = 0;
  for (const auto& group : ZC_ASSERT_NONNULL(layout)) {
    for (const auto slot : group.methods) {
      if (group.instance.interface == interface && slot == method) {
        if (selected != zc::none) return zc::none;
        selected = index;
      }
      ++index;
    }
  }
  return selected;
}

zc::Maybe<uint32_t> ModuleLowerer::upcastSlot(PrincipalKey source, PrincipalKey target) {
  if (!upcastSources.contains(source)) return zc::none;
  const auto layout = vtableLayout(source);
  if (layout == zc::none) return zc::none;
  const auto groups = ZC_ASSERT_NONNULL(layout);
  uint32_t methods = 0;
  for (const auto& group : groups) methods += static_cast<uint32_t>(group.methods.size());
  for (uint32_t k = 1; k < groups.size(); ++k) {
    if (principalKey(groups[k].instance) == target) return methods + (k - 1);
  }
  return zc::none;
}

zc::Maybe<identity::ImplId> ModuleLowerer::vtableImplementation(
    SemanticTypeId source, const checker::signature::InterfaceInstantiation& interface) const {
  if (metadata.coherence == zc::none || metadata.identities == zc::none) return zc::none;
  return checker::signature::findClosedImpl(types, ZC_ASSERT_NONNULL(metadata.identities),
                                            ZC_ASSERT_NONNULL(metadata.coherence).implHeads(),
                                            source, interface);
}

zc::Maybe<uint32_t> ModuleLowerer::vtableMethod(DefId method,
                                                identity::ImplId implementation) const {
  const auto& authority = ZC_ASSERT_NONNULL(metadata.identities);
  const auto implementationRecord = authority.implementation(implementation);
  const auto declaration = authority.definition(method);
  if (implementationRecord == zc::none || declaration == zc::none) return zc::none;
  const auto& implementationKey = ZC_ASSERT_NONNULL(implementationRecord).key();
  const auto name = ZC_ASSERT_NONNULL(declaration).record().name();
  zc::Maybe<uint32_t> body;
  for (uint32_t index = 0; index < callables.size(); ++index) {
    const auto& candidate = callables[index].body;
    if (candidate.sourceDefinitionKind != identity::DefinitionKind::Method) continue;
    ZC_IF_SOME(identity, authority.definition(candidate.owner)) {
      if (identity.record().name() != name) continue;
      for (const auto& owner : identity.record().owners()) {
        ZC_IF_SOME(impl, owner.implKey()) {
          if (impl != implementationKey) continue;
          if (body != zc::none) return zc::none;
          body = index;
        }
      }
    }
  }
  return body;
}

zc::Maybe<uint32_t> ModuleLowerer::vtable(SemanticTypeId source, SemanticTypeId target) {
  ZC_IF_SOME(targetType, existential(target)) {
    if (targetType.additionalInterfaces.empty()) return vtable(source, principalKey(targetType));
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::vtable(SemanticTypeId source, PrincipalKey principal) {
  const auto key = VtableKey{source, principal};
  ZC_IF_SOME(found, vtableIndices.find(key)) { return found; }
  const auto layout = vtableLayout(principal);
  if (layout == zc::none) return zc::none;
  const auto groups = ZC_ASSERT_NONNULL(layout);
  const auto implementation = vtableImplementation(source, groups[0].instance);
  if (implementation == zc::none && !groups[0].markerOnly) return zc::none;
  identity::ImplId impl;
  ZC_IF_SOME(found, implementation) { impl = found; }
  InterfaceInstanceId interfaceId(principal.definition,
                                  zc::heapArray<SemanticTypeId>(principal.arguments));
  const uint32_t interfaceIndex = internInterfaceId(interfaceId);
  const auto interfaceLayout = ensureInterfaceLayout(interfaceIds[interfaceIndex]);
  if (interfaceLayout == zc::none) return zc::none;
  const InterfaceVtableLayout layoutRecord = ZC_ASSERT_NONNULL(interfaceLayout).clone();
  zc::Vector<uint32_t> entries;
  bool complete = true;
  for (size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex) {
    const auto& group = groups[groupIndex];
    if (group.methods.empty()) continue;
    const auto owner =
        groupIndex == 0 ? implementation : vtableImplementation(source, group.instance);
    if (owner == zc::none) return zc::none;
    for (const auto method : group.methods) {
      ZC_IF_SOME(body, vtableMethod(method, ZC_ASSERT_NONNULL(owner))) {
        entries.add(body);
      } else {
        entries.add(kNullVtableFunctionIndex);
        complete = false;
      }
    }
  }
  const bool needsSuperVtables = upcastSources.contains(principal);
  if (!complete && (dispatchInterfaces.contains(principal) || needsSuperVtables)) {
    return zc::none;
  }
  zc::Vector<uint32_t> ancestors;
  for (size_t groupIndex = 1; groupIndex < groups.size(); ++groupIndex) {
    const auto& group = groups[groupIndex];
    const auto ancestor = vtable(source, principalKey(group.instance));
    if (ancestor == zc::none) return zc::none;
    ancestors.add(ZC_ASSERT_NONNULL(ancestor));
  }
  if (ancestors.size() != layoutRecord.ancestorSlotCount) return zc::none;
  auto proof = buildMarkerBitmapProof(source);
  if (proof == zc::none) return zc::none;
  auto proofValue = zc::mv(ZC_ASSERT_NONNULL(proof));
  const auto& concreteLayout = semanticLayout(source);
  if (concreteLayout == zc::none) return zc::none;
  const auto& geometry = ZC_ASSERT_NONNULL(concreteLayout);
  if (geometry.alignment == 0 || (geometry.alignment & (geometry.alignment - 1)) != 0 ||
      geometry.bytes % geometry.alignment != 0) {
    return zc::none;
  }
  const auto thunkOrdinal = thunkOrdinalFor(source);
  if (thunkOrdinal == zc::none) return zc::none;
  const auto ordinal = static_cast<uint32_t>(vtables.size() + 1);
  vtables.add(Vtable(ordinal, interfaceIds[interfaceIndex].clone(), impl, zc::mv(entries),
                     zc::mv(ancestors), geometry.bytes, geometry.alignment, zc::mv(proofValue), 0));
  vtableThunkOrdinals.insert(ordinal, ZC_ASSERT_NONNULL(thunkOrdinal));
  vtableIndices.insert(key, ordinal);
  return ordinal;
}
bool ModuleLowerer::returnsExistential(SemanticTypeId type) {
  using namespace type::semantic;
  zc::Vector<SemanticTypeId> pending;
  zc::HashSet<SemanticTypeId> visited;
  pending.add(type);
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.removeLast();
    if (visited.contains(id)) { continue; }
    visited.insert(id);
    ZC_IF_SOME(data, typeData(id)) {
      if (data.is<ExistentialTypeData>()) { return true; }
      if (data.is<TupleTypeData>()) {
        for (const auto element : data.get<TupleTypeData>().elements) { pending.add(element); }
      } else if (data.is<ObjectTypeData>()) {
        for (const auto& field : data.get<ObjectTypeData>().fields) { pending.add(field.type); }
      } else if (data.is<FixedArrayTypeData>()) {
        pending.add(data.get<FixedArrayTypeData>().element);
      } else if (data.is<SliceTypeData>()) {
        pending.add(data.get<SliceTypeData>().element);
      } else if (data.is<UnionTypeData>()) {
        for (const auto alternative : data.get<UnionTypeData>().alternatives) {
          pending.add(alternative);
        }
      } else if (data.is<NominalTypeData>()) {
        static_cast<void>(carrier(id));
        ZC_IF_SOME(recipe, recipes.find(id)) {
          for (const auto& field : recipe.fields) { pending.add(field.type); }
        }
      }
    }
  }
  return false;
}

bool ModuleLowerer::allowsConstantData(uint32_t vtableOrdinal) const {
  using namespace type::semantic;
  for (const auto function : vtables[vtableOrdinal - 1].functionIndices()) {
    if (function == kNullVtableFunctionIndex) continue;
    if (function >= callables.size()) return false;
    const auto& body = callables[function].body;
    if (body.locals.empty() || body.locals[0].kind != mir::MirLocalKind::Parameter) {
      return false;
    }
    const auto receiver = typeData(body.locals[0].type);
    if (receiver == zc::none || !ZC_ASSERT_NONNULL(receiver).is<ReferenceTypeData>() ||
        ZC_ASSERT_NONNULL(receiver).get<ReferenceTypeData>().mutability != Mutability::Const) {
      return false;
    }
  }
  return true;
}

LoweringResult ModuleLowerer::lower(zc::ArrayPtr<const mir::MirFunction> functions,
                                    zc::ArrayPtr<const InstanceBody> instances,
                                    zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations) {
  for (const auto& function : functions) {
    if (generic(function)) { continue; }
    if (sourceIndices.find(function.owner) != zc::none) {
      return InvalidMir{zc::str("duplicate source function identity")};
    }
    const auto index = static_cast<uint32_t>(callables.size());
    sourceIndices.insert(function.owner, index);
    callables.add(Callable{function,
                           zc::str("zom.function.", index),
                           zc::none,
                           function.resultType,
                           zc::none,
                           {},
                           false,
                           false,
                           zc::none,
                           {}});
  }
  for (const auto& instance : instances) {
    if (instance.identity.definition() != instance.body.owner ||
        instanceIndices.find(instance.identity) != zc::none) {
      return InvalidMir{zc::str("inconsistent or duplicate monomorphic function identity")};
    }
    auto name = ir::deriveMonoInstanceSymbol(instance.identityFrame);
    if (name == zc::none) { return InvalidMir{zc::str("invalid monomorphic symbol identity")}; }
    const auto index = static_cast<uint32_t>(callables.size());
    instanceIndices.insert(instance.identity, index);
    callables.add(Callable{instance.body,
                           zc::mv(ZC_ASSERT_NONNULL(name)),
                           instance.identity,
                           instance.body.resultType,
                           zc::none,
                           {},
                           false,
                           false,
                           zc::none,
                           instance.identityFrame});
  }
  if (callables.empty() && declarations.size() == 0) {
    return UnsupportedFeature{zc::str("module has no concrete function")};
  }
  for (const auto& callable : callables) {
    if (!discoverTypes(callable.body)) {
      return InvalidMir{zc::str("conflicting native layout facts at ", callable.symbol)};
    }
  }
  // Record every error-union role and each callable's result carrier before any
  // union-typed local is lowered: the same union value type may carry opposite
  // success/residual roles in one module.
  if (!discoverErrorUnionRoles()) {
    return UnsupportedFeature{zc::str("conflicting or unresolvable error-union carrier roles")};
  }
  if (!resolveDrops()) {
    return InvalidMir{zc::str("invalid native drop site or unresolved structural cleanup")};
  }
  markReferences();
  bool globalsUnsupported = false;
  zc::String globalsFailure = zc::str("");
  if (!buildSourceGlobals(functions, instances, declarations, globalsUnsupported, globalsFailure)) {
    if (globalsUnsupported) return UnsupportedFeature{zc::mv(globalsFailure)};
    return InvalidMir{zc::mv(globalsFailure)};
  }
  if (!buildExternalGlobals(functions, instances, globalsUnsupported, globalsFailure)) {
    if (globalsUnsupported) return UnsupportedFeature{zc::mv(globalsFailure)};
    return InvalidMir{zc::mv(globalsFailure)};
  }
  const auto selection = metadata.synthesizeProcessEntry ? selectEntry() : EntrySelection{};
  zc::Maybe<uint32_t> entryIndex;
  zc::Maybe<size_t> globalFallbackIndex;
  if (metadata.synthesizeProcessEntry) {
    if (selection.named != zc::none) {
      entryIndex = selection.named;
    } else if (!selection.invalidNamed) {
      globalFallbackIndex = selectGlobalFallback(declarations);
      if (globalFallbackIndex == zc::none) {
        if (selection.freeFunction != zc::none) {
          entryIndex = selection.freeFunction;
        } else if (selection.staticMethod != zc::none) {
          entryIndex = selection.staticMethod;
        }
      }
    }
  }
  zc::Maybe<Function> globalEntry;
  ZC_IF_SOME(index, globalFallbackIndex) {
    auto built = buildGlobalFallback(declarations[index]);
    if (built.is<UnsupportedFeature>()) {
      return UnsupportedFeature{zc::mv(built.get<UnsupportedFeature>())};
    }
    if (built.is<InvalidMir>()) { return InvalidMir{zc::mv(built.get<InvalidMir>())}; }
    globalEntry = zc::mv(built.get<Function>());
  }
  zc::Maybe<uint32_t> stringEntry;
  zc::Maybe<uint32_t> raisingEntry;
  zc::Maybe<uint32_t> unitEntry;
  ZC_IF_SOME(entry, entryIndex) {
    if (isRaisingEntry(callables[entry])) {
      // The raising callable returns its canonical error union; a synthesized
      // process-entry wrapper decodes the tag into an exit status.
      raisingEntry = entry;
    } else if (callables[entry].resultCarrier == ValueType::pointer(0)) {
      stringEntry = entry;
    } else if (callables[entry].resultCarrier != zc::none &&
               ZC_ASSERT_NONNULL(callables[entry].resultCarrier).kind() == ValueTypeKind::Unit) {
      unitEntry = entry;
    } else {
      callables[entry].symbol = zc::str("zom.module_init");
    }
  }

  const auto i64 = integerType(IntegerBitWidth::Bit64);
  zc::Vector<uint32_t> adapted;
  for (uint32_t index = 0; index < callables.size(); ++index) {
    auto& entry = callables[index];
    if (!entry.taskEntry) { continue; }
    uint32_t parameterCount = 0;
    for (const auto& local : entry.body.locals) {
      if (local.kind != mir::MirLocalKind::Parameter) { break; }
      if (parameterCount++ != 0 || carrier(local.type) != i64) {
        return UnsupportedFeature{zc::str("task entry requires zero or one i64 parameter")};
      }
    }
    if (carrier(entry.result) != i64) {
      return UnsupportedFeature{zc::str("task entry requires an i64 return type")};
    }
    if (parameterCount == 0) {
      entry.taskThunkIndex = static_cast<uint32_t>(callables.size() + adapted.size());
      adapted.add(index);
    }
  }
  zc::Vector<Function> lowered(callables.size() + adapted.size() + (stringEntry != zc::none) +
                               (raisingEntry != zc::none) + (unitEntry != zc::none) +
                               (globalEntry != zc::none));
  for (auto& callable : callables) {
    const auto symbol = zc::str(callable.symbol);
    auto result = lowerFunction(*this, callable.body, zc::mv(callable.symbol),
                                callable.taskEntry || !metadata.synthesizeProcessEntry,
                                callable.result, callable.resultCarrier, callable.resultSuccess,
                                callable.instance, callable.identityFrame);
    if (result.is<UnsupportedFeature>()) {
      return UnsupportedFeature{zc::str(symbol, ": ", result.get<UnsupportedFeature>().reason)};
    }
    if (result.is<InvalidMir>()) {
      return InvalidMir{zc::str(symbol, ": ", result.get<InvalidMir>().reason)};
    }
    lowered.add(zc::mv(result.get<Function>()));
  }
  const auto body = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(1));
  const auto done = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(2));
  for (const auto index : adapted) {
    // The runtime calls i64(i64). A nullary source callable requires a thunk
    // whose incoming argument is unused.
    auto call = Terminator::callFunction(index, 2, {}, done);
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(body, zc::mv(ZC_ASSERT_NONNULL(call))));
    blocks.add(BasicBlock(done, Terminator::returnLocal(2)));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i64));
    zc::Vector<Local> locals;
    locals.add(Local(2, i64));
    auto thunk = Function(callables[index].body.owner, zc::str("zom.task.entry.", index), i64,
                          zc::mv(parameters), zc::mv(locals), zc::mv(blocks));
    lowered.add(zc::mv(thunk).withLinkage(FunctionLinkage::Internal));
  }
  const auto entryArguments = [&](const Callable& callable) {
    zc::Vector<Operand> arguments;
    if (entryParameterCount(callable) == 3) {
      arguments.add(Operand::localUse(1));
      arguments.add(Operand::localUse(2));
      arguments.add(Operand::localUse(3));
    }
    return arguments;
  };
  const auto entryParameters = [&](const Callable& callable) {
    zc::Vector<Local> parameters;
    if (entryParameterCount(callable) == 3) {
      parameters.add(Local(1, integerType(IntegerBitWidth::Bit32)));
      parameters.add(Local(2, ValueType::pointer(0)));
      parameters.add(Local(3, ValueType::pointer(0)));
    }
    return parameters;
  };
  ZC_IF_SOME(index, raisingEntry) {
    // Decode the canonical error-union carrier into the process exit status:
    // tag zero returns an `i32` success payload or zero for a zero-sized
    // success; any residual exits with 1.
    const auto carrierU = callables[index].resultCarrier;
    if (carrierU == zc::none || ZC_ASSERT_NONNULL(carrierU).kind() != ValueTypeKind::Aggregate) {
      return InvalidMir{zc::str("raising entry has no aggregate error-union carrier")};
    }
    const uint32_t base = entryParameterCount(callables[index]) == 3 ? 3u : 0u;
    const auto status = integerType(IntegerBitWidth::Bit32);
    const auto boolean = integerType(IntegerBitWidth::Bit1);
    const auto success = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(3));
    const auto error = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(4));
    auto call = Terminator::callFunction(index, base + 1, entryArguments(callables[index]), done);
    zc::Vector<Statement> probe;
    probe.add(Statement::extractField(base + 2, base + 1, 0));
    probe.add(Statement::compare(base + 3, ComparisonOp::Eq, Operand::localUse(base + 2),
                                 integerOperand(status, 0)));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(body, zc::mv(ZC_ASSERT_NONNULL(call))));
    blocks.add(BasicBlock(done, zc::mv(probe), Terminator::condBranch(base + 3, success, error)));
    zc::Vector<Local> locals;
    locals.add(Local(base + 1, ZC_ASSERT_NONNULL(carrierU)));
    locals.add(Local(base + 2, status));
    locals.add(Local(base + 3, boolean));
    if (isRaisingIntEntry(callables[index])) {
      const auto payloadIndex =
          errorUnionPayloadIndex(callables[index].result, callables[index].resultSuccess, 0);
      if (payloadIndex == zc::none || ZC_ASSERT_NONNULL(payloadIndex) == kZeroSizedFieldIndex) {
        return InvalidMir{zc::str("raising entry has no integer success payload field")};
      }
      zc::Vector<Statement> payload;
      payload.add(Statement::extractField(base + 4, base + 1, ZC_ASSERT_NONNULL(payloadIndex)));
      blocks.add(BasicBlock(success, zc::mv(payload), Terminator::returnLocal(base + 4)));
      locals.add(Local(base + 4, status));
    } else {
      blocks.add(BasicBlock(
          success, Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0)))));
    }
    blocks.add(BasicBlock(
        error, Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 1)))));
    lowered.add(Function(callables[index].body.owner, zc::str("zom.module_init"), status,
                         entryParameters(callables[index]), zc::mv(locals), zc::mv(blocks)));
  }
  ZC_IF_SOME(index, stringEntry) {
    // The process entry ABI consumes an exit status. Call the string producer
    // and return a stable success status independent of the string's address.
    const uint32_t base = entryParameterCount(callables[index]) == 3 ? 3u : 0u;
    auto call = Terminator::callFunction(index, base + 1, entryArguments(callables[index]), done);
    const auto status = integerType(IntegerBitWidth::Bit32);
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(body, zc::mv(ZC_ASSERT_NONNULL(call))));
    blocks.add(BasicBlock(
        done, Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0)))));
    zc::Vector<Local> locals;
    locals.add(Local(base + 1, ValueType::pointer(0)));
    lowered.add(Function(callables[index].body.owner, zc::str("zom.module_init"), status,
                         entryParameters(callables[index]), zc::mv(locals), zc::mv(blocks)));
  }
  ZC_IF_SOME(index, unitEntry) {
    // A unit-returning entry contributes no process status; call it and report
    // success with a stable zero exit status.
    auto call = Terminator::callVoidFunction(index, entryArguments(callables[index]), done);
    if (call == zc::none) {
      return InvalidMir{zc::str("unit entry wrapper has no void call terminator")};
    }
    const auto status = integerType(IntegerBitWidth::Bit32);
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(body, zc::mv(ZC_ASSERT_NONNULL(call))));
    blocks.add(BasicBlock(
        done, Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0)))));
    zc::Vector<Local> noLocals;
    lowered.add(Function(callables[index].body.owner, zc::str("zom.module_init"), status,
                         entryParameters(callables[index]), zc::mv(noLocals), zc::mv(blocks)));
  }
  ZC_IF_SOME(entryFunction, globalEntry) { lowered.add(zc::mv(entryFunction)); }
  if (lowered.empty() && globals.empty() && externalGlobals.empty()) {
    return UnsupportedFeature{zc::str("module has no concrete function")};
  }
  const uint32_t thunkBase = static_cast<uint32_t>(lowered.size());
  for (uint32_t ordinal = 0; ordinal < thunkConcreteTypes.size(); ++ordinal) {
    auto thunk = buildDropThunk(thunkConcreteTypes[ordinal], ordinal);
    if (thunk == zc::none) {
      return UnsupportedFeature{zc::str("concrete type has no verified drop thunk")};
    }
    lowered.add(zc::mv(ZC_ASSERT_NONNULL(thunk)));
  }
  for (auto& vtable : vtables) {
    ZC_IF_SOME(ordinal, vtableThunkOrdinals.find(vtable.ordinal())) {
      vtable = zc::mv(vtable).withDropThunkFunction(thunkBase + ordinal);
    }
  }
  zc::Vector<InterfaceVtableLayout> sortedLayouts;
  for (auto& layout : interfaceLayouts) sortedLayouts.add(zc::mv(layout));
  for (size_t left = 0; left < sortedLayouts.size(); ++left) {
    for (size_t right = left + 1; right < sortedLayouts.size(); ++right) {
      if (sortedLayouts[right].interfaceId < sortedLayouts[left].interfaceId) {
        auto moved = zc::mv(sortedLayouts[left]);
        sortedLayouts[left] = zc::mv(sortedLayouts[right]);
        sortedLayouts[right] = zc::mv(moved);
      }
    }
  }
  zc::Vector<DropRecipeBinding> bindings;
  for (const auto& vtable : vtables) {
    const auto& proof = vtable.markerBitmapProof();
    const auto concreteType = proof.concreteType;
    zc::Maybe<DefId> declaredDeinit;
    zc::Vector<uint8_t> plan;
    ZC_IF_SOME(recipe, dropRecipe(concreteType)) {
      declaredDeinit = recipe.declaredDeinitTarget;
      if (!recipe.supported && declaredDeinit == zc::none) {
        return UnsupportedFeature{zc::str("concrete type has no drop recipe")};
      }
      for (const auto byte : recipe.structuralPlan) { plan.add(byte); }
    } else {
      return UnsupportedFeature{zc::str("concrete type has no drop recipe")};
    }
    DropRecipeBinding binding;
    binding.concreteSourceTypeId = concreteType;
    binding.principalInterfaceId = vtable.interfaceInstance().clone();
    binding.vtableOrdinal = vtable.ordinal();
    binding.declaredDeinitTarget = declaredDeinit;
    binding.structuralComponentPlan = zc::heapArray<uint8_t>(plan.asPtr());
    const auto snapshot = encodeMarkerSnapshot(proof);
    binding.markerSnapshot = zc::heapArray<uint8_t>(snapshot.asPtr());
    bindings.add(zc::mv(binding));
  }
  ModuleAbiMetadata abi;
  abi.requester = metadata.authority.requester;
  abi.signatureFactsRevision = zc::heapArray<uint8_t>(metadata.authority.signatureFactsRevision);
  abi.markerPolicyRevision = zc::heapArray<uint8_t>(metadata.authority.markerPolicyRevision);
  abi.coherenceRevision = zc::heapArray<uint8_t>(metadata.authority.coherenceRevision);
  abi.checkedFactsRevision = zc::heapArray<uint8_t>(metadata.authority.checkedFactsRevision);
  abi.targetLayoutIdentity = zc::heapArray<uint8_t>(metadata.authority.targetLayoutIdentity);
  return Module(zc::mv(layouts), zc::mv(lowered), zc::mv(vtables), zc::mv(globals),
                zc::mv(externalSymbols), zc::mv(sortedLayouts), zc::mv(bindings), zc::mv(abi),
                zc::mv(externalGlobals));
}

}  // namespace zomlang::compiler::lir::detail
