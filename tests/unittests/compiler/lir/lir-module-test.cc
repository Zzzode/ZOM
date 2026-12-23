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

// RFC 0021 first-layer aggregate return: a multi-slot direct return carries an
// ordered bundle of integer-constant slots (rendered later as a literal struct).
// This proves the LIR terminator preserves slot order and fails closed on an
// empty or over-cap bundle, without adding an aggregate SSA carrier kind. The
// emitted slot order is MIR/HIR element order; this layer does not claim ABI
// field ordering.

#include "compiler/lir/lir-module.h"

#include "compiler/hir/hir-module.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/lir-store.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

IntegerConstant i32Constant(uint64_t bits) {
  auto carrier = ValueType::integer(IntegerBitWidth::Bit32);
  ZC_REQUIRE(carrier != zc::none);
  auto value = IntegerConstant::from(ZC_REQUIRE_NONNULL(carrier), bits);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

zc::Vector<IntegerConstant> oneSlot(uint64_t bits) {
  zc::Vector<IntegerConstant> result(1);
  result.add(i32Constant(bits));
  return result;
}

ZC_TEST("LIR value type construction validates formats and preserves pointer address spaces") {
  ZC_EXPECT(ValueType::integer(static_cast<IntegerBitWidth>(7)) == zc::none);
  ZC_EXPECT(ValueType::floating(static_cast<FloatFormat>(9)) == zc::none);

  auto p0 = ValueType::pointer(0);
  auto p1 = ValueType::pointer(1);
  ZC_EXPECT(p0.kind() == ValueTypeKind::Pointer);
  ZC_EXPECT(p0 != p1);
}

ZC_TEST("LIR aggregate return preserves the ordered slot bundle") {
  zc::Vector<IntegerConstant> bundle;
  bundle.add(i32Constant(42));
  bundle.add(i32Constant(7));
  auto terminator = Terminator::returnAggregate(zc::mv(bundle));
  ZC_REQUIRE(terminator != zc::none);
  auto& value = ZC_REQUIRE_NONNULL(terminator);
  ZC_EXPECT(value.kind() == TerminatorKind::ReturnAggregate);
  auto returned = value.returnAggregateSlots();
  ZC_REQUIRE(returned.size() == 2);
  ZC_EXPECT(returned[0].bits() == 42);
  ZC_EXPECT(returned[1].bits() == 7);
  ZC_EXPECT(returned[0].carrier().kind() == ValueTypeKind::Integer);
}

ZC_TEST("LIR aggregate return admits a single-slot bundle") {
  auto terminator = Terminator::returnAggregate(oneSlot(99));
  ZC_REQUIRE(terminator != zc::none);
  auto returned = ZC_REQUIRE_NONNULL(terminator).returnAggregateSlots();
  ZC_REQUIRE(returned.size() == 1);
  ZC_EXPECT(returned[0].bits() == 99);
}

ZC_TEST("LIR aggregate return fails closed on an empty bundle") {
  zc::Vector<IntegerConstant> empty;
  ZC_EXPECT(Terminator::returnAggregate(zc::mv(empty)) == zc::none);
}

ZC_TEST("LIR aggregate return fails closed above the slot cap") {
  zc::Vector<IntegerConstant> overCap(kMaxAggregateReturnSlots + 1);
  for (uint32_t index = 0; index <= kMaxAggregateReturnSlots; ++index) {
    overCap.add(i32Constant(index));
  }
  ZC_EXPECT(overCap.size() == kMaxAggregateReturnSlots + 1);
  ZC_EXPECT(Terminator::returnAggregate(zc::mv(overCap)) == zc::none);
}

ZC_TEST("LIR aggregate return admits exactly the slot cap") {
  zc::Vector<IntegerConstant> atCap(kMaxAggregateReturnSlots);
  for (uint32_t index = 0; index < kMaxAggregateReturnSlots; ++index) {
    atCap.add(i32Constant(index));
  }
  auto terminator = Terminator::returnAggregate(zc::mv(atCap));
  ZC_REQUIRE(terminator != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(terminator).returnAggregateSlots().size() ==
            kMaxAggregateReturnSlots);
}

ZC_TEST("LIR single-carrier return terminators are unchanged by the aggregate slot") {
  // The scalar return path stays byte-for-byte behaviorally identical: a
  // ReturnInteger terminator carries its constant and no aggregate slots.
  auto scalar = Terminator::returnInteger(i32Constant(5));
  ZC_EXPECT(scalar.kind() == TerminatorKind::ReturnInteger);
  ZC_EXPECT(scalar.returnIntegerValue().bits() == 5);
  ZC_EXPECT(scalar.returnAggregateSlots().size() == 0);
}

ZC_TEST("LIR string constant admits a pointer carrier and preserves bytes") {
  auto carrier = ValueType::pointer(0);
  zc::Vector<uint8_t> bytes;
  bytes.add(static_cast<uint8_t>('h'));
  bytes.add(static_cast<uint8_t>('e'));
  bytes.add(static_cast<uint8_t>('l'));
  bytes.add(static_cast<uint8_t>('l'));
  bytes.add(static_cast<uint8_t>('o'));
  auto value = StringConstant::from(carrier, zc::mv(bytes));
  ZC_REQUIRE(value != zc::none);
  auto& constant = ZC_REQUIRE_NONNULL(value);
  ZC_EXPECT(constant.carrier().kind() == ValueTypeKind::Pointer);
  auto returned = constant.bytes();
  ZC_REQUIRE(returned.size() == 5);
  ZC_EXPECT(returned[0] == static_cast<uint8_t>('h'));
  ZC_EXPECT(returned[4] == static_cast<uint8_t>('o'));
}

ZC_TEST("LIR string constant fails closed on a non-pointer carrier") {
  auto carrier = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  zc::Vector<uint8_t> bytes;
  bytes.add(static_cast<uint8_t>('x'));
  ZC_EXPECT(StringConstant::from(carrier, zc::mv(bytes)) == zc::none);
}

ZC_TEST("LIR string constant admits an empty byte vector") {
  auto carrier = ValueType::pointer(0);
  zc::Vector<uint8_t> bytes;
  auto value = StringConstant::from(carrier, zc::mv(bytes));
  ZC_REQUIRE(value != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(value).bytes().size() == 0);
}

ZC_TEST("LIR return string terminator carries the string constant") {
  auto carrier = ValueType::pointer(0);
  zc::Vector<uint8_t> bytes;
  bytes.add(static_cast<uint8_t>('h'));
  bytes.add(static_cast<uint8_t>('i'));
  auto value = StringConstant::from(carrier, zc::mv(bytes));
  ZC_REQUIRE(value != zc::none);
  auto terminator = Terminator::returnString(ZC_REQUIRE_NONNULL(zc::mv(value)));
  ZC_EXPECT(terminator.kind() == TerminatorKind::ReturnString);
  auto& returned = terminator.returnStringValue();
  ZC_EXPECT(returned.carrier().kind() == ValueTypeKind::Pointer);
  auto returnedBytes = returned.bytes();
  ZC_REQUIRE(returnedBytes.size() == 2);
  ZC_EXPECT(returnedBytes[0] == static_cast<uint8_t>('h'));
  ZC_EXPECT(returnedBytes[1] == static_cast<uint8_t>('i'));
}

ZC_TEST("LIR return string terminator does not leak aggregate slots") {
  auto carrier = ValueType::pointer(0);
  zc::Vector<uint8_t> bytes;
  bytes.add(static_cast<uint8_t>('z'));
  auto value = StringConstant::from(carrier, zc::mv(bytes));
  ZC_REQUIRE(value != zc::none);
  auto terminator = Terminator::returnString(ZC_REQUIRE_NONNULL(zc::mv(value)));
  ZC_EXPECT(terminator.returnAggregateSlots().size() == 0);
}

ZC_TEST("LIR return float terminator carries the float constant") {
  auto carrier = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  auto value = FloatConstant::from(carrier, 0x3ff8000000000000ULL);
  ZC_REQUIRE(value != zc::none);
  auto terminator = Terminator::returnFloat(ZC_REQUIRE_NONNULL(zc::mv(value)));
  ZC_EXPECT(terminator.kind() == TerminatorKind::ReturnFloat);
  const auto& returned = terminator.returnFloatValue();
  ZC_EXPECT(returned.carrier() == carrier);
  ZC_EXPECT(returned.bits() == 0x3ff8000000000000ULL);
}

ZC_TEST("LIR float constant fails closed on a non-float carrier") {
  auto carrier = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64));
  ZC_EXPECT(FloatConstant::from(carrier, 0x3ff8000000000000ULL) == zc::none);
}

ZC_TEST("LIR internal calls preserve wide parameter lists") {
  constexpr uint32_t arity = 96;
  zc::Vector<Operand> arguments;
  zc::Vector<Operand> indirectArguments;
  zc::Vector<ValueType> carriers;
  const auto i32 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  for (uint32_t index = 0; index < arity; ++index) {
    arguments.add(Operand::localUse(index + 1));
    indirectArguments.add(Operand::localUse(index + 1));
    carriers.add(i32);
  }
  const auto target = ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(2));
  auto direct = Terminator::callFunction(1, 2, zc::mv(arguments), target);
  auto indirect =
      Terminator::indirectCall(1, 2, zc::mv(indirectArguments), i32, zc::mv(carriers), target);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(direct).callArguments().size() == arity);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(indirect).callArguments().size() == arity);
}

// RFC 0066 G4-3: an ExternCall terminator names a freestanding runtime symbol,
// stores its integer result into a destination slot, passes bounded argument
// operands with explicit parameter/return carriers, and branches to a normal
// target. It is the LIR counterpart of the MIR TaskSpawn/TaskJoin terminators.
ZC_TEST("LIR extern call terminator preserves its symbol ordinal, arguments, and target") {
  zc::Vector<Operand> arguments;
  arguments.add(Operand::localUse(1));
  const auto target = ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(2));
  auto terminator = Terminator::externCall(1, 2, zc::mv(arguments), target);
  ZC_REQUIRE(terminator != zc::none);
  const auto& call = ZC_REQUIRE_NONNULL(terminator);
  ZC_EXPECT(call.kind() == TerminatorKind::ExternCall);
  ZC_EXPECT(call.externSymbolOrdinal() == 1);
  ZC_EXPECT(call.callDestinationOrdinal() == 2);
  ZC_EXPECT(call.callNormalTarget() == target);
  ZC_EXPECT(call.callArguments().size() == 1);
}

ZC_TEST("LIR extern call terminator factory rejects an over-cap argument vector") {
  zc::Vector<Operand> overCap;
  for (uint32_t index = 0; index < kMaxExternCallArguments + 1; ++index) {
    overCap.add(Operand::localUse(index + 1));
  }
  ZC_EXPECT(Terminator::externCall(1, 1, zc::mv(overCap), LirBlockId()) == zc::none);
}

// Every LIR function is external by construction today. The linkage field
// exists so the G4-4 LLVM extern emission can read it; until then a function
// stays External and the builder moves to Internal without changing anything
// else.
ZC_TEST("LIR function linkage defaults to external and moves to internal") {
  auto entryId = LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(entryId != zc::none);
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(entryId), Terminator::returnVoid()));
  Function function(tests::testDefinition(0), zc::heapString("zom.task_owner"), ValueType::unit(),
                    zc::mv(blocks));
  ZC_EXPECT(function.linkage() == FunctionLinkage::External);
  auto internal = zc::mv(function).withLinkage(FunctionLinkage::Internal);
  ZC_EXPECT(internal.linkage() == FunctionLinkage::Internal);
  ZC_EXPECT(internal.symbolName() == "zom.task_owner"_zc);
}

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

CanonicalConstValue canonicalInteger(uint8_t magnitude,
                                     IntegerSign sign = IntegerSign::NonNegative) {
  auto bytes = zc::heapArray<uint8_t>(1);
  bytes[0] = magnitude;
  return CanonicalConstValue::integer({sign, zc::mv(bytes)});
}

mir::MirOperand integerUse(SemanticTypeId type, uint8_t magnitude,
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

ZC_TEST("MIR arithmetic preserves signedness, carrier widths, operands, and result slots") {
  using A = mir::MirArithmeticOperator;
  struct Case {
    A input;
    ArithmeticOp signedOp;
    ArithmeticOp unsignedOp;
  };
  constexpr Case operations[] = {
      {A::Add, ArithmeticOp::Add, ArithmeticOp::Add},
      {A::Sub, ArithmeticOp::Sub, ArithmeticOp::Sub},
      {A::Mul, ArithmeticOp::Mul, ArithmeticOp::Mul},
      {A::Div, ArithmeticOp::Div, ArithmeticOp::UDiv},
      {A::Rem, ArithmeticOp::Rem, ArithmeticOp::URem},
      {A::Shl, ArithmeticOp::Shl, ArithmeticOp::Shl},
      {A::Shr, ArithmeticOp::Shr, ArithmeticOp::UShr},
      {A::UShr, ArithmeticOp::UShr, ArithmeticOp::UShr},
      {A::BitAnd, ArithmeticOp::BitAnd, ArithmeticOp::BitAnd},
      {A::BitOr, ArithmeticOp::BitOr, ArithmeticOp::BitOr},
      {A::BitXor, ArithmeticOp::BitXor, ArithmeticOp::BitXor},
  };
  tests::TestSemanticTypeContext context;
  for (const bool isSigned : {false, true}) {
    const auto type = context.internPrimitive(isSigned ? semantic::PrimitiveKind::I8
                                                       : semantic::PrimitiveKind::U8);
    auto function = mirFunction(0, type);
    declareLocal(function, type, mir::MirLocalKind::Parameter);
    declareLocal(function, type);
    zc::Vector<mir::MirStatement> statements;
    for (const auto& operation : operations) {
      statements.add(initialize(
          2, type,
          mir::MirRvalue::arithmetic(operation.input, mir::MirOperand::copy(place(1, type)),
                                     integerUse(type, 2), type)));
    }
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, type)), kMirSpan),
                zc::mv(statements));
    const auto module = lowerVerified(context, {&function, 1});
    const auto& body = module.functions()[0];
    const auto carrier = integerCarrier(IntegerBitWidth::Bit8);
    ZC_REQUIRE(body.parameters().size() == 1);
    ZC_REQUIRE(body.locals().size() == 1);
    ZC_EXPECT(body.parameters()[0].carrier() == carrier);
    ZC_EXPECT(body.locals()[0].carrier() == carrier);
    ZC_EXPECT(body.returnCarrier() == carrier);
    const auto lowered = body.blocks()[0].statements();
    ZC_REQUIRE(lowered.size() == sizeof(operations) / sizeof(Case));
    for (size_t index = 0; index < lowered.size(); ++index) {
      const auto& statement = lowered[index];
      ZC_EXPECT(statement.kind() == StatementKind::Arithmetic);
      ZC_EXPECT(statement.arithmeticOp() ==
                (isSigned ? operations[index].signedOp : operations[index].unsignedOp));
      ZC_EXPECT(statement.destinationOrdinal() == 2);
      ZC_EXPECT(!statement.left().isConstant() && statement.left().localOrdinal() == 1);
      ZC_REQUIRE(statement.right().isConstant());
      ZC_EXPECT(statement.right().constantValue().carrier() == carrier);
      ZC_EXPECT(statement.right().constantValue().bits() == 2);
    }
    const auto& returned = body.blocks()[0].terminator();
    ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnLocal);
    ZC_EXPECT(returned.returnLocalOrdinal() == 2);
  }
}

ZC_TEST("MIR comparisons select unsigned predicates and write i1 results") {
  using C = mir::MirComparisonOperator;
  struct Case {
    C input;
    ComparisonOp signedOp;
    ComparisonOp unsignedOp;
  };
  constexpr Case operations[] = {
      {C::Eq, ComparisonOp::Eq, ComparisonOp::Eq},  {C::Ne, ComparisonOp::Ne, ComparisonOp::Ne},
      {C::Lt, ComparisonOp::Lt, ComparisonOp::ULt}, {C::Le, ComparisonOp::Le, ComparisonOp::ULe},
      {C::Gt, ComparisonOp::Gt, ComparisonOp::UGt}, {C::Ge, ComparisonOp::Ge, ComparisonOp::UGe},
  };
  tests::TestSemanticTypeContext context;
  const auto boolean = context.internPrimitive(semantic::PrimitiveKind::Bool);
  for (const bool isSigned : {false, true}) {
    const auto type = context.internPrimitive(isSigned ? semantic::PrimitiveKind::I16
                                                       : semantic::PrimitiveKind::U16);
    auto function = mirFunction(0, boolean);
    declareLocal(function, type, mir::MirLocalKind::Parameter);
    declareLocal(function, boolean);
    zc::Vector<mir::MirStatement> statements;
    for (const auto& operation : operations) {
      statements.add(initialize(
          2, boolean,
          mir::MirRvalue::comparison(
              operation.input,
              integerUse(type, 127, isSigned ? IntegerSign::Negative : IntegerSign::NonNegative),
              mir::MirOperand::copy(place(1, type)), boolean)));
    }
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, boolean)), kMirSpan),
                zc::mv(statements));
    const auto module = lowerVerified(context, {&function, 1});
    const auto& body = module.functions()[0];
    ZC_REQUIRE(body.locals().size() == 1);
    ZC_EXPECT(body.locals()[0].carrier() == integerCarrier(IntegerBitWidth::Bit1));
    ZC_EXPECT(body.returnCarrier() == integerCarrier(IntegerBitWidth::Bit1));
    const auto lowered = body.blocks()[0].statements();
    ZC_REQUIRE(lowered.size() == sizeof(operations) / sizeof(Case));
    for (size_t index = 0; index < lowered.size(); ++index) {
      const auto& statement = lowered[index];
      ZC_EXPECT(statement.kind() == StatementKind::Compare);
      ZC_EXPECT(statement.comparisonOp() ==
                (isSigned ? operations[index].signedOp : operations[index].unsignedOp));
      ZC_EXPECT(statement.destinationOrdinal() == 2);
      ZC_REQUIRE(statement.left().isConstant());
      ZC_EXPECT(statement.left().constantValue().carrier() ==
                integerCarrier(IntegerBitWidth::Bit16));
      ZC_EXPECT(statement.left().constantValue().bits() == (isSigned ? 0xff81 : 127));
      ZC_EXPECT(!statement.right().isConstant() && statement.right().localOrdinal() == 1);
    }
  }
}

ZC_TEST("MIR float arithmetic and comparison preserve both IEEE carriers and literal bits") {
  tests::TestSemanticTypeContext context;
  const auto boolean = context.internPrimitive(semantic::PrimitiveKind::Bool);
  for (const bool binary32 : {false, true}) {
    const auto type = context.internPrimitive(binary32 ? semantic::PrimitiveKind::F32
                                                       : semantic::PrimitiveKind::F64);
    const uint64_t bits = binary32 ? 0x3fc00000 : 0x3ff8000000000000;
    const auto carrier = ZC_REQUIRE_NONNULL(
        ValueType::floating(binary32 ? FloatFormat::Binary32 : FloatFormat::Binary64));
    const auto constant = [&] {
      return mir::MirOperand::constant(
          type, binary32 ? CanonicalConstValue::float32(static_cast<uint32_t>(bits))
                         : CanonicalConstValue::float64(bits));
    };
    auto function = mirFunction(0, boolean);
    declareLocal(function, type, mir::MirLocalKind::Parameter);
    declareLocal(function, type);
    declareLocal(function, boolean);
    zc::Vector<mir::MirStatement> statements;
    statements.add(initialize(
        2, type,
        mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Div,
                                   mir::MirOperand::copy(place(1, type)), constant(), type)));
    statements.add(initialize(
        3, boolean,
        mir::MirRvalue::comparison(mir::MirComparisonOperator::Gt,
                                   mir::MirOperand::copy(place(2, type)), constant(), boolean)));
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, boolean)), kMirSpan),
                zc::mv(statements));
    auto constantFunction = mirFunction(1, type);
    appendBlock(constantFunction, mir::MirTerminator::returnValue(constant(), kMirSpan));
    const mir::MirFunction bodies[] = {zc::mv(function), zc::mv(constantFunction)};
    const auto module = lowerVerified(context, bodies);
    ZC_REQUIRE(module.functions().size() == 2);
    const auto& body = module.functions()[0];
    const auto lowered = body.blocks()[0].statements();
    ZC_REQUIRE(lowered.size() == 2);
    ZC_EXPECT(body.parameters()[0].carrier() == carrier);
    ZC_EXPECT(body.locals()[0].carrier() == carrier);
    ZC_EXPECT(lowered[0].kind() == StatementKind::Arithmetic);
    ZC_EXPECT(lowered[0].arithmeticOp() == ArithmeticOp::Div);
    ZC_EXPECT(lowered[0].destinationOrdinal() == 2);
    ZC_EXPECT(lowered[1].kind() == StatementKind::Compare);
    ZC_EXPECT(lowered[1].comparisonOp() == ComparisonOp::Gt);
    ZC_EXPECT(lowered[1].left().localOrdinal() == lowered[0].destinationOrdinal());
    for (const auto& operation : lowered) {
      ZC_REQUIRE(operation.right().isFloatConstant());
      ZC_EXPECT(operation.right().floatConstantValue().carrier() == carrier);
      ZC_EXPECT(operation.right().floatConstantValue().bits() == bits);
    }
    const auto& returned = module.functions()[1].blocks()[0].terminator();
    ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnFloat);
    ZC_EXPECT(returned.returnFloatValue().carrier() == carrier);
    ZC_EXPECT(returned.returnFloatValue().bits() == bits);
  }
}

ZC_TEST("Boolean MIR arithmetic and single-arm switches retain the condition and fallback") {
  tests::TestSemanticTypeContext context;
  const auto boolean = context.internPrimitive(semantic::PrimitiveKind::Bool);
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  for (const bool armValue : {false, true}) {
    auto function = mirFunction(0, i32);
    declareLocal(function, boolean, mir::MirLocalKind::Parameter);
    declareLocal(function, boolean);
    zc::Vector<mir::MirStatement> statements;
    statements.add(initialize(
        2, boolean,
        mir::MirRvalue::arithmetic(
            armValue ? mir::MirArithmeticOperator::BitAnd : mir::MirArithmeticOperator::BitOr,
            mir::MirOperand::copy(place(1, boolean)),
            mir::MirOperand::constant(boolean, CanonicalConstValue::boolean(armValue)), boolean)));
    zc::Vector<mir::MirSwitchIntArm> arms;
    arms.add(mir::MirSwitchIntArm{CanonicalConstValue::boolean(armValue), mirBlock(2)});
    appendBlock(function,
                mir::MirTerminator::switchInt(mir::MirOperand::copy(place(2, boolean)),
                                              zc::mv(arms), mirBlock(3), kMirSpan),
                zc::mv(statements));
    appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 7), kMirSpan));
    appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 9), kMirSpan));

    const auto module = lowerVerified(context, {&function, 1});
    const auto blocks = module.functions()[0].blocks();
    ZC_REQUIRE(blocks.size() == 3);
    ZC_REQUIRE(blocks[0].statements().size() == 1);
    const auto& operation = blocks[0].statements()[0];
    ZC_EXPECT(operation.kind() == StatementKind::Arithmetic);
    ZC_EXPECT(operation.arithmeticOp() == (armValue ? ArithmeticOp::BitAnd : ArithmeticOp::BitOr));
    ZC_REQUIRE(operation.right().isConstant());
    ZC_EXPECT(operation.right().constantCarrier() == integerCarrier(IntegerBitWidth::Bit1));
    ZC_EXPECT(operation.right().constantValue().bits() == static_cast<uint64_t>(armValue));
    const auto& branch = blocks[0].terminator();
    ZC_REQUIRE(branch.kind() == TerminatorKind::CondBranch);
    ZC_EXPECT(branch.conditionOrdinal() == operation.destinationOrdinal());
    ZC_EXPECT(branch.condTrueTarget() == blocks[armValue ? 1 : 2].id());
    ZC_EXPECT(branch.condFalseTarget() == blocks[armValue ? 2 : 1].id());
    ZC_REQUIRE(blocks[1].terminator().kind() == TerminatorKind::ReturnInteger);
    ZC_REQUIRE(blocks[2].terminator().kind() == TerminatorKind::ReturnInteger);
    ZC_EXPECT(blocks[1].terminator().returnIntegerValue().bits() == 7);
    ZC_EXPECT(blocks[2].terminator().returnIntegerValue().bits() == 9);
  }
}

ZC_TEST("MIR integer switch retains case bit patterns and the default continuation") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  auto function = mirFunction(0, i32);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{canonicalInteger(7, IntegerSign::Negative), mirBlock(2)});
  arms.add(mir::MirSwitchIntArm{canonicalInteger(42), mirBlock(3)});
  appendBlock(function, mir::MirTerminator::switchInt(mir::MirOperand::copy(place(1, i32)),
                                                      zc::mv(arms), mirBlock(4), kMirSpan));
  appendBlock(function, mir::MirTerminator::gotoTarget(mirBlock(4), kMirSpan));
  appendBlock(function, mir::MirTerminator::unreachable(kMirSpan));
  appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 12), kMirSpan));
  const auto module = lowerVerified(context, {&function, 1});
  const auto blocks = module.functions()[0].blocks();
  ZC_REQUIRE(blocks.size() == 4);
  const auto& select = blocks[0].terminator();
  ZC_REQUIRE(select.kind() == TerminatorKind::SwitchInt);
  ZC_EXPECT(select.switchDiscriminantOrdinal() == 1);
  ZC_EXPECT(select.switchDefaultTarget() == blocks[3].id());
  const auto cases = select.switchArms();
  ZC_REQUIRE(cases.size() == 2);
  ZC_EXPECT(cases[0].bits == 0xfffffff9);
  ZC_EXPECT(cases[0].target == blocks[1].id());
  ZC_EXPECT(cases[1].bits == 42);
  ZC_EXPECT(cases[1].target == blocks[2].id());
  ZC_REQUIRE(blocks[1].terminator().kind() == TerminatorKind::Goto);
  ZC_EXPECT(blocks[1].terminator().gotoTarget() == blocks[3].id());
  ZC_EXPECT(blocks[2].terminator().kind() == TerminatorKind::Unreachable);
}

ZC_TEST("A string module initializer lowers to a pointer producer and an i32 entry wrapper") {
  tests::TestSemanticTypeContext context;
  const auto string = context.internPrimitive(semantic::PrimitiveKind::Str);
  auto function = mirFunction(0, string);
  function.kind = mir::MirFunctionKind::ModuleInitializer;
  auto bytes = zc::heapArray<uint8_t>(3);
  bytes[0] = 'z';
  bytes[1] = 0;
  bytes[2] = 'm';
  appendBlock(
      function,
      mir::MirTerminator::returnValue(
          mir::MirOperand::constant(string, CanonicalConstValue::string(zc::mv(bytes))), kMirSpan));
  const auto module = lowerVerified(context, {&function, 1});
  const auto functions = module.functions();
  ZC_REQUIRE(functions.size() == 2);
  ZC_EXPECT(functions[0].symbolName() == "zom.function.0"_zc);
  ZC_EXPECT(functions[0].returnCarrier() == ValueType::pointer(0));
  const auto& returned = functions[0].blocks()[0].terminator();
  ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnString);
  const auto payload = returned.returnStringValue().bytes();
  ZC_REQUIRE(payload.size() == 3);
  ZC_EXPECT(payload[0] == 'z' && payload[1] == 0 && payload[2] == 'm');
  const auto& entry = functions[1];
  ZC_EXPECT(entry.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(entry.returnCarrier() == integerCarrier(IntegerBitWidth::Bit32));
  ZC_REQUIRE(entry.locals().size() == 1);
  ZC_EXPECT(entry.locals()[0].carrier() == ValueType::pointer(0));
  const auto blocks = entry.blocks();
  ZC_REQUIRE(blocks.size() == 2);
  const auto& call = blocks[0].terminator();
  ZC_REQUIRE(call.kind() == TerminatorKind::Call);
  ZC_EXPECT(call.calleeIndex() == 0);
  ZC_EXPECT(call.callDestinationOrdinal() == 1);
  ZC_EXPECT(call.callNormalTarget() == blocks[1].id());
  ZC_REQUIRE(blocks[1].terminator().kind() == TerminatorKind::ReturnInteger);
  ZC_EXPECT(blocks[1].terminator().returnIntegerValue().bits() == 0);
}

ZC_TEST("A call overwrite tests old ownership and installs the staged result on its normal edge") {
  tests::TestSemanticTypeContext context;
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto boolean = context.internPrimitive(semantic::PrimitiveKind::Bool);
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto definition = context.declareStruct("Parcel"_zc);
  const auto parcel =
      context.internType(semantic::TypeData(semantic::NominalTypeData{definition, {}}));
  const auto receiver = context.internType(
      semantic::TypeData(semantic::ReferenceTypeData{semantic::Mutability::Mutable, parcel}));

  auto make = mirFunction(0, parcel);
  declareLocal(make, parcel);
  zc::Vector<mir::MirNominalAggregateElement> fields;
  fields.add(mir::MirNominalAggregateElement{tests::testDefinition(4), integerUse(i32, 7)});
  zc::Vector<mir::MirStatement> construction;
  construction.add(
      initialize(1, parcel, mir::MirRvalue::nominalAggregate(definition, parcel, zc::mv(fields))));
  appendBlock(make,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(1, parcel)), kMirSpan),
              zc::mv(construction));
  auto destroy = mirFunction(1, unit);
  destroy.sourceDefinitionKind = identity::DefinitionKind::Destructor;
  declareLocal(destroy, receiver, mir::MirLocalKind::Parameter);
  appendBlock(destroy, mir::MirTerminator::returnVoid(kMirSpan));
  auto take = mirFunction(2, unit);
  declareLocal(take, parcel, mir::MirLocalKind::Parameter);
  appendBlock(take, mir::MirTerminator::returnVoid(kMirSpan));

  auto caller = mirFunction(3, parcel);
  declareLocal(caller, parcel, mir::MirLocalKind::Parameter);
  declareLocal(caller, boolean, mir::MirLocalKind::Parameter);
  declareLocal(caller, unit);
  const auto item = place(1, parcel);
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{CanonicalConstValue::boolean(true), mirBlock(2)});
  appendBlock(caller, mir::MirTerminator::switchInt(mir::MirOperand::copy(place(2, boolean)),
                                                    zc::mv(arms), mirBlock(3), kMirSpan));
  zc::Vector<mir::MirOperand> arguments;
  arguments.add(mir::MirOperand::move(item.clone()));
  appendBlock(caller,
              mir::MirTerminator::call(mir::MirCallableIdentity::source(take.owner),
                                       zc::mv(arguments), mir::MirCallEffect::noActivation(),
                                       place(3, unit), mirBlock(3), zc::none, kMirSpan));
  appendBlock(caller, mir::MirTerminator::call(mir::MirCallableIdentity::source(make.owner), {},
                                               mir::MirCallEffect::noActivation(), item.clone(),
                                               mirBlock(4), zc::none, kMirSpan));
  appendBlock(caller,
              mir::MirTerminator::returnValue(mir::MirOperand::move(item.clone()), kMirSpan));

  NativeDropAction drops[] = {{NativeDropKind::Overwrite, caller.owner, mirBlock(3), zc::none, item,
                               NativeDeclaredDrop{destroy.owner}, true},
                              {NativeDropKind::Logical, take.owner, mirBlock(1), zc::none, item,
                               NativeDeclaredDrop{destroy.owner}, false}};
  const mir::MirFunction bodies[] = {zc::mv(make), zc::mv(destroy), zc::mv(take), zc::mv(caller)};
  const auto lower = [&] {
    return MirToLirLowering::lowerModule(bodies, context.semanticTypes(), zc::none, {},
                                         LoweringMetadata{{}, zc::none, zc::none, {}, drops});
  };
  auto lowered = lower();
  ZC_REQUIRE(lowered.is<Module>());
  const auto& module = lowered.get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  const auto blocks = module.functions()[3].blocks();
  ZC_REQUIRE(blocks.size() == 7);
  const auto& produce = blocks[2].terminator();
  ZC_REQUIRE(produce.kind() == TerminatorKind::Call);
  ZC_EXPECT(produce.calleeIndex() == 0);
  ZC_EXPECT(produce.callDestinationOrdinal() != 1);
  const auto& guard = blocks[produce.callNormalTarget().ordinal() - 1].terminator();
  ZC_REQUIRE(guard.kind() == TerminatorKind::CondBranch);
  const auto flag = guard.conditionOrdinal();
  const auto& cleanup = blocks[guard.condTrueTarget().ordinal() - 1].terminator();
  ZC_REQUIRE(cleanup.kind() == TerminatorKind::Call);
  ZC_EXPECT(cleanup.calleeIndex() == 1);
  ZC_EXPECT(cleanup.callNormalTarget() == guard.condFalseTarget());
  const auto& commit = blocks[guard.condFalseTarget().ordinal() - 1];
  ZC_REQUIRE(commit.statements().size() == 2);
  ZC_EXPECT(commit.statements()[0].kind() == StatementKind::Assign);
  ZC_EXPECT(commit.statements()[0].destinationOrdinal() == 1);
  ZC_EXPECT(commit.statements()[0].sourceOrdinal() == produce.callDestinationOrdinal());
  ZC_REQUIRE(commit.terminator().kind() == TerminatorKind::Goto);
  ZC_EXPECT(commit.terminator().gotoTarget() == blocks[3].id());
  const auto expectFlag = [&](const BasicBlock& block, uint64_t bit) {
    const auto statements = block.statements();
    ZC_REQUIRE(statements.size() != 0);
    const auto& write = statements[statements.size() - 1];
    ZC_REQUIRE(write.kind() == StatementKind::Assign && write.destinationOrdinal() == flag);
    ZC_REQUIRE(write.value().isConstant());
    ZC_EXPECT(write.value().constantValue().bits() == bit);
  };
  expectFlag(blocks[0], 1);
  expectFlag(blocks[1], 0);
  expectFlag(commit, 1);
  expectFlag(blocks[3], 0);

  drops[0].beforeStatement = uint32_t{0};
  ZC_EXPECT(lower().is<InvalidMir>());
}

ZC_TEST("Direct calls lower typed arguments, a void call, and a stored return value") {
  tests::TestSemanticTypeContext context;
  const auto i64 = context.internPrimitive(semantic::PrimitiveKind::I64);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  auto discard = mirFunction(0, unit);
  declareLocal(discard, i64, mir::MirLocalKind::Parameter);
  appendBlock(discard, mir::MirTerminator::returnVoid(kMirSpan));
  auto identity = mirFunction(1, i64);
  declareLocal(identity, i64, mir::MirLocalKind::Parameter);
  appendBlock(identity,
              mir::MirTerminator::returnValue(mir::MirOperand::copy(place(1, i64)), kMirSpan));
  auto caller = mirFunction(2, i64);
  declareLocal(caller, unit);
  declareLocal(caller, i64);
  for (const auto& callee : {discard.owner, identity.owner}) {
    const bool returnsVoid = callee == discard.owner;
    zc::Vector<mir::MirOperand> arguments;
    arguments.add(integerUse(i64, returnsVoid ? 11 : 13));
    appendBlock(caller,
                mir::MirTerminator::call(mir::MirCallableIdentity::source(callee),
                                         zc::mv(arguments), mir::MirCallEffect::noActivation(),
                                         returnsVoid ? place(1, unit) : place(2, i64),
                                         mirBlock(returnsVoid ? 2 : 3), zc::none, kMirSpan));
  }
  appendBlock(caller,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, i64)), kMirSpan));
  const mir::MirFunction bodies[] = {zc::mv(discard), zc::mv(identity), zc::mv(caller)};
  const auto module = lowerVerified(context, bodies);
  const auto functions = module.functions();
  ZC_REQUIRE(functions.size() == 3);
  ZC_EXPECT(functions[0].returnCarrier() == ValueType::unit());
  ZC_EXPECT(functions[0].blocks()[0].terminator().kind() == TerminatorKind::ReturnVoid);
  ZC_EXPECT(functions[2].symbolName() == "zom.module_init"_zc);
  ZC_REQUIRE(functions[2].locals().size() == 2);
  ZC_EXPECT(functions[2].locals()[0].carrier() == integerCarrier(IntegerBitWidth::Bit1));
  const auto blocks = functions[2].blocks();
  ZC_REQUIRE(blocks.size() == 3);
  for (uint32_t index = 0; index < 2; ++index) {
    const auto& call = blocks[index].terminator();
    ZC_REQUIRE(call.kind() == TerminatorKind::Call);
    ZC_EXPECT(call.calleeIndex() == index);
    ZC_EXPECT(call.hasCallDestination() == (index == 1));
    ZC_EXPECT(call.callDestinationOrdinal() == (index == 1 ? 2 : 0));
    ZC_EXPECT(call.callNormalTarget() == blocks[index + 1].id());
    const auto args = call.callArguments();
    ZC_REQUIRE(args.size() == 1 && args[0].isConstant());
    ZC_EXPECT(args[0].constantCarrier() == integerCarrier(IntegerBitWidth::Bit64));
    ZC_EXPECT(args[0].constantValue().bits() == (index == 0 ? 11 : 13));
  }
  ZC_REQUIRE(blocks[2].terminator().kind() == TerminatorKind::ReturnLocal);
  ZC_EXPECT(blocks[2].terminator().returnLocalOrdinal() == 2);
}

ZC_TEST("A copied closure pointer retains its code origin and forwards capture arguments") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(semantic::PrimitiveKind::Bool);
  zc::Vector<SemanticTypeId> explicitParameters;
  explicitParameters.add(i32);
  const auto closure = context.internType(
      semantic::TypeData(semantic::FunctionTypeData{zc::mv(explicitParameters), i32, zc::none}));
  auto implementation = mirFunction(0, i32);
  declareLocal(implementation, i32, mir::MirLocalKind::Parameter);
  declareLocal(implementation, boolean, mir::MirLocalKind::Parameter);
  appendBlock(implementation,
              mir::MirTerminator::returnValue(mir::MirOperand::copy(place(1, i32)), kMirSpan));
  auto caller = mirFunction(1, i32);
  declareLocal(caller, closure);
  declareLocal(caller, closure);
  declareLocal(caller, i32);
  zc::Vector<mir::MirStatement> statements;
  statements.add(
      initialize(1, closure, mir::MirRvalue::functionAddress(implementation.owner, closure)));
  statements.add(
      initialize(2, closure, mir::MirRvalue::use(mir::MirOperand::copy(place(1, closure)))));
  zc::Vector<mir::MirOperand> arguments;
  arguments.add(integerUse(i32, 23));
  arguments.add(mir::MirOperand::constant(boolean, CanonicalConstValue::boolean(true)));
  appendBlock(
      caller,
      mir::MirTerminator::codePointerCall(mir::MirOperand::copy(place(2, closure)),
                                          zc::mv(arguments), mir::MirCallEffect::noActivation(),
                                          place(3, i32), mirBlock(2), zc::none, kMirSpan),
      zc::mv(statements));
  appendBlock(caller,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kMirSpan));
  const mir::MirFunction bodies[] = {zc::mv(implementation), zc::mv(caller)};
  const auto module = lowerVerified(context, bodies);
  const auto functions = module.functions();
  ZC_REQUIRE(functions.size() == 2);
  ZC_EXPECT(functions[0].symbolName() == "zom.function.0"_zc);
  ZC_EXPECT(functions[1].symbolName() == "zom.module_init"_zc);
  const auto blocks = functions[1].blocks();
  ZC_REQUIRE(blocks.size() == 2);
  const auto lowered = blocks[0].statements();
  ZC_REQUIRE(lowered.size() == 2);
  ZC_EXPECT(lowered[0].kind() == StatementKind::FunctionSymbolAddr);
  ZC_EXPECT(lowered[0].functionSymbolOrdinal() == 1);
  ZC_EXPECT(lowered[0].destinationOrdinal() == 1);
  ZC_EXPECT(lowered[1].kind() == StatementKind::Assign);
  ZC_EXPECT(lowered[1].destinationOrdinal() == 2);
  ZC_EXPECT(lowered[1].value().localOrdinal() == 1);
  const auto& call = blocks[0].terminator();
  ZC_REQUIRE(call.kind() == TerminatorKind::IndirectCall);
  ZC_EXPECT(call.indirectCallPointerOrdinal() == 2);
  ZC_EXPECT(call.callDestinationOrdinal() == 3);
  ZC_EXPECT(call.callNormalTarget() == blocks[1].id());
  ZC_EXPECT(call.indirectReturnCarrier() == integerCarrier(IntegerBitWidth::Bit32));
  const auto types = call.indirectParameterCarriers();
  const auto args = call.callArguments();
  ZC_REQUIRE(args.size() == 2 && types.size() == 2);
  ZC_EXPECT(types[0] == integerCarrier(IntegerBitWidth::Bit32));
  ZC_EXPECT(types[1] == integerCarrier(IntegerBitWidth::Bit1));
  ZC_REQUIRE(args[0].isConstant() && args[1].isConstant());
  ZC_EXPECT(args[0].constantValue().bits() == 23);
  ZC_EXPECT(args[1].constantValue().bits() == 1);
}

ZC_TEST("MIR task spawn and join share a native handle ABI and adapt nullary task entries") {
  tests::TestSemanticTypeContext context;
  const auto i64 = context.internPrimitive(semantic::PrimitiveKind::I64);
  const auto handle = context.internType(
      semantic::TypeData(semantic::NominalTypeData{context.declareStruct("Handle"_zc), {}}));
  const auto carrier = integerCarrier(IntegerBitWidth::Bit64);
  for (const bool hasEntryParameter : {false, true}) {
    auto entry = mirFunction(0, i64);
    if (hasEntryParameter) { declareLocal(entry, i64, mir::MirLocalKind::Parameter); }
    appendBlock(entry,
                mir::MirTerminator::returnValue(
                    hasEntryParameter ? mir::MirOperand::copy(place(1, i64)) : integerUse(i64, 31),
                    kMirSpan));
    auto caller = mirFunction(1, i64);
    declareLocal(caller, handle);
    declareLocal(caller, i64);
    appendBlock(caller, mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(entry.owner),
                                                      integerUse(i64, 19), place(1, handle),
                                                      mirBlock(2), kMirSpan));
    appendBlock(caller, mir::MirTerminator::taskJoin(mir::MirOperand::move(place(1, handle)),
                                                     place(2, i64), mirBlock(3), kMirSpan));
    appendBlock(caller,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, i64)), kMirSpan));
    const mir::MirFunction bodies[] = {zc::mv(entry), zc::mv(caller)};
    const auto module = lowerVerified(context, bodies);
    const auto functions = module.functions();
    ZC_REQUIRE(functions.size() == (hasEntryParameter ? 2 : 3));
    ZC_EXPECT(functions[0].linkage() == FunctionLinkage::Internal);
    ZC_EXPECT(functions[1].symbolName() == "zom.module_init"_zc);
    ZC_EXPECT(functions[1].locals()[0].carrier() == carrier);
    const auto symbols = module.externalSymbols();
    ZC_REQUIRE(symbols.size() == 2);
    ZC_EXPECT(symbols[0].symbol() == "__zom_task_spawn"_zc);
    ZC_EXPECT(symbols[1].symbol() == "__zom_task_join"_zc);
    for (const auto& symbol : symbols) {
      ZC_EXPECT(symbol.kind() == ExternalSymbolKind::Runtime);
      ZC_EXPECT(symbol.returnCarrier() == carrier);
    }
    ZC_REQUIRE(symbols[0].parameterCarriers().size() == 2);
    ZC_REQUIRE(symbols[1].parameterCarriers().size() == 1);
    ZC_EXPECT(symbols[0].parameterCarriers()[0] == ValueType::pointer(0));
    ZC_EXPECT(symbols[0].parameterCarriers()[1] == carrier);
    ZC_EXPECT(symbols[1].parameterCarriers()[0] == carrier);
    const auto blocks = functions[1].blocks();
    ZC_REQUIRE(blocks.size() == 3);
    ZC_REQUIRE(blocks[0].statements().size() == 1);
    const auto& pointer = blocks[0].statements()[0];
    ZC_EXPECT(pointer.kind() == StatementKind::FunctionSymbolAddr);
    ZC_EXPECT(pointer.functionSymbolOrdinal() == (hasEntryParameter ? 1 : 3));
    const auto& spawn = blocks[0].terminator();
    ZC_REQUIRE(spawn.kind() == TerminatorKind::ExternCall);
    ZC_EXPECT(spawn.externSymbolOrdinal() == 1);
    ZC_EXPECT(spawn.callDestinationOrdinal() == 1);
    ZC_EXPECT(spawn.callNormalTarget() == blocks[1].id());
    const auto spawnArgs = spawn.callArguments();
    ZC_REQUIRE(spawnArgs.size() == 2 && spawnArgs[1].isConstant());
    ZC_EXPECT(spawnArgs[0].localOrdinal() == pointer.destinationOrdinal());
    ZC_EXPECT(spawnArgs[1].constantValue().bits() == 19);
    const auto& join = blocks[1].terminator();
    ZC_REQUIRE(join.kind() == TerminatorKind::ExternCall);
    ZC_EXPECT(join.externSymbolOrdinal() == 2);
    ZC_EXPECT(join.callDestinationOrdinal() == 2);
    ZC_EXPECT(join.callNormalTarget() == blocks[2].id());
    ZC_REQUIRE(join.callArguments().size() == 1);
    ZC_EXPECT(join.callArguments()[0].localOrdinal() == 1);
    if (!hasEntryParameter) {
      const auto& thunk = functions[2];
      ZC_EXPECT(thunk.symbolName() == "zom.task.entry.0"_zc);
      ZC_EXPECT(thunk.linkage() == FunctionLinkage::Internal);
      ZC_REQUIRE(thunk.parameters().size() == 1 && thunk.locals().size() == 1);
      ZC_EXPECT(thunk.parameters()[0].carrier() == carrier);
      ZC_EXPECT(thunk.locals()[0].carrier() == carrier);
      ZC_REQUIRE(thunk.blocks().size() == 2);
      const auto& thunkCall = thunk.blocks()[0].terminator();
      ZC_REQUIRE(thunkCall.kind() == TerminatorKind::Call);
      ZC_EXPECT(thunkCall.calleeIndex() == 0);
      ZC_EXPECT(thunkCall.callArguments().size() == 0);
      ZC_EXPECT(thunkCall.callDestinationOrdinal() == 2);
      ZC_EXPECT(thunkCall.callNormalTarget() == thunk.blocks()[1].id());
      ZC_REQUIRE(thunk.blocks()[1].terminator().kind() == TerminatorKind::ReturnLocal);
      ZC_EXPECT(thunk.blocks()[1].terminator().returnLocalOrdinal() == 2);
    }
  }
}

ZC_TEST("An indexed MIR borrow preserves array stride and bounds through the dereference") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto usize = context.internPrimitive(semantic::PrimitiveKind::Usize);
  const auto array = context.internType(semantic::TypeData(semantic::FixedArrayTypeData{i32, 3}));
  const auto reference = context.internType(
      semantic::TypeData(semantic::ReferenceTypeData{semantic::Mutability::Mutable, i32}));
  const auto indexed = [&] {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::index(mirLocal(2), array, i32));
    return mir::MirPlace(mirLocal(1), array, zc::mv(projections), i32);
  };
  const auto dereferenced = [&] {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::dereference(reference, i32));
    return mir::MirPlace(mirLocal(3), reference, zc::mv(projections), i32);
  };
  auto function = mirFunction(0, i32);
  declareLocal(function, array, mir::MirLocalKind::Parameter);
  declareLocal(function, usize, mir::MirLocalKind::Parameter);
  declareLocal(function, reference);
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(3), kMirSpan));
  statements.add(mir::MirStatement::assign(indexed(), mir::MirRvalue::use(integerUse(i32, 17)),
                                           mir::MirInitializationKind::Overwrite, kMirSpan));
  statements.add(mir::MirStatement::borrowCreation(place(3, reference), mir::MirBorrowKind::Mutable,
                                                   indexed(), kMirSpan));
  statements.add(mir::MirStatement::assign(
      dereferenced(),
      mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Add, integerUse(i32, 17),
                                 integerUse(i32, 2), i32),
      mir::MirInitializationKind::Overwrite, kMirSpan));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::copy(dereferenced()), kMirSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, {&function, 1});
  const auto& body = module.functions()[0];
  ZC_REQUIRE(body.parameters().size() == 2);
  const auto fields = module.aggregateTypes().fields(body.parameters()[0].carrier());
  ZC_REQUIRE(fields.size() == 3);
  for (const auto& field : fields) {
    ZC_EXPECT(field.type == integerCarrier(IntegerBitWidth::Bit32));
  }
  ZC_EXPECT(body.parameters()[1].carrier() == integerCarrier(IntegerBitWidth::Bit64));
  const auto& block = body.blocks()[0];
  const auto lowered = block.statements();
  ZC_REQUIRE(lowered.size() == 13);
  for (const auto start : {0, 3}) {
    const auto& address = lowered[start];
    const auto& offset = lowered[start + 1];
    ZC_EXPECT(address.kind() == StatementKind::TakeAddress);
    ZC_EXPECT(address.sourceOrdinal() == 1);
    ZC_EXPECT(offset.kind() == StatementKind::OffsetAddress);
    ZC_EXPECT(offset.basePointerOrdinal() == address.destinationOrdinal());
    ZC_EXPECT(offset.right().localOrdinal() == 2);
    ZC_EXPECT(offset.fieldOffsetBytes() == 4);
    ZC_EXPECT(offset.addressIndexUpperBound() == 3);
  }
  ZC_EXPECT(lowered[2].kind() == StatementKind::StoreField);
  ZC_EXPECT(lowered[2].basePointerOrdinal() == lowered[1].destinationOrdinal());
  ZC_REQUIRE(lowered[2].storedValue().isConstant());
  ZC_EXPECT(lowered[2].storedValue().constantValue().bits() == 17);
  ZC_EXPECT(lowered[5].kind() == StatementKind::Assign);
  ZC_EXPECT(lowered[5].destinationOrdinal() == 3);
  ZC_EXPECT(lowered[5].value().localOrdinal() == lowered[4].destinationOrdinal());
  ZC_EXPECT(lowered[6].kind() == StatementKind::Arithmetic);
  ZC_EXPECT(lowered[6].arithmeticOp() == ArithmeticOp::Add);
  for (const auto start : {7, 10}) {
    ZC_EXPECT(lowered[start].kind() == StatementKind::TakeAddress);
    ZC_EXPECT(lowered[start].sourceOrdinal() == 3);
    ZC_EXPECT(lowered[start + 1].kind() == StatementKind::LoadField);
    ZC_EXPECT(lowered[start + 1].basePointerOrdinal() == lowered[start].destinationOrdinal());
    ZC_EXPECT(lowered[start + 2].basePointerOrdinal() == lowered[start + 1].destinationOrdinal());
  }
  ZC_EXPECT(lowered[9].kind() == StatementKind::StoreField);
  ZC_EXPECT(lowered[9].storedValue().localOrdinal() == lowered[6].destinationOrdinal());
  ZC_EXPECT(lowered[12].kind() == StatementKind::LoadField);
  const auto& returned = block.terminator();
  ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnLocal);
  ZC_EXPECT(returned.returnLocalOrdinal() == lowered[12].destinationOrdinal());
}

ZC_TEST("MIR direct calls reject incompatible edges at the emitting block") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto u32 = context.internPrimitive(semantic::PrimitiveKind::U32);
  enum class Fault {
    Unwind,
    UnknownTarget,
    MissingArgument,
    ExtraArgument,
    ArgumentType,
    ResultType
  };
  struct Case {
    Fault fault;
    zc::StringPtr reason;
  };
  const Case cases[] = {
      {Fault::Unwind, "native call lowering does not support unwind edges"_zc},
      {Fault::UnknownTarget, "direct call has no emitted source or monomorphic body"_zc},
      {Fault::MissingArgument, "direct call arity does not match its declared parameters"_zc},
      {Fault::ExtraArgument, "direct call arity does not match its declared parameters"_zc},
      {Fault::ArgumentType, "direct call argument type does not match its declared parameter"_zc},
      {Fault::ResultType, "direct call result type does not match its destination"_zc},
  };
  for (const auto& testCase : cases) {
    auto callee = mirFunction(0, i32);
    declareLocal(callee, i32, mir::MirLocalKind::Parameter);
    appendBlock(callee,
                mir::MirTerminator::returnValue(mir::MirOperand::copy(place(1, i32)), kMirSpan));
    const auto resultType = testCase.fault == Fault::ResultType ? u32 : i32;
    auto caller = mirFunction(1, resultType);
    declareLocal(caller, resultType);
    zc::Vector<mir::MirOperand> arguments;
    if (testCase.fault != Fault::MissingArgument) {
      arguments.add(integerUse(testCase.fault == Fault::ArgumentType ? u32 : i32, 7));
    }
    if (testCase.fault == Fault::ExtraArgument) { arguments.add(integerUse(i32, 11)); }
    const auto target =
        testCase.fault == Fault::UnknownTarget ? tests::testDefinition(2) : callee.owner;
    zc::Maybe<mir::MirBlockId> unwind;
    if (testCase.fault == Fault::Unwind) { unwind = mirBlock(2); }
    appendBlock(caller, mir::MirTerminator::call(
                            mir::MirCallableIdentity::source(target), zc::mv(arguments),
                            mir::MirCallEffect::noActivation(), place(1, resultType), mirBlock(2),
                            zc::mv(unwind), kMirSpan));
    appendBlock(caller, mir::MirTerminator::returnValue(mir::MirOperand::move(place(1, resultType)),
                                                        kMirSpan));
    const mir::MirFunction bodies[] = {zc::mv(callee), zc::mv(caller)};
    const auto result = lowerBodies(context, bodies);
    ZC_REQUIRE(result.is<UnsupportedFeature>());
    ZC_EXPECT(result.get<UnsupportedFeature>().reason ==
              zc::str("zom.module_init: block 1: ", testCase.reason));
  }
}

ZC_TEST("Malformed MIR distinguishes invalid identities and ordinals from missing native support") {
  tests::TestSemanticTypeContext context;
  tests::TestSemanticTypeContext unrelatedContext;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto any = context.internPrimitive(semantic::PrimitiveKind::Any);
  const auto foreign = unrelatedContext.internPrimitive(semantic::PrimitiveKind::I32);
  enum class Fault { ForeignResult, ForeignLocal, LocalOrder, BlockOrder, NoBlocks };
  struct Case {
    Fault fault;
    zc::StringPtr reason;
  };
  const Case cases[] = {
      {Fault::ForeignResult,
       "zom.function.0: result type does not belong to the semantic type store"_zc},
      {Fault::ForeignLocal,
       "zom.module_init: local 1 type does not belong to the semantic type store"_zc},
      {Fault::LocalOrder,
       "zom.module_init: non-dense local IDs or parameter declared after body locals"_zc},
      {Fault::BlockOrder, "zom.module_init: MIR function has a non-dense block ID"_zc},
      {Fault::NoBlocks, "zom.module_init: MIR function has no entry block"_zc},
  };
  for (const auto& testCase : cases) {
    auto function = mirFunction(0, testCase.fault == Fault::ForeignResult ? foreign : i32);
    if (testCase.fault != Fault::NoBlocks) {
      appendBlock(function, mir::MirTerminator::returnValue(integerUse(i32, 3), kMirSpan));
    }
    switch (testCase.fault) {
      case Fault::ForeignLocal:
        declareLocal(function, foreign);
        break;
      case Fault::LocalOrder:
        declareLocal(function, i32);
        declareLocal(function, i32, mir::MirLocalKind::Parameter);
        break;
      case Fault::BlockOrder:
        function.blocks[0].id = mirBlock(2);
        break;
      default:
        break;
    }
    const auto result = lowerBodies(context, {&function, 1});
    ZC_REQUIRE(result.is<InvalidMir>());
    ZC_EXPECT(result.get<InvalidMir>().reason == testCase.reason);
  }

  auto first = mirFunction(0, i32);
  auto duplicate = mirFunction(1, i32);
  duplicate.owner = first.owner;
  const mir::MirFunction bodies[] = {zc::mv(first), zc::mv(duplicate)};
  const auto duplicateResult = lowerBodies(context, bodies);
  ZC_REQUIRE(duplicateResult.is<InvalidMir>());
  ZC_EXPECT(duplicateResult.get<InvalidMir>().reason == "duplicate source function identity"_zc);
  const auto emptyResult = lowerBodies(context, {});
  ZC_REQUIRE(emptyResult.is<UnsupportedFeature>());
  ZC_EXPECT(emptyResult.get<UnsupportedFeature>().reason == "module has no concrete function"_zc);

  auto nonNativeLocal = mirFunction(0, i32);
  declareLocal(nonNativeLocal, any);
  appendBlock(nonNativeLocal, mir::MirTerminator::returnValue(integerUse(i32, 7), kMirSpan));
  const auto localResult = lowerBodies(context, {&nonNativeLocal, 1});
  ZC_REQUIRE(localResult.is<UnsupportedFeature>());
  ZC_EXPECT(localResult.get<UnsupportedFeature>().reason ==
            "zom.module_init: local 1 has no native ABI carrier"_zc);
}

ZC_TEST("Dynamic exponentiation and unrepresentable literals fail at the native boundary") {
  tests::TestSemanticTypeContext context;
  const auto i8 = context.internPrimitive(semantic::PrimitiveKind::I8);
  auto exponent = mirFunction(0, i8);
  declareLocal(exponent, i8, mir::MirLocalKind::Parameter);
  declareLocal(exponent, i8);
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(2), kMirSpan));
  statements.add(
      initialize(2, i8,
                 mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Pow, integerUse(i8, 2),
                                            mir::MirOperand::copy(place(1, i8)), i8)));
  appendBlock(exponent,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, i8)), kMirSpan),
              zc::mv(statements));
  const auto exponentResult = lowerBodies(context, {&exponent, 1});
  ZC_REQUIRE(exponentResult.is<UnsupportedFeature>());
  ZC_EXPECT(exponentResult.get<UnsupportedFeature>().reason.contains(
      "power requires an integer base and a non-negative constant integer exponent"_zc));

  auto tooNegative = mirFunction(0, i8);
  appendBlock(tooNegative, mir::MirTerminator::returnValue(
                               integerUse(i8, 129, IntegerSign::Negative), kMirSpan));
  const auto constantResult = lowerBodies(context, {&tooNegative, 1});
  ZC_REQUIRE(constantResult.is<UnsupportedFeature>());
  ZC_EXPECT(constantResult.get<UnsupportedFeature>().reason ==
            "zom.module_init: block 1: return value has no native representation"_zc);
}

ZC_TEST("LIR function instance identity and linkage compose without field loss") {
  const auto i32 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  const auto makeBlocks = [&]() {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(1)),
                          Terminator::returnInteger(i32Constant(0))));
    return blocks;
  };
  // Field propagation only: this fixture does not need an issued identity.
  const ir::InstanceId identity{};
  uint8_t frameBytes[] = {ir::kInstanceIdentityDomainTag, 0x00};
  const auto frame = [&]() { return zc::heapArray<uint8_t>(zc::arrayPtr(frameBytes, 2)); };
  const auto expectCarried = [&](const Function& function) {
    ZC_EXPECT(function.linkage() == FunctionLinkage::Internal);
    ZC_REQUIRE(function.instance() != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(function.instance()) == identity);
    ZC_EXPECT(function.instanceIdentityFrame().size() == 2);
    ZC_EXPECT(function.instanceIdentityFrame()[0] == ir::kInstanceIdentityDomainTag);
  };

  auto instanceThenLinkage =
      Function(tests::testDefinition(0), zc::heapString("zom.mono.a"), i32, makeBlocks())
          .withInstance(identity, frame())
          .withLinkage(FunctionLinkage::Internal);
  expectCarried(instanceThenLinkage);

  auto linkageThenInstance =
      Function(tests::testDefinition(0), zc::heapString("zom.mono.b"), i32, makeBlocks())
          .withLinkage(FunctionLinkage::Internal)
          .withInstance(identity, frame());
  expectCarried(linkageThenInstance);
}

ZC_TEST("LIR external symbols expose the variadic flag and default it off") {
  const auto i32 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  zc::Vector<ValueType> fixedParameters;
  fixedParameters.add(i32);
  ExternalSymbol fixed(ExternalSymbolKind::C, zc::heapString("fixed"), i32,
                       zc::mv(fixedParameters));
  ZC_EXPECT(!fixed.isVariadic());
  zc::Vector<ValueType> variadicParameters;
  variadicParameters.add(i32);
  ExternalSymbol variadic(ExternalSymbolKind::C, zc::heapString("variadic"), i32,
                          zc::mv(variadicParameters), NarrowInteger::None, {}, true);
  ZC_EXPECT(variadic.isVariadic());
  ZC_REQUIRE(variadic.parameterCarriers().size() == 1);
  ZC_EXPECT(variadic.parameterCarriers()[0] == i32);
}

ZC_TEST("Untagged union builtin drops fail closed without a tagged carrier") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(semantic::PrimitiveKind::Bool);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  zc::Vector<SemanticTypeId> alternatives;
  alternatives.add(i32);
  alternatives.add(boolean);
  const auto unionType =
      context.internType(semantic::TypeData(semantic::UnionTypeData{zc::mv(alternatives)}));
  auto entry = mirFunction(0, unit);
  declareLocal(entry, unionType, mir::MirLocalKind::Parameter);
  appendBlock(entry, mir::MirTerminator::returnVoid(kMirSpan));
  const auto item = place(1, unionType);
  NativeDropAction drops[] = {{NativeDropKind::Logical, entry.owner, mirBlock(1), zc::none, item,
                               NativeBuiltinDrop{unionType}, false}};
  const mir::MirFunction bodies[] = {zc::mv(entry)};
  const auto lowered =
      MirToLirLowering::lowerModule(bodies, context.semanticTypes(), zc::none, {},
                                    LoweringMetadata{{}, zc::none, zc::none, {}, drops});
  ZC_REQUIRE(lowered.is<InvalidMir>());
}

ZC_TEST("LIR variadic extern call preserves narrow integer signedness annotations") {
  zc::Vector<Operand> arguments;
  arguments.add(Operand::localUse(1));
  arguments.add(Operand::localUse(2));
  arguments.add(Operand::localUse(3));
  zc::Vector<NarrowInteger> annotations;
  annotations.add(NarrowInteger::Signed);
  annotations.add(NarrowInteger::Unsigned);
  annotations.add(NarrowInteger::None);
  const auto target = ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(2));
  auto terminator = Terminator::externCall(1, 2, zc::mv(arguments), target, zc::mv(annotations));
  ZC_REQUIRE(terminator != zc::none);
  const auto& call = ZC_REQUIRE_NONNULL(terminator);
  const auto recorded = call.variadicIntegers();
  ZC_REQUIRE(recorded.size() == 3);
  ZC_EXPECT(recorded[0] == NarrowInteger::Signed);
  ZC_EXPECT(recorded[1] == NarrowInteger::Unsigned);
  ZC_EXPECT(recorded[2] == NarrowInteger::None);
  ZC_EXPECT(call.callArguments().size() == 3);

  zc::Vector<Operand> noArguments;
  auto fixed = Terminator::externCall(1, 2, zc::mv(noArguments), target);
  ZC_REQUIRE(fixed != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(fixed).variadicIntegers().size() == 0);
  ZC_EXPECT(Terminator::returnVoid().variadicIntegers().size() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::lir
