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

// RFC 0053 slice 1: the structural LIR verifier accepts well-formed instances
// of every admitted module shape and rejects one minimal mutation per closed
// fault tag. These tests construct modules directly through the public LIR
// algebra; no MIR input is involved at the structural stage.

#include "compiler/lir/verify/lir-verifier.h"

#include "compiler/ir/ir-identity.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/lir-store.h"
#include "compiler/lir/verify/lir-provenance.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

ValueType carrier(IntegerBitWidth width) {
  auto value = ValueType::integer(width);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

IntegerConstant constant(ValueType valueType, uint64_t bits) {
  auto value = IntegerConstant::from(valueType, bits);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

LirBlockId blockId(uint32_t ordinal) {
  auto id = LirBlockId::fromOrdinal(ordinal);
  ZC_REQUIRE(id != zc::none);
  return ZC_REQUIRE_NONNULL(id);
}

// A well-formed scalar module: one function, one block returning an i32
// constant. This is the LIR shape of the scalar module initializer.
Module validScalarModule() {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

// A well-formed two-function call module: the caller stores a zero-argument
// call result into its one local and returns it; the callee returns an i32
// constant.
Module validCallModule() {
  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> entryStatements;
    zc::Vector<Operand> noArguments;
    blocks.add(BasicBlock(
        blockId(1), zc::mv(entryStatements),
        ZC_ASSERT_NONNULL(Terminator::callFunction(
            /*calleeIndex=*/1, /*destinationOrdinal=*/1, zc::mv(noArguments), blockId(2)))));
    zc::Vector<Statement> continuationStatements;
    blocks.add(BasicBlock(blockId(2), zc::mv(continuationStatements),
                          Terminator::returnLocal(/*localOrdinal=*/1)));
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.caller"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 7))));
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.callee"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  }
  return Module(zc::mv(functions));
}

// A well-formed four-block comparison diamond: one i1 parameter, an i32
// result local and an i1 comparison temporary, an entry comparing two i32
// constants and branching, two assignment arms, and a join return.
Module validConditionalModule() {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::compare(
        /*destinationOrdinal=*/3, ComparisonOp::Eq,
        Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1)),
        Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 2))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                          Terminator::condBranch(/*conditionOrdinal=*/3, blockId(2), blockId(3))));
  }
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(2, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 5))));
    blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(2, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 7))));
    blocks.add(BasicBlock(blockId(3), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(4), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
  locals.add(Local(3, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.conditional_cmp"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  return Module(zc::mv(functions));
}

// A well-formed one-block arithmetic module: one i32 parameter, an i32 result
// local, and one arithmetic statement adding the parameter to an i32 constant,
// followed by a return of the result.
Module validArithmeticModule(ArithmeticOp op = ArithmeticOp::Add) {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::arithmetic(
        /*destinationOrdinal=*/2, op, Operand::localUse(/*localOrdinal=*/1),
        Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.arithmetic"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  return Module(zc::mv(functions));
}

// A well-formed shared-receiver call module: the caller folds its one-field
// owner slot, takes its address into a pointer temporary, calls the pointer-
// parameter callee with that address, and returns the result; the callee
// returns an i32 constant.
Module validReceiverCallModule() {
  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 0))));
    statements.add(Statement::takeAddress(2, 1));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(2));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(
        blockId(1), zc::mv(statements),
        ZC_ASSERT_NONNULL(Terminator::callFunction(
            /*calleeIndex=*/1, /*destinationOrdinal=*/3, zc::mv(arguments), blockId(2)))));
    blocks.add(BasicBlock(blockId(2), zc::Vector<Statement>(), Terminator::returnLocal(3)));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    locals.add(Local(2, ValueType::pointer(0)));
    locals.add(Local(3, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(noParameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 7))));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Local> noLocals;
    functions.add(Function(tests::testDefinition(1), zc::heapString("zom.callee"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(noLocals),
                           zc::mv(blocks)));
  }
  return Module(zc::mv(functions));
}

ZC_TEST("LIR structural verifier accepts the admitted scalar, call, and diamond modules") {
  {
    Module module = validScalarModule();
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    Module module = validCallModule();
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    Module module = validConditionalModule();
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    Module module = validArithmeticModule();
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
}

ZC_TEST("LIR structural verifier accepts a shared-receiver take-address call module") {
  Module module = validReceiverCallModule();
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

// Builds the receiver field-read module with the callee's load field tuned:
// the base and destination carriers, byte offset, and base ordinal are all
// parameterized so malformed carriers/ordinals can be exercised.
Module fieldReadModule(ValueType baseCarrier, ValueType destinationCarrier,
                       uint32_t basePointerOrdinal, uint32_t fieldOffsetBytes) {
  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 42))));
    statements.add(Statement::takeAddress(2, 1));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(2));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(
        blockId(1), zc::mv(statements),
        ZC_ASSERT_NONNULL(Terminator::callFunction(
            /*calleeIndex=*/1, /*destinationOrdinal=*/3, zc::mv(arguments), blockId(2)))));
    blocks.add(BasicBlock(blockId(2), zc::Vector<Statement>(), Terminator::returnLocal(3)));
    zc::Vector<Local> noParameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    locals.add(Local(2, ValueType::pointer(0)));
    locals.add(Local(3, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(noParameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::loadField(2, basePointerOrdinal, fieldOffsetBytes));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(2)));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, baseCarrier));
    zc::Vector<Local> locals;
    locals.add(Local(2, destinationCarrier));
    functions.add(Function(tests::testDefinition(1), zc::heapString("zom.callee"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  return Module(zc::mv(functions));
}

ZC_TEST("LIR structural verifier accepts an offset-zero receiver load-field callee") {
  Module module = fieldReadModule(ValueType::pointer(0), carrier(IntegerBitWidth::Bit32),
                                  /*basePointerOrdinal=*/1, /*fieldOffsetBytes=*/0);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier admits a load field at the ABI byte displacement") {
  Module module = fieldReadModule(ValueType::pointer(0), carrier(IntegerBitWidth::Bit32), 1, 4);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier accepts pointer loads and still checks the return carrier") {
  Module module = fieldReadModule(ValueType::pointer(0), ValueType::pointer(0), 1, 0);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::ReturnCarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects a load field through a non-pointer base") {
  Module module =
      fieldReadModule(carrier(IntegerBitWidth::Bit32), carrier(IntegerBitWidth::Bit32), 1, 0);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects a load field through an undeclared base") {
  Module module = fieldReadModule(ValueType::pointer(0), carrier(IntegerBitWidth::Bit32),
                                  /*basePointerOrdinal=*/3, /*fieldOffsetBytes=*/0);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::UndeclaredLocalSlot);
}

ZC_TEST("LIR structural verifier rejects take-address into a non-pointer slot") {
  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 0))));
    statements.add(Statement::takeAddress(2, 1));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(2));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(
        blockId(1), zc::mv(statements),
        ZC_ASSERT_NONNULL(Terminator::callFunction(1, 3, zc::mv(arguments), blockId(2)))));
    blocks.add(BasicBlock(blockId(2), zc::Vector<Statement>(), Terminator::returnLocal(3)));
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    // Slot 2 must be a pointer for TakeAddress; i32 is the mismatch under test.
    locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
    locals.add(Local(3, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 7))));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Local> noLocals;
    functions.add(Function(tests::testDefinition(1), zc::heapString("zom.callee"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(noLocals),
                           zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects an empty function symbol") {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString(""),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::EmptyOrDuplicateSymbol);
}

ZC_TEST("LIR structural verifier rejects duplicate function symbols") {
  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> blocks;
    {
      zc::Vector<Statement> statements;
      zc::Vector<Operand> noArguments;
      blocks.add(BasicBlock(
          blockId(1), zc::mv(statements),
          ZC_ASSERT_NONNULL(Terminator::callFunction(1, 1, zc::mv(noArguments), blockId(2)))));
    }
    {
      zc::Vector<Statement> statements;
      blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::returnLocal(1)));
    }
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(0), zc::heapString("shared.symbol"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 7))));
    functions.add(Function(tests::testDefinition(0), zc::heapString("shared.symbol"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).functionIndex == 1);
}

ZC_TEST("LIR structural verifier rejects a function without blocks") {
  zc::Vector<BasicBlock> blocks;
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("empty.body"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::MissingEntryBlock);
}

ZC_TEST("LIR structural verifier rejects duplicate block ordinals") {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  blocks.add(BasicBlock(blockId(1), Terminator::gotoBlock(blockId(1))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("dup.block"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::DuplicateBlockOrdinal);
}

ZC_TEST("LIR structural verifier rejects non-dense block ordinals") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::gotoBlock(blockId(3))));
  }
  blocks.add(BasicBlock(blockId(3),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("sparse.block"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::NonDenseBlockOrdinals);
}

ZC_TEST("LIR structural verifier rejects an unreachable block") {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  blocks.add(BasicBlock(blockId(2),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 1))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("unreachable.block"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::UnreachableBlock);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).blockOrdinal == 2);
}

ZC_TEST("LIR structural verifier rejects non-dense parameter and local slots") {
  // The same diamond as validConditionalModule but declaring its result local
  // at ordinal 4 instead of the dense 2, leaving a gap after the parameter.
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                          Terminator::condBranch(1, blockId(2), blockId(3))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(3), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(4), zc::mv(statements), Terminator::returnLocal(4)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Local> locals;
  locals.add(Local(4, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("sparse.local"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module sparse(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(sparse);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::NonDenseLocalSlots);
}

ZC_TEST("LIR structural verifier rejects a dangling block target") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::gotoBlock(blockId(5))));
  }
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("dangling.target"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::DanglingBlockTarget);
}

ZC_TEST("LIR structural verifier rejects a use of an undeclared slot") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(9, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(9)));
  }
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("undeclared.slot"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::UndeclaredLocalSlot);
}

ZC_TEST("LIR structural verifier rejects an assignment with a mismatched carrier") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(
        Statement::assign(1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(1)));
  }
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  locals.add(Local(1, carrier(IntegerBitWidth::Bit8)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("carrier.mismatch"),
                         carrier(IntegerBitWidth::Bit8), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects a branch condition that is not one bit") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                          Terminator::condBranch(1, blockId(2), blockId(3))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(3), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(4), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("wide.condition"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::ConditionNotBit1);
}

ZC_TEST("LIR structural verifier rejects a call index outside the module range") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    zc::Vector<Operand> noArguments;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                          ZC_ASSERT_NONNULL(Terminator::callFunction(
                              /*calleeIndex=*/9, 1, zc::mv(noArguments), blockId(2)))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::returnLocal(1)));
  }
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("bad.callee.index"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CalleeIndexOutOfRange);
}

ZC_TEST("LIR structural verifier rejects call argument count arity mismatch") {
  zc::Vector<Function> functions;
  {
    zc::Vector<BasicBlock> blocks;
    {
      zc::Vector<Statement> statements;
      zc::Vector<Operand> noArguments;
      blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                            ZC_ASSERT_NONNULL(Terminator::callFunction(
                                /*calleeIndex=*/1, 1, zc::mv(noArguments), blockId(2)))));
    }
    {
      zc::Vector<Statement> statements;
      blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::returnLocal(1)));
    }
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    locals.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(0), zc::heapString("arity.caller"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, carrier(IntegerBitWidth::Bit32)));
    zc::Vector<Local> locals;
    functions.add(Function(tests::testDefinition(0), zc::heapString("arity.callee"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::TerminatorArity);
}

ZC_TEST("LIR structural verifier rejects a return constant with the wrong carrier") {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("return.carrier"),
                         carrier(IntegerBitWidth::Bit8), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::ReturnCarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects a compare whose operands disagree on carrier") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::compare(
        3, ComparisonOp::Eq, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1)),
        Operand::constant(constant(carrier(IntegerBitWidth::Bit8), 2))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                          Terminator::condBranch(3, blockId(2), blockId(2))));
  }
  {
    zc::Vector<Statement> statements;
    blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
  locals.add(Local(3, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("compare.carrier"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects an arithmetic result whose operands disagree on carrier") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::arithmetic(
        2, ArithmeticOp::Add, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1)),
        Operand::constant(constant(carrier(IntegerBitWidth::Bit8), 2))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("arithmetic.carrier"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier accepts a void function returning void and a void call") {
  // A unit-returning callee takes an integer and a pointer parameter and
  // returns void; the unit caller calls it with no destination then returns
  // void.
  zc::Vector<Function> functions;
  {
    // Callee: StoreField through the receiver pointer then ReturnVoid.
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> statements;
    statements.add(Statement::storeField(
        /*basePointerOrdinal=*/1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 0)),
        /*fieldOffsetBytes=*/0));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnVoid()));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    parameters.add(Local(2, carrier(IntegerBitWidth::Bit32)));
    zc::Vector<Local> locals;
    functions.add(Function(tests::testDefinition(1), zc::heapString("zom.void_callee"),
                           ValueType::unit(), zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    // Caller: two blocks, void call to index 0 then ReturnVoid.
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> callStatements;
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(1));
    arguments.add(Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 42)));
    auto call = Terminator::callVoidFunction(/*calleeIndex=*/0, zc::mv(arguments), blockId(2));
    ZC_REQUIRE(call != zc::none);
    blocks.add(BasicBlock(blockId(1), zc::mv(callStatements), zc::mv(ZC_ASSERT_NONNULL(call))));
    zc::Vector<Statement> returnStatements;
    blocks.add(BasicBlock(blockId(2), zc::mv(returnStatements), Terminator::returnVoid()));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Local> locals;
    functions.add(Function(tests::testDefinition(2), zc::heapString("zom.void_caller"),
                           ValueType::unit(), zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST(
    "LIR structural verifier accepts a void call followed by a destination call in one caller") {
  // The void-then-value receiver caller: one dense caller block performs a
  // destination-less void call into the unit setter, the next block performs a
  // destination-carrying call into the i32 getter, and the last block returns
  // that destination slot. The two callees precede the caller at indices 0 and 1.
  zc::Vector<Function> functions;
  {
    // Function 0: unit setter; pointer plus i32 parameter, StoreField, ReturnVoid.
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> statements;
    statements.add(Statement::storeField(
        /*basePointerOrdinal=*/1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 0)),
        /*fieldOffsetBytes=*/0));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnVoid()));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    parameters.add(Local(2, carrier(IntegerBitWidth::Bit32)));
    zc::Vector<Local> locals;
    functions.add(Function(tests::testDefinition(1), zc::heapString("zom.setter"),
                           ValueType::unit(), zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    // Function 1: i32 getter; pointer parameter, LoadField into slot 2, return it.
    zc::Vector<BasicBlock> blocks;
    zc::Vector<Statement> statements;
    statements.add(Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/1,
                                        /*fieldOffsetBytes=*/0));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(2)));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Local> locals;
    locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(2), zc::heapString("zom.getter"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    // Function 2: caller; three dense blocks chained through call normal edges.
    zc::Vector<BasicBlock> blocks;
    {
      zc::Vector<Statement> statements;
      zc::Vector<Operand> arguments;
      arguments.add(Operand::localUse(1));
      arguments.add(Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 42)));
      auto call = Terminator::callVoidFunction(/*calleeIndex=*/0, zc::mv(arguments), blockId(2));
      ZC_REQUIRE(call != zc::none);
      blocks.add(BasicBlock(blockId(1), zc::mv(statements), zc::mv(ZC_ASSERT_NONNULL(call))));
    }
    {
      zc::Vector<Statement> statements;
      zc::Vector<Operand> arguments;
      arguments.add(Operand::localUse(1));
      auto call = Terminator::callFunction(/*calleeIndex=*/1, /*destinationOrdinal=*/2,
                                           zc::mv(arguments), blockId(3));
      ZC_REQUIRE(call != zc::none);
      blocks.add(BasicBlock(blockId(2), zc::mv(statements), zc::mv(ZC_ASSERT_NONNULL(call))));
    }
    {
      zc::Vector<Statement> statements;
      blocks.add(BasicBlock(blockId(3), zc::mv(statements), Terminator::returnLocal(2)));
    }
    zc::Vector<Local> parameters;
    parameters.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Local> locals;
    locals.add(Local(2, carrier(IntegerBitWidth::Bit32)));
    functions.add(Function(tests::testDefinition(3), zc::heapString("zom.module_init"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                           zc::mv(blocks)));
  }
  Module module(zc::mv(functions));
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects a void return on an integer carrier function") {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), Terminator::returnVoid()));
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("bad.void"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::ReturnCarrierMismatch);
}

ZC_TEST("LIR structural verifier admits a float constant return matching its carrier") {
  const auto floatCarrier = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  const auto constant =
      ZC_REQUIRE_NONNULL(FloatConstant::from(floatCarrier, 0x3ff0000000000000ULL));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), Terminator::returnFloat(constant)));
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("float.ret"), floatCarrier,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  Module module(zc::mv(functions));
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects a float return whose carrier differs") {
  const auto binary64 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  const auto binary32 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary32));
  const auto constant = ZC_REQUIRE_NONNULL(FloatConstant::from(binary32, 0x3f800000ULL));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), Terminator::returnFloat(constant)));
  zc::Vector<Local> parameters;
  zc::Vector<Local> locals;
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("float.ret"), binary64,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::ReturnCarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects arithmetic into a one-bit destination") {
  zc::Vector<BasicBlock> blocks;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::arithmetic(
        2, ArithmeticOp::Add, Operand::constant(constant(carrier(IntegerBitWidth::Bit1), 1)),
        Operand::constant(constant(carrier(IntegerBitWidth::Bit1), 0))));
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(2)));
  }
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit1)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("arithmetic.bit1"),
                         carrier(IntegerBitWidth::Bit1), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects unsigned ordering of float operands") {
  const auto floating = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  const auto boolean = carrier(IntegerBitWidth::Bit1);
  zc::Vector<Local> parameters;
  parameters.add(Local(1, floating));
  parameters.add(Local(2, floating));
  zc::Vector<Local> locals;
  locals.add(Local(3, boolean));
  zc::Vector<Statement> statements;
  statements.add(
      Statement::compare(3, ComparisonOp::ULt, Operand::localUse(1), Operand::localUse(2)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(3)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("float.unsigned.ordering"),
                         boolean, zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  auto finding = LirStructuralVerifier::verify(Module(zc::mv(functions)));
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

// Builds a two-function indirect-call module: the leaf (function ordinal 2) is
// a one-parameter function returning its i32 parameter; the entry materializes
// the leaf address into slot 1, calls through the pointer, and returns the
// result. `targetFunctionOrdinal` selects the FunctionSymbolAddr ordinal and
// `pointerDestination` selects whether slot 1 carries an opaque pointer
// (well-formed) or an i32 (carrier mutation).
Module functionSymbolAddrModule(uint32_t targetFunctionOrdinal, bool pointerDestination) {
  const ValueType i32 = carrier(IntegerBitWidth::Bit32);
  const ValueType pointerCarrier = ValueType::pointer(0);
  const uint32_t pointerSlot = pointerDestination ? 1 : 2;
  const uint32_t resultSlot = pointerDestination ? 2 : 3;

  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::functionSymbolAddr(/*destinationOrdinal=*/1, targetFunctionOrdinal));
    zc::Vector<Operand> arguments;
    arguments.add(Operand::constant(constant(i32, 42)));
    zc::Vector<ValueType> parameterCarriers;
    parameterCarriers.add(i32);
    auto indirect = Terminator::indirectCall(pointerSlot, resultSlot, zc::mv(arguments), i32,
                                             zc::mv(parameterCarriers), blockId(2));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements), ZC_ASSERT_NONNULL(zc::mv(indirect))));
    blocks.add(BasicBlock(blockId(2), Terminator::returnLocal(resultSlot)));
    zc::Vector<Local> parameters;
    zc::Vector<Local> locals;
    if (pointerDestination) {
      locals.add(Local(1, pointerCarrier));
      locals.add(Local(2, i32));
    } else {
      locals.add(Local(1, i32));
      locals.add(Local(2, pointerCarrier));
      locals.add(Local(3, i32));
    }
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"), i32,
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i32));
    zc::Vector<Local> locals;
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnLocal(1)));
    functions.add(Function(tests::testDefinition(1), zc::heapString("zom.closure_callee"), i32,
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  return Module(zc::mv(functions));
}

ZC_TEST("LIR structural verifier accepts a function symbol address fed to an indirect call") {
  Module module = functionSymbolAddrModule(/*targetFunctionOrdinal=*/2,
                                           /*pointerDestination=*/true);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects a function symbol ordinal outside the module range") {
  Module module = functionSymbolAddrModule(/*targetFunctionOrdinal=*/3,
                                           /*pointerDestination=*/true);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::FunctionSymbolOrdinalOutOfRange);
}

ZC_TEST("LIR structural verifier rejects a function symbol address stored in an integer slot") {
  Module module = functionSymbolAddrModule(/*targetFunctionOrdinal=*/2,
                                           /*pointerDestination=*/false);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

// RFC 0066 G4-3: a two-block extern call. Block 1 invokes the runtime symbol
// with one i64 argument slot and stores the i64 result into local 2, then
// continues to block 2 which returns it. Each variation flips one contract
// field so the verifier fault that fires is the field-specific one.
Module externCallModule(zc::String&& symbol, uint32_t argumentCount, uint32_t parameterCarrierCount,
                        LirBlockId normalTarget, uint32_t ordinal = 1,
                        ExternalSymbolKind kind = ExternalSymbolKind::Runtime) {
  zc::Vector<Function> functions;
  zc::Vector<BasicBlock> blocks;
  zc::Vector<Operand> arguments;
  for (uint32_t index = 0; index < argumentCount; ++index) { arguments.add(Operand::localUse(1)); }
  zc::Vector<ValueType> parameterCarriers;
  for (uint32_t index = 0; index < parameterCarrierCount; ++index) {
    parameterCarriers.add(carrier(IntegerBitWidth::Bit64));
  }
  zc::Vector<ExternalSymbol> symbols;
  symbols.add(ExternalSymbol(kind, zc::mv(symbol), carrier(IntegerBitWidth::Bit64),
                             zc::mv(parameterCarriers)));
  auto externCall = Terminator::externCall(ordinal, 2, zc::mv(arguments), normalTarget);
  blocks.add(
      BasicBlock(blockId(1), zc::Vector<Statement>(), ZC_ASSERT_NONNULL(zc::mv(externCall))));
  blocks.add(BasicBlock(blockId(2), zc::Vector<Statement>(), Terminator::returnLocal(2)));
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit64)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrier(IntegerBitWidth::Bit64)));
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.task_owner"),
                         carrier(IntegerBitWidth::Bit64), zc::mv(parameters), zc::mv(locals),
                         zc::mv(blocks)));
  return Module({}, zc::mv(functions), {}, {}, zc::mv(symbols));
}

ZC_TEST("LIR structural verifier accepts a well-formed runtime-domain extern call") {
  Module module = externCallModule(zc::heapString("__zom_task_join"), /*argumentCount=*/1,
                                   /*parameterCarrierCount=*/1, blockId(2));
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects an empty extern call symbol") {
  Module module = externCallModule(zc::heapString(""), 1, 1, blockId(2));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
}

ZC_TEST("LIR structural verifier rejects an extern symbol outside the runtime domain") {
  Module module = externCallModule(zc::heapString("libc.exit"), 1, 1, blockId(2));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
}

ZC_TEST("C symbol narrow integer signedness must cover exactly the narrow carriers") {
  const auto accepts = [](NarrowInteger result, NarrowInteger argument, bool extra) {
    zc::Vector<ExternalSymbol> symbols;
    zc::Vector<ValueType> parameters;
    parameters.add(carrier(IntegerBitWidth::Bit16));
    zc::Vector<NarrowInteger> integers;
    integers.add(argument);
    if (extra) integers.add(NarrowInteger::None);
    symbols.add(ExternalSymbol(ExternalSymbolKind::C, zc::str("convert"),
                               carrier(IntegerBitWidth::Bit8), zc::mv(parameters), result,
                               zc::mv(integers)));
    Module module({}, {}, {}, {}, zc::mv(symbols));
    return LirStructuralVerifier::verify(module) == zc::none;
  };
  ZC_EXPECT(accepts(NarrowInteger::Signed, NarrowInteger::Unsigned, false));
  ZC_EXPECT(accepts(NarrowInteger::Unsigned, NarrowInteger::Signed, false));
  ZC_EXPECT(!accepts(NarrowInteger::None, NarrowInteger::Signed, false));
  ZC_EXPECT(!accepts(NarrowInteger::Signed, NarrowInteger::None, false));
  ZC_EXPECT(!accepts(NarrowInteger::Signed, NarrowInteger::Signed, true));
}

ZC_TEST("LIR structural verifier accepts a declared C symbol") {
  Module module =
      externCallModule(zc::str("foreign_value"), 1, 1, blockId(2), 1, ExternalSymbolKind::C);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects an undeclared extern call ordinal") {
  Module module = externCallModule(zc::str("__zom_task_join"), 1, 1, blockId(2), 2);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::ExternSymbolOrdinalOutOfRange);
}

ZC_TEST("LIR structural verifier checks the C ABI of the task join declaration") {
  Module module = externCallModule(zc::str("__zom_task_join"), 0, 0, blockId(2));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

Module panicSymbolModule(ValueType result, zc::Vector<ValueType>&& parameters) {
  zc::Vector<ExternalSymbol> symbols;
  symbols.add(ExternalSymbol(ExternalSymbolKind::Runtime, zc::str("__zom_panic"), result,
                             zc::mv(parameters)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  return Module({}, zc::mv(functions), {}, {}, zc::mv(symbols));
}

ZC_TEST("LIR structural verifier accepts the RFC 0006 panic entry ABI") {
  zc::Vector<ValueType> parameters;
  parameters.add(ValueType::pointer(0));
  Module module = panicSymbolModule(ValueType::unit(), zc::mv(parameters));
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects a panic entry with a non-unit result") {
  zc::Vector<ValueType> parameters;
  parameters.add(ValueType::pointer(0));
  Module module = panicSymbolModule(carrier(IntegerBitWidth::Bit64), zc::mv(parameters));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::RuntimePanicSignatureMismatch);
}

ZC_TEST("LIR structural verifier rejects a panic entry with the wrong argument count") {
  zc::Vector<ValueType> parameters;
  parameters.add(ValueType::pointer(0));
  parameters.add(ValueType::pointer(0));
  Module module = panicSymbolModule(ValueType::unit(), zc::mv(parameters));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::RuntimePanicSignatureMismatch);
}

ZC_TEST("LIR structural verifier rejects a panic entry with a non-pointer argument") {
  zc::Vector<ValueType> parameters;
  parameters.add(carrier(IntegerBitWidth::Bit64));
  Module module = panicSymbolModule(ValueType::unit(), zc::mv(parameters));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::RuntimePanicSignatureMismatch);
}

Module runtimeSymbolModule(zc::String&& symbol, ValueType result,
                           zc::Vector<ValueType>&& parameters) {
  zc::Vector<ExternalSymbol> symbols;
  symbols.add(
      ExternalSymbol(ExternalSymbolKind::Runtime, zc::mv(symbol), result, zc::mv(parameters)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.module_init"),
                         carrier(IntegerBitWidth::Bit32), zc::mv(blocks)));
  return Module({}, zc::mv(functions), {}, {}, zc::mv(symbols));
}

ZC_TEST("LIR structural verifier accepts the managed allocator runtime ABI") {
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  const auto pointer = ValueType::pointer(0);
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(
                  zc::str("__zom_heap_alloc"), pointer, zc::mv(parameters))) == zc::none);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(
                  zc::str("__zom_heap_alloc_zeroed"), pointer, zc::mv(parameters))) == zc::none);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    parameters.add(i64);
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(
                  zc::str("__zom_heap_realloc"), pointer, zc::mv(parameters))) == zc::none);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(
                  zc::str("__zom_heap_dealloc"), ValueType::unit(), zc::mv(parameters))) ==
              zc::none);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(carrier(IntegerBitWidth::Bit32));
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(
                  zc::str("__zom_runtime_exit"), ValueType::unit(), zc::mv(parameters))) ==
              zc::none);
  }
}

ZC_TEST("LIR structural verifier rejects the removed runtime drop symbol") {
  const auto pointer = ValueType::pointer(0);
  zc::Vector<ValueType> parameters;
  parameters.add(pointer);
  auto finding = LirStructuralVerifier::verify(
      runtimeSymbolModule(zc::str("__zom_", "drop"), ValueType::unit(), zc::mv(parameters)));
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
}

ZC_TEST("LIR structural verifier rejects malformed allocator runtime declarations") {
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  const auto pointer = ValueType::pointer(0);
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_heap_alloc"), i64, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_heap_alloc_zeroed"), pointer, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_heap_realloc"), pointer, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_heap_dealloc"), pointer, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(pointer);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_", "drop"), ValueType::unit(), zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
              LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
  }
}

ZC_TEST("LIR structural verifier rejects a function definition in the runtime domain") {
  for (const auto linkage : {FunctionLinkage::External, FunctionLinkage::Internal}) {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
    zc::Vector<Function> functions;
    functions.add(Function(tests::testDefinition(0), zc::heapString("__zom_heap_alloc"),
                           carrier(IntegerBitWidth::Bit32), zc::mv(blocks))
                      .withLinkage(linkage));
    Module module({}, zc::mv(functions), {}, {}, {});
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
              LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
  }
}

ZC_TEST("LIR structural verifier rejects function symbols outside the safe symbol charset") {
  const auto makeModule = [](zc::String name) {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
    zc::Vector<Function> functions;
    functions.add(Function(tests::testDefinition(0), zc::mv(name), carrier(IntegerBitWidth::Bit32),
                           zc::mv(blocks)));
    return Module({}, zc::mv(functions), {}, {}, {});
  };
  for (const char* symbol :
       {"\x01"
        "__zom_heap_alloc",
        "\x01"
        "___zom_heap_alloc",
        "bad name", "bad-name", "1bad", ".leading", "bad/name", "bad:name", "bad\nname"}) {
    auto module = makeModule(zc::heapString(symbol));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    auto module = makeModule(zc::heapString("bad\0name", 8));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  for (const char* symbol : {"zom.module_init", "zom.function.0", "_zom.helper"}) {
    auto module = makeModule(zc::heapString(symbol));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
}

ZC_TEST("LIR structural verifier accepts the RFC 0063 freestanding allocator ABI") {
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  const auto pointer = ValueType::pointer(0);
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(zc::str("__zom_alloc"), pointer,
                                                                zc::mv(parameters))) == zc::none);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    ZC_EXPECT(LirStructuralVerifier::verify(runtimeSymbolModule(
                  zc::str("__zom_free"), ValueType::unit(), zc::mv(parameters))) == zc::none);
  }
}

ZC_TEST("LIR structural verifier rejects malformed freestanding allocator declarations") {
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  const auto pointer = ValueType::pointer(0);
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_alloc"), i64, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_alloc"), pointer, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_alloc"), pointer, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_free"), pointer, zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(i64);
    parameters.add(pointer);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_free"), ValueType::unit(), zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    auto finding = LirStructuralVerifier::verify(
        runtimeSymbolModule(zc::str("__zom_free"), ValueType::unit(), zc::mv(parameters)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
}

ZC_TEST("LIR structural verifier rejects an unauthenticated runtime symbol") {
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  zc::Vector<ValueType> parameters;
  parameters.add(i64);
  parameters.add(i64);
  auto finding = LirStructuralVerifier::verify(runtimeSymbolModule(
      zc::str("__zom_unauthenticated_alloc"), ValueType::pointer(0), zc::mv(parameters)));
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
}

ZC_TEST("LIR structural verifier rejects an extern call arity mismatch") {
  Module module = externCallModule(zc::heapString("__zom_task_join"), /*argumentCount=*/2,
                                   /*parameterCarrierCount=*/1, blockId(2));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::TerminatorArity);
}

ZC_TEST("LIR structural verifier rejects an extern call with a dangling target") {
  Module module = externCallModule(zc::heapString("__zom_task_join"), 1, 1, blockId(7));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::DanglingBlockTarget);
}

template <typename T, typename... Rest>
zc::Vector<T> valuesOf(T first, Rest... rest) {
  zc::Vector<T> result;
  result.add(first);
  (result.add(rest), ...);
  return result;
}

zc::Vector<Operand> localUses(uint32_t count) {
  zc::Vector<Operand> result;
  for (uint32_t index = 0; index < count; ++index) { result.add(Operand::localUse(index + 1)); }
  return result;
}

ValueType floatCarrier(FloatFormat format) {
  auto value = ValueType::floating(format);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

Module variadicExternModule(ExternalSymbolKind kind, bool variadic,
                            zc::Vector<ValueType>&& fixedCarriers,
                            zc::Vector<NarrowInteger>&& fixedIntegers,
                            zc::Vector<ValueType>&& parameterCarriers,
                            zc::Vector<Operand>&& arguments,
                            zc::Vector<NarrowInteger>&& annotations,
                            AggregateTypeTable&& aggregateTypes = {}) {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  zc::Vector<Local> parameters;
  for (uint32_t index = 0; index < parameterCarriers.size(); ++index) {
    parameters.add(Local(index + 1, parameterCarriers[index]));
  }
  const uint32_t destination = static_cast<uint32_t>(parameters.size()) + 1;
  zc::Vector<Local> locals;
  locals.add(Local(destination, i32));
  zc::Vector<BasicBlock> blocks;
  auto call =
      Terminator::externCall(1, destination, zc::mv(arguments), blockId(2), zc::mv(annotations));
  blocks.add(BasicBlock(blockId(1), zc::Vector<Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  blocks.add(BasicBlock(blockId(2), zc::Vector<Statement>(), Terminator::returnLocal(destination)));
  zc::Vector<ExternalSymbol> symbols;
  symbols.add(ExternalSymbol(kind,
                             kind == ExternalSymbolKind::Runtime ? zc::str("__zom_variadic_probe")
                                                                 : zc::str("foreign_variadic"),
                             i32, zc::mv(fixedCarriers), NarrowInteger::None, zc::mv(fixedIntegers),
                             variadic));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("zom.variadic_owner"), i32,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(aggregateTypes), zc::mv(functions), {}, {}, zc::mv(symbols));
}

ZC_TEST("LIR structural verifier rejects a variadic runtime declaration") {
  Module module = variadicExternModule(ExternalSymbolKind::Runtime, /*variadic=*/true,
                                       valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32)),
                                       zc::Vector<NarrowInteger>(),
                                       valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32)),
                                       localUses(1), zc::Vector<NarrowInteger>());
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
}

ZC_TEST("LIR structural verifier rejects a variadic C declaration without fixed parameters") {
  Module module = variadicExternModule(ExternalSymbolKind::C, /*variadic=*/true,
                                       zc::Vector<ValueType>(), zc::Vector<NarrowInteger>(),
                                       valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32)),
                                       localUses(1), zc::Vector<NarrowInteger>());
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier accepts variadic C calls") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i8 = carrier(IntegerBitWidth::Bit8);
  const auto i16 = carrier(IntegerBitWidth::Bit16);
  const auto f64 = floatCarrier(FloatFormat::Binary64);
  {
    Module module = variadicExternModule(
        ExternalSymbolKind::C, true, valuesOf<ValueType>(i32), zc::Vector<NarrowInteger>(),
        valuesOf<ValueType>(i32, f64, i32), localUses(3), zc::Vector<NarrowInteger>());
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    Module module = variadicExternModule(
        ExternalSymbolKind::C, true, valuesOf<ValueType>(i32), zc::Vector<NarrowInteger>(),
        valuesOf<ValueType>(i32, i8, i16, i32, f64), localUses(5),
        valuesOf<NarrowInteger>(NarrowInteger::Signed, NarrowInteger::Unsigned, NarrowInteger::None,
                                NarrowInteger::None));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    Module module = variadicExternModule(ExternalSymbolKind::C, true, valuesOf<ValueType>(i32),
                                         zc::Vector<NarrowInteger>(), valuesOf<ValueType>(i32),
                                         localUses(1), zc::Vector<NarrowInteger>());
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
}

ZC_TEST("LIR structural verifier rejects variadic annotations on a fixed-arity call") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  Module module = variadicExternModule(ExternalSymbolKind::C, false, valuesOf<ValueType>(i32),
                                       zc::Vector<NarrowInteger>(), valuesOf<ValueType>(i32),
                                       localUses(1), valuesOf<NarrowInteger>(NarrowInteger::None));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects variadic call shape mismatches") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  {
    Module module = variadicExternModule(ExternalSymbolKind::C, true, valuesOf<ValueType>(i32, i32),
                                         zc::Vector<NarrowInteger>(), valuesOf<ValueType>(i32),
                                         localUses(1), zc::Vector<NarrowInteger>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::TerminatorArity);
  }
  {
    Module module = variadicExternModule(ExternalSymbolKind::C, true, valuesOf<ValueType>(i32),
                                         zc::Vector<NarrowInteger>(), valuesOf<ValueType>(i64),
                                         localUses(1), zc::Vector<NarrowInteger>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
}

ZC_TEST("LIR structural verifier rejects missing or mismatched variadic narrow annotations") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i8 = carrier(IntegerBitWidth::Bit8);
  {
    Module module = variadicExternModule(ExternalSymbolKind::C, true, valuesOf<ValueType>(i32),
                                         zc::Vector<NarrowInteger>(), valuesOf<ValueType>(i32, i8),
                                         localUses(2), zc::Vector<NarrowInteger>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    Module module = variadicExternModule(
        ExternalSymbolKind::C, true, valuesOf<ValueType>(i32), zc::Vector<NarrowInteger>(),
        valuesOf<ValueType>(i32, i8), localUses(2),
        valuesOf<NarrowInteger>(NarrowInteger::Signed, NarrowInteger::None));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  const auto expectRejected = [](ValueType variadicCarrier, NarrowInteger annotation) {
    Module module = variadicExternModule(
        ExternalSymbolKind::C, true, valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32)),
        zc::Vector<NarrowInteger>(),
        valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32), variadicCarrier), localUses(2),
        valuesOf<NarrowInteger>(annotation));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  };
  expectRejected(i8, NarrowInteger::None);
  expectRejected(i32, NarrowInteger::Signed);
  expectRejected(floatCarrier(FloatFormat::Binary64), NarrowInteger::Signed);
  expectRejected(carrier(IntegerBitWidth::Bit1), NarrowInteger::Signed);
  expectRejected(ValueType::pointer(0), NarrowInteger::Unsigned);
}

ZC_TEST("LIR structural verifier rejects a unit variadic argument") {
  Module module = variadicExternModule(
      ExternalSymbolKind::C, true, valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32)),
      zc::Vector<NarrowInteger>(),
      valuesOf<ValueType>(carrier(IntegerBitWidth::Bit32), ValueType::unit()), localUses(2),
      zc::Vector<NarrowInteger>());
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier validates registered variadic aggregate arguments") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto f32 = floatCarrier(FloatFormat::Binary32);
  const auto makeRegisteredModule = [&](zc::Vector<NarrowInteger>&& annotations) {
    AggregateTypeTable types;
    zc::Vector<AggregateField> fields;
    fields.add(AggregateField(zc::str("integer"), i32));
    fields.add(AggregateField(zc::str("floating"), f32));
    auto aggregate = types.intern(zc::mv(fields));
    ZC_REQUIRE(aggregate != zc::none);
    return variadicExternModule(ExternalSymbolKind::C, true, valuesOf<ValueType>(i32),
                                zc::Vector<NarrowInteger>(),
                                valuesOf<ValueType>(i32, ZC_REQUIRE_NONNULL(aggregate)),
                                localUses(2), zc::mv(annotations), zc::mv(types));
  };
  ZC_EXPECT(LirStructuralVerifier::verify(makeRegisteredModule({})) == zc::none);
  ZC_EXPECT(LirStructuralVerifier::verify(
                makeRegisteredModule(valuesOf<NarrowInteger>(NarrowInteger::None))) == zc::none);
  auto mismatch = LirStructuralVerifier::verify(
      makeRegisteredModule(valuesOf<NarrowInteger>(NarrowInteger::Signed)));
  ZC_REQUIRE(mismatch != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(mismatch).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("LIR structural verifier rejects an unregistered variadic aggregate constant") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  AggregateTypeTable foreign;
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("value"), i32));
  auto foreignAggregate = foreign.intern(zc::mv(fields));
  ZC_REQUIRE(foreignAggregate != zc::none);
  zc::Vector<Operand> members;
  members.add(Operand::constant(constant(i32, 1)));
  auto foreignConstant =
      AggregateConstant::from(foreign, ZC_REQUIRE_NONNULL(foreignAggregate), zc::mv(members));
  ZC_REQUIRE(foreignConstant != zc::none);
  zc::Vector<Operand> arguments;
  arguments.add(Operand::constant(constant(i32, 1)));
  arguments.add(Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(foreignConstant))));
  Module module = variadicExternModule(
      ExternalSymbolKind::C, true, valuesOf<ValueType>(i32), zc::Vector<NarrowInteger>(),
      zc::Vector<ValueType>(), zc::mv(arguments), valuesOf<NarrowInteger>(NarrowInteger::None));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

// --- Phase F4: pointer attributes and the comparison carrier matrix --------

Operand nullPointerOperand() {
  auto value = NullPointerConstant::from(ValueType::pointer(0));
  ZC_REQUIRE(value != zc::none);
  return Operand::constant(ZC_REQUIRE_NONNULL(value));
}

Operand floatOperand(FloatFormat format, uint64_t bits) {
  const auto carrier = ZC_REQUIRE_NONNULL(ValueType::floating(format));
  auto value = FloatConstant::from(carrier, bits);
  ZC_REQUIRE(value != zc::none);
  return Operand::constant(ZC_REQUIRE_NONNULL(value));
}

// One-block function whose single local is the one-bit compare result and is
// returned directly. The compare operands are constants.
Module compareConstantModule(ComparisonOp op, Operand left, Operand right) {
  const auto boolean = carrier(IntegerBitWidth::Bit1);
  zc::Vector<Statement> statements;
  statements.add(Statement::compare(1, op, zc::mv(left), zc::mv(right)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(1)));
  zc::Vector<Local> locals;
  locals.add(Local(1, boolean));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("compare.matrix"), boolean, {},
                         zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions));
}

ZC_TEST("Verifier admits pointer equality and unsigned ordering but rejects signed ordering") {
  for (const auto op : {ComparisonOp::Eq, ComparisonOp::Ne, ComparisonOp::ULt, ComparisonOp::ULe,
                        ComparisonOp::UGt, ComparisonOp::UGe}) {
    Module module = compareConstantModule(op, nullPointerOperand(), nullPointerOperand());
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  for (const auto op : {ComparisonOp::Lt, ComparisonOp::Le, ComparisonOp::Gt, ComparisonOp::Ge}) {
    Module module = compareConstantModule(op, nullPointerOperand(), nullPointerOperand());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
}

ZC_TEST("Verifier rejects unsigned ordering on float and ordering on one-bit integers") {
  Module floatUnsigned =
      compareConstantModule(ComparisonOp::ULt, floatOperand(FloatFormat::Binary32, 0),
                            floatOperand(FloatFormat::Binary32, 1));
  auto floatFinding = LirStructuralVerifier::verify(floatUnsigned);
  ZC_REQUIRE(floatFinding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(floatFinding).fault == LirVerificationFaultKind::CarrierMismatch);

  Module floatSigned =
      compareConstantModule(ComparisonOp::Lt, floatOperand(FloatFormat::Binary32, 0),
                            floatOperand(FloatFormat::Binary32, 1));
  ZC_EXPECT(LirStructuralVerifier::verify(floatSigned) == zc::none);

  const auto bit1 = carrier(IntegerBitWidth::Bit1);
  Module bit1Order = compareConstantModule(ComparisonOp::Lt, Operand::constant(constant(bit1, 0)),
                                           Operand::constant(constant(bit1, 1)));
  auto bit1Finding = LirStructuralVerifier::verify(bit1Order);
  ZC_REQUIRE(bit1Finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(bit1Finding).fault == LirVerificationFaultKind::CarrierMismatch);

  Module bit1Equality = compareConstantModule(
      ComparisonOp::Eq, Operand::constant(constant(bit1, 0)), Operand::constant(constant(bit1, 1)));
  ZC_EXPECT(LirStructuralVerifier::verify(bit1Equality) == zc::none);
}

ZC_TEST("Verifier rejects comparison of aggregate carriers") {
  AggregateTypeTable types;
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("value"), carrier(IntegerBitWidth::Bit32)));
  const auto aggregate = ZC_REQUIRE_NONNULL(types.intern(zc::mv(fields)));
  const auto boolean = carrier(IntegerBitWidth::Bit1);
  zc::Vector<Statement> statements;
  statements.add(
      Statement::compare(2, ComparisonOp::Eq, Operand::localUse(1), Operand::localUse(1)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(2)));
  zc::Vector<Local> locals;
  locals.add(Local(1, aggregate));
  locals.add(Local(2, boolean));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("compare.aggregate"), boolean, {},
                         zc::mv(locals), zc::mv(blocks)));
  Module module(zc::mv(types), zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

Module attributeModule(PointerAttributes parameterAttributes, ValueType parameterCarrier,
                       PointerAttributes returnAttributes = PointerAttributes{},
                       ValueType returnCarrier = ValueType::pointer(0)) {
  zc::Vector<Local> parameters;
  parameters.add(Local(1, parameterCarrier, parameterAttributes));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::Vector<Statement>(), Terminator::returnLocal(1)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("attributes.fn"), returnCarrier,
                         zc::mv(parameters), {}, zc::mv(blocks), returnAttributes));
  return Module(zc::mv(functions));
}

ZC_TEST("Verifier accepts sound reference pointer attributes") {
  PointerAttributes sound{true, 4, 4};
  Module module = attributeModule(sound, ValueType::pointer(0), sound);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("Verifier rejects pointer attributes on non-pointer carriers") {
  PointerAttributes attributes{true, 4, 4};
  Module module = attributeModule(attributes, carrier(IntegerBitWidth::Bit32), {},
                                  carrier(IntegerBitWidth::Bit32));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("Verifier rejects pointer attributes on a non-zero address space") {
  PointerAttributes attributes{true, 4, 4};
  Module module = attributeModule(attributes, ValueType::pointer(1));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("Verifier rejects non-power-of-two pointer alignment") {
  PointerAttributes attributes{true, 3, 0};
  Module module = attributeModule(attributes, ValueType::pointer(0));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("Verifier rejects dereferenceable bytes without non-null") {
  PointerAttributes attributes{false, 4, 8};
  Module module = attributeModule(attributes, ValueType::pointer(0));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("Verifier validates return pointer attributes independently of parameters") {
  PointerAttributes badReturn{true, 6, 0};
  Module module = attributeModule(PointerAttributes{}, ValueType::pointer(0), badReturn);
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

ZC_TEST("Verifier rejects pointer attributes on a function body local") {
  // Body locals are alloca slots; PointerAttributes are only legal on
  // parameters and the function return. A malformed non-empty record on a
  // body local must fail closed instead of being ignored.
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::Vector<Statement>(), Terminator::returnLocal(1)));
  zc::Vector<Local> locals;
  locals.add(Local(1, ValueType::pointer(0), PointerAttributes{true, 4, 4}));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(0), zc::heapString("attributes.body_local"),
                         ValueType::pointer(0), zc::Vector<Local>(), zc::mv(locals),
                         zc::mv(blocks)));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
}

// Builds one well-formed vtable module with a method slot and a drop slot.
Module vtableSlotModule(bool withTableAddress, VtableSlotRole role, uint32_t slotIndex,
                        FunctionLinkage thunkLinkage = FunctionLinkage::Internal,
                        ValueType thunkReturn = ValueType::unit(),
                        bool thunkPointerParameter = true, bool corruptBinding = false,
                        bool emptyDigest = false, bool unorderedMarkerKeys = false,
                        bool orderedMarkerKeys = false) {
  const auto interfaceDef = tests::testDefinition(0);
  const auto concrete = tests::testSemanticType(0);
  InterfaceInstanceId interfaceId(interfaceDef, zc::heapArray<identity::SemanticTypeId>(0));
  InterfaceVtableLayout layout(interfaceId.clone(), /*methods=*/1, /*ancestors=*/0,
                               zc::Vector<InterfaceInstanceId>(), /*total=*/2);
  MarkerBitmapProof proof;
  proof.concreteType = concrete;
  if (!emptyDigest) {
    proof.concreteTypeDigest = zc::heapArray<uint8_t>(1);
    proof.concreteTypeDigest[0] = 0x01;
  }
  proof.concreteSizeBytes = 8;
  proof.concreteAlignment = 8;
  for (uint32_t index = 0; index < 4; ++index) {
    zc::Array<uint8_t> markerKey;
    if (unorderedMarkerKeys || orderedMarkerKeys) {
      markerKey = zc::heapArray<uint8_t>(1);
      markerKey[0] = static_cast<uint8_t>(unorderedMarkerKeys ? 4 - index : index + 1);
    }
    proof.decisions.add(MarkerDecisionBinding(identity::DefId(), MarkerDecisionState::Unsatisfied,
                                              zc::heapArray<uint8_t>(0), zc::mv(markerKey)));
  }
  const auto snapshot = encodeMarkerSnapshot(proof);
  zc::Vector<uint32_t> entries;
  entries.add(0);
  Vtable table(1, interfaceId.clone(), identity::ImplId(), zc::mv(entries), zc::Vector<uint32_t>(),
               8, 8, proof.clone(), 1);
  DropRecipeBinding binding;
  binding.concreteSourceTypeId = concrete;
  binding.principalInterfaceId = interfaceId.clone();
  binding.vtableOrdinal = corruptBinding ? 0 : 1;
  binding.structuralComponentPlan = zc::heapArray<uint8_t>(1);
  binding.structuralComponentPlan[0] = 0x01;
  binding.markerSnapshot = zc::heapArray<uint8_t>(snapshot.asPtr());

  zc::Vector<Function> functions;
  {
    zc::Vector<Statement> statements;
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    locals.add(Local(2, ValueType::pointer(0)));
    if (withTableAddress) { statements.add(Statement::vtableAddr(1, 1)); }
    statements.add(Statement::vtableSlotLoad(2, 1, interfaceId.clone(), role, slotIndex));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                          Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 0))));
    functions.add(Function(tests::testDefinition(1), zc::heapString("vtable.call"),
                           carrier(IntegerBitWidth::Bit32), zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks)));
  }
  {
    zc::Vector<Local> parameters;
    parameters.add(
        Local(1, thunkPointerParameter ? ValueType::pointer(0) : carrier(IntegerBitWidth::Bit32)));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnVoid()));
    auto thunk =
        Function(tests::testDefinition(2), zc::heapString("zom.drop.thunk.0"), thunkReturn,
                 zc::mv(parameters), zc::Vector<Local>(), zc::mv(blocks), PointerAttributes{},
                 zc::Vector<FrameSentinelStorage>(), AbiSlotProvenance())
            .withLinkage(thunkLinkage);
    functions.add(zc::mv(thunk));
  }
  zc::Vector<InterfaceVtableLayout> layouts;
  layouts.add(zc::mv(layout));
  zc::Vector<Vtable> tables;
  tables.add(zc::mv(table));
  zc::Vector<DropRecipeBinding> bindings;
  bindings.add(zc::mv(binding));
  ModuleAbiMetadata metadata;
  return Module(AggregateTypeTable(), zc::mv(functions), zc::mv(tables), zc::Vector<GlobalData>(),
                zc::Vector<ExternalSymbol>(), zc::mv(layouts), zc::mv(bindings), zc::mv(metadata));
}

Module ownedDynJoinModule(bool differentOrigins) {
  AggregateTypeTable types;
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("data"), ValueType::pointer(0)));
  fields.add(AggregateField(zc::str("vtable"), ValueType::pointer(0)));
  auto carrierType = types.intern(zc::mv(fields));
  ZC_REQUIRE(carrierType != zc::none);
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrierType);
  InterfaceInstanceId interfaceId(tests::testDefinition(0),
                                  zc::heapArray<identity::SemanticTypeId>(0));
  InterfaceVtableLayout layout(interfaceId.clone(), /*methods=*/0, /*ancestors=*/0,
                               zc::Vector<InterfaceInstanceId>(), /*total=*/1);
  const auto provenance = [&](bool withPair) {
    zc::Maybe<InterfaceInstanceId> pair;
    if (withPair) pair = interfaceId.clone();
    return AbiSlotProvenance(AbiProvenance::ownedDyn(interfaceId.clone()), zc::mv(pair));
  };
  zc::Vector<Local> parameters;
  parameters.add(Local(1, carrier(IntegerBitWidth::Bit1)));
  parameters.add(
      Local(2, carrierValue, PointerAttributes{}, tests::testSemanticType(0), provenance(true)));
  parameters.add(
      Local(3, carrierValue, PointerAttributes{}, tests::testSemanticType(0), provenance(true)));
  zc::Vector<Local> locals;
  locals.add(
      Local(4, carrierValue, PointerAttributes{}, tests::testSemanticType(0), provenance(false)));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::Vector<Statement>(),
                        Terminator::condBranch(1, blockId(2), blockId(3))));
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::assign(4, Operand::localUse(2)));
    blocks.add(BasicBlock(blockId(2), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  {
    zc::Vector<Statement> statements;
    statements.add(Statement::assign(4, Operand::localUse(differentOrigins ? 3 : 2)));
    blocks.add(BasicBlock(blockId(3), zc::mv(statements), Terminator::gotoBlock(blockId(4))));
  }
  blocks.add(BasicBlock(blockId(4), zc::Vector<Statement>(), Terminator::returnLocal(4)));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(1), zc::heapString("zom.dyn_join"), carrierValue,
                         zc::mv(parameters), zc::mv(locals), zc::mv(blocks), PointerAttributes{},
                         zc::Vector<FrameSentinelStorage>(), provenance(true)));
  zc::Vector<InterfaceVtableLayout> layouts;
  layouts.add(zc::mv(layout));
  return Module(zc::mv(types), zc::mv(functions), zc::Vector<Vtable>(), zc::Vector<GlobalData>(),
                zc::Vector<ExternalSymbol>(), zc::mv(layouts));
}

Module forgedOwnedDynLoadModule() {
  AggregateTypeTable types;
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("data"), ValueType::pointer(0)));
  fields.add(AggregateField(zc::str("vtable"), ValueType::pointer(0)));
  auto carrierType = types.intern(zc::mv(fields));
  ZC_REQUIRE(carrierType != zc::none);
  const auto carrierValue = ZC_REQUIRE_NONNULL(carrierType);
  InterfaceInstanceId interfaceId(tests::testDefinition(0),
                                  zc::heapArray<identity::SemanticTypeId>(0));
  InterfaceVtableLayout layout(interfaceId.clone(), /*methods=*/0, /*ancestors=*/0,
                               zc::Vector<InterfaceInstanceId>(), /*total=*/1);
  zc::Vector<Local> parameters;
  parameters.add(Local(1, ValueType::pointer(0)));
  zc::Vector<Local> locals;
  locals.add(Local(2, carrierValue, PointerAttributes{}, tests::testSemanticType(0),
                   AbiSlotProvenance(AbiProvenance::ownedDyn(interfaceId.clone()), zc::none)));
  zc::Vector<Statement> statements;
  statements.add(Statement::loadField(2, 1, 0));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnVoid()));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(1), zc::heapString("zom.forged_load"),
                         ValueType::unit(), zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  zc::Vector<InterfaceVtableLayout> layouts;
  layouts.add(zc::mv(layout));
  return Module(zc::mv(types), zc::mv(functions), zc::Vector<Vtable>(), zc::Vector<GlobalData>(),
                zc::Vector<ExternalSymbol>(), zc::mv(layouts));
}

ZC_TEST("Verifier joins OwnedDyn pair origins only when all incoming paths agree") {
  auto sameFinding = LirStructuralVerifier::verify(ownedDynJoinModule(false));
  ZC_EXPECT(sameFinding == zc::none);
  auto differentFinding = LirStructuralVerifier::verify(ownedDynJoinModule(true));
  ZC_REQUIRE(differentFinding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(differentFinding).fault ==
            LirVerificationFaultKind::VtableProvenanceMismatch);
}

ZC_TEST(
    "Verifier rejects an Opaque-base LoadField forging an OwnedDyn pair in an ordinary function") {
  auto finding = LirStructuralVerifier::verify(forgedOwnedDynLoadModule());
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::VtableProvenanceMissing);
}

ZC_TEST("Verifier rejects empty concrete digests and unordered marker bindings") {
  auto digestFinding = LirStructuralVerifier::verify(
      vtableSlotModule(true, VtableSlotRole::Method, 0, FunctionLinkage::Internal,
                       ValueType::unit(), true, false, true));
  ZC_REQUIRE(digestFinding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(digestFinding).fault ==
            LirVerificationFaultKind::VtableProvenanceMissing);
  auto unorderedFinding = LirStructuralVerifier::verify(
      vtableSlotModule(true, VtableSlotRole::Method, 0, FunctionLinkage::Internal,
                       ValueType::unit(), true, false, false, true, false));
  ZC_REQUIRE(unorderedFinding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(unorderedFinding).fault ==
            LirVerificationFaultKind::VtableLayoutMismatch);
  auto orderedFinding = LirStructuralVerifier::verify(
      vtableSlotModule(true, VtableSlotRole::Method, 0, FunctionLinkage::Internal,
                       ValueType::unit(), true, false, false, false, true));
  ZC_EXPECT(orderedFinding == zc::none);
}

ZC_TEST("Verifier accepts a role-valid VtableSlotLoad from a verified vtable pointer") {
  auto finding = LirStructuralVerifier::verify(vtableSlotModule(true, VtableSlotRole::Method, 0));
  ZC_EXPECT(finding == zc::none);
  auto dropFinding = LirStructuralVerifier::verify(vtableSlotModule(true, VtableSlotRole::Drop, 1));
  ZC_EXPECT(dropFinding == zc::none);
}

ZC_TEST("Verifier rejects VtableSlotLoad with a mismatched role or out-of-range slot") {
  auto roleFinding = LirStructuralVerifier::verify(vtableSlotModule(true, VtableSlotRole::Drop, 0));
  ZC_REQUIRE(roleFinding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(roleFinding).fault ==
            LirVerificationFaultKind::VtableSlotRoleMismatch);
  auto rangeFinding =
      LirStructuralVerifier::verify(vtableSlotModule(true, VtableSlotRole::Method, 2));
  ZC_REQUIRE(rangeFinding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(rangeFinding).fault ==
            LirVerificationFaultKind::VtableSlotOutOfRange);
  auto provenanceFinding =
      LirStructuralVerifier::verify(vtableSlotModule(false, VtableSlotRole::Method, 0));
  ZC_REQUIRE(provenanceFinding != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(provenanceFinding).fault ==
            LirVerificationFaultKind::VtableProvenanceMismatch);
}

ZC_TEST("Verifier rejects external or wrong-signature drop thunks") {
  auto linkageFinding = LirStructuralVerifier::verify(
      vtableSlotModule(true, VtableSlotRole::Method, 0, FunctionLinkage::External));
  ZC_REQUIRE(linkageFinding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(linkageFinding).fault ==
            LirVerificationFaultKind::VtableDropThunkLinkageMismatch);
  auto returnFinding = LirStructuralVerifier::verify(vtableSlotModule(
      true, VtableSlotRole::Method, 0, FunctionLinkage::Internal, carrier(IntegerBitWidth::Bit32)));
  ZC_REQUIRE(returnFinding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(returnFinding).fault ==
            LirVerificationFaultKind::VtableDropThunkSignatureMismatch);
  auto parameterFinding = LirStructuralVerifier::verify(vtableSlotModule(
      true, VtableSlotRole::Method, 0, FunctionLinkage::Internal, ValueType::unit(), false));
  ZC_REQUIRE(parameterFinding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(parameterFinding).fault ==
            LirVerificationFaultKind::VtableDropThunkSignatureMismatch);
}

ZC_TEST("Verifier rejects mismatched drop recipe bindings") {
  auto bindingFinding = LirStructuralVerifier::verify(vtableSlotModule(
      true, VtableSlotRole::Method, 0, FunctionLinkage::Internal, ValueType::unit(), true, true));
  ZC_REQUIRE(bindingFinding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(bindingFinding).fault ==
            LirVerificationFaultKind::VtableDropThunkBindingMismatch);
}

Module globalsTestModule(zc::Vector<GlobalData>&& globals, zc::Vector<Local>&& locals,
                         zc::Vector<Statement>&& statements) {
  const auto resultCarrier = carrier(IntegerBitWidth::Bit32);
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                        Terminator::returnInteger(constant(resultCarrier, 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(100), zc::heapString("zom.global_test"),
                         resultCarrier, zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks)));
  return Module(zc::mv(functions), zc::Vector<Vtable>(), zc::mv(globals));
}

constexpr auto kGlobalDigest =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"_zc;

GlobalData sourceGlobalData(uint32_t ordinal, zc::String&& symbol, Operand value, uint32_t size = 4,
                            uint32_t alignment = 4, GlobalLinkage linkage = GlobalLinkage::Internal,
                            GlobalVisibility visibility = GlobalVisibility::Module,
                            bool sentinel = false) {
  return GlobalData(ordinal, zc::mv(value), zc::mv(symbol), GlobalStorageClass::ReadOnly, size,
                    alignment, tests::testSemanticType(0), linkage, visibility,
                    tests::testDefinition(ordinal), sentinel);
}

GlobalData helperGlobalData(uint32_t ordinal, zc::String&& symbol, Operand value, uint32_t size = 4,
                            uint32_t alignment = 4, bool sentinel = false) {
  return GlobalData(ordinal, zc::mv(value), zc::mv(symbol), GlobalStorageClass::ReadOnly, size,
                    alignment, identity::SemanticTypeId(), GlobalLinkage::Internal,
                    GlobalVisibility::Module, identity::DefId(), sentinel);
}

GlobalData sentinelGlobalData(uint32_t ordinal, uint32_t size = 1, uint32_t alignment = 1,
                              GlobalStorageClass storageClass = GlobalStorageClass::ReadOnly,
                              bool sourceBinding = true,
                              GlobalLinkage linkage = GlobalLinkage::Internal,
                              GlobalVisibility visibility = GlobalVisibility::Module) {
  auto value = Operand::constant(constant(carrier(IntegerBitWidth::Bit8), 0));
  if (sourceBinding) {
    return GlobalData(ordinal, zc::mv(value), zc::str("zom.global.", kGlobalDigest), storageClass,
                      size, alignment, tests::testSemanticType(0), linkage, visibility,
                      tests::testDefinition(ordinal), true);
  }
  return GlobalData(ordinal, zc::mv(value), zc::str("zom.helper.sentinel"), storageClass, size,
                    alignment, identity::SemanticTypeId(), linkage, visibility, identity::DefId(),
                    true);
}

ZC_TEST("Verifier accepts source and helper globals with natural geometry") {
  zc::Vector<GlobalData> globals;
  globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                               Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 7))));
  globals.add(helperGlobalData(2, zc::str("zom.helper.constant"),
                               Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 9))));
  auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("Verifier rejects malformed global symbols, provenance, and linkage metadata") {
  const auto i32Value = [&] {
    return Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1));
  };
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.short"), i32Value()));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value()));
    globals.add(helperGlobalData(2, zc::str("zom.global.", kGlobalDigest), i32Value()));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(helperGlobalData(1, zc::str("zom.global_test"), i32Value()));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(GlobalData(1, i32Value(), zc::str("zom.global.", kGlobalDigest),
                           GlobalStorageClass::ReadOnly, 4, 4, identity::SemanticTypeId(),
                           GlobalLinkage::Internal, GlobalVisibility::Module,
                           tests::testDefinition(1), false));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value(), 4, 4,
                                 GlobalLinkage::External, GlobalVisibility::Module));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest, "0"), i32Value()));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(helperGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value()));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(helperGlobalData(1, zc::str("__zom_reserved_global"), i32Value()));
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ExternSymbolNotInRuntimeDomain);
  }
}

ZC_TEST("Verifier enforces natural geometry and zero-sized sentinel storage rules") {
  const auto i32Value = [&] {
    return Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1));
  };
  const auto expectCarrierFault = [&](zc::Vector<GlobalData>&& globals) {
    auto module = globalsTestModule(zc::mv(globals), zc::Vector<Local>(), zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  };
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value(), 4, 3));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value(), 0, 1));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value(), 6, 4));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest), i32Value(), 4, 0));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1, 2, 1));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1, 1, 2));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1, 1, 1, GlobalStorageClass::Writable));
    expectCarrierFault(zc::mv(globals));
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1, 1, 1, GlobalStorageClass::ReadOnly, false));
    expectCarrierFault(zc::mv(globals));
  }
}

ZC_TEST("Verifier validates GlobalLoad and rejects sentinel reads and writes") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i8 = carrier(IntegerBitWidth::Bit8);
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 5))));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalLoad(1, 1));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 5))));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalLoad(1, 2));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 5))));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalAddr(1, 2));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 5))));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalAddr(1, 0));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 5))));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalLoad(1, 0));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 5))));
    zc::Vector<Local> locals;
    locals.add(Local(1, i8));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalLoad(1, 1));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1));
    zc::Vector<Local> locals;
    locals.add(Local(1, i8));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalLoad(1, 1));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    locals.add(Local(2, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalAddr(1, 1));
    statements.add(Statement::loadField(2, 1, 0));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sentinelGlobalData(1));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalAddr(1, 1));
    statements.add(Statement::storeField(1, Operand::constant(constant(i32, 0)), 0));
    auto module = globalsTestModule(zc::mv(globals), zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
}

ExternalGlobal externalGlobal(uint32_t ordinal, zc::String&& symbol, ValueType carrierType,
                              uint32_t sizeBytes = 4, uint32_t alignmentBytes = 4,
                              identity::DefId definition = identity::DefId()) {
  return ExternalGlobal(ordinal, zc::mv(symbol), carrierType, sizeBytes, alignmentBytes,
                        tests::testSemanticType(0), definition);
}

Module externalGlobalsTestModule(zc::Vector<GlobalData>&& globals,
                                 zc::Vector<ExternalGlobal>&& externals, zc::Vector<Local>&& locals,
                                 zc::Vector<Statement>&& statements) {
  const auto resultCarrier = carrier(IntegerBitWidth::Bit32);
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements),
                        Terminator::returnInteger(constant(resultCarrier, 0))));
  zc::Vector<Function> functions;
  functions.add(Function(tests::testDefinition(100), zc::heapString("zom.external_global_test"),
                         resultCarrier, zc::Vector<Local>(), zc::mv(locals), zc::mv(blocks)));
  return Module(AggregateTypeTable(), zc::mv(functions), zc::Vector<Vtable>(), zc::mv(globals),
                zc::Vector<ExternalSymbol>(), zc::Vector<InterfaceVtableLayout>(),
                zc::Vector<DropRecipeBinding>(), ModuleAbiMetadata(), zc::mv(externals));
}

ZC_TEST("Verifier accepts external read-only globals and rejects external writes") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i8 = carrier(IntegerBitWidth::Bit8);
  const auto digestSymbol = zc::str("zom.global.", kGlobalDigest);
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalLoad(1, 1));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalAddr(1, 1));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalAddr(1, 1));
    statements.add(Statement::storeField(1, Operand::constant(constant(i32, 7)), 0));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalLoad(1, 2));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalAddr(1, 0));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalAddr(1, 1));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, i8));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalLoad(1, 1));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  }
  (void)digestSymbol;
}

ZC_TEST("Provenance rejects out-of-range external global statements") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalAddr(1, 0));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = detail::verifyFunctionProvenance(module, module.functions()[0], 0);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::externalGlobalLoad(1, 2));
    auto module = externalGlobalsTestModule(zc::Vector<GlobalData>(), zc::mv(externals),
                                            zc::mv(locals), zc::mv(statements));
    auto finding = detail::verifyFunctionProvenance(module, module.functions()[0], 0);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
}

ZC_TEST("Verifier rejects malformed external global metadata") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto expectFault = [&](zc::Vector<GlobalData>&& globals,
                               zc::Vector<ExternalGlobal>&& externals,
                               LirVerificationFaultKind expected) {
    auto module = externalGlobalsTestModule(zc::mv(globals), zc::mv(externals), zc::Vector<Local>(),
                                            zc::Vector<Statement>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == expected);
  };
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(
        externalGlobal(1, zc::str("zom.global.short"), i32, 4, 4, tests::testDefinition(1)));
    expectFault(zc::Vector<GlobalData>(), zc::mv(externals),
                LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 7))));
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(2)));
    expectFault(zc::mv(globals), zc::mv(externals),
                LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 7))));
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", "0"_zc, kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    expectFault(zc::mv(globals), zc::mv(externals),
                LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 3, 4,
                                 tests::testDefinition(1)));
    expectFault(zc::Vector<GlobalData>(), zc::mv(externals),
                LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), ValueType::unit(), 4, 4,
                                 tests::testDefinition(1)));
    expectFault(zc::Vector<GlobalData>(), zc::mv(externals),
                LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(
        externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4, identity::DefId()));
    expectFault(zc::Vector<GlobalData>(), zc::mv(externals),
                LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<ExternalGlobal> externals;
    externals.add(externalGlobal(1, zc::str("zom.global.", kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    externals.add(externalGlobal(2, zc::str("zom.global.", "a"_zc, kGlobalDigest), i32, 4, 4,
                                 tests::testDefinition(1)));
    expectFault(zc::Vector<GlobalData>(), zc::mv(externals),
                LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  }
}

constexpr auto kInitDigestA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_zc;
constexpr auto kInitDigestB = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"_zc;

zc::String initSymbol(const zc::StringPtr digest) { return zc::str("zom.module.init.", digest); }

Function makeFunction(zc::String&& symbol, ValueType returnCarrier, zc::Vector<Local>&& parameters,
                      zc::Vector<Local>&& locals, zc::Vector<BasicBlock>&& blocks,
                      FunctionLinkage linkage = FunctionLinkage::External,
                      FunctionVisibility visibility = FunctionVisibility::Default) {
  auto function = Function(tests::testDefinition(0), zc::mv(symbol), returnCarrier,
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks));
  if (linkage == FunctionLinkage::Internal) {
    function = zc::mv(function).withLinkage(FunctionLinkage::Internal);
  }
  if (visibility == FunctionVisibility::Hidden) {
    function = zc::mv(function).withVisibility(FunctionVisibility::Hidden);
  }
  return function;
}

Module initFunctionModule(zc::String&& symbol, ValueType returnCarrier,
                          zc::Vector<Local>&& parameters, zc::Vector<Local>&& locals,
                          zc::Vector<BasicBlock>&& blocks, zc::Vector<GlobalData>&& globals,
                          ModuleInitializationInfo&& info,
                          FunctionLinkage linkage = FunctionLinkage::External,
                          FunctionVisibility visibility = FunctionVisibility::Hidden) {
  zc::Vector<Function> functions;
  functions.add(makeFunction(zc::mv(symbol), returnCarrier, zc::mv(parameters), zc::mv(locals),
                             zc::mv(blocks), linkage, visibility));
  return Module(AggregateTypeTable(), zc::mv(functions), zc::Vector<Vtable>(), zc::mv(globals),
                zc::Vector<ExternalSymbol>(), zc::Vector<InterfaceVtableLayout>(),
                zc::Vector<DropRecipeBinding>(), ModuleAbiMetadata(), zc::Vector<ExternalGlobal>(),
                zc::mv(info));
}

ModuleInitializationInfo moduleInitInfo(const zc::StringPtr digest) {
  ModuleInitializationInfo info;
  info.definesModuleInit = true;
  info.moduleInitSymbol = initSymbol(digest);
  return info;
}

ModuleInitializationInfo cloneModuleInitInfo(const ModuleInitializationInfo& info) {
  ModuleInitializationInfo copy;
  copy.definesModuleInit = info.definesModuleInit;
  copy.moduleInitSymbol = zc::str(info.moduleInitSymbol.asPtr());
  copy.emitsCoordinator = info.emitsCoordinator;
  for (const auto& symbol : info.coordinatorOrder) {
    copy.coordinatorOrder.add(zc::str(symbol.asPtr()));
  }
  copy.blockedInvalidEntry = info.blockedInvalidEntry;
  copy.invalidEntryName = zc::str(info.invalidEntryName.asPtr());
  return copy;
}

Module coordinatorModule(const ModuleInitializationInfo& info, bool duplicateSecondCall = false,
                         bool omitSecondCall = false, bool declareExternal = true) {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  zc::Vector<Local> locals;
  locals.add(Local(1, i32));
  zc::Vector<BasicBlock> initBlocks;
  initBlocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
  zc::Vector<Function> functions;
  functions.add(makeFunction(initSymbol(kInitDigestA), i32, zc::Vector<Local>(),
                             zc::Vector<Local>(), zc::mv(initBlocks), FunctionLinkage::External,
                             FunctionVisibility::Hidden));
  zc::Vector<BasicBlock> blocks;
  if (omitSecondCall) {
    blocks.add(BasicBlock(
        blockId(1), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::externCall(1, 1, zc::Vector<Operand>(), blockId(2)))));
    blocks.add(BasicBlock(blockId(2), zc::Vector<Statement>(),
                          Terminator::returnInteger(constant(i32, 0))));
  } else if (duplicateSecondCall) {
    blocks.add(BasicBlock(
        blockId(1), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::externCall(1, 1, zc::Vector<Operand>(), blockId(2)))));
    blocks.add(BasicBlock(
        blockId(2), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::externCall(1, 1, zc::Vector<Operand>(), blockId(3)))));
    blocks.add(BasicBlock(blockId(3), zc::Vector<Statement>(),
                          Terminator::returnInteger(constant(i32, 0))));
  } else {
    blocks.add(BasicBlock(
        blockId(1), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::externCall(1, 1, zc::Vector<Operand>(), blockId(2)))));
    blocks.add(BasicBlock(
        blockId(2), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::callFunction(0, 1, zc::Vector<Operand>(), blockId(3)))));
    blocks.add(BasicBlock(blockId(3), zc::Vector<Statement>(),
                          Terminator::returnInteger(constant(i32, 0))));
  }
  functions.add(makeFunction(zc::heapString("zom.module_init"), i32, zc::Vector<Local>(),
                             zc::mv(locals), zc::mv(blocks)));
  zc::Vector<ExternalSymbol> externals;
  if (declareExternal) {
    externals.add(ExternalSymbol(ExternalSymbolKind::ModuleInitializer, initSymbol(kInitDigestB),
                                 i32, zc::Vector<ValueType>()));
  }
  return Module(AggregateTypeTable(), zc::mv(functions), zc::Vector<Vtable>(),
                zc::Vector<GlobalData>(), zc::mv(externals), zc::Vector<InterfaceVtableLayout>(),
                zc::Vector<DropRecipeBinding>(), ModuleAbiMetadata(), zc::Vector<ExternalGlobal>(),
                cloneModuleInitInfo(info));
}

GlobalData writableGlobal(uint32_t ordinal, const zc::StringPtr digest, ValueType valueCarrier) {
  return GlobalData(ordinal, Operand::constant(constant(valueCarrier, 0)),
                    zc::str("zom.global.", digest), GlobalStorageClass::Writable, 4, 4,
                    tests::testSemanticType(0), GlobalLinkage::Internal, GlobalVisibility::Module,
                    tests::testDefinition(ordinal), false);
}

ModuleInitializationInfo coordinatorInfo(bool swapped) {
  auto info = moduleInitInfo(kInitDigestA);
  info.emitsCoordinator = true;
  info.coordinatorOrder.add(initSymbol(swapped ? kInitDigestA : kInitDigestB));
  info.coordinatorOrder.add(initSymbol(swapped ? kInitDigestB : kInitDigestA));
  return info;
}

ZC_TEST("Verifier validates module initializer signature linkage and metadata") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), moduleInitInfo(kInitDigestA));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i64, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i64, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), moduleInitInfo(kInitDigestA));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerSignatureMismatch);
  }
  {
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i32));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::mv(parameters), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), moduleInitInfo(kInitDigestA));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerSignatureMismatch);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), moduleInitInfo(kInitDigestA),
                           FunctionLinkage::External, FunctionVisibility::Default);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerLinkageMismatch);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), moduleInitInfo(kInitDigestA),
                           FunctionLinkage::Internal, FunctionVisibility::Hidden);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerLinkageMismatch);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto module = initFunctionModule(zc::heapString("zom.helper"), i32, zc::Vector<Local>(),
                                     zc::Vector<Local>(), zc::mv(blocks), zc::Vector<GlobalData>(),
                                     ModuleInitializationInfo(), FunctionLinkage::External,
                                     FunctionVisibility::Hidden);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerLinkageMismatch);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), ModuleInitializationInfo());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerMetadataMismatch);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto info = moduleInitInfo(kInitDigestB);
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), zc::mv(info));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerMetadataMismatch);
  }
  {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    auto info = moduleInitInfo(kInitDigestA);
    info.emitsCoordinator = true;
    info.coordinatorOrder.add(initSymbol(kInitDigestA));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::Vector<Local>(),
                           zc::mv(blocks), zc::Vector<GlobalData>(), zc::mv(info));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerMetadataMismatch);
  }
}

ZC_TEST("Verifier enforces coordinator signature order uniqueness and declarations") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  auto info = coordinatorInfo(false);
  {
    auto module = coordinatorModule(info);
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    auto swapped = coordinatorInfo(true);
    auto module = coordinatorModule(swapped);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerCallOrderMismatch);
  }
  {
    auto module = coordinatorModule(info, /*duplicateSecondCall=*/true);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerDuplicateCall);
  }
  {
    auto module = coordinatorModule(info, /*duplicateSecondCall=*/false,
                                    /*omitSecondCall=*/true);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerCallOrderMismatch);
  }
  {
    auto duplicateTargets = moduleInitInfo(kInitDigestA);
    duplicateTargets.emitsCoordinator = true;
    duplicateTargets.coordinatorOrder.add(initSymbol(kInitDigestB));
    duplicateTargets.coordinatorOrder.add(initSymbol(kInitDigestB));
    auto module = coordinatorModule(duplicateTargets);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerMetadataMismatch);
  }
  {
    auto module = coordinatorModule(info, false, false, /*declareExternal=*/false);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ExternSymbolOrdinalOutOfRange);
  }
  {
    auto noOrder = moduleInitInfo(kInitDigestA);
    noOrder.emitsCoordinator = true;
    auto module = coordinatorModule(noOrder);
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerMetadataMismatch);
  }
  {
    zc::Vector<BasicBlock> initBlocks;
    initBlocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    zc::Vector<Function> functions;
    functions.add(makeFunction(initSymbol(kInitDigestA), i32, zc::Vector<Local>(),
                               zc::Vector<Local>(), zc::mv(initBlocks), FunctionLinkage::External,
                               FunctionVisibility::Hidden));
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i32));
    zc::Vector<Local> locals;
    locals.add(Local(2, i32));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(
        blockId(1), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::externCall(1, 2, zc::Vector<Operand>(), blockId(2)))));
    blocks.add(BasicBlock(
        blockId(2), zc::Vector<Statement>(),
        ZC_ASSERT_NONNULL(Terminator::callFunction(0, 2, zc::Vector<Operand>(), blockId(3)))));
    blocks.add(BasicBlock(blockId(3), zc::Vector<Statement>(),
                          Terminator::returnInteger(constant(i32, 0))));
    functions.add(makeFunction(zc::heapString("zom.module_init"), i32, zc::mv(parameters),
                               zc::mv(locals), zc::mv(blocks)));
    zc::Vector<ExternalSymbol> externals;
    externals.add(ExternalSymbol(ExternalSymbolKind::ModuleInitializer, initSymbol(kInitDigestB),
                                 i32, zc::Vector<ValueType>()));
    auto signatureInfo = moduleInitInfo(kInitDigestA);
    signatureInfo.emitsCoordinator = true;
    signatureInfo.coordinatorOrder.add(initSymbol(kInitDigestB));
    signatureInfo.coordinatorOrder.add(initSymbol(kInitDigestA));
    auto module = Module(AggregateTypeTable(), zc::mv(functions), zc::Vector<Vtable>(),
                         zc::Vector<GlobalData>(), zc::mv(externals),
                         zc::Vector<InterfaceVtableLayout>(), zc::Vector<DropRecipeBinding>(),
                         ModuleAbiMetadata(), zc::Vector<ExternalGlobal>(), zc::mv(signatureInfo));
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerSignatureMismatch);
  }
  {
    const auto i64 = carrier(IntegerBitWidth::Bit64);
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnInteger(constant(i32, 0))));
    zc::Vector<Function> functions;
    functions.add(makeFunction(zc::heapString("zom.helper"), i32, zc::Vector<Local>(),
                               zc::Vector<Local>(), zc::mv(blocks)));
    zc::Vector<ExternalSymbol> externals;
    externals.add(ExternalSymbol(ExternalSymbolKind::ModuleInitializer, initSymbol(kInitDigestB),
                                 i64, zc::Vector<ValueType>()));
    auto module =
        Module(AggregateTypeTable(), zc::mv(functions), zc::Vector<Vtable>(),
               zc::Vector<GlobalData>(), zc::mv(externals), zc::Vector<InterfaceVtableLayout>(),
               zc::Vector<DropRecipeBinding>(), ModuleAbiMetadata(), zc::Vector<ExternalGlobal>());
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::ModuleInitializerSignatureMismatch);
  }
}

ZC_TEST("Verifier restricts GlobalStore to module initializers and writable bindings") {
  const auto i32 = carrier(IntegerBitWidth::Bit32);
  const auto i64 = carrier(IntegerBitWidth::Bit64);
  const auto expectFault = [&](Module&& module, LirVerificationFaultKind expected) {
    auto finding = LirStructuralVerifier::verify(module);
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault == expected);
  };
  {
    zc::Vector<GlobalData> globals;
    globals.add(writableGlobal(1, kInitDigestA, i32));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::assign(1, Operand::constant(constant(i32, 5))));
    statements.add(Statement::globalStore(1, Operand::localUse(1)));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks), zc::mv(globals), moduleInitInfo(kInitDigestA));
    ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(sourceGlobalData(1, zc::str("zom.global.", kGlobalDigest),
                                 Operand::constant(constant(i32, 0))));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalStore(1, Operand::constant(constant(i32, 5))));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks), zc::mv(globals), moduleInitInfo(kInitDigestA));
    expectFault(zc::mv(module), LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(GlobalData(1, Operand::constant(constant(i32, 0)), zc::str("zom.helper.zero"),
                           GlobalStorageClass::Writable, 4, 4, identity::SemanticTypeId(),
                           GlobalLinkage::Internal, GlobalVisibility::Module, identity::DefId(),
                           false));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalStore(1, Operand::constant(constant(i32, 5))));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks), zc::mv(globals), moduleInitInfo(kInitDigestA));
    expectFault(zc::mv(module), LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(writableGlobal(1, kInitDigestA, i32));
    zc::Vector<Local> locals;
    locals.add(Local(1, i64));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalStore(1, Operand::localUse(1)));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks), zc::mv(globals), moduleInitInfo(kInitDigestA));
    expectFault(zc::mv(module), LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(writableGlobal(1, kInitDigestA, i32));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalStore(2, Operand::constant(constant(i32, 5))));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks), zc::mv(globals), moduleInitInfo(kInitDigestA));
    expectFault(zc::mv(module), LirVerificationFaultKind::GlobalOrdinalOutOfRange);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(writableGlobal(1, kInitDigestA, i32));
    zc::Vector<Local> locals;
    locals.add(Local(1, ValueType::pointer(0)));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalAddr(1, 1));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    auto module =
        initFunctionModule(initSymbol(kInitDigestA), i32, zc::Vector<Local>(), zc::mv(locals),
                           zc::mv(blocks), zc::mv(globals), moduleInitInfo(kInitDigestA));
    expectFault(zc::mv(module), LirVerificationFaultKind::CarrierMismatch);
  }
  {
    zc::Vector<GlobalData> globals;
    globals.add(writableGlobal(1, kInitDigestA, i32));
    zc::Vector<Local> locals;
    locals.add(Local(1, i32));
    zc::Vector<Statement> statements;
    statements.add(Statement::globalStore(1, Operand::constant(constant(i32, 5))));
    zc::Vector<BasicBlock> blocks;
    blocks.add(
        BasicBlock(blockId(1), zc::mv(statements), Terminator::returnInteger(constant(i32, 0))));
    zc::Vector<Function> functions;
    functions.add(makeFunction(zc::heapString("zom.caller"), i32, zc::Vector<Local>(),
                               zc::mv(locals), zc::mv(blocks)));
    auto module =
        Module(AggregateTypeTable(), zc::mv(functions), zc::Vector<Vtable>(), zc::mv(globals));
    expectFault(zc::mv(module), LirVerificationFaultKind::ModuleInitializerCallOrderMismatch);
  }
}

}  // namespace
}  // namespace zomlang::compiler::lir
