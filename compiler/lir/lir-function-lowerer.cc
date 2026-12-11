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

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/mir-operand-type.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

using checker::signature::CanonicalConstValueTag;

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
  struct DropFlag final {
    const mir::MirPlace& place;
    uint32_t slot;
  };

  void declareDropFlags();
  void updateDropFlags(const mir::MirPlace& place, bool initialized);
  void finishBlock(LirBlockId block, Terminator ending);
  bool lowerClosureDrops(mir::MirBlockId origin, zc::Maybe<uint32_t> beforeStatement,
                         LirBlockId& current);
  bool lowerClosureDrop(const ClosureDropAction& drop, LirBlockId& current);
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
  bool constructOrderedAggregate(uint32_t destination, SemanticTypeId type,
                                 zc::ArrayPtr<const mir::MirOperand> elements);
  bool erase(uint32_t destination, const mir::MirOperand& value, SemanticTypeId sourceType,
             SemanticTypeId targetType);
  bool upcastExistential(uint32_t destination, const mir::MirOperand& value,
                         const type::semantic::ExistentialTypeData& from,
                         const type::semantic::ExistentialTypeData& to);
  void buildExistential(uint32_t destination, uint32_t data, uint32_t table);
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
  zc::Vector<BasicBlock> blocks;
  zc::Vector<BasicBlock> cleanupBlocks;
  zc::Vector<DropFlag> dropFlags;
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
      case mir::MirProjectionKind::Field:
      case mir::MirProjectionKind::PositionalField: {
        // A type used only behind a reference has no recipe until its carrier is resolved.
        const auto aggregate = module.carrier(projection.inputType());
        if (aggregate == zc::none ||
            ZC_ASSERT_NONNULL(aggregate).kind() != ValueTypeKind::Aggregate) {
          return zc::none;
        }
        const zc::Maybe<uint32_t> field =
            projection.kind() == mir::MirProjectionKind::Field
                ? module.fieldIndex(projection.inputType(), projection.fieldValue().field)
                : zc::Maybe<uint32_t>(module.extractionIndex(
                      projection.inputType(), projection.positionalFieldValue().index,
                      projection.resultType()));
        const auto fields = module.layouts.fields(ZC_ASSERT_NONNULL(aggregate));
        if (field == zc::none || ZC_ASSERT_NONNULL(field) >= fields.size()) { return zc::none; }
        if (module.carrier(projection.resultType()) != fields[ZC_ASSERT_NONNULL(field)].type) {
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
        if (element == zc::none || length == 0 || length > kMaxNativeFixedArrayLength) {
          return zc::none;
        }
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
  if (value.kind() != mir::MirOperandKind::Constant) {
    auto result = read(value.place());
    if (value.kind() == mir::MirOperandKind::Move) updateDropFlags(value.place(), false);
    return zc::mv(result);
  }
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
  const auto carrier = local(destination);
  if (carrier == zc::none) { return false; }
  if (ZC_ASSERT_NONNULL(carrier).kind() == ValueTypeKind::Integer && module.isTagged(value.type)) {
    if (value.elements.size() != 1) { return false; }
    const auto index = module.aggregateIndex(value, 0);
    if (index == zc::none || ZC_ASSERT_NONNULL(index) != 0) { return false; }
    auto tag = operand(value.elements[0].operand);
    if (tag == zc::none) { return false; }
    statements.add(Statement::assign(destination, zc::mv(ZC_ASSERT_NONNULL(tag))));
    return true;
  }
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

bool FunctionLowerer::constructOrderedAggregate(uint32_t destination, SemanticTypeId type,
                                                zc::ArrayPtr<const mir::MirOperand> elements) {
  const auto carrier = module.carrier(type);
  if (carrier == zc::none || carrier != local(destination) ||
      ZC_ASSERT_NONNULL(carrier).kind() != ValueTypeKind::Aggregate ||
      module.layouts.fields(ZC_ASSERT_NONNULL(carrier)).size() != elements.size()) {
    return false;
  }
  auto fields = arguments(elements);
  if (fields == zc::none) { return false; }
  const auto construction = temporary(ZC_ASSERT_NONNULL(carrier));
  statements.add(Statement::zeroInitialize(construction));
  uint32_t index = 0;
  for (auto& field : ZC_ASSERT_NONNULL(fields)) {
    statements.add(Statement::insertField(construction, construction, index++, zc::mv(field)));
  }
  statements.add(Statement::assign(destination, Operand::localUse(construction)));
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
  ZC_IF_SOME(from, module.existential(sourceType)) {
    ZC_IF_SOME(to, module.existential(targetType)) {
      return upcastExistential(destination, value, from, to);
    }
    return false;
  }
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
  buildExistential(destination, data, table);
  return true;
}

bool FunctionLowerer::upcastExistential(uint32_t destination, const mir::MirOperand& value,
                                        const type::semantic::ExistentialTypeData& from,
                                        const type::semantic::ExistentialTypeData& to) {
  if (!from.additionalInterfaces.empty() || !to.additionalInterfaces.empty()) return false;
  auto lowered = operand(value);
  if (lowered == zc::none) return false;
  const auto sourceSlot = materialize(zc::mv(ZC_ASSERT_NONNULL(lowered)));
  const auto pointer = ValueType::pointer(0);
  const auto data = temporary(pointer);
  const auto sourceTable = temporary(pointer);
  statements.add(Statement::extractField(data, sourceSlot, 0));
  statements.add(Statement::extractField(sourceTable, sourceSlot, 1));
  auto targetTable = sourceTable;
  const auto sourceKey = principalKey(from);
  const auto targetKey = principalKey(to);
  if (sourceKey != targetKey) {
    const auto slot = module.upcastSlot(sourceKey, targetKey);
    if (slot == zc::none) {
      note("the existential does not have a super vtable slot in this module");
      return false;
    }
    targetTable = temporary(pointer);
    statements.add(Statement::vtableSlotLoad(targetTable, sourceTable, ZC_ASSERT_NONNULL(slot)));
  }
  buildExistential(destination, data, targetTable);
  return true;
}

void FunctionLowerer::buildExistential(uint32_t destination, uint32_t data, uint32_t table) {
  statements.add(Statement::zeroInitialize(destination));
  statements.add(Statement::insertField(destination, destination, 0, Operand::localUse(data)));
  statements.add(Statement::insertField(destination, destination, 1, Operand::localUse(table)));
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
    case mir::MirRvalueKind::TupleAggregate: {
      const auto& tuple = value.tupleAggregateValue();
      return constructOrderedAggregate(destination, tuple.type, tuple.elements.asPtr());
    }
    case mir::MirRvalueKind::ArrayAggregate: {
      const auto& array = value.arrayAggregateValue();
      return constructOrderedAggregate(destination, array.type, array.elements.asPtr());
    }
    case mir::MirRvalueKind::ClosureEnvironment: {
      const auto& environment = value.closureEnvironmentValue();
      return constructOrderedAggregate(destination, environment.resultType,
                                       environment.elements.asPtr());
    }
    case mir::MirRvalueKind::TakeClosureEnvironment: {
      ZC_IF_SOME(source, read(value.takeClosureEnvironmentValue().source)) {
        statements.add(Statement::assign(destination, zc::mv(source)));
        return true;
      }
      return false;
    }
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
  ZC_IF_SOME(environment, value.effect.consumedClosureEnvironment()) {
    const auto& local = source.locals[environment.ordinal() - 1];
    updateDropFlags(mir::MirPlace(environment, local.type, {}, local.type), false);
  }
  updateDropFlags(value.destination, true);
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
  updateDropFlags(destination, true);
  return Terminator::indirectCall(
      pointer, result.kind() == ValueTypeKind::Unit ? 0 : destination.local().ordinal(),
      zc::mv(operands), result, zc::mv(parameterTypes), ZC_ASSERT_NONNULL(next));
}

zc::Maybe<Terminator> FunctionLowerer::indirectCall(const mir::MirIndirectCallTerminator& value) {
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
  const auto& existential = ZC_ASSERT_NONNULL(receiverType).get<ExistentialTypeData>();
  const auto field = module.methodSlot(existential, value.interface, value.method);
  if (field == zc::none || value.unwindTarget != zc::none) {
    note("dynamic dispatch requires a verified vtable slot and a normal continuation");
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

bool containsDropPlace(const mir::MirPlace& outer, const mir::MirPlace& inner) {
  if (outer.local() != inner.local() || outer.projections().size() > inner.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < outer.projections().size(); ++index) {
    const auto& left = outer.projections()[index];
    const auto& right = inner.projections()[index];
    if (left.kind() != right.kind()) return false;
    switch (left.kind()) {
      case mir::MirProjectionKind::Field:
        if (left.fieldValue().field != right.fieldValue().field) return false;
        break;
      case mir::MirProjectionKind::PositionalField:
        if (left.positionalFieldValue() != right.positionalFieldValue()) return false;
        break;
      case mir::MirProjectionKind::Downcast:
        if (left.downcastValue().variant != right.downcastValue().variant) return false;
        break;
      case mir::MirProjectionKind::Index:
      case mir::MirProjectionKind::Dereference:
      case mir::MirProjectionKind::Subslice:
        return false;
    }
  }
  return true;
}

bool sameDropPlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  return left.projections().size() == right.projections().size() && containsDropPlace(left, right);
}

void FunctionLowerer::declareDropFlags() {
  const auto carrier = integerType(IntegerBitWidth::Bit1);
  for (const auto& drop : module.metadata.closureDrops) {
    if (drop.owner != source.owner || !drop.conditional) continue;
    bool declared = false;
    for (const auto& flag : dropFlags) {
      if (sameDropPlace(flag.place, drop.place)) {
        declared = true;
        break;
      }
    }
    if (declared) continue;
    const auto slot = temporary(carrier);
    const bool parameter =
        source.locals[drop.place.local().ordinal() - 1].kind == mir::MirLocalKind::Parameter;
    statements.add(Statement::assign(slot, integerOperand(carrier, parameter ? 1 : 0)));
    dropFlags.add(DropFlag{drop.place, slot});
  }
}

void FunctionLowerer::updateDropFlags(const mir::MirPlace& place, bool initialized) {
  if (dropFlags.empty()) return;
  const auto carrier = integerType(IntegerBitWidth::Bit1);
  for (const auto& flag : dropFlags) {
    if (containsDropPlace(place, flag.place) ||
        (!initialized && containsDropPlace(flag.place, place))) {
      statements.add(Statement::assign(flag.slot, integerOperand(carrier, initialized ? 1 : 0)));
    }
  }
}

void FunctionLowerer::finishBlock(LirBlockId block, Terminator ending) {
  auto& list = block.ordinal() <= source.blocks.size() ? blocks : cleanupBlocks;
  list.add(BasicBlock(block, zc::mv(statements), zc::mv(ending)));
}

bool FunctionLowerer::lowerClosureDrop(const ClosureDropAction& drop, LirBlockId& current) {
  const auto index = module.callable(drop.deinitializer);
  if (index == zc::none) return false;
  const auto& callee = module.callables[ZC_ASSERT_NONNULL(index)];
  if (callee.body.sourceDefinitionKind != identity::DefinitionKind::Destructor ||
      module.carrier(callee.result) != ValueType::unit()) {
    return false;
  }
  auto nextOrdinal = static_cast<uint32_t>(source.blocks.size() + cleanupBlocks.size() + 1);
  if (current.ordinal() > source.blocks.size()) ++nextOrdinal;
  if (drop.conditional) {
    zc::Maybe<uint32_t> condition;
    for (const auto& flag : dropFlags) {
      if (sameDropPlace(flag.place, drop.place)) {
        condition = flag.slot;
        break;
      }
    }
    if (condition == zc::none) return false;
    const auto action = LirBlockId::fromOrdinal(nextOrdinal++);
    const auto skip = LirBlockId::fromOrdinal(nextOrdinal);
    if (action == zc::none || skip == zc::none) return false;
    finishBlock(current,
                Terminator::condBranch(ZC_ASSERT_NONNULL(condition), ZC_ASSERT_NONNULL(action),
                                       ZC_ASSERT_NONNULL(skip)));
    current = ZC_ASSERT_NONNULL(action);
  }
  const auto continuation = LirBlockId::fromOrdinal(nextOrdinal);
  if (continuation == zc::none) return false;
  zc::Vector<Operand> arguments;
  if (!callee.body.locals.empty() && callee.body.locals[0].kind == mir::MirLocalKind::Parameter) {
    const auto data = module.typeData(callee.body.locals[0].type);
    using type::semantic::ReferenceTypeData;
    if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<ReferenceTypeData>() ||
        ZC_ASSERT_NONNULL(data).get<ReferenceTypeData>().referent != drop.place.resultType()) {
      return false;
    }
    const auto address = addressSlot(drop.place);
    if (address == zc::none) return false;
    arguments.add(Operand::localUse(ZC_ASSERT_NONNULL(address)));
  }
  updateDropFlags(drop.place, false);
  auto call = Terminator::callVoidFunction(ZC_ASSERT_NONNULL(index), zc::mv(arguments),
                                           ZC_ASSERT_NONNULL(continuation));
  if (call == zc::none) return false;
  finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(call)));
  current = ZC_ASSERT_NONNULL(continuation);
  return true;
}

bool FunctionLowerer::lowerClosureDrops(mir::MirBlockId block, zc::Maybe<uint32_t> beforeStatement,
                                        LirBlockId& current) {
  for (const auto& drop : module.metadata.closureDrops) {
    if (drop.owner == source.owner && drop.block == block &&
        drop.beforeStatement == beforeStatement && !lowerClosureDrop(drop, current)) {
      return false;
    }
  }
  return true;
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
  for (const auto& block : source.blocks) {
    const auto id = target(block.id);
    if (id == zc::none || block.id.ordinal() != blocks.size() + 1) {
      return InvalidMir{zc::str("MIR function has a non-dense block ID")};
    }
    auto current = ZC_ASSERT_NONNULL(id);
    if (blocks.empty()) declareDropFlags();
    freshMutableBorrow = zc::none;
    uint32_t statementIndex = 0;
    for (const auto& item : block.statements) {
      if (!lowerClosureDrops(block.id, statementIndex, current)) {
        return UnsupportedFeature{zc::str("closure scope cleanup has no native representation")};
      }
      ++statementIndex;
      if (!statement(item)) {
        return UnsupportedFeature{
            zc::str("block ", block.id.ordinal(), " statement ", statementIndex, ": ", failure)};
      }
      if (!dropFlags.empty()) {
        if (item.kind() == mir::MirStatementKind::Assign) {
          updateDropFlags(item.assignmentValue().destination, true);
        } else if (item.kind() == mir::MirStatementKind::Deinitialize) {
          updateDropFlags(item.deinitializeValue().destination, false);
        } else if (item.kind() == mir::MirStatementKind::StorageDead) {
          const auto local = item.storageLocal();
          const auto type = source.locals[local.ordinal() - 1].type;
          updateDropFlags(mir::MirPlace(local, type, {}, type), false);
        }
      }
    }
    note("terminator has an unresolved continuation");
    auto ending = terminator(block.terminator);
    if (ending == zc::none) {
      return UnsupportedFeature{zc::str("block ", block.id.ordinal(), ": ", failure)};
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Return &&
        !lowerClosureDrops(block.id, zc::none, current)) {
      return UnsupportedFeature{zc::str("closure return cleanup has no native representation")};
    }
    finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(ending)));
  }
  for (auto& block : cleanupBlocks) blocks.add(zc::mv(block));
  auto function = Function(source.owner, zc::mv(symbol), returnCarrier, zc::mv(parameters),
                           zc::mv(locals), zc::mv(blocks));
  if (internal) { return zc::mv(function).withLinkage(FunctionLinkage::Internal); }
  return function;
}

}  // namespace

zc::OneOf<Function, UnsupportedFeature, InvalidMir> lowerFunction(ModuleLowerer& module,
                                                                  const mir::MirFunction& source,
                                                                  zc::String&& symbol,
                                                                  bool internal,
                                                                  SemanticTypeId resultType) {
  return FunctionLowerer(module, source).lower(zc::mv(symbol), internal, resultType);
}

}  // namespace zomlang::compiler::lir::detail
