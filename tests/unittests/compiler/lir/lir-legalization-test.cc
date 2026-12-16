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
// See the License for the specific language governing permissions and
// limitations under the License.

// Phase F1 general MIR-to-LIR legalization: constant non-negative integer
// exponentiation, zero-sized aggregate/error-union compaction, and
// alias-safe error-union staging. These tests construct verified MIR shapes
// directly through the public algebra.

#include "compiler/basic/sort.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/ir/ir-identity.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

namespace semantic = type::semantic;
using checker::signature::CanonicalConstValue;
using checker::signature::IntegerSign;
using identity::SemanticTypeId;

constexpr ir::CompactSpan kMirSpan{ir::SourceFileId::ModuleSource, 1, 7};

mir::MirLocalId mirLocal(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(ordinal));
}

mir::MirBlockId mirBlock(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(ordinal));
}

mir::MirSourceScopeId mirScope() {
  return ZC_REQUIRE_NONNULL(mir::MirSourceScopeId::fromOrdinal(1));
}

mir::MirPlace place(uint32_t ordinal, SemanticTypeId type) {
  return mir::MirPlace(mirLocal(ordinal), type, {}, type);
}

CanonicalConstValue canonicalInteger(uint64_t value, IntegerSign sign = IntegerSign::NonNegative) {
  uint8_t bytes[8];
  size_t count = 0;
  do {
    bytes[7 - count] = static_cast<uint8_t>(value & 0xffU);
    value >>= 8;
    ++count;
  } while (value != 0);
  auto magnitude = zc::heapArray<uint8_t>(count);
  for (size_t index = 0; index < count; ++index) { magnitude[index] = bytes[8 - count + index]; }
  return CanonicalConstValue::integer({sign, zc::mv(magnitude)});
}

CanonicalConstValue oversizedInteger() {
  auto bytes = zc::heapArray<uint8_t>(9);
  for (size_t index = 0; index < bytes.size(); ++index) { bytes[index] = 0; }
  bytes[0] = 1;
  return CanonicalConstValue::integer({IntegerSign::NonNegative, zc::mv(bytes)});
}

mir::MirOperand integerUse(SemanticTypeId type, uint64_t magnitude,
                           IntegerSign sign = IntegerSign::NonNegative) {
  return mir::MirOperand::constant(type, canonicalInteger(magnitude, sign));
}

mir::MirFunction mirFunction(uint32_t owner, SemanticTypeId result) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{mirScope(), zc::none, kMirSpan});
  return {tests::testDefinition(owner),
          mir::MirFunctionKind::Function,
          identity::DefinitionKind::Function,
          result,
          kMirSpan,
          zc::mv(scopes),
          {},
          {}};
}

void declareLocal(mir::MirFunction& function, SemanticTypeId type,
                  mir::MirLocalKind kind = mir::MirLocalKind::Temporary) {
  function.locals.add(
      mir::MirLocalDeclaration{mirLocal(static_cast<uint32_t>(function.locals.size() + 1)), kind,
                               type, mirScope(), kMirSpan});
}

void appendBlock(mir::MirFunction& function, mir::MirTerminator&& terminator,
                 zc::Vector<mir::MirStatement>&& statements = {}) {
  function.blocks.add(
      mir::MirBasicBlock{mirBlock(static_cast<uint32_t>(function.blocks.size() + 1)), mirScope(),
                         zc::mv(statements), zc::mv(terminator)});
}

mir::MirStatement initialize(uint32_t local, SemanticTypeId type, mir::MirRvalue&& value) {
  return mir::MirStatement::assign(place(local, type), zc::mv(value),
                                   mir::MirInitializationKind::Initialize, kMirSpan);
}

LoweringResult lowerBodies(const tests::TestSemanticTypeContext& context,
                           zc::ArrayPtr<const mir::MirFunction> bodies) {
  return MirToLirLowering::lowerModule(bodies, context.semanticTypes(), zc::none);
}

Module lowerVerified(const tests::TestSemanticTypeContext& context,
                     zc::ArrayPtr<const mir::MirFunction> bodies) {
  auto result = lowerBodies(context, bodies);
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto& module = result.get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return zc::mv(module);
}

ValueType integerCarrier(IntegerBitWidth width) {
  return ZC_REQUIRE_NONNULL(ValueType::integer(width));
}

SemanticTypeId internUnion(tests::TestSemanticTypeContext& context,
                           zc::Vector<SemanticTypeId> alternatives) {
  struct Keyed {
    SemanticTypeId id;
    zc::Array<uint8_t> key;
  };
  zc::Vector<Keyed> keyed;
  for (const auto id : alternatives) {
    auto lookup = context.semanticTypes().get(id);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    keyed.add(Keyed{id, zc::heapArray(lookup.get<type::SemanticTypeLookup>().key().bytes())});
  }
  basic::stableSort(keyed.asPtr(), [](const Keyed& left, const Keyed& right) {
    return left.key.asPtr() < right.key.asPtr();
  });
  zc::Vector<SemanticTypeId> sorted;
  for (const auto& entry : keyed) { sorted.add(entry.id); }
  return context.internType(semantic::TypeData(semantic::UnionTypeData{zc::mv(sorted)}));
}

size_t powProductCount(uint64_t exponent) {
  if (exponent <= 1) return 0;
  unsigned highest = 0;
  for (uint64_t probe = exponent; probe > 1; probe >>= 1) { ++highest; }
  size_t products = 0;
  for (unsigned bit = highest; bit-- > 0;) {
    ++products;
    if (((exponent >> bit) & 1U) != 0) { ++products; }
  }
  return products;
}

mir::MirFunction powFunction(tests::TestSemanticTypeContext& context,
                             semantic::PrimitiveKind primitive, const CanonicalConstValue& exponent,
                             bool aliasDestination) {
  const auto type = context.internPrimitive(primitive);
  auto function = mirFunction(0, type);
  declareLocal(function, type, mir::MirLocalKind::Parameter);
  if (!aliasDestination) { declareLocal(function, type); }
  const uint32_t destination = aliasDestination ? 1 : 2;
  zc::Vector<mir::MirStatement> statements;
  statements.add(initialize(
      destination, type,
      mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Pow,
                                 mir::MirOperand::copy(place(1, type)),
                                 mir::MirOperand::constant(type, exponent.clone()), type)));
  appendBlock(
      function,
      mir::MirTerminator::returnValue(mir::MirOperand::move(place(destination, type)), kMirSpan),
      zc::mv(statements));
  return function;
}

}  // namespace

ZC_TEST("Constant integer pow expands to repeated squaring for every integer width") {
  tests::TestSemanticTypeContext context;
  struct WidthCase {
    semantic::PrimitiveKind kind;
    IntegerBitWidth width;
  };
  const WidthCase widths[] = {
      {semantic::PrimitiveKind::I8, IntegerBitWidth::Bit8},
      {semantic::PrimitiveKind::I16, IntegerBitWidth::Bit16},
      {semantic::PrimitiveKind::I32, IntegerBitWidth::Bit32},
      {semantic::PrimitiveKind::I64, IntegerBitWidth::Bit64},
      {semantic::PrimitiveKind::Isize, IntegerBitWidth::Bit64},
      {semantic::PrimitiveKind::U8, IntegerBitWidth::Bit8},
      {semantic::PrimitiveKind::U16, IntegerBitWidth::Bit16},
      {semantic::PrimitiveKind::U32, IntegerBitWidth::Bit32},
      {semantic::PrimitiveKind::U64, IntegerBitWidth::Bit64},
      {semantic::PrimitiveKind::Usize, IntegerBitWidth::Bit64},
  };
  const uint64_t exponents[] = {0, 1, 2, 5, 13};
  for (const auto& width : widths) {
    const auto type = context.internPrimitive(width.kind);
    for (const auto exponent : exponents) {
      auto function = mirFunction(0, type);
      declareLocal(function, type, mir::MirLocalKind::Parameter);
      declareLocal(function, type);
      zc::Vector<mir::MirStatement> statements;
      statements.add(initialize(2, type,
                                mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Pow,
                                                           mir::MirOperand::copy(place(1, type)),
                                                           integerUse(type, exponent), type)));
      appendBlock(function,
                  mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, type)), kMirSpan),
                  zc::mv(statements));
      const auto module = lowerVerified(context, {&function, 1});
      ZC_REQUIRE(module.functions().size() == 1);
      const auto& lowered = module.functions()[0];
      ZC_EXPECT(lowered.returnCarrier() == integerCarrier(width.width));
      ZC_REQUIRE(lowered.blocks().size() == 1);
      const auto body = lowered.blocks()[0].statements();
      const auto products = powProductCount(exponent);
      ZC_REQUIRE(body.size() == products + 1);
      uint64_t powers[140] = {};
      powers[1] = 1;
      for (size_t i = 0; i < products; ++i) {
        ZC_REQUIRE(body[i].kind() == StatementKind::Arithmetic);
        ZC_EXPECT(body[i].arithmeticOp() == ArithmeticOp::Mul);
        ZC_EXPECT(body[i].destinationOrdinal() == i + 3);
        ZC_REQUIRE(!body[i].left().isConstant() && !body[i].right().isConstant());
        ZC_REQUIRE(body[i].left().localOrdinal() < i + 3);
        ZC_REQUIRE(body[i].right().localOrdinal() < i + 3);
        powers[i + 3] =
            powers[body[i].left().localOrdinal()] + powers[body[i].right().localOrdinal()];
      }
      const auto& result = body.back();
      ZC_REQUIRE(result.kind() == StatementKind::Assign);
      ZC_EXPECT(result.destinationOrdinal() == 2);
      if (exponent == 0) {
        ZC_REQUIRE(result.value().isConstant());
        ZC_EXPECT(result.value().constantValue().carrier() == integerCarrier(width.width));
        ZC_EXPECT(result.value().constantValue().bits() == 1);
      } else {
        ZC_REQUIRE(!result.value().isConstant());
        ZC_EXPECT(result.value().localOrdinal() == (products == 0 ? 1 : products + 2));
        ZC_EXPECT(powers[result.value().localOrdinal()] == exponent);
      }
    }
  }
}

ZC_TEST("Constant pow handles the widest exponent and an aliased destination slot") {
  tests::TestSemanticTypeContext context;
  const auto u64 = context.internPrimitive(semantic::PrimitiveKind::U64);
  {
    auto function =
        powFunction(context, semantic::PrimitiveKind::U64, canonicalInteger(UINT64_MAX), false);
    const auto module = lowerVerified(context, {&function, 1});
    const auto& body = module.functions()[0].blocks()[0].statements();
    const auto products = powProductCount(UINT64_MAX);
    ZC_EXPECT(products == 126);
    ZC_REQUIRE(body.size() == products + 1);
    ZC_EXPECT(body.back().kind() == StatementKind::Assign);
    ZC_EXPECT(body.back().destinationOrdinal() == 2);
  }
  for (const uint64_t exponent : {uint64_t{0}, uint64_t{1}, uint64_t{5}}) {
    auto function =
        powFunction(context, semantic::PrimitiveKind::I32, canonicalInteger(exponent), true);
    const auto module = lowerVerified(context, {&function, 1});
    ZC_REQUIRE(module.functions().size() == 1);
    const auto& lowered = module.functions()[0];
    const auto body = lowered.blocks()[0].statements();
    const auto products = powProductCount(exponent);
    ZC_REQUIRE(body.size() == products + 1);
    for (size_t index = 0; index < products; ++index) {
      ZC_REQUIRE(body[index].kind() == StatementKind::Arithmetic);
      ZC_EXPECT(body[index].destinationOrdinal() != 1);
    }
    ZC_REQUIRE(body.back().kind() == StatementKind::Assign);
    ZC_EXPECT(body.back().destinationOrdinal() == 1);
    if (exponent == 0) {
      ZC_REQUIRE(body.back().value().isConstant());
      ZC_EXPECT(body.back().value().constantValue().bits() == 1);
    } else if (exponent == 1) {
      ZC_EXPECT(body.back().value().localOrdinal() == 1);
    } else {
      ZC_EXPECT(body.back().value().localOrdinal() == products + 1);
    }
  }
  (void)u64;
}

ZC_TEST("Non-constant, negative, out-of-range, and non-integer pow fail closed") {
  tests::TestSemanticTypeContext context;
  size_t failureCase = 0;
  const auto checkFailure = [&](mir::MirFunction& function, zc::StringPtr fragment) {
    const mir::MirFunction bodies[] = {zc::mv(function)};
    const auto result = lowerBodies(context, bodies);
    if (!result.is<UnsupportedFeature>()) {
      if (result.is<InvalidMir>()) {
        ZC_FAIL_REQUIRE("case ", failureCase, " invalid: ", result.get<InvalidMir>().reason.cStr());
      }
      ZC_FAIL_REQUIRE("case ", failureCase, " unexpectedly lowered");
    }
    ZC_EXPECT(result.get<UnsupportedFeature>().reason.contains(fragment));
    ++failureCase;
  };
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  {
    auto function = mirFunction(0, i32);
    declareLocal(function, i32, mir::MirLocalKind::Parameter);
    declareLocal(function, i32, mir::MirLocalKind::Parameter);
    declareLocal(function, i32);
    zc::Vector<mir::MirStatement> statements;
    statements.add(
        initialize(3, i32,
                   mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Pow, integerUse(i32, 2),
                                              mir::MirOperand::copy(place(2, i32)), i32)));
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kMirSpan),
                zc::mv(statements));
    checkFailure(function, "non-negative constant integer exponent"_zc);
  }
  {
    auto function = powFunction(context, semantic::PrimitiveKind::I8,
                                canonicalInteger(3, IntegerSign::Negative), false);
    checkFailure(function, "non-negative constant integer exponent"_zc);
  }
  {
    auto function = powFunction(context, semantic::PrimitiveKind::I8, canonicalInteger(128), false);
    checkFailure(function, "non-negative constant integer exponent"_zc);
  }
  {
    auto function = powFunction(context, semantic::PrimitiveKind::U8, canonicalInteger(256), false);
    checkFailure(function, "non-negative constant integer exponent"_zc);
  }
  {
    auto function = powFunction(context, semantic::PrimitiveKind::I64, oversizedInteger(), false);
    checkFailure(function, "non-negative constant integer exponent"_zc);
  }
  for (const auto primitive : {semantic::PrimitiveKind::Bool, semantic::PrimitiveKind::Char}) {
    auto function = powFunction(context, primitive, canonicalInteger(2), false);
    checkFailure(function, "power requires an integer base"_zc);
  }
  {
    const auto f64 = context.internPrimitive(semantic::PrimitiveKind::F64);
    auto function = mirFunction(0, f64);
    declareLocal(function, f64);
    zc::Vector<mir::MirStatement> statements;
    statements.add(initialize(
        1, f64,
        mir::MirRvalue::arithmetic(
            mir::MirArithmeticOperator::Pow,
            mir::MirOperand::constant(f64, CanonicalConstValue::float64(0x3ff0000000000000ULL)),
            mir::MirOperand::constant(f64, CanonicalConstValue::float64(0x4000000000000000ULL)),
            f64)));
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(1, f64)), kMirSpan),
                zc::mv(statements));
    checkFailure(function, "power requires an integer base"_zc);
  }
  {
    const auto u32 = context.internPrimitive(semantic::PrimitiveKind::U32);
    auto function = mirFunction(0, u32);
    declareLocal(function, i32, mir::MirLocalKind::Parameter);
    declareLocal(function, u32);
    zc::Vector<mir::MirStatement> statements;
    statements.add(initialize(
        2, u32,
        mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Pow,
                                   mir::MirOperand::copy(place(1, i32)), integerUse(u32, 3), u32)));
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, u32)), kMirSpan),
                zc::mv(statements));
    checkFailure(function, "power requires an integer base"_zc);
  }
}

ZC_TEST("Zero-sized aggregate carriers compact to unit placeholder slots") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto emptyDefinition = context.declareStruct("Empty"_zc);
  const auto emptyType =
      context.internType(semantic::TypeData(semantic::NominalTypeData{emptyDefinition, {}}));
  const auto zeroArray =
      context.internType(semantic::TypeData(semantic::FixedArrayTypeData{i32, 0}));
  const auto unitArray =
      context.internType(semantic::TypeData(semantic::FixedArrayTypeData{unit, 2}));

  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, emptyType);
  declareLocal(function, zeroArray);
  declareLocal(function, unitArray);
  declareLocal(function, unitArray);
  declareLocal(function, zeroArray);
  zc::Vector<mir::MirStatement> statements;
  statements.add(
      initialize(2, emptyType,
                 mir::MirRvalue::nominalAggregate(emptyDefinition, emptyType,
                                                  zc::Vector<mir::MirNominalAggregateElement>{})));
  zc::Vector<mir::MirOperand> noArrayElements;
  statements.add(
      initialize(3, zeroArray, mir::MirRvalue::arrayAggregate(zeroArray, zc::mv(noArrayElements))));
  zc::Vector<mir::MirOperand> units;
  units.add(mir::MirOperand::constant(unit, CanonicalConstValue::unit()));
  units.add(mir::MirOperand::constant(unit, CanonicalConstValue::unit()));
  statements.add(
      initialize(4, unitArray, mir::MirRvalue::arrayAggregate(unitArray, zc::mv(units))));
  zc::Vector<CanonicalConstValue> constantUnits;
  constantUnits.add(CanonicalConstValue::unit());
  constantUnits.add(CanonicalConstValue::unit());
  statements.add(initialize(5, unitArray,
                            mir::MirRvalue::use(mir::MirOperand::constant(
                                unitArray, CanonicalConstValue::array(zc::mv(constantUnits))))));
  zc::Vector<CanonicalConstValue> noElements;
  statements.add(initialize(6, zeroArray,
                            mir::MirRvalue::use(mir::MirOperand::constant(
                                zeroArray, CanonicalConstValue::array(zc::mv(noElements))))));
  appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 7), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& lowered = module.functions()[0];
  ZC_REQUIRE(lowered.locals().size() == 5);
  for (const auto& local : lowered.locals()) {
    ZC_EXPECT(local.carrier() == integerCarrier(IntegerBitWidth::Bit1));
  }
  const auto body = lowered.blocks()[0].statements();
  ZC_REQUIRE(body.size() == 5);
  for (const auto& statement : body) {
    ZC_EXPECT(statement.kind() == StatementKind::Assign);
    ZC_REQUIRE(statement.value().isConstant());
    ZC_EXPECT(statement.value().constantValue().carrier() == integerCarrier(IntegerBitWidth::Bit1));
    ZC_EXPECT(statement.value().constantValue().bits() == 0);
  }
  ZC_EXPECT(lowered.returnCarrier() == integerCarrier(IntegerBitWidth::Bit32));
}

ZC_TEST("Struct unit fields are omitted from layout and reads and writes are placeholders") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto definition = context.declareStruct("Holder"_zc);
  const auto holder =
      context.internType(semantic::TypeData(semantic::NominalTypeData{definition, {}}));
  const auto unitField = tests::testDefinition(4);
  const auto valueField = tests::testDefinition(5);

  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, holder);
  declareLocal(function, i32);
  declareLocal(function, unit);
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      unitField, mir::MirOperand::constant(unit, CanonicalConstValue::unit())});
  elements.add(mir::MirNominalAggregateElement{valueField, integerUse(i32, 41)});
  zc::Vector<mir::MirStatement> statements;
  statements.add(initialize(
      2, holder, mir::MirRvalue::nominalAggregate(definition, holder, zc::mv(elements))));
  {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::field(unitField, holder, unit));
    mir::MirPlace unitPlace(mirLocal(2), holder, zc::mv(projections), unit);
    statements.add(mir::MirStatement::assign(
        zc::mv(unitPlace),
        mir::MirRvalue::use(mir::MirOperand::constant(unit, CanonicalConstValue::unit())),
        mir::MirInitializationKind::Overwrite, kMirSpan));
  }
  {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::field(valueField, holder, i32));
    mir::MirPlace valuePlace(mirLocal(2), holder, zc::mv(projections), i32);
    statements.add(mir::MirStatement::assign(valuePlace.clone(),
                                             mir::MirRvalue::use(integerUse(i32, 99)),
                                             mir::MirInitializationKind::Overwrite, kMirSpan));
    statements.add(
        initialize(3, i32, mir::MirRvalue::use(mir::MirOperand::copy(valuePlace.clone()))));
  }
  {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::field(unitField, holder, unit));
    mir::MirPlace unitPlace(mirLocal(2), holder, zc::mv(projections), unit);
    statements.add(
        initialize(4, unit, mir::MirRvalue::use(mir::MirOperand::copy(unitPlace.clone()))));
  }
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  const auto& lowered = module.functions()[0];
  ZC_REQUIRE(lowered.locals().size() >= 3);
  const auto holderCarrier = lowered.locals()[0].carrier();
  const auto fields = module.aggregateTypes().fields(holderCarrier);
  ZC_REQUIRE(fields.size() == 1);
  ZC_EXPECT(fields[0].type == integerCarrier(IntegerBitWidth::Bit32));
  ZC_EXPECT(lowered.locals()[2].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  const auto body = lowered.blocks()[0].statements();
  bool sawConstantAggregate = false;
  bool sawValueStore = false;
  bool sawPlaceholderRead = false;
  size_t unitLoads = 0;
  for (const auto& statement : body) {
    if (statement.kind() == StatementKind::Assign && statement.destinationOrdinal() == 2 &&
        statement.value().isAggregateConstant()) {
      const auto& aggregate = statement.value().aggregateConstantValue();
      ZC_EXPECT(aggregate.carrier() == holderCarrier);
      ZC_REQUIRE(aggregate.fields().size() == 1);
      ZC_EXPECT(aggregate.fields()[0].constantValue().bits() == 41);
      sawConstantAggregate = true;
    }
    if (statement.kind() == StatementKind::StoreField) {
      ZC_EXPECT(statement.fieldOffsetBytes() == 0);
      ZC_REQUIRE(statement.storedValue().isConstant());
      ZC_EXPECT(statement.storedValue().constantValue().bits() == 99);
      sawValueStore = true;
    }
    if (statement.kind() == StatementKind::Assign && statement.destinationOrdinal() == 4) {
      ZC_REQUIRE(statement.value().isConstant());
      ZC_EXPECT(statement.value().constantValue().bits() == 0);
      sawPlaceholderRead = true;
    }
    if (statement.kind() == StatementKind::LoadField) {
      ZC_EXPECT(statement.fieldOffsetBytes() == 0);
      ++unitLoads;
    }
  }
  ZC_EXPECT(sawConstantAggregate);
  ZC_EXPECT(sawValueStore);
  ZC_EXPECT(sawPlaceholderRead);
  ZC_EXPECT(unitLoads == 1);
  ZC_REQUIRE(lowered.blocks().size() == 1);
  ZC_EXPECT(lowered.blocks()[0].terminator().kind() == TerminatorKind::ReturnLocal);
}

ZC_TEST("Tuple zero-sized elements compact and extract to physical field zero") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  zc::Vector<SemanticTypeId> elements;
  elements.add(unit);
  elements.add(i32);
  const auto tupleType =
      context.internType(semantic::TypeData(semantic::TupleTypeData{zc::mv(elements)}));
  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, tupleType);
  declareLocal(function, i32);
  declareLocal(function, unit);
  zc::Vector<mir::MirOperand> tupleElements;
  tupleElements.add(mir::MirOperand::constant(unit, CanonicalConstValue::unit()));
  tupleElements.add(integerUse(i32, 23));
  zc::Vector<mir::MirStatement> statements;
  statements.add(
      initialize(2, tupleType, mir::MirRvalue::tupleAggregate(tupleType, zc::mv(tupleElements))));
  statements.add(initialize(
      3, i32, mir::MirRvalue::extractField(mir::MirOperand::copy(place(2, tupleType)), 1, i32)));
  statements.add(initialize(
      4, unit, mir::MirRvalue::extractField(mir::MirOperand::copy(place(2, tupleType)), 0, unit)));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  const auto& lowered = module.functions()[0];
  const auto fields = module.aggregateTypes().fields(lowered.locals()[0].carrier());
  ZC_REQUIRE(fields.size() == 1);
  ZC_EXPECT(fields[0].type == integerCarrier(IntegerBitWidth::Bit32));
  bool sawInsert = false;
  bool sawExtract = false;
  bool sawUnitExtract = false;
  for (const auto& statement : lowered.blocks()[0].statements()) {
    if (statement.kind() == StatementKind::InsertField) {
      ZC_EXPECT(statement.fieldIndex() == 0);
      sawInsert = true;
    }
    if (statement.kind() == StatementKind::ExtractField) {
      ZC_EXPECT(statement.fieldIndex() == 0);
      sawExtract = true;
    }
    if (statement.kind() == StatementKind::Assign && statement.destinationOrdinal() == 4) {
      ZC_REQUIRE(statement.value().isConstant());
      ZC_EXPECT(statement.value().constantValue().bits() == 0);
      sawUnitExtract = true;
    }
  }
  ZC_EXPECT(sawInsert);
  ZC_EXPECT(sawExtract);
  ZC_EXPECT(sawUnitExtract);
}

ZC_TEST("Error unions skip zero-sized alternatives and map tags to physical payload fields") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto emptyDefinition = context.declareStruct("EmptyErr"_zc);
  const auto emptyType =
      context.internType(semantic::TypeData(semantic::NominalTypeData{emptyDefinition, {}}));
  zc::Vector<SemanticTypeId> alternatives;
  alternatives.add(unit);
  alternatives.add(i32);
  const auto sum = internUnion(context, zc::mv(alternatives));
  zc::Vector<SemanticTypeId> unitAlternatives;
  unitAlternatives.add(unit);
  unitAlternatives.add(emptyType);
  const auto unitSum = internUnion(context, zc::mv(unitAlternatives));

  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, sum);
  declareLocal(function, sum);
  declareLocal(function, i32);
  declareLocal(function, i32);
  declareLocal(function, unit);
  declareLocal(function, unit);
  declareLocal(function, emptyType);
  declareLocal(function, unitSum);
  declareLocal(function, emptyType);
  zc::Vector<mir::MirStatement> statements;
  statements.add(
      initialize(2, sum, mir::MirRvalue::errorUnion(sum, i32, unit, 0, integerUse(i32, 41))));
  statements.add(
      initialize(3, sum, mir::MirRvalue::errorUnion(sum, unit, i32, 1, integerUse(i32, 7))));
  statements.add(initialize(
      4, i32, mir::MirRvalue::extractField(mir::MirOperand::copy(place(2, sum)), 1, i32)));
  statements.add(initialize(
      5, i32, mir::MirRvalue::extractField(mir::MirOperand::copy(place(3, sum)), 1, i32)));
  statements.add(initialize(
      6, unit, mir::MirRvalue::extractField(mir::MirOperand::copy(place(2, sum)), 1, unit)));
  statements.add(initialize(
      7, unit, mir::MirRvalue::extractField(mir::MirOperand::copy(place(3, sum)), 1, unit)));
  statements.add(
      initialize(8, emptyType,
                 mir::MirRvalue::nominalAggregate(emptyDefinition, emptyType,
                                                  zc::Vector<mir::MirNominalAggregateElement>{})));
  statements.add(
      initialize(9, unitSum,
                 mir::MirRvalue::errorUnion(
                     unitSum, unit, emptyType, 1,
                     mir::MirOperand::constant(emptyType, CanonicalConstValue::unit()))));
  statements.add(initialize(
      10, emptyType,
      mir::MirRvalue::extractField(mir::MirOperand::copy(place(9, unitSum)), 1, emptyType)));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(4, i32)), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  const auto& lowered = module.functions()[0];
  const auto firstCarrier = lowered.locals()[0].carrier();
  const auto secondCarrier = lowered.locals()[1].carrier();
  const auto unitCarrier = lowered.locals()[7].carrier();
  ZC_EXPECT(firstCarrier == secondCarrier);
  ZC_REQUIRE(firstCarrier.kind() == ValueTypeKind::Aggregate);
  const auto fields = module.aggregateTypes().fields(firstCarrier);
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].name == "tag"_zc);
  ZC_EXPECT(fields[1].type == integerCarrier(IntegerBitWidth::Bit32));
  ZC_REQUIRE(unitCarrier.kind() == ValueTypeKind::Aggregate);
  const auto unitFields = module.aggregateTypes().fields(unitCarrier);
  ZC_REQUIRE(unitFields.size() == 1);
  ZC_EXPECT(unitFields[0].name == "tag"_zc);
  ZC_EXPECT(lowered.locals()[4].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  ZC_EXPECT(lowered.locals()[5].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  ZC_EXPECT(lowered.locals()[6].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  ZC_EXPECT(lowered.locals()[8].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  size_t inserts = 0;
  size_t payloadInserts = 0;
  size_t extracts = 0;
  size_t placeholderAssigns = 0;
  for (const auto& statement : lowered.blocks()[0].statements()) {
    if (statement.kind() == StatementKind::InsertField) {
      ++inserts;
      if (statement.fieldIndex() == 0) {
        ZC_REQUIRE(statement.storedValue().isConstant());
        ZC_EXPECT(statement.storedValue().constantValue().bits() == 0 ||
                  statement.storedValue().constantValue().bits() == 1);
      } else {
        ZC_EXPECT(statement.fieldIndex() == 1);
        ++payloadInserts;
      }
    }
    if (statement.kind() == StatementKind::ExtractField) {
      ZC_EXPECT(statement.fieldIndex() == 1);
      ++extracts;
    }
    if (statement.kind() == StatementKind::Assign && statement.value().isConstant() &&
        statement.value().constantValue().carrier() == integerCarrier(IntegerBitWidth::Bit1)) {
      ++placeholderAssigns;
    }
  }
  ZC_EXPECT(inserts == 5);
  ZC_EXPECT(payloadInserts == 2);
  ZC_EXPECT(extracts == 2);
  ZC_EXPECT(placeholderAssigns >= 3);
}

ZC_TEST("Unit and unit-raising process entries synthesize zero or one exit wrappers") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  auto unitEntry = mirFunction(0, unit);
  appendBlock(unitEntry, mir::MirTerminator::returnVoid(kMirSpan));
  {
    const auto module = lowerVerified(context, {&unitEntry, 1});
    ZC_REQUIRE(module.functions().size() == 2);
    ZC_EXPECT(module.functions()[0].returnCarrier() == ValueType::unit());
    ZC_EXPECT(module.functions()[0].blocks()[0].terminator().kind() == TerminatorKind::ReturnVoid);
    const auto& wrapper = module.functions()[1];
    ZC_EXPECT(wrapper.symbolName() == "zom.module_init"_zc);
    ZC_EXPECT(wrapper.returnCarrier() == integerCarrier(IntegerBitWidth::Bit32));
    ZC_REQUIRE(wrapper.blocks().size() == 2);
    const auto& call = wrapper.blocks()[0].terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(call.calleeIndex() == 0);
    ZC_EXPECT(!call.hasCallDestination());
    const auto& done = wrapper.blocks()[1].terminator();
    ZC_REQUIRE(done.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(done.returnIntegerValue().bits() == 0);
  }
  zc::Vector<SemanticTypeId> alternatives;
  alternatives.add(unit);
  alternatives.add(i32);
  const auto sum = internUnion(context, zc::mv(alternatives));
  auto raisingEntry = mirFunction(1, sum);
  declareLocal(raisingEntry, sum, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirStatement> statements;
  statements.add(initialize(
      1, sum,
      mir::MirRvalue::errorUnion(sum, unit, i32, 0,
                                 mir::MirOperand::constant(unit, CanonicalConstValue::unit()))));
  appendBlock(raisingEntry,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(1, sum)), kMirSpan),
              zc::mv(statements));
  {
    const auto module = lowerVerified(context, {&raisingEntry, 1});
    ZC_REQUIRE(module.functions().size() == 2);
    const auto& callee = module.functions()[0];
    ZC_EXPECT(callee.returnCarrier().kind() == ValueTypeKind::Aggregate);
    const auto& wrapper = module.functions()[1];
    ZC_REQUIRE(wrapper.symbolName() == "zom.module_init"_zc);
    ZC_EXPECT(wrapper.returnCarrier() == integerCarrier(IntegerBitWidth::Bit32));
    ZC_REQUIRE(wrapper.blocks().size() == 4);
    const auto& done = wrapper.blocks()[1];
    ZC_REQUIRE(done.statements().size() == 2);
    ZC_EXPECT(done.statements()[0].kind() == StatementKind::ExtractField);
    ZC_EXPECT(done.statements()[0].fieldIndex() == 0);
    ZC_EXPECT(done.terminator().kind() == TerminatorKind::CondBranch);
    const auto& success = wrapper.blocks()[2];
    ZC_EXPECT(success.statements().size() == 0);
    const auto& successEnd = success.terminator();
    ZC_REQUIRE(successEnd.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(successEnd.returnIntegerValue().bits() == 0);
    const auto& error = wrapper.blocks()[3].terminator();
    ZC_REQUIRE(error.kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(error.returnIntegerValue().bits() == 1);
  }
}

ZC_TEST("Error-union construction stages a temporary before committing an aliased payload") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto f64 = context.internPrimitive(semantic::PrimitiveKind::F64);
  zc::Vector<SemanticTypeId> alternatives;
  alternatives.add(i32);
  alternatives.add(f64);
  const auto sum = internUnion(context, zc::mv(alternatives));
  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, sum);
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::positionalField(1, sum, i32));
  mir::MirPlace payloadPlace(mirLocal(2), sum, zc::mv(projections), i32);
  zc::Vector<mir::MirStatement> statements;
  statements.add(initialize(
      2, sum,
      mir::MirRvalue::errorUnion(sum, i32, f64, 0, mir::MirOperand::copy(payloadPlace.clone()))));
  appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 1), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  const auto& lowered = module.functions()[0];
  const auto& body = lowered.blocks()[0].statements();
  ZC_REQUIRE(body.size() >= 5);
  size_t loadIndex = body.size();
  for (size_t index = 0; index < body.size(); ++index) {
    if (body[index].kind() == StatementKind::LoadField) {
      loadIndex = index;
      break;
    }
  }
  ZC_REQUIRE(loadIndex != body.size());
  bool sawZero = false;
  bool sawAssignCommit = false;
  for (size_t index = 0; index < body.size(); ++index) {
    const auto& statement = body[index];
    if (statement.kind() == StatementKind::ZeroInitialize) {
      ZC_EXPECT(index > loadIndex);
      ZC_EXPECT(statement.destinationOrdinal() != 2);
      sawZero = true;
    }
    if (statement.kind() == StatementKind::InsertField) {
      ZC_EXPECT(statement.destinationOrdinal() != 2);
    }
    if (statement.kind() == StatementKind::Assign && statement.destinationOrdinal() == 2 &&
        !statement.value().isConstant()) {
      sawAssignCommit = true;
    }
  }
  ZC_EXPECT(sawZero);
  ZC_EXPECT(sawAssignCommit);
}

ZC_TEST("A struct with only unit fields constructs and accesses as a unit placeholder") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto definition = context.declareStruct("Marker"_zc);
  const auto marker =
      context.internType(semantic::TypeData(semantic::NominalTypeData{definition, {}}));
  const auto fieldId = tests::testDefinition(7);
  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, marker);
  declareLocal(function, unit);
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      fieldId, mir::MirOperand::constant(unit, CanonicalConstValue::unit())});
  zc::Vector<mir::MirStatement> statements;
  statements.add(initialize(
      2, marker, mir::MirRvalue::nominalAggregate(definition, marker, zc::mv(elements))));
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::field(fieldId, marker, unit));
  mir::MirPlace fieldPlace(mirLocal(2), marker, zc::mv(projections), unit);
  statements.add(mir::MirStatement::assign(
      fieldPlace.clone(),
      mir::MirRvalue::use(mir::MirOperand::constant(unit, CanonicalConstValue::unit())),
      mir::MirInitializationKind::Overwrite, kMirSpan));
  statements.add(
      initialize(3, unit, mir::MirRvalue::use(mir::MirOperand::copy(fieldPlace.clone()))));
  appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 7), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  const auto& lowered = module.functions()[0];
  ZC_REQUIRE(lowered.locals().size() >= 3);
  const auto carrier = lowered.locals()[0].carrier();
  ZC_EXPECT(carrier == integerCarrier(IntegerBitWidth::Bit1));
  ZC_EXPECT(lowered.locals()[1].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  bool sawConstruct = false;
  bool sawPlaceholderRead = false;
  for (const auto& statement : lowered.blocks()[0].statements()) {
    ZC_EXPECT(statement.kind() != StatementKind::StoreField);
    if (statement.kind() == StatementKind::Assign && statement.destinationOrdinal() == 2 &&
        statement.value().isConstant()) {
      ZC_EXPECT(statement.value().constantValue().bits() == 0);
      sawConstruct = true;
    }
    if (statement.kind() == StatementKind::Assign && statement.destinationOrdinal() == 3 &&
        statement.value().isConstant()) {
      ZC_EXPECT(statement.value().constantValue().bits() == 0);
      sawPlaceholderRead = true;
    }
  }
  ZC_EXPECT(sawConstruct);
  ZC_EXPECT(sawPlaceholderRead);
}

}  // namespace zomlang::compiler::lir
