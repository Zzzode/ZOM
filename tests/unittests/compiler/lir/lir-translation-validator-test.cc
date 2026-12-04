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

// RFC 0053 slice 2: the translation validator accepts the LIR the producer
// emits for a scalar constant return and a comparison diamond, and rejects one
// minimal semantic mutation per translation fault tag. The MIR functions are
// constructed directly through the Built MIR algebra; the LIR modules are
// constructed directly so each mutation changes exactly one correspondence.

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/ir/ir-identity.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/lir-store.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/lir/verify/translation-validator.h"
#include "compiler/mir/built-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

using tests::testDefinition;
using tests::TestSemanticTypeContext;

identity::SourceSpan span() {
  auto snapshot = identity::ImmutableSourceSnapshot::from(tests::test_identity_detail::source(),
                                                          zc::heapArray<uint8_t>(8, uint8_t{0}));
  ZC_REQUIRE(snapshot != zc::none);
  ZC_IF_SOME(value, snapshot) {
    auto admitted = value.span(1, 7);
    ZC_IF_SOME(result, admitted) { return zc::mv(result); }
  }
  ZC_FAIL_REQUIRE("invalid source span fixture");
}

checker::checked::CanonicalConstValue integerConstant(uint8_t value) {
  auto magnitude = zc::heapArray<uint8_t>(1);
  magnitude[0] = value;
  return checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
      checker::signature::IntegerSign::NonNegative, zc::mv(magnitude)});
}

mir::MirLocalId mirLocal(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(ordinal));
}
mir::MirBlockId mirBlock(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(ordinal));
}
mir::MirSourceScopeId mirScope(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirSourceScopeId::fromOrdinal(ordinal));
}
LirBlockId lirBlock(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(ordinal));
}

mir::MirPlace place(mir::MirLocalId local, identity::SemanticTypeId type) {
  zc::Vector<mir::MirProjection> projections;
  return mir::MirPlace(local, type, zc::mv(projections), type);
}

ValueType i32Carrier() { return ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32)); }
ValueType bit1Carrier() { return ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit1)); }
IntegerConstant i32Const(uint64_t bits) {
  return ZC_REQUIRE_NONNULL(IntegerConstant::from(i32Carrier(), bits));
}

// MIR: scope#1, local#1 module-initializer result i32, block#1:
// StorageLive(1); 1 = const 42; return move 1.
mir::MirFunction scalarMir(identity::DefId owner, identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::ModuleInitializerResult, i32,
                                      mirScope(1), span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(1), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(42))),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::move(place(mirLocal(1), i32)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::ModuleInitializer,
                          identity::DefinitionKind::Static,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// LIR corresponding to scalarMir folded: one block returning an i32 constant.
Module scalarLir(identity::DefId owner, uint64_t bits) {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(bits))));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

// MIR `fn f(unused: i32) -> i32 { let x = 40; return x; }`: parameter#1 i32,
// user local#2 i32; block#1: StorageLive(2); 2 = const 40; return copy 2. The
// unused parameter is what distinguishes this from scalarMir, whose lone local
// is the module-initializer result.
mir::MirFunction parameterizedConstantLocalMir(identity::DefId owner,
                                               identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, i32, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::UserLocal, i32, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(2), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(40))),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(2), i32)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// MIR comparison diamond: param#1 bool, result#2 i32, temp#3 bool; entry
// computes temp = (const 1 Eq const 2) and switches on it, arms assign i32
// constants 5 and 7, join returns result.
mir::MirFunction diamondMir(identity::DefId owner, identity::SemanticTypeId i32,
                            identity::SemanticTypeId boolType, mir::MirComparisonOperator op,
                            bool firstArmValue = true) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, boolType,
                                      mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::FunctionResult, i32,
                                      mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(3), mir::MirLocalKind::Temporary, boolType,
                                      mirScope(1), span()});
  zc::Vector<mir::MirBasicBlock> blocks;
  {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
    statements.add(mir::MirStatement::storageLive(mirLocal(3), span()));
    statements.add(mir::MirStatement::assign(
        place(mirLocal(3), boolType),
        mir::MirRvalue::comparison(op, mir::MirOperand::constant(i32, integerConstant(1)),
                                   mir::MirOperand::constant(i32, integerConstant(2)), boolType),
        mir::MirInitializationKind::Initialize, span()));
    zc::Vector<mir::MirSwitchIntArm> arms;
    arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(firstArmValue),
                                  mirBlock(2)});
    auto terminator = mir::MirTerminator::switchInt(
        mir::MirOperand::copy(place(mirLocal(3), boolType)), zc::mv(arms), mirBlock(3), span());
    blocks.add(
        mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  }
  for (uint32_t armBlock = 2; armBlock <= 3; ++armBlock) {
    const uint8_t value = armBlock == 2 ? 5 : 7;
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        place(mirLocal(2), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(value))),
        mir::MirInitializationKind::Initialize, span()));
    auto terminator = mir::MirTerminator::gotoTarget(mirBlock(4), span());
    blocks.add(mir::MirBasicBlock{mirBlock(armBlock), mirScope(1), zc::mv(statements),
                                  zc::mv(terminator)});
  }
  {
    zc::Vector<mir::MirStatement> statements;
    auto terminator =
        mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(2), i32)), span());
    blocks.add(
        mir::MirBasicBlock{mirBlock(4), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  }
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

struct DiamondMutation final {
  ComparisonOp op = ComparisonOp::Eq;
  bool polaritySwap = false;
  uint64_t thenBits = 5;
  uint64_t elseBits = 7;
  bool extraLocal = false;
  bool dropThenAssign = false;
  uint32_t blockCount = 4;
  uint32_t conditionOrdinal = 3;
  uint32_t returnOrdinal = 2;
};

// LIR for diamondMir with each correspondence independently mutable.
Module diamondLir(identity::DefId owner, const DiamondMutation& mutation) {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::compare(mutation.conditionOrdinal, mutation.op,
                                      Operand::constant(i32Const(1)),
                                      Operand::constant(i32Const(2))));
    const LirBlockId trueTarget = lirBlock(mutation.polaritySwap ? 3 : 2);
    const LirBlockId falseTarget = lirBlock(mutation.polaritySwap ? 2 : 3);
    blocks.add(
        BasicBlock(lirBlock(1), zc::mv(statements),
                   Terminator::condBranch(mutation.conditionOrdinal, trueTarget, falseTarget)));
  }
  {
    zc::Vector<Statement> statements;
    if (!mutation.dropThenAssign) {
      statements.add(Statement::assign(2, Operand::constant(i32Const(mutation.thenBits))));
    }
    blocks.add(BasicBlock(lirBlock(2), zc::mv(statements), Terminator::gotoBlock(lirBlock(4))));
  }
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::assign(2, Operand::constant(i32Const(mutation.elseBits))));
    blocks.add(BasicBlock(lirBlock(3), zc::mv(statements), Terminator::gotoBlock(lirBlock(4))));
  }
  if (mutation.blockCount == 4) {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(lirBlock(4), zc::mv(statements),
                          Terminator::returnLocal(mutation.returnOrdinal)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, bit1Carrier()));
  zc::Vector<Local> locals;
  locals.add(Local(2, i32Carrier()));
  locals.add(Local(3, bit1Carrier()));
  if (mutation.extraLocal) locals.add(Local(4, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.conditional_cmp"), i32Carrier(),
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

TranslationFaultKind validateDiamond(const Module& module, TestSemanticTypeContext& types,
                                     identity::SemanticTypeId i32,
                                     identity::SemanticTypeId boolType, identity::DefId owner) {
  auto finding = TranslationValidator::validate(
      diamondMir(owner, i32, boolType, mir::MirComparisonOperator::Eq), module,
      types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  return ZC_REQUIRE_NONNULL(finding).fault;
}

// MIR one-block arithmetic return: parameter#1 i32, result#2 i32; block:
// StorageLive(2); 2 = copy 1 Add const 1; return copy 2.
mir::MirFunction arithmeticMir(identity::DefId owner, identity::SemanticTypeId i32,
                               mir::MirArithmeticOperator op) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, i32, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::FunctionResult, i32,
                                      mirScope(1), span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(2), i32),
      mir::MirRvalue::arithmetic(op, mir::MirOperand::copy(place(mirLocal(1), i32)),
                                 mir::MirOperand::constant(i32, integerConstant(1)), i32),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(2), i32)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// LIR corresponding to arithmeticMir: parameter#1 i32, result#2 i32, one
// arithmetic statement returning local 2.
Module arithmeticLir(identity::DefId owner, ArithmeticOp op, uint64_t rightBits = 1) {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::arithmetic(
        /*destinationOrdinal=*/2, op, Operand::localUse(/*localOrdinal=*/1),
        Operand::constant(i32Const(rightBits))));
    blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, i32Carrier()));
  zc::Vector<Local> locals;
  locals.add(Local(2, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.arithmetic"), i32Carrier(), zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

// MIR one-block multi-field struct local summed over two fields:
// user local#1 (struct), temp#2 i32, temp#3 i32, result#4 i32; block:
// StorageLive(1); 1 = NominalAggregate{fieldX: 1, fieldY: 2};
// StorageLive(2); 2 = ExtractField(1, 0); StorageLive(3);
// 3 = ExtractField(1, 1); StorageLive(4); 4 = 2 Add 3; return copy 4.
mir::MirFunction fieldBinaryMir(identity::DefId owner, identity::SemanticTypeId structType,
                                identity::SemanticTypeId i32, identity::DefId aggregate,
                                identity::DefId fieldX, identity::DefId fieldY) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, structType,
                                      mirScope(1), span()});
  for (uint32_t ordinal = 2; ordinal <= 4; ++ordinal) {
    locals.add(mir::MirLocalDeclaration{mirLocal(ordinal), mir::MirLocalKind::Temporary, i32,
                                        mirScope(1), span()});
  }
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(
      mir::MirNominalAggregateElement{fieldX, mir::MirOperand::constant(i32, integerConstant(1))});
  elements.add(
      mir::MirNominalAggregateElement{fieldY, mir::MirOperand::constant(i32, integerConstant(2))});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(1), structType),
      mir::MirRvalue::nominalAggregate(aggregate, structType, zc::mv(elements)),
      mir::MirInitializationKind::Initialize, span()));
  const auto emitExtract = [&](uint32_t target, uint32_t fieldIndex) {
    statements.add(mir::MirStatement::storageLive(mirLocal(target), span()));
    statements.add(mir::MirStatement::assign(
        place(mirLocal(target), i32),
        mir::MirRvalue::extractField(mir::MirOperand::copy(place(mirLocal(1), structType)),
                                     fieldIndex, i32),
        mir::MirInitializationKind::Initialize, span()));
  };
  emitExtract(2, 0);
  emitExtract(3, 1);
  statements.add(mir::MirStatement::storageLive(mirLocal(4), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(4), i32),
      mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Add,
                                 mir::MirOperand::copy(place(mirLocal(2), i32)),
                                 mir::MirOperand::copy(place(mirLocal(3), i32)), i32),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(4), i32)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// LIR corresponding to fieldBinaryMir, with both extraction indices mutable so
// a test can prove the field-order correspondence is checked.
Module fieldBinaryLir(identity::DefId owner, uint32_t leftIndex, uint32_t rightIndex) {
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("field0"), i32Carrier()));
  fields.add(AggregateField(zc::str("field1"), i32Carrier()));
  auto aggregateCarrier = ZC_REQUIRE_NONNULL(ValueType::aggregate(zc::mv(fields)));
  zc::Vector<Operand> aggregateFields;
  aggregateFields.add(Operand::constant(i32Const(1)));
  aggregateFields.add(Operand::constant(i32Const(2)));
  auto aggregateConstant =
      ZC_REQUIRE_NONNULL(AggregateConstant::from(aggregateCarrier, zc::mv(aggregateFields)));
  zc::Vector<Statement> statements;
  statements.add(Statement::assign(1, Operand::constant(zc::mv(aggregateConstant))));
  statements.add(Statement::extractField(2, 1, leftIndex));
  statements.add(Statement::extractField(3, 1, rightIndex));
  statements.add(
      Statement::arithmetic(4, ArithmeticOp::Add, Operand::localUse(2), Operand::localUse(3)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnLocal(4)));
  zc::Vector<Local> locals;
  locals.add(Local(1, aggregateCarrier));
  locals.add(Local(2, i32Carrier()));
  locals.add(Local(3, i32Carrier()));
  locals.add(Local(4, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                         zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

ZC_TEST("Translation validator accepts a multi-field struct field arithmetic return") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(70);
  const auto aggregate = testDefinition(71);
  const auto fieldX = testDefinition(72);
  const auto fieldY = testDefinition(73);
  ZC_EXPECT(TranslationValidator::validate(
                fieldBinaryMir(owner, structType, i32, aggregate, fieldX, fieldY),
                fieldBinaryLir(owner, 0, 1), types.semanticTypes()) == zc::none);
}

ZC_TEST("Translation validator rejects a swapped multi-field extraction index") {
  // The extraction index is the only place the field order is observable after
  // HIR, so a wrong index must fail rather than silently read the other field.
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(74);
  const auto aggregate = testDefinition(75);
  const auto fieldX = testDefinition(76);
  const auto fieldY = testDefinition(77);
  auto finding = TranslationValidator::validate(
      fieldBinaryMir(owner, structType, i32, aggregate, fieldX, fieldY),
      fieldBinaryLir(owner, /*leftIndex=*/1, /*rightIndex=*/1), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::EffectMismatch);
}

ZC_TEST("Translation validator rejects a multi-field aggregate with a wrong constant") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(78);
  const auto aggregate = testDefinition(79);
  const auto fieldX = testDefinition(80);
  const auto fieldY = testDefinition(81);
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("field0"), i32Carrier()));
  fields.add(AggregateField(zc::str("field1"), i32Carrier()));
  auto aggregateCarrier = ZC_REQUIRE_NONNULL(ValueType::aggregate(zc::mv(fields)));
  zc::Vector<Operand> aggregateFields;
  aggregateFields.add(Operand::constant(i32Const(1)));
  aggregateFields.add(Operand::constant(i32Const(9)));
  auto aggregateConstant =
      ZC_REQUIRE_NONNULL(AggregateConstant::from(aggregateCarrier, zc::mv(aggregateFields)));
  zc::Vector<Statement> statements;
  statements.add(Statement::assign(1, Operand::constant(zc::mv(aggregateConstant))));
  statements.add(Statement::extractField(2, 1, 0));
  statements.add(Statement::extractField(3, 1, 1));
  statements.add(
      Statement::arithmetic(4, ArithmeticOp::Add, Operand::localUse(2), Operand::localUse(3)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnLocal(4)));
  zc::Vector<Local> locals;
  locals.add(Local(1, aggregateCarrier));
  locals.add(Local(2, i32Carrier()));
  locals.add(Local(3, i32Carrier()));
  locals.add(Local(4, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                         zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = TranslationValidator::validate(
      fieldBinaryMir(owner, structType, i32, aggregate, fieldX, fieldY), module,
      types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::ConstantMismatch);
}

ZC_TEST("Translation validator accepts the folded scalar and comparison diamond") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto scalarOwner = testDefinition(10);
  ZC_EXPECT(TranslationValidator::validate(scalarMir(scalarOwner, i32), scalarLir(scalarOwner, 42),
                                           types.semanticTypes()) == zc::none);
  const auto diamondOwner = testDefinition(11);
  ZC_EXPECT(TranslationValidator::validate(
                diamondMir(diamondOwner, i32, boolType, mir::MirComparisonOperator::Eq),
                diamondLir(diamondOwner, DiamondMutation{}), types.semanticTypes()) == zc::none);
  const auto arithmeticOwner = testDefinition(50);
  ZC_EXPECT(TranslationValidator::validate(
                arithmeticMir(arithmeticOwner, i32, mir::MirArithmeticOperator::Add),
                arithmeticLir(arithmeticOwner, ArithmeticOp::Add),
                types.semanticTypes()) == zc::none);
}

ZC_TEST("Translation validator rejects a wrong arithmetic operator") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(51);
  auto finding = TranslationValidator::validate(
      arithmeticMir(owner, i32, mir::MirArithmeticOperator::Add),
      arithmeticLir(owner, ArithmeticOp::Sub), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::OperatorMismatch);
}

ZC_TEST("Translation validator rejects an arithmetic statement with a wrong constant") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(52);
  auto finding = TranslationValidator::validate(
      arithmeticMir(owner, i32, mir::MirArithmeticOperator::Add),
      arithmeticLir(owner, ArithmeticOp::Add, /*rightBits=*/2), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::ConstantMismatch);
}

ZC_TEST("Translation validator rejects an arithmetic rvalue mapped to an assign statement") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(53);
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::assign(2, Operand::localUse(1)));
    blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, i32Carrier()));
  zc::Vector<Local> locals;
  locals.add(Local(2, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.arithmetic"), i32Carrier(), zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = TranslationValidator::validate(
      arithmeticMir(owner, i32, mir::MirArithmeticOperator::Add), module, types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::OperatorMismatch);
}

ZC_TEST("Translation validator accepts a parameterized constant-local body both ways") {
  // One MIR body — an unused parameter plus `let x = 40; return x;` — has two
  // faithful LIR translations: the fold that elides the source slot and the
  // materialized one that declares it. The validator must accept both, so the
  // choice of lowering rail can never turn a valid module into a compiler
  // incident.
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(60);
  const auto mir = parameterizedConstantLocalMir(owner, i32);

  // Folded: no body slot, the constant lives in the terminator.
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(40))));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i32Carrier()));
    zc::Vector<Local> locals;
    zc::Vector<Function> functions;
    functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
    ZC_EXPECT(TranslationValidator::validate(mir, Module(zc::mv(functions)),
                                             types.semanticTypes()) == zc::none);
  }

  // Materialized: the local is a declared slot and the block assigns then
  // returns it.
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::assign(2, Operand::constant(i32Const(40))));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnLocal(2)));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i32Carrier()));
    zc::Vector<Local> locals;
    locals.add(Local(2, i32Carrier()));
    zc::Vector<Function> functions;
    functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
    ZC_EXPECT(TranslationValidator::validate(mir, Module(zc::mv(functions)),
                                             types.semanticTypes()) == zc::none);
  }
}

ZC_TEST("Translation validator rejects a folded terminator beside a declared source slot") {
  // Declaring the source slot rejects the fold, so the assignment and the
  // return must be materialized. A terminator that still carries the constant
  // while the slot is declared is neither translation and is rejected.
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(61);
  const auto mir = parameterizedConstantLocalMir(owner, i32);
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(40))));
  zc::Vector<Local> parameters;
  parameters.add(Local(1, i32Carrier()));
  zc::Vector<Local> locals;
  locals.add(Local(2, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(), zc::mv(parameters),
                         zc::mv(locals), zc::mv(blocks)));
  auto finding =
      TranslationValidator::validate(mir, Module(zc::mv(functions)), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  // The slot set matches, so the rejection is the missing materialized assign
  // rather than a slot-count fault.
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::EffectMismatch);
}

// MIR `fn f() -> i32 { let b = 7; let c = 8; return 2; }`: two user locals,
// each initialized from a constant, and a terminator returning a direct
// constant that neither local feeds. The general scalar lowering keeps both
// body slots (and their assign effects) while carrying the returned constant
// in the terminator — the materialized correspondence, not the no-slot fold.
mir::MirFunction deadBindingsLiteralReturnMir(identity::DefId owner, identity::SemanticTypeId i32,
                                              uint8_t returnedBits) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, i32, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::UserLocal, i32, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(1), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(7))),
      mir::MirInitializationKind::Initialize, span()));
  statements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  statements.add(mir::MirStatement::assign(
      place(mirLocal(2), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(8))),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::constant(i32, integerConstant(returnedBits)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Translation validator accepts materialized dead locals beside a constant return") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(62);
  zc::Vector<Statement> statements;
  statements.add(Statement::assign(1, Operand::constant(i32Const(7))));
  statements.add(Statement::assign(2, Operand::constant(i32Const(8))));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnInteger(i32Const(2))));
  zc::Vector<Local> locals;
  locals.add(Local(1, i32Carrier()));
  locals.add(Local(2, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                         zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks)));
  ZC_EXPECT(TranslationValidator::validate(deadBindingsLiteralReturnMir(owner, i32, 2),
                                           Module(zc::mv(functions)),
                                           types.semanticTypes()) == zc::none);
}

ZC_TEST("Translation validator rejects a materialized constant return with the wrong constant") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(63);
  zc::Vector<Statement> statements;
  statements.add(Statement::assign(1, Operand::constant(i32Const(7))));
  statements.add(Statement::assign(2, Operand::constant(i32Const(8))));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnInteger(i32Const(3))));
  zc::Vector<Local> locals;
  locals.add(Local(1, i32Carrier()));
  locals.add(Local(2, i32Carrier()));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                         zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks)));
  auto finding = TranslationValidator::validate(deadBindingsLiteralReturnMir(owner, i32, 2),
                                                Module(zc::mv(functions)), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::ConstantMismatch);
}

ZC_TEST("Translation validator rejects a folded scalar with the wrong constant") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = testDefinition(12);
  auto finding = TranslationValidator::validate(scalarMir(owner, i32), scalarLir(owner, 43),
                                                types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::ConstantMismatch);
}

ZC_TEST("Translation validator rejects an extra LIR function") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(42))));
    functions.add(Function(testDefinition(0), zc::heapString("zom.module_init"), i32Carrier(),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(1))));
    functions.add(
        Function(testDefinition(1), zc::heapString("zom.extra"), i32Carrier(), zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  auto finding = TranslationValidator::validate(scalarMir(testDefinition(0), i32), module,
                                                types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::FunctionSetMismatch);
}

ZC_TEST("Translation validator rejects a missing join block") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(20);
  DiamondMutation mutation;
  mutation.blockCount = 3;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::BlockBijectionMismatch);
}

ZC_TEST("Translation validator rejects a dropped arm assignment") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(21);
  DiamondMutation mutation;
  mutation.dropThenAssign = true;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::EffectMismatch);
}

ZC_TEST("Translation validator rejects an arm with the wrong constant") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(22);
  DiamondMutation mutation;
  mutation.thenBits = 99;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::ConstantMismatch);
}

ZC_TEST("Translation validator rejects a wrong comparison operator") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(23);
  DiamondMutation mutation;
  mutation.op = ComparisonOp::Ne;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::OperatorMismatch);
}

ZC_TEST("Translation validator rejects signed ordering of unsigned MIR operands") {
  TestSemanticTypeContext types;
  const auto u32 = types.internPrimitive(type::semantic::PrimitiveKind::U32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(23);
  auto source = diamondMir(owner, u32, boolType, mir::MirComparisonOperator::Lt);
  DiamondMutation mutation;
  mutation.op = ComparisonOp::ULt;
  ZC_EXPECT(TranslationValidator::validate(source, diamondLir(owner, mutation),
                                           types.semanticTypes()) == zc::none);
  mutation.op = ComparisonOp::Lt;
  auto finding =
      TranslationValidator::validate(source, diamondLir(owner, mutation), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::OperatorMismatch);
}

ZC_TEST("Translation validator rejects swapped branch polarity") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(24);
  DiamondMutation mutation;
  mutation.polaritySwap = true;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::EdgeTargetMismatch);
}

ZC_TEST("Translation validator rejects an inverted MIR switch arm value") {
  // The LIR is faithful (TRUE -> bb2, FALSE -> bb3), but the MIR arm mapped to
  // bb2 carries the value `false`, so taking bb2 happens when the condition is
  // false. Polarity is therefore inverted even though every target ordinal
  // matches; the validator must read the arm value rather than trust its
  // position.
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(40);
  auto finding = TranslationValidator::validate(
      diamondMir(owner, i32, boolType, mir::MirComparisonOperator::Eq, /*firstArmValue=*/false),
      diamondLir(owner, DiamondMutation{}), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::EdgeTargetMismatch);
}

ZC_TEST("Translation validator rejects an undeclared-condition branch") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(25);
  DiamondMutation mutation;
  mutation.conditionOrdinal = 9;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::PlaceMappingMismatch);
}

ZC_TEST("Translation validator rejects an extra declared local slot") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(26);
  DiamondMutation mutation;
  mutation.extraLocal = true;
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::SlotSetMismatch);
}

ZC_TEST("Translation validator rejects a return of the wrong local") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = types.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = testDefinition(27);
  DiamondMutation mutation;
  mutation.returnOrdinal = 1;
  // Returning the boolean parameter slot also changes the return carrier to
  // i1, which the structural verifier catches first; build the LIR and expect
  // the translation correspondence to reject the place mapping itself.
  ZC_EXPECT(validateDiamond(diamondLir(owner, mutation), types, i32, boolType, owner) ==
            TranslationFaultKind::PlaceMappingMismatch);
}

// MIR caller: local#1 result i32; block#1 Call(calleeOwner)->2, block#2
// return copy 1. MIR callee: no locals, block#1 return const 5.
struct CallPair final {
  mir::MirFunction caller;
  mir::MirFunction callee;
};

CallPair callPair(identity::DefId callerOwner, identity::DefId calleeOwner,
                  identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> callerScopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  callerScopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});

  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::FunctionResult, i32,
                                            mirScope(1), span()});
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
    zc::Vector<mir::MirOperand> arguments;
    auto effect = mir::MirCallEffect::noActivation();
    auto terminator = mir::MirTerminator::call(
        mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments), zc::mv(effect),
        place(mirLocal(1), i32), mirBlock(2), zc::none, span());
    callerBlocks.add(
        mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  }
  {
    zc::Vector<mir::MirStatement> statements;
    auto terminator =
        mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(1), i32)), span());
    callerBlocks.add(
        mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  }
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  zc::Vector<mir::MirLocalDeclaration> calleeLocals;
  zc::Vector<mir::MirBasicBlock> calleeBlocks;
  {
    auto terminator =
        mir::MirTerminator::returnValue(mir::MirOperand::constant(i32, integerConstant(5)), span());
    calleeBlocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>{},
                                        zc::mv(terminator)});
  }
  zc::Vector<mir::MirSourceScope> calleeScopes;
  zc::Maybe<mir::MirSourceScopeId> calleeNoParent;
  calleeScopes.add(mir::MirSourceScope{mirScope(1), zc::mv(calleeNoParent), span()});
  mir::MirFunction callee{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(calleeScopes),
                          zc::mv(calleeLocals),
                          zc::mv(calleeBlocks)};
  return CallPair{zc::mv(caller), zc::mv(callee)};
}

// LIR for callPair. `wrongCalleeOwner` makes the stored call index resolve to a
// function whose MIR owner differs from the MIR call target.
Module callLir(identity::DefId callerOwner, identity::DefId calleeOwner, bool wrongCalleeOwner) {
  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> blocks;
    {
      zc::Vector<Statement> statements;
      zc::Vector<Operand> noArguments;
      blocks.add(BasicBlock(
          lirBlock(1), zc::mv(statements),
          ZC_ASSERT_NONNULL(Terminator::callFunction(
              /*calleeIndex=*/1, /*destinationOrdinal=*/1, zc::mv(noArguments), lirBlock(2)))));
    }
    {
      zc::Vector<Statement> statements;
      blocks.add(BasicBlock(lirBlock(2), zc::mv(statements), Terminator::returnLocal(1)));
    }
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, i32Carrier()));
    functions.add(Function(callerOwner, zc::heapString("zom.caller"), i32Carrier(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(5))));
    const identity::DefId storedOwner = wrongCalleeOwner ? testDefinition(99) : calleeOwner;
    functions.add(
        Function(storedOwner, zc::heapString("zom.callee"), i32Carrier(), zc::mv(blocks)));
  }
  return Module(zc::mv(functions));
}

ZC_TEST("Translation validator accepts a two-function call module by owner") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = testDefinition(40);
  const auto calleeOwner = testDefinition(41);
  auto pair = callPair(callerOwner, calleeOwner, i32);
  auto module = callLir(callerOwner, calleeOwner, false);
  auto functions = zc::heapArray<const mir::MirFunction*>(2);
  functions[0] = &pair.caller;
  functions[1] = &pair.callee;
  ZC_EXPECT(TranslationValidator::validate(functions.asPtr(), module, types.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Translation validator rejects a call whose index resolves to the wrong owner") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = testDefinition(42);
  const auto calleeOwner = testDefinition(43);
  auto pair = callPair(callerOwner, calleeOwner, i32);
  // The LIR callee carries a foreign owner while the stored index still points
  // at it. The caller is validated first: its call index resolves to a function
  // whose owner is neither the MIR callee nor present in the MIR set, so call
  // target integrity fails before the function-set comparison reaches the
  // callee. Either way this module cannot preserve the MIR call.
  auto module = callLir(callerOwner, calleeOwner, true);
  auto functions = zc::heapArray<const mir::MirFunction*>(2);
  functions[0] = &pair.caller;
  functions[1] = &pair.callee;
  auto finding = TranslationValidator::validate(functions.asPtr(), module, types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  const auto fault = ZC_ASSERT_NONNULL(finding).fault;
  ZC_EXPECT(fault == TranslationFaultKind::CallCalleeMismatch ||
            fault == TranslationFaultKind::FunctionSetMismatch);
}

ZC_TEST("Translation validator rejects a call index aimed at a sibling with the right set") {
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = testDefinition(44);
  const auto calleeOwner = testDefinition(45);
  auto pair = callPair(callerOwner, calleeOwner, i32);
  // Keep both owners present (function set matches) but emit the callee at
  // index 0 and the caller at index 1, so the caller's hard-coded index 1
  // resolves to itself rather than the named callee.
  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> calleeBlocks;
    calleeBlocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(5))));
    functions.add(
        Function(calleeOwner, zc::heapString("zom.callee"), i32Carrier(), zc::mv(calleeBlocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    {
      zc::Vector<Statement> statements;
      zc::Vector<Operand> noArguments;
      blocks.add(BasicBlock(
          lirBlock(1), zc::mv(statements),
          ZC_ASSERT_NONNULL(Terminator::callFunction(1, 1, zc::mv(noArguments), lirBlock(2)))));
    }
    {
      zc::Vector<Statement> statements;
      blocks.add(BasicBlock(lirBlock(2), zc::mv(statements), Terminator::returnLocal(1)));
    }
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, i32Carrier()));
    functions.add(Function(callerOwner, zc::heapString("zom.caller"), i32Carrier(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  auto mirFunctions = zc::heapArray<const mir::MirFunction*>(2);
  mirFunctions[0] = &pair.caller;
  mirFunctions[1] = &pair.callee;
  auto finding =
      TranslationValidator::validate(mirFunctions.asPtr(), module, types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::CallCalleeMismatch);
}

ZC_TEST("Translation validator fail-closes on a call argument kind mismatch") {
  // A place call argument must correspond to a LIR local-use operand, and a
  // constant argument to a LIR constant operand; a place paired with a constant
  // is a correspondence mismatch and produces a translation finding.
  TestSemanticTypeContext types;
  const auto i32 = types.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = testDefinition(46);
  const auto calleeOwner = testDefinition(47);

  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::FunctionResult, i32,
                                      mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::Temporary, i32, mirScope(1),
                                      span()});
  zc::Vector<mir::MirBasicBlock> blocks;
  {
    zc::Vector<mir::MirOperand> arguments;
    arguments.add(mir::MirOperand::copy(place(mirLocal(2), i32)));
    auto effect = mir::MirCallEffect::noActivation();
    auto terminator = mir::MirTerminator::call(
        mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments), zc::mv(effect),
        place(mirLocal(1), i32), mirBlock(2), zc::none, span());
    blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>{},
                                  zc::mv(terminator)});
  }
  {
    auto terminator =
        mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(1), i32)), span());
    blocks.add(mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::Vector<mir::MirStatement>{},
                                  zc::mv(terminator)});
  }
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
  zc::Vector<mir::MirBasicBlock> calleeBlocks;
  calleeBlocks.add(mir::MirBasicBlock{
      mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>{},
      mir::MirTerminator::returnValue(mir::MirOperand::constant(i32, integerConstant(5)), span())});
  zc::Vector<mir::MirSourceScope> calleeScopes;
  zc::Maybe<mir::MirSourceScopeId> calleeNoParent;
  calleeScopes.add(mir::MirSourceScope{mirScope(1), zc::mv(calleeNoParent), span()});
  mir::MirFunction callee{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(calleeScopes),
                          zc::Vector<mir::MirLocalDeclaration>{},
                          zc::mv(calleeBlocks)};

  zc::Vector<Function> lirFunctions;
  {
    zc::Vector<BasicBlock> callerBlocks;
    zc::Vector<Operand> callArguments;
    callArguments.add(Operand::constant(i32Const(9)));
    callerBlocks.add(BasicBlock(lirBlock(1), ZC_ASSERT_NONNULL(Terminator::callFunction(
                                                 /*calleeIndex=*/1, /*destinationOrdinal=*/1,
                                                 zc::mv(callArguments), lirBlock(2)))));
    callerBlocks.add(BasicBlock(lirBlock(2), Terminator::returnLocal(1)));
    zc::Vector<Local> parameters;
    zc::Vector<Local> lirLocals;
    lirLocals.add(Local(1, i32Carrier()));
    lirFunctions.add(Function(callerOwner, zc::heapString("zom.caller"), i32Carrier(),
                              zc::mv(parameters), zc::mv(lirLocals), zc::mv(callerBlocks)));
  }
  {
    zc::Vector<BasicBlock> calleeLirBlocks;
    calleeLirBlocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(5))));
    lirFunctions.add(
        Function(calleeOwner, zc::heapString("zom.callee"), i32Carrier(), zc::mv(calleeLirBlocks)));
  }

  auto mirFunctions = zc::heapArray<const mir::MirFunction*>(2);
  mirFunctions[0] = &caller;
  mirFunctions[1] = &callee;
  // The guard guarantees a finding is returned (not an abort); the exact tag is
  // a constant/call correspondence mismatch.
  auto finding = TranslationValidator::validate(mirFunctions.asPtr(), Module(zc::mv(lirFunctions)),
                                                types.semanticTypes());
  ZC_EXPECT(finding != zc::none);
}

// Interns one mutable or shared reference type through the production admission
// boundary. The referent is deliberately the scalar i32 type: the validator
// independently re-derives mutability and projection type chains but never
// requires a nominal referent in this hand-built correspondence.
identity::SemanticTypeId internReference(TestSemanticTypeContext& context,
                                         type::semantic::Mutability mutability,
                                         identity::SemanticTypeId referent) {
  auto& store = context.semanticTypes();
  auto canonical = store.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::ReferenceTypeData{mutability, referent}));
  ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
  auto interned = store.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  return interned.get<type::SemanticTypeInterned>().id;
}

// A receiver-rooted place projected through Dereference then one Field.
mir::MirPlace projectedFieldPlace(mir::MirLocalId root, identity::SemanticTypeId receiverType,
                                  identity::SemanticTypeId fieldType, identity::DefId field) {
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::dereference(receiverType, fieldType));
  projections.add(mir::MirProjection::field(field, fieldType, fieldType));
  return mir::MirPlace(root, receiverType, zc::mv(projections), fieldType);
}

struct VoidVerticalTypes final {
  identity::SemanticTypeId i32;
  identity::SemanticTypeId unit;
  identity::SemanticTypeId mutableReference;
  identity::SemanticTypeId sharedReference;
};

VoidVerticalTypes voidVerticalTypes(TestSemanticTypeContext& context) {
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(type::semantic::PrimitiveKind::Unit);
  return {i32, unit, internReference(context, type::semantic::Mutability::Mutable, i32),
          internReference(context, type::semantic::Mutability::Const, i32)};
}

// MIR unit setter: two parameter locals (mutable receiver, i32 x), one
// projected Overwrite Assign copying x, then a value-less Return.
mir::MirFunction voidSetterMir(identity::DefId owner, const VoidVerticalTypes& types,
                               identity::DefId field) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter,
                                      types.mutableReference, mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::Parameter, types.i32,
                                      mirScope(1), span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::assign(
      projectedFieldPlace(mirLocal(1), types.mutableReference, types.i32, field),
      mir::MirRvalue::use(mir::MirOperand::copy(place(mirLocal(2), types.i32))),
      mir::MirInitializationKind::Overwrite, span()));
  auto terminator = mir::MirTerminator::returnVoid(span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          types.unit,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// MIR shared getter: one receiver parameter, zero statements, a projected
// field-copy valued Return.
mir::MirFunction valueGetterMir(identity::DefId owner, const VoidVerticalTypes& types,
                                identity::DefId field) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter,
                                      types.sharedReference, mirScope(1), span()});
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(projectedFieldPlace(
                                          mirLocal(1), types.sharedReference, types.i32, field)),
                                      span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>{},
                                zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          types.i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// MIR three-block caller: owner aggregate, a mutable unit call, a shared value
// call, then a valued Return of the result temporary.
mir::MirFunction voidCallerMir(identity::DefId owner, identity::DefId setterOwner,
                               identity::DefId getterOwner, identity::DefId structDefinition,
                               identity::DefId field, const VoidVerticalTypes& types) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, types.i32,
                                      mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::Temporary,
                                      types.mutableReference, mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(3), mir::MirLocalKind::Temporary, types.unit,
                                      mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(4), mir::MirLocalKind::Temporary,
                                      types.sharedReference, mirScope(1), span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(5), mir::MirLocalKind::Temporary, types.i32,
                                      mirScope(1), span()});
  zc::Vector<mir::MirBasicBlock> blocks;
  {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        field, mir::MirOperand::constant(types.i32, integerConstant(0))});
    statements.add(mir::MirStatement::assign(
        place(mirLocal(1), types.i32),
        mir::MirRvalue::nominalAggregate(structDefinition, types.i32, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
    statements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
    statements.add(mir::MirStatement::borrowCreation(place(mirLocal(2), types.mutableReference),
                                                     mir::MirBorrowKind::Mutable,
                                                     place(mirLocal(1), types.i32), span()));
    statements.add(mir::MirStatement::storageLive(mirLocal(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    arguments.add(mir::MirOperand::copy(place(mirLocal(2), types.mutableReference)));
    arguments.add(mir::MirOperand::constant(types.i32, integerConstant(42)));
    auto effect = mir::MirCallEffect::activateMutableReceiver(mirLocal(2));
    auto terminator = mir::MirTerminator::call(
        mir::MirCallableIdentity::source(setterOwner), zc::mv(arguments), zc::mv(effect),
        place(mirLocal(3), types.unit), mirBlock(2), zc::none, span());
    blocks.add(
        mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  }
  {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::storageLive(mirLocal(4), span()));
    statements.add(mir::MirStatement::borrowCreation(place(mirLocal(4), types.sharedReference),
                                                     mir::MirBorrowKind::Shared,
                                                     place(mirLocal(1), types.i32), span()));
    statements.add(mir::MirStatement::storageLive(mirLocal(5), span()));
    zc::Vector<mir::MirOperand> arguments;
    arguments.add(mir::MirOperand::copy(place(mirLocal(4), types.sharedReference)));
    auto effect = mir::MirCallEffect::noActivation();
    auto terminator = mir::MirTerminator::call(
        mir::MirCallableIdentity::source(getterOwner), zc::mv(arguments), zc::mv(effect),
        place(mirLocal(5), types.i32), mirBlock(3), zc::none, span());
    blocks.add(
        mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  }
  {
    auto terminator = mir::MirTerminator::returnValue(
        mir::MirOperand::copy(place(mirLocal(5), types.i32)), span());
    blocks.add(mir::MirBasicBlock{mirBlock(3), mirScope(1), zc::Vector<mir::MirStatement>{},
                                  zc::mv(terminator)});
  }
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          types.i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// LIR for the three functions. Emission order is entry (0), setter (1), getter
// (2). When `voidCallCarriesDestination` is set the setter call is mutated into
// a destination-carrying call, the one semantic mutation the reject test needs.
Module voidVerticalLir(identity::DefId entryOwner, identity::DefId setterOwner,
                       identity::DefId getterOwner, bool voidCallCarriesDestination) {
  zc::Vector<Function> functions;
  {
    // Entry: four dense slots (the MIR unit temporary is dropped), three blocks.
    zc::Vector<BasicBlock> blocks;
    {
      zc::Vector<Statement> statements;
      statements.add(Statement::assign(/*destinationOrdinal=*/1, Operand::constant(i32Const(0))));
      statements.add(Statement::takeAddress(/*destinationOrdinal=*/2, /*sourceOrdinal=*/1));
      zc::Vector<Operand> arguments;
      arguments.add(Operand::localUse(2));
      arguments.add(Operand::constant(i32Const(42)));
      zc::Maybe<Terminator> terminator;
      if (voidCallCarriesDestination) {
        terminator = ZC_ASSERT_NONNULL(Terminator::callFunction(
            /*calleeIndex=*/1, /*destinationOrdinal=*/4, zc::mv(arguments), lirBlock(2)));
      } else {
        terminator = ZC_ASSERT_NONNULL(
            Terminator::callVoidFunction(/*calleeIndex=*/1, zc::mv(arguments), lirBlock(2)));
      }
      blocks.add(
          BasicBlock(lirBlock(1), zc::mv(statements), zc::mv(ZC_ASSERT_NONNULL(terminator))));
    }
    {
      zc::Vector<Statement> statements;
      statements.add(Statement::takeAddress(/*destinationOrdinal=*/3, /*sourceOrdinal=*/1));
      zc::Vector<Operand> arguments;
      arguments.add(Operand::localUse(3));
      auto terminator = ZC_ASSERT_NONNULL(Terminator::callFunction(
          /*calleeIndex=*/2, /*destinationOrdinal=*/4, zc::mv(arguments), lirBlock(3)));
      blocks.add(BasicBlock(lirBlock(2), zc::mv(statements), zc::mv(terminator)));
    }
    {
      zc::Vector<Statement> statements;
      blocks.add(BasicBlock(lirBlock(3), zc::mv(statements), Terminator::returnLocal(4)));
    }
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, i32Carrier()));
    locals.add(Local(2, ValueType::pointer(0)));
    locals.add(Local(3, ValueType::pointer(0)));
    locals.add(Local(4, i32Carrier()));
    functions.add(Function(entryOwner, zc::heapString("zom.module_init"), i32Carrier(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    // Setter: pointer plus i32 parameter, one StoreField of the parameter, ReturnVoid.
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> statements;
    statements.add(Statement::storeField(/*basePointerOrdinal=*/1, Operand::localUse(2),
                                         /*fieldOffsetBytes=*/0));
    blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnVoid()));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    parameters.add(Local(2, i32Carrier()));
    zc::Vector<Local> locals;
    functions.add(Function(setterOwner, zc::heapString("zom.setter"), ValueType::unit(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    // Getter: pointer parameter, one LoadField into slot 2, return it.
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> statements;
    statements.add(Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/1,
                                        /*fieldOffsetBytes=*/0));
    blocks.add(BasicBlock(lirBlock(1), zc::mv(statements), Terminator::returnLocal(2)));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Local> locals;
    locals.add(Local(2, i32Carrier()));
    functions.add(Function(getterOwner, zc::heapString("zom.getter"), i32Carrier(),
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  return Module(zc::mv(functions));
}

ZC_TEST(
    "Translation validator accepts a unit callee, a destination-less void call, and a trailing "
    "receiver call") {
  TestSemanticTypeContext context;
  const auto types = voidVerticalTypes(context);
  const auto entryOwner = testDefinition(80);
  const auto setterOwner = testDefinition(81);
  const auto getterOwner = testDefinition(82);
  const auto field = testDefinition(83);
  const auto structDefinition = testDefinition(84);
  auto caller = voidCallerMir(entryOwner, setterOwner, getterOwner, structDefinition, field, types);
  auto setter = voidSetterMir(setterOwner, types, field);
  auto getter = valueGetterMir(getterOwner, types, field);
  auto module = voidVerticalLir(entryOwner, setterOwner, getterOwner,
                                /*voidCallCarriesDestination=*/false);
  auto functions = zc::heapArray<const mir::MirFunction*>(3);
  functions[0] = &caller;
  functions[1] = &setter;
  functions[2] = &getter;
  ZC_EXPECT(TranslationValidator::validate(functions.asPtr(), module, context.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Translation validator rejects a void call that incorrectly carries a destination") {
  // One semantic mutation: the destination-less setter call is emitted as a
  // destination-carrying call. The bespoke caller correspondence requires the
  // unit call to have no destination, so the first block reports an effect
  // mismatch.
  TestSemanticTypeContext context;
  const auto types = voidVerticalTypes(context);
  const auto entryOwner = testDefinition(90);
  const auto setterOwner = testDefinition(91);
  const auto getterOwner = testDefinition(92);
  const auto field = testDefinition(93);
  const auto structDefinition = testDefinition(94);
  auto caller = voidCallerMir(entryOwner, setterOwner, getterOwner, structDefinition, field, types);
  auto setter = voidSetterMir(setterOwner, types, field);
  auto getter = valueGetterMir(getterOwner, types, field);
  auto module = voidVerticalLir(entryOwner, setterOwner, getterOwner,
                                /*voidCallCarriesDestination=*/true);
  auto functions = zc::heapArray<const mir::MirFunction*>(3);
  functions[0] = &caller;
  functions[1] = &setter;
  functions[2] = &getter;
  auto finding = TranslationValidator::validate(functions.asPtr(), module, context.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::EffectMismatch);
}

// MIR direct float constant return with no local:
//   fn f() -> f64 { return 1.5; }
mir::MirFunction floatScalarMir(identity::DefId owner, identity::SemanticTypeId floatType,
                                uint64_t bits) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  auto terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::constant(floatType, checker::checked::CanonicalConstValue::float64(bits)),
      span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), /*statements=*/{}, zc::mv(terminator)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          floatType,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// LIR corresponding to floatScalarMir: one block returning a Binary64 constant.
Module floatScalarLir(identity::DefId owner, uint64_t bits) {
  const auto carrier = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  const auto constant = ZC_REQUIRE_NONNULL(FloatConstant::from(carrier, bits));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), Terminator::returnFloat(constant)));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), carrier, zc::mv(blocks)));
  return Module(zc::mv(functions));
}

ZC_TEST("Translation validator accepts a folded float constant return") {
  TestSemanticTypeContext types;
  const auto f64 = types.internPrimitive(type::semantic::PrimitiveKind::F64);
  const auto owner = testDefinition(95);
  // 1.5 in Binary64.
  constexpr uint64_t bits = 0x3ff8000000000000ULL;
  ZC_EXPECT(TranslationValidator::validate(floatScalarMir(owner, f64, bits),
                                           floatScalarLir(owner, bits),
                                           types.semanticTypes()) == zc::none);

  // The same shape with the wrong bit pattern is a constant mismatch.
  auto finding = TranslationValidator::validate(floatScalarMir(owner, f64, bits),
                                                floatScalarLir(owner, 0), types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::ConstantMismatch);

  // A float return lowered as an integer return is an effect mismatch.
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), Terminator::returnInteger(i32Const(bits))));
  zc::Vector<Local> noParameters;
  zc::Vector<Local> noLocals;
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.module_init"), i32Carrier(),
                         zc::mv(noParameters), zc::mv(noLocals), zc::mv(blocks)));
  Module integerModule(zc::mv(functions));
  auto wrongKind = TranslationValidator::validate(floatScalarMir(owner, f64, bits), integerModule,
                                                  types.semanticTypes());
  ZC_REQUIRE(wrongKind != zc::none);
}

// RFC 0066 G4-3: the two-block task-join MIR shape. Parameter#1 is the i64
// handle moved by the TaskJoin terminator, local#2 the i64 answer initialized
// on the normal edge; block 2 returns it.
mir::MirFunction taskJoinMir(identity::DefId owner, identity::SemanticTypeId i64) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, i64, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  auto join = mir::MirTerminator::taskJoin(mir::MirOperand::move(place(mirLocal(1), i64)),
                                           place(mirLocal(2), i64), mirBlock(2), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(entryStatements), zc::mv(join)});
  zc::Vector<mir::MirStatement> continuationStatements;
  auto ret =
      mir::MirTerminator::returnValue(mir::MirOperand::move(place(mirLocal(2), i64)), span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::mv(continuationStatements), zc::mv(ret)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// The LIR counterpart: one i64 parameter slot, one i64 answer local, and an
// ExternCall terminator naming the join runtime symbol. `symbol` is varied so
// the contract-mismatch fault is reachable.
Module taskJoinExternCallLir(identity::DefId owner, zc::String&& symbol) {
  const ValueType i64Carrier = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64));
  zc::Vector<Local> parameters;
  parameters.add(Local(1, i64Carrier));
  zc::Vector<Local> lirLocals;
  lirLocals.add(Local(2, i64Carrier));
  zc::Vector<BasicBlock> blocks;
  zc::Vector<Operand> arguments;
  arguments.add(Operand::localUse(1));
  zc::Vector<ValueType> parameterCarriers;
  parameterCarriers.add(i64Carrier);
  auto externCall =
      Terminator::externCall(zc::mv(symbol), /*destinationOrdinal=*/2, zc::mv(arguments),
                             i64Carrier, zc::mv(parameterCarriers), lirBlock(2));
  blocks.add(
      BasicBlock(lirBlock(1), zc::Vector<Statement>(), ZC_ASSERT_NONNULL(zc::mv(externCall))));
  blocks.add(BasicBlock(lirBlock(2), zc::Vector<Statement>(), Terminator::returnLocal(2)));
  zc::Vector<Function> functions;
  functions.add(Function(owner, zc::heapString("zom.task_join_owner"), i64Carrier,
                         zc::mv(parameters), zc::mv(lirLocals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

ZC_TEST("Translation validator accepts a task join lowering to a runtime extern call") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(0);
  auto module = taskJoinExternCallLir(owner, zc::heapString("__zom_task_join"));
  ZC_EXPECT(TranslationValidator::validate(taskJoinMir(owner, i64), module,
                                           types.semanticTypes()) == zc::none);
}

ZC_TEST("Translation validator rejects a task join extern call with the wrong runtime symbol") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(0);
  auto module = taskJoinExternCallLir(owner, zc::heapString("__zom_task_spawn"));
  auto finding =
      TranslationValidator::validate(taskJoinMir(owner, i64), module, types.semanticTypes());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == TranslationFaultKind::ExternCallContractMismatch);
}

// RFC 0066 G4-3: the general scalar MIR->LIR translator lowers the two-block
// task-join MIR into an ExternCall terminator, preserves the one-to-one slot
// correspondence, and the result passes both structural and translation
// verification without any synthesized slot.
ZC_TEST("General scalar lowering emits a verified task join extern call") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(0);
  auto mir = taskJoinMir(owner, i64);
  auto lowered = MirToLirLowering::lowerGeneralScalarFunction(mir, types.semanticTypes());
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_REQUIRE_NONNULL(lowered);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  ZC_REQUIRE(function.blocks().size() == 2);
  ZC_EXPECT(function.blocks()[0].terminator().kind() == TerminatorKind::ExternCall);
  const auto& externCall = function.blocks()[0].terminator();
  ZC_EXPECT(externCall.externSymbol() == "__zom_task_join"_zc);
  ZC_EXPECT(externCall.callArguments().size() == 1);
  ZC_EXPECT(externCall.callDestinationOrdinal() == 2);
  ZC_EXPECT(TranslationValidator::validate(mir, module, types.semanticTypes()) == zc::none);
}

// RFC 0066 G4-3 open fork: task spawn needs a module-level lowerer to
// materialize the entry-thunk function address (a synthesized pointer slot and
// a module-local function ordinal). The single-function general scalar
// translator declines it rather than inventing a slot, and the translation
// validator independently faults any ExternCall presented for a spawn. This
// pins both fail-closed rails until the G4-4 entry-thunk slice.
ZC_TEST("Single-function translator declines task spawn without the module-level thunk slot") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = testDefinition(0);
  const auto entry = testDefinition(3);
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  auto spawn = mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(entry),
                                             mir::MirOperand::constant(i64, integerConstant(21)),
                                             place(mirLocal(1), i64), mirBlock(2), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(entryStatements), zc::mv(spawn)});
  zc::Vector<mir::MirStatement> continuationStatements;
  auto ret = mir::MirTerminator::returnVoid(span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::mv(continuationStatements), zc::mv(ret)});
  mir::MirFunction spawnMir{owner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i64,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  // The single-function general scalar translator still declines the spawn
  // shape: the thunk address needs the module-level lowerer's synthesized
  // pointer slot, which the single-function translator cannot provide. The
  // module-level path is covered by the lowerTaskSpawnModule ztest below.
  ZC_EXPECT(MirToLirLowering::lowerGeneralScalarFunction(spawnMir, types.semanticTypes()) ==
            zc::none);
}

// The entry thunk MIR: one i64 parameter returned directly, so the general
// scalar translator admits it as the second function of the spawn module.
mir::MirFunction taskThunkMir(identity::DefId owner, identity::SemanticTypeId i64) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, i64, mirScope(1),
                                      span()});
  auto ret =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(1), i64)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(
      mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>(), zc::mv(ret)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// The spawn caller MIR: one handle local, a TaskSpawn entry block naming the
// thunk owner with a constant argument, and a constant-return continuation.
mir::MirFunction taskSpawnCallerMir(identity::DefId owner, identity::DefId thunkOwner,
                                    identity::SemanticTypeId i64) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  auto spawn = mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(thunkOwner),
                                             mir::MirOperand::constant(i64, integerConstant(21)),
                                             place(mirLocal(1), i64), mirBlock(2), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(entryStatements), zc::mv(spawn)});
  auto ret =
      mir::MirTerminator::returnValue(mir::MirOperand::constant(i64, integerConstant(0)), span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::Vector<mir::MirStatement>(), zc::mv(ret)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// The spawn caller MIR with a non-constant argument: local 1 is the handle,
// local 2 is an ordinary i64 user local whose copy is passed to the runtime.
// The checker admits this shape because the role contract only requires an
// i64 argument, so lowering must carry the place as a normal operand rather
// than reject it as an internal invariant.
mir::MirFunction taskSpawnCallerLocalArgMir(identity::DefId owner, identity::DefId thunkOwner,
                                            identity::SemanticTypeId i64) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  auto spawn = mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(thunkOwner),
                                             mir::MirOperand::copy(place(mirLocal(2), i64)),
                                             place(mirLocal(1), i64), mirBlock(2), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(entryStatements), zc::mv(spawn)});
  auto ret =
      mir::MirTerminator::returnValue(mir::MirOperand::constant(i64, integerConstant(0)), span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::Vector<mir::MirStatement>(), zc::mv(ret)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// The spawn caller MIR with a projected argument: the runtime argument reads a
// field of local 2 rather than the local itself. Projected places have no
// scalar carrier in this slice, so the module lowerer must fail closed rather
// than silently flatten the projection.
mir::MirFunction taskSpawnCallerProjectedArgMir(identity::DefId owner, identity::DefId thunkOwner,
                                                identity::SemanticTypeId i64) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  zc::Vector<mir::MirProjection> argumentProjections;
  argumentProjections.add(mir::MirProjection::field(testDefinition(9), i64, i64));
  auto projectedPlace = mir::MirPlace(mirLocal(2), i64, zc::mv(argumentProjections), i64);
  auto spawn = mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(thunkOwner),
                                             mir::MirOperand::copy(zc::mv(projectedPlace)),
                                             place(mirLocal(1), i64), mirBlock(2), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(entryStatements), zc::mv(spawn)});
  auto ret =
      mir::MirTerminator::returnValue(mir::MirOperand::constant(i64, integerConstant(0)), span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::Vector<mir::MirStatement>(), zc::mv(ret)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}
// RFC 0066 G4-4: the module-level spawn lowerer materializes the thunk address
// into a synthesized pointer slot and emits the runtime ExternCall. Both
// verifiers accept the two-function module.
ZC_TEST("Task spawn module lowerer synthesizes a thunk pointer slot and emits the extern call") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = testDefinition(0);
  const auto thunkOwner = testDefinition(3);
  auto caller = taskSpawnCallerMir(callerOwner, thunkOwner, i64);
  auto thunk = taskThunkMir(thunkOwner, i64);

  auto lowered = MirToLirLowering::lowerTaskSpawnModule(caller, thunk, types.semanticTypes());
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_REQUIRE_NONNULL(lowered);
  ZC_REQUIRE(module.functions().size() == 2);

  const auto& lirCaller = module.functions()[0];
  ZC_REQUIRE(lirCaller.blocks().size() == 2);
  const auto& entry = lirCaller.blocks()[0];
  // One synthesized thunk-address statement, then the ExternCall terminator.
  ZC_REQUIRE(entry.statements().size() == 1);
  ZC_EXPECT(entry.statements()[0].kind() == StatementKind::FunctionSymbolAddr);
  ZC_EXPECT(entry.terminator().kind() == TerminatorKind::ExternCall);
  const auto& externCall = entry.terminator();
  ZC_EXPECT(externCall.externSymbol() == "__zom_task_spawn"_zc);
  ZC_REQUIRE(externCall.callArguments().size() == 2);
  ZC_EXPECT(!externCall.callArguments()[0].isConstant());
  ZC_EXPECT(externCall.callArguments()[1].isConstant());
  ZC_EXPECT(externCall.callDestinationOrdinal() == 1);
  // The synthesized pointer slot is the highest ordinal and carries a pointer.
  ZC_REQUIRE(lirCaller.locals().size() == 2);
  ZC_EXPECT(lirCaller.locals()[1].ordinal() == 2);
  ZC_EXPECT(lirCaller.locals()[1].carrier().kind() == ValueTypeKind::Pointer);
  ZC_EXPECT(lirCaller.locals()[0].carrier() ==
            ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64)));

  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  auto presented = zc::heapArray<const mir::MirFunction*>(2);
  presented[0] = &caller;
  presented[1] = &thunk;
  ZC_EXPECT(TranslationValidator::validate(presented.asPtr(), module, types.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Task spawn thunk is internal while the caller stays external") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = testDefinition(0);
  const auto thunkOwner = testDefinition(3);
  auto caller = taskSpawnCallerMir(callerOwner, thunkOwner, i64);
  auto thunk = taskThunkMir(thunkOwner, i64);

  auto lowered = MirToLirLowering::lowerTaskSpawnModule(caller, thunk, types.semanticTypes());
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_REQUIRE_NONNULL(lowered);
  ZC_REQUIRE(module.functions().size() == 2);

  // The caller carries the module entry symbol and must stay exported.
  ZC_EXPECT(module.functions()[0].linkage() == FunctionLinkage::External);
  // The thunk is address-taken only inside this module; internal linkage keeps
  // its symbol out of the export set so two spawn modules cannot collide.
  ZC_EXPECT(module.functions()[1].linkage() == FunctionLinkage::Internal);
}

ZC_TEST("Task spawn lowerer passes a non-constant i64 local as the runtime argument") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = testDefinition(0);
  const auto thunkOwner = testDefinition(3);
  auto caller = taskSpawnCallerLocalArgMir(callerOwner, thunkOwner, i64);
  auto thunk = taskThunkMir(thunkOwner, i64);

  auto lowered = MirToLirLowering::lowerTaskSpawnModule(caller, thunk, types.semanticTypes());
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_REQUIRE_NONNULL(lowered);
  ZC_REQUIRE(module.functions().size() == 2);

  const auto& entry = module.functions()[0].blocks()[0];
  ZC_EXPECT(entry.terminator().kind() == TerminatorKind::ExternCall);
  const auto& externCall = entry.terminator();
  ZC_REQUIRE(externCall.callArguments().size() == 2);
  // Arg 0 is the synthesized thunk pointer; arg 1 is the copied i64 local,
  // carried as a place operand rather than folded into a constant.
  ZC_EXPECT(!externCall.callArguments()[0].isConstant());
  ZC_EXPECT(!externCall.callArguments()[1].isConstant());
  ZC_EXPECT(externCall.callArguments()[1].localOrdinal() == 2);

  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  auto presented = zc::heapArray<const mir::MirFunction*>(2);
  presented[0] = &caller;
  presented[1] = &thunk;
  ZC_EXPECT(TranslationValidator::validate(presented.asPtr(), module, types.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Task spawn lowerer rejects a projected runtime argument") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = testDefinition(0);
  const auto thunkOwner = testDefinition(3);
  auto caller = taskSpawnCallerProjectedArgMir(callerOwner, thunkOwner, i64);
  auto thunk = taskThunkMir(thunkOwner, i64);

  // A field-projected argument has no scalar carrier in this slice; the
  // lowerer fails closed instead of flattening or misreading the projection.
  ZC_EXPECT(MirToLirLowering::lowerTaskSpawnModule(caller, thunk, types.semanticTypes()) ==
            zc::none);
}

// RFC 0060 W6: the combined spawn-join caller MIR. Local 1 is the i64 seed
// initialized in the entry block, local 2 is the spawned handle, and local 3 is
// the join answer. The three blocks chain TaskSpawn -> TaskJoin -> Return of
// the answer slot, matching the production recursive MIR builder shape.
mir::MirFunction combinedTaskSpawnJoinCallerMir(identity::DefId owner, identity::DefId thunkOwner,
                                                identity::SemanticTypeId i64) {
  zc::Vector<mir::MirSourceScope> scopes;
  zc::Maybe<mir::MirSourceScopeId> noParent;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::mv(noParent), span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  locals.add(mir::MirLocalDeclaration{mirLocal(3), mir::MirLocalKind::UserLocal, i64, mirScope(1),
                                      span()});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(1), span()));
  entryStatements.add(mir::MirStatement::assign(
      place(mirLocal(1), i64),
      mir::MirRvalue::use(mir::MirOperand::constant(i64, integerConstant(21))),
      mir::MirInitializationKind::Initialize, span()));
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(2), span()));
  entryStatements.add(mir::MirStatement::storageLive(mirLocal(3), span()));
  auto spawn = mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(thunkOwner),
                                             mir::MirOperand::copy(place(mirLocal(1), i64)),
                                             place(mirLocal(2), i64), mirBlock(2), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(entryStatements), zc::mv(spawn)});
  auto join = mir::MirTerminator::taskJoin(mir::MirOperand::move(place(mirLocal(2), i64)),
                                           place(mirLocal(3), i64), mirBlock(3), span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(2), mirScope(1), zc::Vector<mir::MirStatement>(), zc::mv(join)});
  auto ret =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(place(mirLocal(3), i64)), span());
  blocks.add(
      mir::MirBasicBlock{mirBlock(3), mirScope(1), zc::Vector<mir::MirStatement>(), zc::mv(ret)});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Combined spawn-join lowerer emits the spawn, join, and return blocks") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = testDefinition(0);
  const auto thunkOwner = testDefinition(3);
  auto caller = combinedTaskSpawnJoinCallerMir(callerOwner, thunkOwner, i64);
  auto thunk = taskThunkMir(thunkOwner, i64);

  auto lowered =
      MirToLirLowering::lowerCombinedTaskSpawnJoinModule(caller, thunk, types.semanticTypes());
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_REQUIRE_NONNULL(lowered);
  ZC_REQUIRE(module.functions().size() == 2);

  const auto& lirCaller = module.functions()[0];
  // A parameter-free caller folds to the reserved runtime entry so the module
  // is natively runnable.
  ZC_EXPECT(lirCaller.symbolName() == "zom.module_init"_zc);
  ZC_EXPECT(lirCaller.linkage() == FunctionLinkage::External);
  ZC_REQUIRE(lirCaller.blocks().size() == 3);

  // Block 1: the seed assign, then the synthesized thunk-address statement,
  // then the runtime spawn extern call.
  const auto& entry = lirCaller.blocks()[0];
  ZC_REQUIRE(entry.statements().size() == 2);
  ZC_EXPECT(entry.statements()[0].kind() == StatementKind::Assign);
  ZC_EXPECT(entry.statements()[0].destinationOrdinal() == 1);
  ZC_EXPECT(entry.statements()[1].kind() == StatementKind::FunctionSymbolAddr);
  ZC_EXPECT(entry.statements()[1].destinationOrdinal() == 4);
  ZC_EXPECT(entry.statements()[1].functionSymbolOrdinal() == 2);
  const auto& spawnCall = entry.terminator();
  ZC_EXPECT(spawnCall.kind() == TerminatorKind::ExternCall);
  ZC_EXPECT(spawnCall.externSymbol() == "__zom_task_spawn"_zc);
  ZC_REQUIRE(spawnCall.callArguments().size() == 2);
  ZC_EXPECT(spawnCall.callArguments()[1].localOrdinal() == 1);
  ZC_EXPECT(spawnCall.callDestinationOrdinal() == 2);
  ZC_EXPECT(spawnCall.callNormalTarget().ordinal() == 2);

  // Block 2: the moved handle feeds the runtime join entry, answering local 3.
  const auto& joinBlock = lirCaller.blocks()[1];
  ZC_EXPECT(joinBlock.statements().size() == 0);
  const auto& joinCall = joinBlock.terminator();
  ZC_EXPECT(joinCall.kind() == TerminatorKind::ExternCall);
  ZC_EXPECT(joinCall.externSymbol() == "__zom_task_join"_zc);
  ZC_REQUIRE(joinCall.callArguments().size() == 1);
  ZC_EXPECT(joinCall.callArguments()[0].localOrdinal() == 2);
  ZC_EXPECT(joinCall.callDestinationOrdinal() == 3);
  ZC_EXPECT(joinCall.callNormalTarget().ordinal() == 3);

  // Block 3: return the answer slot the join block initialized.
  const auto& returnBlock = lirCaller.blocks()[2];
  ZC_EXPECT(returnBlock.terminator().kind() == TerminatorKind::ReturnLocal);
  ZC_EXPECT(returnBlock.terminator().returnLocalOrdinal() == 3);

  // The synthesized thunk slot is the highest ordinal and carries a pointer.
  ZC_REQUIRE(lirCaller.locals().size() == 4);
  ZC_EXPECT(lirCaller.locals()[3].ordinal() == 4);
  ZC_EXPECT(lirCaller.locals()[3].carrier().kind() == ValueTypeKind::Pointer);
  ZC_EXPECT(module.functions()[1].linkage() == FunctionLinkage::Internal);

  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  auto presented = zc::heapArray<const mir::MirFunction*>(2);
  presented[0] = &caller;
  presented[1] = &thunk;
  ZC_EXPECT(TranslationValidator::validate(presented.asPtr(), module, types.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Combined spawn-join lowerer rejects the standalone two-block spawn shape") {
  TestSemanticTypeContext types;
  const auto i64 = types.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = testDefinition(0);
  const auto thunkOwner = testDefinition(3);
  auto standaloneCaller = taskSpawnCallerMir(callerOwner, thunkOwner, i64);
  auto thunk = taskThunkMir(thunkOwner, i64);

  // The combined lowerer admits exactly the three-block spawn-join-return
  // chain; a two-block module fails closed rather than emitting a join-less
  // module under the combined contract.
  ZC_EXPECT(MirToLirLowering::lowerCombinedTaskSpawnJoinModule(standaloneCaller, thunk,
                                                               types.semanticTypes()) == zc::none);
}

}  // namespace
}  // namespace zomlang::compiler::lir
