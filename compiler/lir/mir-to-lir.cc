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

#include "compiler/lir/mir-to-lir.h"

#include "compiler/artifact/target/host-execution-profile.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/mir-operand-type.h"
#include "compiler/mir/built-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::lir {
namespace {

using checker::signature::CanonicalConstValue;
using checker::signature::CanonicalConstValueTag;
using checker::signature::CanonicalInteger;
using checker::signature::SemanticSignature;
using identity::DefId;
using identity::SemanticTypeId;
using type::semantic::PrimitiveKind;

SemanticTypeId operandType(const mir::MirOperand& operand) {
  return operand.kind() == mir::MirOperandKind::Constant ? operand.constantValue().type
                                                         : operand.place().resultType();
}

ValueType integerType(IntegerBitWidth width) {
  return ZC_ASSERT_NONNULL(ValueType::integer(width));
}

Operand integerOperand(ValueType carrier, uint64_t value) {
  return Operand::constant(ZC_ASSERT_NONNULL(IntegerConstant::from(carrier, value)));
}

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
    default:
      break;
  }
  return zc::none;
}
ComparisonOp lirComparisonOpFor(const mir::MirComparisonRvalue& comparison,
                                const type::SemanticTypeStore& semanticTypes) {
  switch (comparison.op) {
    case mir::MirComparisonOperator::Eq:
      return ComparisonOp::Eq;
    case mir::MirComparisonOperator::Ne:
      return ComparisonOp::Ne;
    case mir::MirComparisonOperator::Lt:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::ULt
                                                                      : ComparisonOp::Lt;
    case mir::MirComparisonOperator::Le:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::ULe
                                                                      : ComparisonOp::Le;
    case mir::MirComparisonOperator::Gt:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::UGt
                                                                      : ComparisonOp::Gt;
    case mir::MirComparisonOperator::Ge:
      return isUnsignedIntegerOperand(comparison.left, semanticTypes) ? ComparisonOp::UGe
                                                                      : ComparisonOp::Ge;
  }
  return ComparisonOp::Eq;
}

/// \brief Maps a MIR arithmetic operator to its LIR arithmetic operator.
/// \return The LIR operator, or none for exponentiation, which has no integer
/// machine operation and stays outside the admitted lowering shapes.
zc::Maybe<ArithmeticOp> lirArithmeticOpFor(const mir::MirArithmeticRvalue& arithmetic,
                                           const type::SemanticTypeStore& semanticTypes) {
  switch (arithmetic.op) {
    case mir::MirArithmeticOperator::Add:
      return ArithmeticOp::Add;
    case mir::MirArithmeticOperator::Sub:
      return ArithmeticOp::Sub;
    case mir::MirArithmeticOperator::Mul:
      return ArithmeticOp::Mul;
    case mir::MirArithmeticOperator::Div:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::UDiv
                                                                      : ArithmeticOp::Div;
    case mir::MirArithmeticOperator::Rem:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::URem
                                                                      : ArithmeticOp::Rem;
    case mir::MirArithmeticOperator::Pow:
      return zc::none;
    case mir::MirArithmeticOperator::Shl:
      return ArithmeticOp::Shl;
    case mir::MirArithmeticOperator::Shr:
      return isUnsignedIntegerOperand(arithmetic.left, semanticTypes) ? ArithmeticOp::UShr
                                                                      : ArithmeticOp::Shr;
    case mir::MirArithmeticOperator::UShr:
      return ArithmeticOp::UShr;
    case mir::MirArithmeticOperator::BitAnd:
      return ArithmeticOp::BitAnd;
    case mir::MirArithmeticOperator::BitOr:
      return ArithmeticOp::BitOr;
    case mir::MirArithmeticOperator::BitXor:
      return ArithmeticOp::BitXor;
  }
  return zc::none;
}

struct Field final {
  DefId name;
  SemanticTypeId type;
  uint32_t logicalIndex = 0;
};

struct LayoutRecipe final {
  zc::Vector<Field> fields;
  bool tagged = false;
  bool errorUnion = false;
};

struct Callable final {
  const mir::MirFunction& body;
  zc::String symbol;
  bool instance;
  SemanticTypeId result;
  bool referenced = false;
  bool taskEntry = false;
  zc::Maybe<uint32_t> taskThunkIndex = zc::none;
};

struct VtableKey final {
  SemanticTypeId source;
  DefId interface;
  bool operator==(const VtableKey&) const noexcept = default;
  uint32_t hashCode() const noexcept { return zc::hashCode(source, interface); }
};

struct MachineLayout final {
  uint32_t bytes;
  uint32_t alignment;
};

uint32_t alignTo(uint32_t offset, uint32_t alignment) {
  return (offset + alignment - 1) & ~(alignment - 1);
}

class ModuleLowerer final {
public:
  ModuleLowerer(const type::SemanticTypeStore& types, LoweringMetadata metadata,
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

  LoweringResult lower(zc::ArrayPtr<const mir::MirFunction> functions,
                       zc::ArrayPtr<const InstanceBody> instances);
  zc::Maybe<ValueType> carrier(SemanticTypeId id);
  zc::Maybe<const type::semantic::TypeData&> typeData(SemanticTypeId id) const;
  zc::Maybe<const SemanticSignature&> signature(DefId id) const;
  zc::Maybe<uint32_t> callable(DefId id) const {
    ZC_IF_SOME(found, sourceIndices.find(id)) { return found; }
    return zc::none;
  }
  zc::Maybe<uint32_t> callable(const mir::MirCallableIdentity& id) const {
    if (id.kind() == mir::MirCallableIdentityKind::Source) { return callable(id.sourceValue()); }
    ZC_IF_SOME(found, instanceIndices.find(id.instanceValue())) { return found; }
    return zc::none;
  }
  zc::Maybe<uint32_t> fieldIndex(SemanticTypeId id, DefId field) const;
  zc::Maybe<uint32_t> aggregateIndex(const mir::MirNominalAggregateRvalue& aggregate,
                                     uint32_t elementIndex) const;
  uint32_t extractionIndex(SemanticTypeId source, uint32_t field, SemanticTypeId result) const;
  bool isTagged(SemanticTypeId type) const;
  zc::Maybe<uint32_t> methodSlot(DefId interface, DefId method) const;
  zc::Maybe<uint32_t> vtable(SemanticTypeId source, SemanticTypeId target);
  zc::Maybe<Operand> constant(const CanonicalConstValue& value, SemanticTypeId type);
  zc::Maybe<uint64_t> switchBits(const CanonicalConstValue& value, SemanticTypeId type,
                                 ValueType scalarCarrier);
  zc::Maybe<AggregateConstant> aggregateConstant(const mir::MirNominalAggregateRvalue& value);
  zc::Maybe<uint64_t> discriminant(DefId variant) const;
  uint32_t addGlobal(AggregateConstant&& constant) {
    const auto ordinal = static_cast<uint32_t>(globals.size() + 1);
    globals.add(GlobalData(ordinal, zc::mv(constant)));
    return ordinal;
  }
  uint32_t declareTaskRuntimeSymbol(bool spawn) {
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
  uint32_t fieldOffset(ValueType aggregate, uint32_t index) const;
  MachineLayout layout(ValueType carrier) const;
  bool returnsExistential(SemanticTypeId type);
  bool allowsConstantData(uint32_t vtableOrdinal) const;

  const type::SemanticTypeStore& types;
  const LoweringMetadata metadata;
  const uint32_t pointerBytes;
  AggregateTypeTable layouts;
  zc::Vector<Callable> callables;

private:
  zc::Vector<ExternalSymbol> externalSymbols;
  uint32_t taskSpawnOrdinal = 0;
  uint32_t taskJoinOrdinal = 0;

  zc::Maybe<ValueType> carrierFor(SemanticTypeId id);
  zc::Maybe<ValueType> aggregateCarrier(zc::ArrayPtr<const Field> fields, bool tagged);
  zc::Maybe<ValueType> pointerSizedInteger() const;
  bool generic(const mir::MirFunction& body) const;
  bool discoverTypes(const mir::MirFunction& body);
  bool discoverCallResults();
  bool recordAggregate(const mir::MirNominalAggregateRvalue& aggregate);
  void markReferenced(DefId id);
  void markReferences();
  zc::Maybe<uint32_t> selectEntry();
  zc::Vector<DefId> interfaceMethods(DefId interface) const;
  bool declareRecipe(SemanticTypeId id, const type::semantic::NominalTypeData& nominal);

  zc::HashMap<DefId, zc::Maybe<const SemanticSignature&>> signatures;
  zc::HashMap<DefId, uint32_t> sourceIndices;
  zc::HashMap<ir::InstanceId, uint32_t> instanceIndices;
  zc::HashMap<SemanticTypeId, ValueType> carriers;
  zc::HashSet<SemanticTypeId> resolvingTypes;
  zc::HashSet<SemanticTypeId> taskTypes;
  zc::HashMap<SemanticTypeId, LayoutRecipe> recipes;
  zc::HashMap<VtableKey, uint32_t> vtableIndices;
  zc::HashSet<DefId> dispatchInterfaces;
  zc::Vector<Vtable> vtables;
  zc::Vector<GlobalData> globals;
};

zc::Maybe<const type::semantic::TypeData&> ModuleLowerer::typeData(SemanticTypeId id) const {
  auto lookup = types.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  return lookup.get<type::SemanticTypeLookup>().data();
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
    if (type == zc::none || ZC_ASSERT_NONNULL(type).kind() == ValueTypeKind::Unit) {
      return zc::none;
    }
    members.add(AggregateField(zc::str("field", members.size()), ZC_ASSERT_NONNULL(type)));
  }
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
    const auto specialize = [&](SemanticTypeId type) {
      ZC_IF_SOME(data, typeData(type)) {
        if (data.is<type::semantic::TypeParameterTypeData>()) {
          const auto& key = data.get<type::semantic::TypeParameterTypeData>().parameter;
          for (size_t i = 0; i < payload.genericParameters.size(); ++i) {
            if (payload.genericParameters[i].parameter == key) { return nominal.arguments[i]; }
          }
        }
      }
      return type;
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
        const auto& branch =
            ZC_ASSERT_NONNULL(variant).payload.variant().get<EnumVariantSignature>();
        for (uint32_t index = 0; index < branch.payload.size(); ++index) {
          const auto type = specialize(branch.payload[index]);
          bool present = false;
          for (const auto& field : recipe.fields) {
            if (field.logicalIndex == index && field.type == type) { present = true; }
          }
          if (!present) { recipe.fields.add(Field{{}, type, index}); }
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
        recipe.fields.add(Field{
            field,
            specialize(ZC_ASSERT_NONNULL(member).payload.variant().get<ValueSignature>().type)});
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
      if (array.length > kMaxAggregateFields) { return zc::none; }
      zc::Vector<Field> fields;
      for (uint64_t i = 0; i < array.length; ++i) { fields.add(Field{{}, array.element}); }
      return aggregateCarrier(fields.asPtr(), false);
    }
    case TypeDataTag::Union:
      ZC_IF_SOME(recipe, recipes.find(id)) { return aggregateCarrier(recipe.fields.asPtr(), true); }
      break;
    default:
      break;
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::fieldIndex(SemanticTypeId id, DefId field) const {
  ZC_IF_SOME(recipe, recipes.find(id)) {
    for (uint32_t i = 0; i < recipe.fields.size(); ++i) {
      if (recipe.fields[i].name == field) { return i + (recipe.tagged ? 1 : 0); }
    }
  }
  return zc::none;
}

uint32_t ModuleLowerer::extractionIndex(SemanticTypeId source, uint32_t field,
                                        SemanticTypeId result) const {
  ZC_IF_SOME(recipe, recipes.find(source)) {
    // The logical payload position names the active success or residual value.
    if (recipe.errorUnion && field == 1 && recipe.fields.size() == 2 &&
        recipe.fields[1].type == result) {
      return 2;
    }
    if (recipe.tagged && !recipe.errorUnion && field > 0) {
      for (uint32_t index = 0; index < recipe.fields.size(); ++index) {
        const auto& payload = recipe.fields[index];
        if (payload.logicalIndex == field - 1 && payload.type == result) { return index + 1; }
      }
      return UINT32_MAX;
    }
  }
  return field;
}

zc::Maybe<uint32_t> ModuleLowerer::aggregateIndex(const mir::MirNominalAggregateRvalue& aggregate,
                                                  uint32_t elementIndex) const {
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
  return extractionIndex(aggregate.type, elementIndex, operandType(element.operand));
}

bool ModuleLowerer::isTagged(SemanticTypeId type) const {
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
  if (valueCarrier.kind() == ValueTypeKind::Unit && value.tag() == CanonicalConstValueTag::Unit) {
    return integerOperand(integerType(IntegerBitWidth::Bit1), 0);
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
  const auto fieldCount = layouts.fields(ZC_ASSERT_NONNULL(aggregate)).size();
  if (value.elements.size() != fieldCount) { return zc::none; }
  zc::Vector<Operand> members;
  zc::Vector<zc::Maybe<Operand>> ordered;
  for (size_t i = 0; i < fieldCount; ++i) { ordered.add(zc::none); }
  for (uint32_t i = 0; i < value.elements.size(); ++i) {
    const auto& element = value.elements[i];
    if (element.operand.kind() != mir::MirOperandKind::Constant) { return zc::none; }
    const auto index = aggregateIndex(value, i);
    if (index == zc::none || ZC_ASSERT_NONNULL(index) >= ordered.size()) { return zc::none; }
    const auto& operand = element.operand.constantValue();
    ordered[ZC_ASSERT_NONNULL(index)] = constant(operand.value, operand.type);
  }
  for (auto& member : ordered) {
    if (member == zc::none) { return zc::none; }
    members.add(zc::mv(ZC_ASSERT_NONNULL(member)));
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
        case mir::MirRvalueKind::ErrorUnion: {
          const auto& construction = value.errorUnionValue();
          auto& recipe = recipes.findOrCreate(construction.unionType, [&]() {
            LayoutRecipe layout;
            layout.tagged = true;
            layout.errorUnion = true;
            layout.fields.add(Field{{}, construction.successType});
            if (construction.residualType != construction.successType) {
              layout.fields.add(Field{{}, construction.residualType});
            }
            return decltype(recipes)::Entry{construction.unionType, zc::mv(layout)};
          });
          if (!recipe.errorUnion || recipe.fields[0].type != construction.successType) {
            return false;
          }
          break;
        }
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

bool ModuleLowerer::discoverCallResults() {
  using checker::signature::CallableSignature;
  using type::semantic::UnionTypeData;
  for (const auto& function : callables) {
    for (const auto& block : function.body.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Call) { continue; }
      const auto& edge = block.terminator.callValue();
      const auto target = callable(edge.callee);
      if (target == zc::none) { continue; }
      auto& callee = callables[ZC_ASSERT_NONNULL(target)];
      const auto destination = edge.destination.resultType();
      if (callee.body.resultType == destination) { continue; }
      const auto& success = callee.body.resultType;
      const auto declaration = signature(callee.body.owner);
      if (declaration == zc::none ||
          !ZC_ASSERT_NONNULL(declaration).payload.variant().is<CallableSignature>()) {
        continue;
      }
      const auto& contract =
          ZC_ASSERT_NONNULL(declaration).payload.variant().get<CallableSignature>();
      if (contract.success != success || contract.raises == zc::none) { continue; }
      const auto residual = ZC_ASSERT_NONNULL(contract.raises);
      const auto encoded = typeData(destination);
      if (encoded == zc::none || !ZC_ASSERT_NONNULL(encoded).is<UnionTypeData>()) { continue; }
      const auto& alternatives = ZC_ASSERT_NONNULL(encoded).get<UnionTypeData>().alternatives;
      if (alternatives.size() != 2 ||
          !((alternatives[0] == success && alternatives[1] == residual) ||
            (alternatives[1] == success && alternatives[0] == residual))) {
        continue;
      }
      if (callee.result != callee.body.resultType && callee.result != destination) { return false; }
      callee.result = destination;
      auto& recipe = recipes.findOrCreate(destination, [&]() {
        LayoutRecipe layout;
        layout.tagged = true;
        layout.errorUnion = true;
        layout.fields.add(Field{{}, success});
        layout.fields.add(Field{{}, residual});
        return decltype(recipes)::Entry{destination, zc::mv(layout)};
      });
      if (!recipe.errorUnion || recipe.fields[0].type != success) { return false; }
    }
  }
  return true;
}

void ModuleLowerer::markReferenced(DefId id) {
  ZC_IF_SOME(index, callable(id)) { callables[index].referenced = true; }
}

void ModuleLowerer::markReferences() {
  for (const auto& callable : callables) {
    for (const auto& block : callable.body.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
        const auto& value = statement.assignmentValue().value;
        if (value.kind() == mir::MirRvalueKind::FunctionAddress) {
          markReferenced(value.functionAddressValue().function);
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
          const auto interface = terminator.indirectCallValue().interface;
          if (!dispatchInterfaces.contains(interface)) { dispatchInterfaces.insert(interface); }
          break;
        }
        default:
          break;
      }
    }
  }
}

zc::Maybe<uint32_t> ModuleLowerer::selectEntry() {
  zc::Maybe<uint32_t> namedEntry;
  zc::Maybe<uint32_t> freeEntry;
  zc::Maybe<uint32_t> staticMethodEntry;
  for (uint32_t i = 0; i < callables.size(); ++i) {
    const auto& candidate = callables[i];
    if (candidate.instance) { continue; }
    const auto result = carrier(candidate.result);
    const auto semantic = typeData(candidate.result);
    const bool stringResult =
        semantic != zc::none && ZC_ASSERT_NONNULL(semantic).primitiveKind() == PrimitiveKind::Str;
    if (result == zc::none ||
        (ZC_ASSERT_NONNULL(result).kind() != ValueTypeKind::Integer && !stringResult)) {
      continue;
    }
    if (candidate.body.kind == mir::MirFunctionKind::ModuleInitializer) { return i; }
    if (candidate.referenced || (!candidate.body.locals.empty() &&
                                 candidate.body.locals[0].kind == mir::MirLocalKind::Parameter)) {
      continue;
    }
    if (candidate.body.sourceDefinitionKind == identity::DefinitionKind::Function) {
      ZC_IF_SOME(identities, metadata.identities) {
        ZC_IF_SOME(definition, identities.definition(candidate.body.owner)) {
          const auto name = definition.record().name();
          if (name == "entry"_zc || (namedEntry == zc::none && name == "main"_zc)) {
            namedEntry = i;
          }
        }
      }
      if (freeEntry == zc::none) { freeEntry = i; }
    } else if (candidate.body.sourceDefinitionKind == identity::DefinitionKind::Method &&
               staticMethodEntry == zc::none) {
      staticMethodEntry = i;
    }
  }
  if (namedEntry != zc::none) { return namedEntry; }
  if (freeEntry != zc::none) { return freeEntry; }
  return staticMethodEntry;
}

zc::Vector<DefId> ModuleLowerer::interfaceMethods(DefId interface) const {
  zc::Vector<DefId> methods;
  ZC_IF_SOME(declaration, signature(interface)) {
    using checker::signature::CallableSignature;
    using checker::signature::InterfaceSignature;
    if (!declaration.payload.variant().is<InterfaceSignature>()) { return methods; }
    for (const auto member : declaration.payload.variant().get<InterfaceSignature>().members) {
      ZC_IF_SOME(method, signature(member)) {
        if (method.payload.variant().is<CallableSignature>() &&
            method.payload.variant().get<CallableSignature>().receiver != zc::none) {
          methods.add(member);
        }
      }
    }
  }
  return methods;
}

zc::Maybe<uint32_t> ModuleLowerer::methodSlot(DefId interface, DefId method) const {
  const auto methods = interfaceMethods(interface);
  for (uint32_t i = 0; i < methods.size(); ++i) {
    if (methods[i] == method) { return i; }
  }
  return zc::none;
}

zc::Maybe<uint32_t> ModuleLowerer::vtable(SemanticTypeId source, SemanticTypeId target) {
  using namespace checker::signature;
  using type::semantic::ExistentialTypeData;
  const auto targetType = typeData(target);
  if (targetType == zc::none || !ZC_ASSERT_NONNULL(targetType).is<ExistentialTypeData>()) {
    return zc::none;
  }
  const auto& existential = ZC_ASSERT_NONNULL(targetType).get<ExistentialTypeData>();
  if (!existential.additionalInterfaces.empty() || !existential.principal.arguments.empty()) {
    return zc::none;
  }
  const auto interface = existential.principal.definition;
  const auto key = VtableKey{source, interface};
  ZC_IF_SOME(found, vtableIndices.find(key)) { return found; }
  if (metadata.coherence == zc::none || metadata.identities == zc::none) { return zc::none; }
  const auto& authority = ZC_ASSERT_NONNULL(metadata.identities);
  zc::Maybe<identity::ImplId> implementation;
  for (const auto& head : ZC_ASSERT_NONNULL(metadata.coherence).implHeads()) {
    if (head.selfType == source && head.genericParameters.empty() &&
        SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) == interface) {
      if (implementation != zc::none) { return zc::none; }
      implementation = head.impl;
    }
  }
  if (implementation == zc::none) { return zc::none; }
  const auto implementationRecord = authority.implementation(ZC_ASSERT_NONNULL(implementation));
  if (implementationRecord == zc::none) { return zc::none; }
  const auto& implementationKey = ZC_ASSERT_NONNULL(implementationRecord).key();
  const auto methods = interfaceMethods(interface);
  zc::Vector<uint32_t> entries;
  for (const auto method : methods) {
    const auto declaration = authority.definition(method);
    if (declaration == zc::none) { return zc::none; }
    const auto name = ZC_ASSERT_NONNULL(declaration).record().name();
    zc::Maybe<uint32_t> body;
    for (uint32_t index = 0; index < callables.size(); ++index) {
      const auto& candidate = callables[index].body;
      if (candidate.sourceDefinitionKind != identity::DefinitionKind::Method) { continue; }
      ZC_IF_SOME(identity, authority.definition(candidate.owner)) {
        if (identity.record().name() != name) { continue; }
        for (const auto& owner : identity.record().owners()) {
          ZC_IF_SOME(impl, owner.implKey()) {
            if (impl != implementationKey) { continue; }
            if (body != zc::none) { return zc::none; }
            body = index;
          }
        }
      }
    }
    if (body == zc::none) {
      if (dispatchInterfaces.contains(interface)) { return zc::none; }
      // An opaque existential can be emitted without dispatch support. A
      // module that loads a slot must have all of the concrete method bodies.
      entries.clear();
      break;
    }
    entries.add(ZC_ASSERT_NONNULL(body));
  }
  const auto ordinal = static_cast<uint32_t>(vtables.size() + 1);
  vtables.add(Vtable(ordinal, interface, ZC_ASSERT_NONNULL(implementation), zc::mv(entries)));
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

struct Address final {
  uint32_t slot;
  uint32_t offset;
};

struct CodePointerOrigin final {
  DefId definition;
  uint32_t alias = 0;
  bool assigned = false;
  bool ambiguous = false;
};

class FunctionLowerer final {
public:
  FunctionLowerer(ModuleLowerer& module, const mir::MirFunction& source)
      : module(module), source(source) {}

  zc::OneOf<Function, UnsupportedFeature, InvalidMir> lower(zc::String&& symbol, bool internal,
                                                            SemanticTypeId resultType);

private:
  zc::Maybe<ValueType> local(uint32_t ordinal) const;
  uint32_t temporary(ValueType carrier);
  zc::Maybe<Address> address(const mir::MirPlace& place);
  zc::Maybe<uint32_t> addressSlot(const mir::MirPlace& place);
  zc::Maybe<Operand> read(const mir::MirPlace& place);
  zc::Maybe<Operand> operand(const mir::MirOperand& value);
  zc::Maybe<Operand> tagOperand(const mir::MirOperand& value);
  zc::Maybe<Operand> readTag(Operand&& lowered);
  uint32_t materialize(Operand&& value);
  zc::Maybe<zc::Vector<Operand>> arguments(zc::ArrayPtr<const mir::MirOperand> values);
  bool write(const mir::MirPlace& destination, Operand&& value);
  bool statement(const mir::MirStatement& statement);
  bool assignment(const mir::MirAssignmentStatement& assignment);
  bool rvalue(uint32_t destination, const mir::MirRvalue& value);
  bool construct(uint32_t destination, const mir::MirNominalAggregateRvalue& value);
  bool erase(uint32_t destination, const mir::MirOperand& value, SemanticTypeId sourceType,
             SemanticTypeId targetType);
  zc::Maybe<Terminator> terminator(const mir::MirTerminator& terminator);
  zc::Maybe<Terminator> returnValue(const mir::MirReturnTerminator& value);
  zc::Maybe<Terminator> switchInt(const mir::MirSwitchIntTerminator& value);
  zc::Maybe<Terminator> directCall(const mir::MirCallTerminator& value);
  zc::Maybe<Terminator> indirectCall(const mir::MirIndirectCallTerminator& value);
  zc::Maybe<Terminator> codePointerCall(const mir::MirCodePointerCallTerminator& value);
  zc::Maybe<Terminator> taskSpawn(const mir::MirTaskSpawnTerminator& value);
  zc::Maybe<Terminator> taskJoin(const mir::MirTaskJoinTerminator& value);
  zc::Maybe<Terminator> callPointer(uint32_t pointer, const mir::MirPlace& destination,
                                    mir::MirBlockId target, zc::Vector<Operand>&& arguments);
  zc::Maybe<LirBlockId> target(mir::MirBlockId id) const;
  void note(const char* reason) { failure = reason; }
  zc::Maybe<const mir::MirNominalAggregateRvalue&> soleConstantConstruction(
      const mir::MirPlace& source) const;
  void discoverCodePointers();
  zc::Maybe<uint32_t> pointerTarget(const mir::MirOperand& pointer) const;

  ModuleLowerer& module;
  const mir::MirFunction& source;
  ValueType returnCarrier;
  bool wrapSuccess = false;
  bool escapingErasure = false;
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  zc::Vector<Statement> statements;
  zc::HashMap<uint32_t, CodePointerOrigin> codeOrigins;
  bool codeOriginsReady = false;
  zc::Maybe<mir::MirLocalId> freshMutableBorrow;
  zc::StringPtr failure;
};

zc::Maybe<ValueType> FunctionLowerer::local(uint32_t ordinal) const {
  if (ordinal == 0) { return zc::none; }
  if (ordinal <= parameters.size()) { return parameters[ordinal - 1].carrier(); }
  const size_t index = ordinal - parameters.size() - 1;
  if (index < locals.size()) { return locals[index].carrier(); }
  return zc::none;
}

uint32_t FunctionLowerer::temporary(ValueType carrier) {
  const auto ordinal = static_cast<uint32_t>(parameters.size() + locals.size() + 1);
  locals.add(Local(ordinal, carrier));
  return ordinal;
}

zc::Maybe<Address> FunctionLowerer::address(const mir::MirPlace& place) {
  const uint32_t root = place.local().ordinal();
  if (local(root) == zc::none) { return zc::none; }
  uint32_t slot = temporary(ValueType::pointer(0));
  uint32_t offset = 0;
  statements.add(Statement::takeAddress(slot, root));
  for (const auto& projection : place.projections()) {
    switch (projection.kind()) {
      case mir::MirProjectionKind::Dereference: {
        const uint32_t pointer = temporary(ValueType::pointer(0));
        statements.add(Statement::loadField(pointer, slot, offset));
        slot = pointer;
        offset = 0;
        break;
      }
      case mir::MirProjectionKind::Field: {
        const auto field = module.fieldIndex(projection.inputType(), projection.fieldValue().field);
        const auto aggregate = module.carrier(projection.inputType());
        if (field == zc::none || aggregate == zc::none ||
            ZC_ASSERT_NONNULL(field) >=
                module.layouts.fields(ZC_ASSERT_NONNULL(aggregate)).size()) {
          return zc::none;
        }
        offset += module.fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(field));
        break;
      }
      case mir::MirProjectionKind::Index: {
        const auto data = module.typeData(projection.inputType());
        if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::FixedArrayTypeData>()) {
          return zc::none;
        }
        const auto element = module.carrier(projection.resultType());
        const auto length =
            ZC_ASSERT_NONNULL(data).get<type::semantic::FixedArrayTypeData>().length;
        if (element == zc::none || length == 0 || length > kMaxAggregateFields) { return zc::none; }
        if (offset != 0) {
          const uint32_t base = temporary(ValueType::pointer(0));
          statements.add(Statement::offsetAddress(
              base, slot, integerOperand(integerType(IntegerBitWidth::Bit32), offset), 1));
          slot = base;
        }
        const auto indexed = temporary(ValueType::pointer(0));
        statements.add(Statement::offsetAddress(
            indexed, slot, Operand::localUse(projection.indexValue().index.ordinal()),
            module.layout(ZC_ASSERT_NONNULL(element)).bytes, static_cast<uint32_t>(length)));
        slot = indexed;
        offset = 0;
        break;
      }
      case mir::MirProjectionKind::Downcast: {
        const auto aggregate = module.carrier(projection.inputType());
        if (aggregate == zc::none ||
            ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate ||
            module.layouts.fields(ZC_ASSERT_NONNULL(aggregate)).size() < 2) {
          return zc::none;
        }
        offset += module.fieldOffset(ZC_ASSERT_NONNULL(aggregate), 1);
        break;
      }
      case mir::MirProjectionKind::Subslice:
        return zc::none;
    }
  }
  return Address{slot, offset};
}

zc::Maybe<uint32_t> FunctionLowerer::addressSlot(const mir::MirPlace& place) {
  const auto lowered = address(place);
  if (lowered == zc::none) { return zc::none; }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered);
  if (offset == 0) { return slot; }
  const auto pointer = temporary(ValueType::pointer(0));
  statements.add(Statement::offsetAddress(
      pointer, slot, integerOperand(integerType(IntegerBitWidth::Bit32), offset), 1));
  return pointer;
}

zc::Maybe<Operand> FunctionLowerer::read(const mir::MirPlace& place) {
  if (place.projections().size() == 0) {
    if (local(place.local().ordinal()) == zc::none) { return zc::none; }
    return Operand::localUse(place.local().ordinal());
  }
  const auto lowered = address(place);
  const auto carrier = module.carrier(place.resultType());
  if (lowered == zc::none || carrier == zc::none ||
      ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
    return zc::none;
  }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered);
  const auto value = temporary(ZC_ASSERT_NONNULL(carrier));
  statements.add(Statement::loadField(value, slot, offset));
  return Operand::localUse(value);
}

zc::Maybe<Operand> FunctionLowerer::operand(const mir::MirOperand& value) {
  if (value.kind() != mir::MirOperandKind::Constant) { return read(value.place()); }
  const auto& constant = value.constantValue();
  return module.constant(constant.value, constant.type);
}

zc::Maybe<Operand> FunctionLowerer::tagOperand(const mir::MirOperand& value) {
  const auto tag = integerType(IntegerBitWidth::Bit32);
  if (value.kind() == mir::MirOperandKind::Constant) {
    const auto& constant = value.constantValue();
    ZC_IF_SOME(bits, module.switchBits(constant.value, constant.type, tag)) {
      return integerOperand(tag, bits);
    }
    return zc::none;
  }
  auto lowered = operand(value);
  if (lowered == zc::none) { return zc::none; }
  return readTag(zc::mv(ZC_ASSERT_NONNULL(lowered)));
}

zc::Maybe<Operand> FunctionLowerer::readTag(Operand&& lowered) {
  const auto tag = integerType(IntegerBitWidth::Bit32);
  const auto source = materialize(zc::mv(lowered));
  const auto carrier = local(source);
  if (carrier == tag) { return Operand::localUse(source); }
  if (carrier == zc::none || ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Aggregate) {
    return zc::none;
  }
  const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(carrier));
  if (fields.size() == 0 || fields[0].type != tag) { return zc::none; }
  const auto slot = temporary(tag);
  statements.add(Statement::extractField(slot, source, 0));
  return Operand::localUse(slot);
}

uint32_t FunctionLowerer::materialize(Operand&& value) {
  if (!value.isConstant()) { return value.localOrdinal(); }
  const auto slot = temporary(value.constantCarrier());
  statements.add(Statement::assign(slot, zc::mv(value)));
  return slot;
}

zc::Maybe<zc::Vector<Operand>> FunctionLowerer::arguments(
    zc::ArrayPtr<const mir::MirOperand> values) {
  zc::Vector<Operand> arguments(values.size());
  for (const auto& value : values) {
    auto lowered = operand(value);
    if (lowered == zc::none) { return zc::none; }
    arguments.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  }
  return arguments;
}

bool FunctionLowerer::write(const mir::MirPlace& destination, Operand&& value) {
  if (destination.projections().size() == 0) {
    statements.add(Statement::assign(destination.local().ordinal(), zc::mv(value)));
    return true;
  }
  const auto lowered = address(destination);
  if (lowered == zc::none) { return false; }
  const auto [slot, offset] = ZC_ASSERT_NONNULL(lowered);
  statements.add(Statement::storeField(slot, zc::mv(value), offset));
  return true;
}

bool FunctionLowerer::construct(uint32_t destination, const mir::MirNominalAggregateRvalue& value) {
  ZC_IF_SOME(constant, module.aggregateConstant(value)) {
    statements.add(Statement::assign(destination, Operand::constant(zc::mv(constant))));
    return true;
  }
  statements.add(Statement::zeroInitialize(destination));
  for (uint32_t i = 0; i < value.elements.size(); ++i) {
    const auto& element = value.elements[i];
    const auto field = module.aggregateIndex(value, i);
    auto argument = operand(element.operand);
    if (field == zc::none || ZC_ASSERT_NONNULL(field) == UINT32_MAX || argument == zc::none) {
      return false;
    }
    statements.add(Statement::insertField(destination, destination, ZC_ASSERT_NONNULL(field),
                                          zc::mv(ZC_ASSERT_NONNULL(argument))));
  }
  return true;
}

zc::Maybe<const mir::MirNominalAggregateRvalue&> FunctionLowerer::soleConstantConstruction(
    const mir::MirPlace& place) const {
  if (place.projections().size() != 0) { return zc::none; }
  const auto id = place.local();
  zc::Maybe<const mir::MirNominalAggregateRvalue&> initializer;
  for (const auto& block : source.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == mir::MirStatementKind::BorrowCreation &&
          statement.borrowCreationValue().source.local() == id &&
          statement.borrowCreationValue().kind == mir::MirBorrowKind::Mutable) {
        return zc::none;
      }
      if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.local() != id) { continue; }
      if (initializer != zc::none || assignment.destination.projections().size() != 0 ||
          assignment.value.kind() != mir::MirRvalueKind::NominalAggregate) {
        return zc::none;
      }
      initializer = assignment.value.nominalAggregateValue();
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call &&
        block.terminator.callValue().destination.local() == id) {
      return zc::none;
    }
  }
  return initializer;
}

bool FunctionLowerer::erase(uint32_t destination, const mir::MirOperand& value,
                            SemanticTypeId sourceType, SemanticTypeId targetType) {
  const auto vtable = module.vtable(sourceType, targetType);
  if (vtable == zc::none) {
    note("the existential does not have a concrete vtable in this module");
    return false;
  }
  uint32_t data = 0;
  if (escapingErasure) {
    // A returned existential cannot name a stack slot. A single immutable
    // aggregate construction admits a constant with module storage duration.
    if (value.kind() == mir::MirOperandKind::Constant ||
        !module.allowsConstantData(ZC_ASSERT_NONNULL(vtable))) {
      note("an escaping existential needs constant data and shared methods");
      return false;
    }
    const auto construction = soleConstantConstruction(value.place());
    if (construction == zc::none) {
      note("an escaping existential requires module-owned constant data");
      return false;
    }
    auto global = module.aggregateConstant(ZC_ASSERT_NONNULL(construction));
    if (global == zc::none) {
      note("an escaping existential requires a constant aggregate");
      return false;
    }
    data = temporary(ValueType::pointer(0));
    statements.add(
        Statement::globalAddr(data, module.addGlobal(zc::mv(ZC_ASSERT_NONNULL(global)))));
  } else {
    auto concrete = operand(value);
    const auto carrier = module.carrier(sourceType);
    if (concrete == zc::none || carrier == zc::none ||
        ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Unit) {
      return false;
    }
    const auto storage = temporary(ZC_ASSERT_NONNULL(carrier));
    statements.add(Statement::assign(storage, zc::mv(ZC_ASSERT_NONNULL(concrete))));
    data = temporary(ValueType::pointer(0));
    statements.add(Statement::takeAddress(data, storage));
  }
  const auto table = temporary(ValueType::pointer(0));
  statements.add(Statement::vtableAddr(table, ZC_ASSERT_NONNULL(vtable)));
  statements.add(Statement::zeroInitialize(destination));
  statements.add(Statement::insertField(destination, destination, 0, Operand::localUse(data)));
  statements.add(Statement::insertField(destination, destination, 1, Operand::localUse(table)));
  return true;
}

bool FunctionLowerer::rvalue(uint32_t destination, const mir::MirRvalue& value) {
  switch (value.kind()) {
    case mir::MirRvalueKind::Use:
      ZC_IF_SOME(lowered, operand(value.useValue().operand)) {
        statements.add(Statement::assign(destination, zc::mv(lowered)));
        return true;
      }
      return false;
    case mir::MirRvalueKind::Comparison: {
      const auto& comparison = value.comparisonValue();
      const auto isDiscriminant = [&](const mir::MirOperand& candidate) {
        return candidate.kind() == mir::MirOperandKind::Constant &&
               candidate.constantValue().value.tag() == CanonicalConstValueTag::Integer &&
               module.isTagged(operandType(candidate));
      };
      const bool tagComparison =
          isDiscriminant(comparison.left) || isDiscriminant(comparison.right);
      auto left = tagComparison ? tagOperand(comparison.left) : operand(comparison.left);
      auto right = tagComparison ? tagOperand(comparison.right) : operand(comparison.right);
      if (left == zc::none || right == zc::none) { return false; }
      statements.add(Statement::compare(destination, lirComparisonOpFor(comparison, module.types),
                                        zc::mv(ZC_ASSERT_NONNULL(left)),
                                        zc::mv(ZC_ASSERT_NONNULL(right))));
      return true;
    }
    case mir::MirRvalueKind::Arithmetic: {
      const auto& arithmetic = value.arithmeticValue();
      const auto op = lirArithmeticOpFor(arithmetic, module.types);
      if (op == zc::none) {
        note("integer exponentiation has no native reduction");
        return false;
      }
      auto left = operand(arithmetic.left);
      auto right = operand(arithmetic.right);
      if (left == zc::none || right == zc::none) { return false; }
      statements.add(Statement::arithmetic(destination, ZC_ASSERT_NONNULL(op),
                                           zc::mv(ZC_ASSERT_NONNULL(left)),
                                           zc::mv(ZC_ASSERT_NONNULL(right))));
      return true;
    }
    case mir::MirRvalueKind::NominalAggregate:
      return construct(destination, value.nominalAggregateValue());
    case mir::MirRvalueKind::Erase: {
      const auto& erasure = value.eraseValue();
      return erase(destination, erasure.source, erasure.sourceType, erasure.targetType);
    }
    case mir::MirRvalueKind::ErrorUnion: {
      const auto& construction = value.errorUnionValue();
      auto payload = operand(construction.payload);
      if (payload == zc::none) { return false; }
      const auto index =
          construction.tag == 0 || construction.successType == construction.residualType ? 1u : 2u;
      statements.add(Statement::zeroInitialize(destination));
      statements.add(Statement::insertField(
          destination, destination, 0,
          integerOperand(integerType(IntegerBitWidth::Bit32), construction.tag)));
      statements.add(Statement::insertField(destination, destination, index,
                                            zc::mv(ZC_ASSERT_NONNULL(payload))));
      return true;
    }
    case mir::MirRvalueKind::ExtractField: {
      const auto& extract = value.extractFieldValue();
      auto lowered = operand(extract.source);
      if (lowered == zc::none) { return false; }
      const auto ordinal = materialize(zc::mv(ZC_ASSERT_NONNULL(lowered)));
      const auto sourceType = local(ordinal);
      if (sourceType == zc::none ||
          ZC_ASSERT_NONNULL(sourceType).kind() != ValueTypeKind::Aggregate) {
        note("field extraction requires a materialized aggregate");
        return false;
      }
      const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(sourceType));
      const auto index = module.extractionIndex(operandType(extract.source), extract.fieldIndex,
                                                extract.resultType);
      if (index >= fields.size() || fields[index].type != local(destination)) { return false; }
      statements.add(Statement::extractField(destination, ordinal, index));
      return true;
    }
    case mir::MirRvalueKind::Discriminant: {
      auto source = read(value.discriminantValue().source);
      if (source == zc::none) return false;
      auto tag = readTag(zc::mv(ZC_ASSERT_NONNULL(source)));
      if (tag == zc::none) return false;
      statements.add(Statement::assign(destination, zc::mv(ZC_ASSERT_NONNULL(tag))));
      return true;
    }
    case mir::MirRvalueKind::FunctionAddress:
      ZC_IF_SOME(index, module.callable(value.functionAddressValue().function)) {
        statements.add(Statement::functionSymbolAddr(destination, index + 1));
        return true;
      }
      note("function address has no emitted target");
      return false;
  }
  ZC_UNREACHABLE;
}

bool FunctionLowerer::assignment(const mir::MirAssignmentStatement& assignment) {
  if (assignment.destination.projections().size() == 0) {
    return rvalue(assignment.destination.local().ordinal(), assignment.value);
  }
  if (assignment.value.kind() == mir::MirRvalueKind::Use) {
    ZC_IF_SOME(value, operand(assignment.value.useValue().operand)) {
      return write(assignment.destination, zc::mv(value));
    }
    return false;
  }
  ZC_IF_SOME(carrier, module.carrier(assignment.destination.resultType())) {
    const auto slot = temporary(carrier);
    return rvalue(slot, assignment.value) && write(assignment.destination, Operand::localUse(slot));
  }
  return false;
}

bool FunctionLowerer::statement(const mir::MirStatement& statement) {
  switch (statement.kind()) {
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead:
    case mir::MirStatementKind::UnsafeScopeBoundary:
    case mir::MirStatementKind::Deinitialize:
      // These operations record logical storage and move state.
      return true;
    case mir::MirStatementKind::Assign:
      note("assignment has no native representation for its operands or result");
      return assignment(statement.assignmentValue());
    case mir::MirStatementKind::BorrowCreation: {
      note("borrow source does not have addressable native storage");
      const auto& borrow = statement.borrowCreationValue();
      if (borrow.kind == mir::MirBorrowKind::Mutable) {
        freshMutableBorrow = borrow.destination.local();
      }
      const auto source = addressSlot(borrow.source);
      return source != zc::none &&
             write(borrow.destination, Operand::localUse(ZC_ASSERT_NONNULL(source)));
    }
    case mir::MirStatementKind::SetDiscriminant: {
      note("enum discriminant has no verified native representation");
      const auto& discriminant = statement.setDiscriminantValue();
      const auto tag = module.discriminant(discriminant.variant);
      if (tag == zc::none) { return false; }
      auto tagValue = integerOperand(integerType(IntegerBitWidth::Bit32), ZC_ASSERT_NONNULL(tag));
      const auto carrier = module.carrier(discriminant.destination.resultType());
      if (carrier == zc::none) { return false; }
      if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Integer) {
        return write(discriminant.destination,
                     integerOperand(ZC_ASSERT_NONNULL(carrier), ZC_ASSERT_NONNULL(tag)));
      }
      const auto destination = address(discriminant.destination);
      if (destination == zc::none) { return false; }
      const auto [slot, offset] = ZC_ASSERT_NONNULL(destination);
      statements.add(Statement::storeField(slot, zc::mv(tagValue), offset));
      return true;
    }
  }
  ZC_UNREACHABLE;
}

zc::Maybe<LirBlockId> FunctionLowerer::target(mir::MirBlockId id) const {
  if (!id.isValid() || id.ordinal() > source.blocks.size()) { return zc::none; }
  return LirBlockId::fromOrdinal(id.ordinal());
}

zc::Maybe<Terminator> FunctionLowerer::returnValue(const mir::MirReturnTerminator& value) {
  if (returnCarrier.kind() == ValueTypeKind::Unit) { return Terminator::returnVoid(); }
  if (value.value == zc::none) { return zc::none; }
  const auto& result = ZC_ASSERT_NONNULL(value.value);
  if (wrapSuccess) {
    auto payload = operand(result);
    if (payload == zc::none) { return zc::none; }
    const auto slot = temporary(returnCarrier);
    statements.add(Statement::zeroInitialize(slot));
    statements.add(Statement::insertField(slot, slot, 1, zc::mv(ZC_ASSERT_NONNULL(payload))));
    return Terminator::returnLocal(slot);
  }
  auto lowered = operand(result);
  if (lowered == zc::none) { return zc::none; }
  auto& returned = ZC_ASSERT_NONNULL(lowered);
  if (returned.isStringConstant()) {
    return Terminator::returnString(zc::mv(returned).releaseStringConstant());
  }
  if (!returned.isConstant() || returned.isAggregateConstant()) {
    return Terminator::returnLocal(materialize(zc::mv(returned)));
  }
  if (returned.isFloatConstant()) { return Terminator::returnFloat(returned.floatConstantValue()); }
  return Terminator::returnInteger(returned.constantValue());
}

zc::Maybe<Terminator> FunctionLowerer::switchInt(const mir::MirSwitchIntTerminator& value) {
  const auto discriminantType = operandType(value.discriminant);
  auto operandValue = module.isTagged(discriminantType) ? tagOperand(value.discriminant)
                                                        : operand(value.discriminant);
  auto fallback = target(value.defaultTarget);
  if (operandValue == zc::none || fallback == zc::none) { return zc::none; }
  const auto discr = materialize(zc::mv(ZC_ASSERT_NONNULL(operandValue)));
  const auto carrier = local(discr);
  if (carrier == zc::none || ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Integer) {
    return zc::none;
  }
  zc::Vector<SwitchArm> arms;
  for (const auto& arm : value.arms) {
    const auto armTarget = target(arm.target);
    const auto bits =
        module.switchBits(arm.value, operandType(value.discriminant), ZC_ASSERT_NONNULL(carrier));
    if (armTarget == zc::none || bits == zc::none) { return zc::none; }
    arms.add(SwitchArm{ZC_ASSERT_NONNULL(bits), ZC_ASSERT_NONNULL(armTarget)});
  }
  if (arms.empty()) { return Terminator::gotoBlock(ZC_ASSERT_NONNULL(fallback)); }
  if (ZC_ASSERT_NONNULL(carrier).integerWidth() == IntegerBitWidth::Bit1) {
    auto trueTarget = ZC_ASSERT_NONNULL(fallback);
    auto falseTarget = trueTarget;
    for (const auto& arm : arms) {
      if (arm.bits == 0) {
        falseTarget = arm.target;
      } else if (arm.bits == 1) {
        trueTarget = arm.target;
      } else {
        return zc::none;
      }
    }
    if (trueTarget == ZC_ASSERT_NONNULL(fallback) || falseTarget == ZC_ASSERT_NONNULL(fallback)) {
      return Terminator::condBranch(discr, trueTarget, falseTarget);
    }
  }
  return Terminator::switchInt(discr, ZC_ASSERT_NONNULL(fallback), zc::mv(arms));
}

zc::Maybe<Terminator> FunctionLowerer::directCall(const mir::MirCallTerminator& value) {
  if (value.unwindTarget != zc::none) {
    note("native call lowering does not support unwind edges");
    return zc::none;
  }
  const auto index = module.callable(value.callee);
  if (index == zc::none) {
    note("direct call has no emitted source or monomorphic body");
    return zc::none;
  }
  const auto& callee = module.callables[ZC_ASSERT_NONNULL(index)];
  size_t parameterCount = 0;
  zc::Vector<Operand> operands;
  for (const auto& parameter : callee.body.locals) {
    if (parameter.kind != mir::MirLocalKind::Parameter) { break; }
    if (parameterCount >= value.arguments.size()) {
      note("direct call arity does not match its declared parameters");
      return zc::none;
    }
    const auto& argument = value.arguments[parameterCount++];
    const auto actual = operandType(argument);
    if (actual == parameter.type) {
      auto lowered = operand(argument);
      if (lowered == zc::none) { return zc::none; }
      operands.add(zc::mv(ZC_ASSERT_NONNULL(lowered)));
      continue;
    }
    const auto parameterType = module.typeData(parameter.type);
    const auto parameterCarrier = module.carrier(parameter.type);
    if (parameterType == zc::none || parameterCarrier == zc::none ||
        !ZC_ASSERT_NONNULL(parameterType).is<type::semantic::ExistentialTypeData>()) {
      note("direct call argument type does not match its declared parameter");
      return zc::none;
    }
    const auto existential = temporary(ZC_ASSERT_NONNULL(parameterCarrier));
    if (!erase(existential, argument, actual, parameter.type)) { return zc::none; }
    operands.add(Operand::localUse(existential));
  }
  if (parameterCount != value.arguments.size()) {
    note("direct call arity does not match its declared parameters");
    return zc::none;
  }
  if (callee.body.sourceDefinitionKind == identity::DefinitionKind::Method && parameterCount > 0 &&
      value.arguments[0].kind() != mir::MirOperandKind::Constant &&
      freshMutableBorrow == value.arguments[0].place().local() &&
      value.effect.activatedMutableReceiver() != freshMutableBorrow) {
    note("a fresh mutable receiver borrow has no call activation");
    return zc::none;
  }
  if (value.destination.resultType() != callee.result) {
    note("direct call result type does not match its destination");
    return zc::none;
  }
  const auto returnType = module.carrier(callee.result);
  const auto continuation = target(value.normalTarget);
  if (continuation == zc::none || returnType == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(returnType).kind() == ValueTypeKind::Unit) {
    return Terminator::callVoidFunction(ZC_ASSERT_NONNULL(index), zc::mv(operands),
                                        ZC_ASSERT_NONNULL(continuation));
  }
  if (value.destination.projections().size() != 0) {
    note("a call result requires a whole destination local");
    return zc::none;
  }
  return Terminator::callFunction(ZC_ASSERT_NONNULL(index), value.destination.local().ordinal(),
                                  zc::mv(operands), ZC_ASSERT_NONNULL(continuation));
}

zc::Maybe<Terminator> FunctionLowerer::callPointer(uint32_t pointer,
                                                   const mir::MirPlace& destination,
                                                   mir::MirBlockId continuation,
                                                   zc::Vector<Operand>&& operands) {
  const auto next = target(continuation);
  const auto returnType = module.carrier(destination.resultType());
  if (next == zc::none || returnType == zc::none || destination.projections().size() != 0) {
    return zc::none;
  }
  zc::Vector<ValueType> parameterTypes;
  for (const auto& operand : operands) {
    const auto carrier = operand.isConstant() ? zc::Maybe<ValueType>(operand.constantCarrier())
                                              : local(operand.localOrdinal());
    if (carrier == zc::none) { return zc::none; }
    parameterTypes.add(ZC_ASSERT_NONNULL(carrier));
  }
  const auto result = ZC_ASSERT_NONNULL(returnType);
  return Terminator::indirectCall(
      pointer, result.kind() == ValueTypeKind::Unit ? 0 : destination.local().ordinal(),
      zc::mv(operands), result, zc::mv(parameterTypes), ZC_ASSERT_NONNULL(next));
}

zc::Maybe<Terminator> FunctionLowerer::indirectCall(const mir::MirIndirectCallTerminator& value) {
  const auto field = module.methodSlot(value.interface, value.method);
  if (field == zc::none || value.unwindTarget != zc::none) {
    note("dynamic dispatch requires a verified vtable slot and a normal continuation");
    return zc::none;
  }
  auto receiver = operand(value.receiver);
  if (receiver == zc::none) { return zc::none; }
  auto base = materialize(zc::mv(ZC_ASSERT_NONNULL(receiver)));
  auto receiverType = module.typeData(operandType(value.receiver));
  if (receiverType == zc::none) { return zc::none; }
  using namespace type::semantic;
  if (ZC_ASSERT_NONNULL(receiverType).is<ReferenceTypeData>()) {
    const auto referent = ZC_ASSERT_NONNULL(receiverType).get<ReferenceTypeData>().referent;
    receiverType = module.typeData(referent);
    const auto carrier = module.carrier(referent);
    if (carrier == zc::none) { return zc::none; }
    const auto loaded = temporary(ZC_ASSERT_NONNULL(carrier));
    statements.add(Statement::loadField(loaded, base, 0));
    base = loaded;
  }
  if (receiverType == zc::none || !ZC_ASSERT_NONNULL(receiverType).is<ExistentialTypeData>()) {
    note("dynamic dispatch requires an existential value or a reference to one");
    return zc::none;
  }
  const auto data = temporary(ValueType::pointer(0));
  const auto table = temporary(ValueType::pointer(0));
  const auto function = temporary(ValueType::pointer(0));
  statements.add(Statement::extractField(data, base, 0));
  statements.add(Statement::extractField(table, base, 1));
  statements.add(Statement::vtableSlotLoad(function, table, ZC_ASSERT_NONNULL(field)));
  auto explicitArgs = arguments(value.arguments.asPtr());
  if (explicitArgs == zc::none) { return zc::none; }
  zc::Vector<Operand> operands;
  operands.add(Operand::localUse(data));
  for (auto& argument : ZC_ASSERT_NONNULL(explicitArgs)) { operands.add(zc::mv(argument)); }
  return callPointer(function, value.destination, value.normalTarget, zc::mv(operands));
}

void FunctionLowerer::discoverCodePointers() {
  codeOriginsReady = true;
  auto record = [&](uint32_t slot, DefId definition, uint32_t alias) {
    auto& origin = codeOrigins.findOrCreate(
        slot, [&] { return decltype(codeOrigins)::Entry{slot, CodePointerOrigin{}}; });
    if (origin.assigned) {
      if (origin.definition != definition || origin.alias != alias) { origin.ambiguous = true; }
    } else {
      origin.assigned = true;
      origin.definition = definition;
      origin.alias = alias;
    }
  };
  for (const auto& block : source.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == mir::MirStatementKind::BorrowCreation &&
          statement.borrowCreationValue().kind == mir::MirBorrowKind::Mutable) {
        record(statement.borrowCreationValue().source.local().ordinal(), {}, 0);
      }
      if (statement.kind() != mir::MirStatementKind::Assign) { continue; }
      const auto& assignment = statement.assignmentValue();
      const auto destination = assignment.destination.local().ordinal();
      if (assignment.value.kind() == mir::MirRvalueKind::FunctionAddress &&
          assignment.destination.projections().size() == 0) {
        record(destination, assignment.value.functionAddressValue().function, 0);
      } else if (assignment.value.kind() == mir::MirRvalueKind::Use &&
                 assignment.destination.projections().size() == 0) {
        const auto& operand = assignment.value.useValue().operand;
        if (operand.kind() != mir::MirOperandKind::Constant &&
            operand.place().projections().size() == 0) {
          record(destination, {}, operand.place().local().ordinal());
        } else {
          record(destination, {}, 0);
        }
      } else {
        record(destination, {}, 0);
      }
    }
    const auto& terminator = block.terminator;
    switch (terminator.kind()) {
      case mir::MirTerminatorKind::Call:
        record(terminator.callValue().destination.local().ordinal(), {}, 0);
        break;
      case mir::MirTerminatorKind::IndirectCall:
        record(terminator.indirectCallValue().destination.local().ordinal(), {}, 0);
        break;
      case mir::MirTerminatorKind::CodePointerCall:
        record(terminator.codePointerCallValue().destination.local().ordinal(), {}, 0);
        break;
      default:
        break;
    }
  }
}

zc::Maybe<uint32_t> FunctionLowerer::pointerTarget(const mir::MirOperand& pointer) const {
  if (pointer.kind() == mir::MirOperandKind::Constant ||
      pointer.place().projections().size() != 0) {
    return zc::none;
  }
  auto slot = pointer.place().local().ordinal();
  for (size_t visited = 0; slot != 0 && visited < codeOrigins.size(); ++visited) {
    const auto found = codeOrigins.find(slot);
    if (found == zc::none || ZC_ASSERT_NONNULL(found).ambiguous) { return zc::none; }
    const auto& origin = ZC_ASSERT_NONNULL(found);
    if (origin.definition.isValid()) { return module.callable(origin.definition); }
    slot = origin.alias;
  }
  return zc::none;
}

zc::Maybe<Terminator> FunctionLowerer::codePointerCall(
    const mir::MirCodePointerCallTerminator& value) {
  if (value.unwindTarget != zc::none) { return zc::none; }
  const auto data = module.typeData(operandType(value.function));
  if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::FunctionTypeData>()) {
    note("a code pointer requires a verified function signature");
    return zc::none;
  }
  const auto& signature = ZC_ASSERT_NONNULL(data).get<type::semantic::FunctionTypeData>();
  if (signature.parameters.size() > value.arguments.size() ||
      signature.success != value.destination.resultType() || signature.raises != zc::none) {
    note("the code pointer signature does not agree with the call");
    return zc::none;
  }
  for (size_t index = 0; index < signature.parameters.size(); ++index) {
    if (signature.parameters[index] != operandType(value.arguments[index])) { return zc::none; }
  }
  if (!codeOriginsReady) { discoverCodePointers(); }
  ZC_IF_SOME(index, pointerTarget(value.function)) {
    const auto& callable = module.callables[index];
    if (callable.result != signature.success) { return zc::none; }
    size_t parameter = 0;
    for (const auto& local : callable.body.locals) {
      if (local.kind != mir::MirLocalKind::Parameter) { break; }
      if (parameter >= value.arguments.size() ||
          local.type != operandType(value.arguments[parameter])) {
        note("the code pointer's physical parameters do not match its arguments");
        return zc::none;
      }
      ++parameter;
    }
    if (parameter != value.arguments.size()) { return zc::none; }
  } else if (signature.parameters.size() != value.arguments.size()) {
    note("closure capture arguments require a known physical function signature");
    return zc::none;
  }
  auto pointer = operand(value.function);
  auto operands = arguments(value.arguments.asPtr());
  if (pointer == zc::none || operands == zc::none) { return zc::none; }
  return callPointer(materialize(zc::mv(ZC_ASSERT_NONNULL(pointer))), value.destination,
                     value.normalTarget, zc::mv(ZC_ASSERT_NONNULL(operands)));
}

zc::Maybe<Terminator> FunctionLowerer::taskSpawn(const mir::MirTaskSpawnTerminator& value) {
  const auto index = module.callable(value.entry);
  if (index == zc::none) {
    note("task spawn entry does not resolve to an emitted function");
    return zc::none;
  }
  const auto& entry = module.callables[ZC_ASSERT_NONNULL(index)];
  auto argument = operand(value.argument);
  auto continuation = target(value.normalTarget);
  if (argument == zc::none || continuation == zc::none ||
      value.destination.projections().size() != 0) {
    return zc::none;
  }
  const auto pointer = ValueType::pointer(0);
  const auto thunk = temporary(pointer);
  uint32_t thunkIndex = ZC_ASSERT_NONNULL(index);
  ZC_IF_SOME(adapter, entry.taskThunkIndex) { thunkIndex = adapter; }
  statements.add(Statement::functionSymbolAddr(thunk, thunkIndex + 1));
  zc::Vector<Operand> operands;
  operands.add(Operand::localUse(thunk));
  operands.add(zc::mv(ZC_ASSERT_NONNULL(argument)));
  return Terminator::externCall(module.declareTaskRuntimeSymbol(true),
                                value.destination.local().ordinal(), zc::mv(operands),
                                ZC_ASSERT_NONNULL(continuation));
}

zc::Maybe<Terminator> FunctionLowerer::taskJoin(const mir::MirTaskJoinTerminator& value) {
  auto handle = operand(value.handle);
  const auto continuation = target(value.normalTarget);
  if (handle == zc::none || continuation == zc::none ||
      value.destination.projections().size() != 0) {
    return zc::none;
  }
  zc::Vector<Operand> operands;
  operands.add(zc::mv(ZC_ASSERT_NONNULL(handle)));
  return Terminator::externCall(module.declareTaskRuntimeSymbol(false),
                                value.destination.local().ordinal(), zc::mv(operands),
                                ZC_ASSERT_NONNULL(continuation));
}

zc::Maybe<Terminator> FunctionLowerer::terminator(const mir::MirTerminator& terminator) {
  switch (terminator.kind()) {
    case mir::MirTerminatorKind::Return:
      note("return value has no native representation");
      return returnValue(terminator.returnValue());
    case mir::MirTerminatorKind::Goto:
      ZC_IF_SOME(next, target(terminator.gotoValue().target)) {
        return Terminator::gotoBlock(next);
      }
      return zc::none;
    case mir::MirTerminatorKind::SwitchInt:
      note("switch discriminant or arm has no integer representation");
      return switchInt(terminator.switchIntValue());
    case mir::MirTerminatorKind::Call:
      note("direct call has no native argument, destination, or continuation representation");
      return directCall(terminator.callValue());
    case mir::MirTerminatorKind::IndirectCall:
      note("indirect call has no native signature or receiver representation");
      return indirectCall(terminator.indirectCallValue());
    case mir::MirTerminatorKind::CodePointerCall:
      note("code pointer call has no native signature representation");
      return codePointerCall(terminator.codePointerCallValue());
    case mir::MirTerminatorKind::TaskSpawn:
      note("task spawn has no freestanding runtime ABI representation");
      return taskSpawn(terminator.taskSpawnValue());
    case mir::MirTerminatorKind::TaskJoin:
      note("task join has no freestanding runtime ABI representation");
      return taskJoin(terminator.taskJoinValue());
    case mir::MirTerminatorKind::Unreachable:
      return Terminator::unreachable();
  }
  ZC_UNREACHABLE;
}

zc::OneOf<Function, UnsupportedFeature, InvalidMir> FunctionLowerer::lower(
    zc::String&& symbol, bool internal, SemanticTypeId resultType) {
  if (module.typeData(resultType) == zc::none) {
    return InvalidMir{zc::str("result type does not belong to the semantic type store")};
  }
  const auto result = module.carrier(resultType);
  if (result == zc::none) {
    return UnsupportedFeature{zc::str("return type has no native ABI carrier")};
  }
  returnCarrier = ZC_ASSERT_NONNULL(result);
  wrapSuccess = resultType != source.resultType;
  escapingErasure = module.returnsExistential(resultType);
  for (const auto& sourceLocal : source.locals) {
    const bool parameter = sourceLocal.kind == mir::MirLocalKind::Parameter;
    if (sourceLocal.id.ordinal() != parameters.size() + locals.size() + 1 ||
        (parameter && !locals.empty())) {
      return InvalidMir{zc::str("non-dense local IDs or parameter declared after body locals")};
    }
    if (module.typeData(sourceLocal.type) == zc::none) {
      return InvalidMir{zc::str("local ", sourceLocal.id.ordinal(),
                                " type does not belong to the semantic type store")};
    }
    const auto localType = module.carrier(sourceLocal.type);
    if (localType == zc::none) {
      return UnsupportedFeature{
          zc::str("local ", sourceLocal.id.ordinal(), " has no native ABI carrier")};
    }
    const auto slot = ZC_ASSERT_NONNULL(localType).kind() == ValueTypeKind::Unit
                          ? integerType(IntegerBitWidth::Bit1)
                          : ZC_ASSERT_NONNULL(localType);
    (parameter ? parameters : locals).add(Local(sourceLocal.id.ordinal(), slot));
  }
  if (source.blocks.empty()) { return InvalidMir{zc::str("MIR function has no entry block")}; }
  zc::Vector<BasicBlock> blocks(source.blocks.size());
  for (const auto& block : source.blocks) {
    const auto id = target(block.id);
    if (id == zc::none || block.id.ordinal() != blocks.size() + 1) {
      return InvalidMir{zc::str("MIR function has a non-dense block ID")};
    }
    freshMutableBorrow = zc::none;
    uint32_t statementIndex = 0;
    for (const auto& item : block.statements) {
      ++statementIndex;
      if (!statement(item)) {
        return UnsupportedFeature{
            zc::str("block ", block.id.ordinal(), " statement ", statementIndex, ": ", failure)};
      }
    }
    note("terminator has an unresolved continuation");
    auto ending = terminator(block.terminator);
    if (ending == zc::none) {
      return UnsupportedFeature{zc::str("block ", block.id.ordinal(), ": ", failure)};
    }
    blocks.add(
        BasicBlock(ZC_ASSERT_NONNULL(id), zc::mv(statements), zc::mv(ZC_ASSERT_NONNULL(ending))));
  }
  auto function = Function(source.owner, zc::mv(symbol), returnCarrier, zc::mv(parameters),
                           zc::mv(locals), zc::mv(blocks));
  if (internal) { return zc::mv(function).withLinkage(FunctionLinkage::Internal); }
  return function;
}

LoweringResult ModuleLowerer::lower(zc::ArrayPtr<const mir::MirFunction> functions,
                                    zc::ArrayPtr<const InstanceBody> instances) {
  for (const auto& function : functions) {
    if (generic(function)) { continue; }
    if (sourceIndices.find(function.owner) != zc::none) {
      return InvalidMir{zc::str("duplicate source function identity")};
    }
    const auto index = static_cast<uint32_t>(callables.size());
    sourceIndices.insert(function.owner, index);
    callables.add(Callable{function, zc::str("zom.function.", index), false, function.resultType});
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
    callables.add(
        Callable{instance.body, zc::mv(ZC_ASSERT_NONNULL(name)), true, instance.body.resultType});
  }
  if (callables.empty()) { return UnsupportedFeature{zc::str("module has no concrete function")}; }
  markReferences();
  for (const auto& callable : callables) {
    if (!discoverTypes(callable.body)) {
      return InvalidMir{zc::str("conflicting native layout facts at ", callable.symbol)};
    }
  }
  if (!discoverCallResults()) {
    return InvalidMir{zc::str("conflicting native call result types")};
  }
  zc::Maybe<uint32_t> stringEntry;
  ZC_IF_SOME(entry, selectEntry()) {
    if (carrier(callables[entry].result) == ValueType::pointer(0)) {
      stringEntry = entry;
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
  zc::Vector<Function> lowered(callables.size() + adapted.size() + (stringEntry != zc::none));
  for (auto& callable : callables) {
    const auto symbol = zc::str(callable.symbol);
    auto result = FunctionLowerer(*this, callable.body)
                      .lower(zc::mv(callable.symbol), callable.taskEntry, callable.result);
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
  ZC_IF_SOME(index, stringEntry) {
    // The process entry ABI consumes an exit status. Call the string producer
    // and return a stable success status independent of the string's address.
    auto call = Terminator::callFunction(index, 1, {}, done);
    const auto status = integerType(IntegerBitWidth::Bit32);
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(body, zc::mv(ZC_ASSERT_NONNULL(call))));
    blocks.add(BasicBlock(
        done, Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0)))));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    lowered.add(Function(callables[index].body.owner, zc::str("zom.module_init"), status, {},
                         zc::mv(locals), zc::mv(blocks)));
  }
  return Module(zc::mv(layouts), zc::mv(lowered), zc::mv(vtables), zc::mv(globals),
                zc::mv(externalSymbols));
}

}  // namespace

LoweringResult MirToLirLowering::lowerModule(zc::ArrayPtr<const mir::MirFunction> functions,
                                             const type::SemanticTypeStore& types,
                                             zc::Maybe<const target::CanonicalTargetSpec&> target,
                                             zc::ArrayPtr<const InstanceBody> instances,
                                             LoweringMetadata metadata) {
  uint32_t pointerBytes = 8;
  ZC_IF_SOME(specification, target) {
    const auto profile = artifact::artifactExecutionProfileFromTargetSpec(specification);
    if (profile == zc::none) {
      return UnsupportedFeature{zc::str("no native ABI for target ", specification.triple())};
    }
    pointerBytes = ZC_ASSERT_NONNULL(profile).pointerWidthBits() / 8;
  }
  return ModuleLowerer(types, metadata, pointerBytes).lower(functions, instances);
}

}  // namespace zomlang::compiler::lir
