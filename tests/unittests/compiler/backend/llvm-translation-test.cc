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
// the License.

// RFC 0021 O2/KR2.4 first vertical slice: build one verified scalar module
// initializer Built MIR shape, lower it to LIR, translate it to an LLVM module,
// and assert llvm::verifyModule reports no broken module (success) and the IR
// carries the expected `ret i32 42`. This test links LLVM and is built ONLY when
// ZOM_ENABLE_LLVM_BACKEND is ON.

#include <cstdio>

#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/source/source-snapshot.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/lir-store.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/lir/verify/translation-validator.h"
#include "compiler/mir/built-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::backend::llvm {
namespace {

mir::MirLocalId localId(uint32_t ordinal) {
  auto value = mir::MirLocalId::fromOrdinal(ordinal);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

mir::MirSourceScopeId scopeId(uint32_t ordinal) {
  auto value = mir::MirSourceScopeId::fromOrdinal(ordinal);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

mir::MirBlockId blockId(uint32_t ordinal) {
  auto value = mir::MirBlockId::fromOrdinal(ordinal);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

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

// A big-endian canonical magnitude for a small non-negative integer literal.
checker::signature::CanonicalConstValue integerConstant(uint8_t value) {
  auto magnitude = zc::heapArray<uint8_t>(1);
  magnitude[0] = value;
  return checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
      checker::signature::IntegerSign::NonNegative, zc::mv(magnitude)});
}

// An IEEE-754 bit pattern for a floating-point literal of the given width.
checker::signature::CanonicalConstValue floatConstant(bool binary32, uint64_t bits) {
  if (binary32) {
    return checker::checked::CanonicalConstValue::float32(static_cast<uint32_t>(bits));
  }
  return checker::checked::CanonicalConstValue::float64(bits);
}

mir::MirPlace resultPlace(mir::MirLocalId local, identity::SemanticTypeId type) {
  zc::Vector<mir::MirProjection> projections;
  return mir::MirPlace(local, type, zc::mv(projections), type);
}

// Build the exact verified scalar module-initializer MIR shape:
//   scope#1; local#1 = ModuleInitializerResult : i32;
//   block#1: StorageLive(local#1); local#1 = const 42; return move local#1;
mir::MirFunction buildScalarInitializer(identity::DefId owner, identity::SemanticTypeId i32,
                                        uint8_t constantValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::ModuleInitializerResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(1), span()));
  statements.add(mir::MirStatement::assign(
      resultPlace(localId(1), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(constantValue))),
      mir::MirInitializationKind::Initialize, span()));

  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::move(resultPlace(localId(1), i32)), span());

  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), zc::mv(terminator)});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::ModuleInitializer,
                          identity::DefinitionKind::Static,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Scalar module initializer lowers MIR -> LIR -> verified LLVM ret i32 42") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function = buildScalarInitializer(owner, i32, 42);

  // MIR -> LIR.
  auto lir = lir::MirToLirLowering::lowerScalarInitializer(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].returnCarrier().integerWidth() == lir::IntegerBitWidth::Bit32);

  // LIR -> LLVM, with mandatory verifyModule.
  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("ret i32 42"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));

  // RFC 0021 ObjectEmission: the verified module lowers to a non-empty native
  // object file. On this Linux host the bytes begin with the ELF magic
  // (0x7f 'E' 'L' 'F'); the emission path is the same host TargetMachine that
  // produced the data layout, so the object matches the verified IR.
  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// RFC 0021 aggregate first slice: a verified struct-local field-return function
// (`fn f() -> i32 { let p = P{42, 7}; return p.x; }`) lowers MIR -> LIR by
// folding the selected constant field to the existing single-block integer
// return, then translates to verified LLVM `ret i32 42`. No struct is
// materialized in LIR or LLVM. `structType` stands in for the struct's own
// semantic type: the field read is folded, so its layout is never inspected.
mir::MirFunction buildAggregateFieldFunction(identity::DefId owner,
                                             identity::SemanticTypeId structType,
                                             identity::SemanticTypeId i32,
                                             identity::DefId aggregate, identity::DefId fieldX,
                                             identity::DefId fieldY, uint8_t valueX,
                                             uint8_t valueY) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, structType,
                                      scopeId(1), span()});

  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      fieldX, mir::MirOperand::constant(i32, integerConstant(valueX))});
  elements.add(mir::MirNominalAggregateElement{
      fieldY, mir::MirOperand::constant(i32, integerConstant(valueY))});

  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(1), span()));
  statements.add(mir::MirStatement::assign(
      resultPlace(localId(1), structType),
      mir::MirRvalue::nominalAggregate(aggregate, structType, zc::mv(elements)),
      mir::MirInitializationKind::Initialize, span()));

  // return copy local#1.x : the field projection selects the constant element.
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::field(fieldX, structType, i32));
  auto fieldPlace = mir::MirPlace(localId(1), structType, zc::mv(projections), i32);
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::copy(zc::mv(fieldPlace)), span());

  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), zc::mv(terminator)});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Builds the whole-struct constant-return shape:
//   fn f() -> P { let p = P{valueX, valueY}; return p; }
// identical to buildAggregateFieldFunction except the return copies the whole
// struct local (zero projections) and the function result type is the struct.
mir::MirFunction buildAggregateReturnFunction(identity::DefId owner,
                                              identity::SemanticTypeId structType,
                                              identity::SemanticTypeId i32,
                                              identity::DefId aggregate, identity::DefId fieldX,
                                              identity::DefId fieldY, uint8_t valueX,
                                              uint8_t valueY) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, structType,
                                      scopeId(1), span()});

  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      fieldX, mir::MirOperand::constant(i32, integerConstant(valueX))});
  elements.add(mir::MirNominalAggregateElement{
      fieldY, mir::MirOperand::constant(i32, integerConstant(valueY))});

  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(1), span()));
  statements.add(mir::MirStatement::assign(
      resultPlace(localId(1), structType),
      mir::MirRvalue::nominalAggregate(aggregate, structType, zc::mv(elements)),
      mir::MirInitializationKind::Initialize, span()));

  // return copy local#1 : the whole struct, no projections.
  auto terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::copy(resultPlace(localId(1), structType)), span());

  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), zc::mv(terminator)});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          structType,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Whole-struct return lowers MIR -> LIR -> verified LLVM literal struct") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = typeContext.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = tests::testDefinition(1);
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto function =
      buildAggregateReturnFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);

  // MIR -> LIR: the whole struct lowers to a two-slot aggregate return.
  auto lir = lir::MirToLirLowering::lowerAggregateReturn(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_REQUIRE(lirModule.functions().size() == 1);
  ZC_REQUIRE(lirModule.functions()[0].blocks().size() == 1);
  const auto& terminator = lirModule.functions()[0].blocks()[0].terminator();
  ZC_EXPECT(terminator.kind() == lir::TerminatorKind::ReturnAggregate);
  ZC_REQUIRE(terminator.returnAggregateSlots().size() == 2);
  ZC_EXPECT(terminator.returnAggregateSlots()[0].bits() == 42);
  ZC_EXPECT(terminator.returnAggregateSlots()[1].bits() == 7);

  // LIR -> LLVM: end-to-end verified literal struct.
  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("insertvalue"_zc));
  ZC_EXPECT(ir.contains("ret { i32, i32 }"_zc));
}

ZC_TEST("Whole-struct return slots follow source-literal element order, not a sort") {
  // The emitted slot order is the source struct-literal property order preserved
  // through HIR and MIR, NOT the nominal declared field order (which the
  // signature facts discard by a digest sort) and NOT any value/DefId sort. Build
  // a literal whose first element's value is greater than the second's; the slots
  // must appear in that literal order, so slot[0] is the first element (100), not
  // the numerically smaller one.
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = typeContext.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = tests::testDefinition(1);
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto function =
      buildAggregateReturnFunction(owner, structType, i32, aggregate, fieldX, fieldY, 100, 3);

  auto lir = lir::MirToLirLowering::lowerAggregateReturn(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(ZC_REQUIRE_NONNULL(lir)) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, ZC_REQUIRE_NONNULL(lir),
                                                typeContext.semanticTypes()) == zc::none);
  const auto& terminator = ZC_REQUIRE_NONNULL(lir).functions()[0].blocks()[0].terminator();
  ZC_REQUIRE(terminator.returnAggregateSlots().size() == 2);
  // Slot order is the literal element order: the first element (100) stays first.
  ZC_EXPECT(terminator.returnAggregateSlots()[0].bits() == 100);
  ZC_EXPECT(terminator.returnAggregateSlots()[1].bits() == 3);
}

ZC_TEST("Whole-struct return lowering rejects the field-return shape") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = typeContext.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = tests::testDefinition(1);
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  // A field-return function (return place has one Field projection) is not the
  // whole-struct shape.
  auto field =
      buildAggregateFieldFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);
  ZC_EXPECT(lir::MirToLirLowering::lowerAggregateReturn(field, typeContext.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Aggregate field lowering rejects the whole-struct return shape") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = typeContext.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = tests::testDefinition(1);
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  // The whole-struct return (return place has zero projections) is not the
  // field-return shape.
  auto whole =
      buildAggregateReturnFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);
  ZC_EXPECT(lir::MirToLirLowering::lowerAggregateFieldInitializer(
                whole, typeContext.semanticTypes()) == zc::none);
}

ZC_TEST("Whole-struct return lowering rejects a scalar initializer") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto scalar = buildScalarInitializer(owner, i32, 42);
  ZC_EXPECT(lir::MirToLirLowering::lowerAggregateReturn(scalar, typeContext.semanticTypes()) ==
            zc::none);
}

ZC_TEST("Struct-local field return lowers MIR -> LIR -> verified LLVM ret i32 42") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structType = typeContext.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = tests::testDefinition(1);
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto function =
      buildAggregateFieldFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);

  // MIR -> LIR: the field read is folded to the scalar constant 42.
  auto lir =
      lir::MirToLirLowering::lowerAggregateFieldInitializer(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].returnCarrier().integerWidth() == lir::IntegerBitWidth::Bit32);

  // LIR -> LLVM, with mandatory verifyModule.
  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("ret i32 42"_zc));
}

ZC_TEST("Aggregate field lowering fails closed outside the verified shape") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  // A scalar module initializer is not the aggregate-field shape.
  auto scalar = buildScalarInitializer(owner, i32, 42);
  ZC_EXPECT(lir::MirToLirLowering::lowerAggregateFieldInitializer(
                scalar, typeContext.semanticTypes()) == zc::none);
}

// the LIR integer carrier width (I8/I16/I32/I64 and their unsigned peers), but
// only i32 was covered. Prove a narrow (i16) and a wide (i64) scalar module
// initializer lower MIR -> LIR -> verified LLVM IR -> a native ELF object, so
// the proven shape is no longer i32-only.
ZC_TEST("Scalar module initializers of non-i32 integer widths lower to a verified object") {
  struct WidthCase {
    type::semantic::PrimitiveKind kind;
    uint8_t value;
    zc::StringPtr expectedReturn;
  };
  const WidthCase cases[] = {
      {type::semantic::PrimitiveKind::I16, 7, "ret i16 7"_zc},
      {type::semantic::PrimitiveKind::I64, 9, "ret i64 9"_zc},
  };

  for (const auto& widthCase : cases) {
    tests::TestSemanticTypeContext typeContext;
    const auto carrier = typeContext.internPrimitive(widthCase.kind);
    const auto owner = tests::testDefinition(0);

    auto function = buildScalarInitializer(owner, carrier, widthCase.value);

    auto lir = lir::MirToLirLowering::lowerScalarInitializer(function, typeContext.semanticTypes());
    ZC_REQUIRE(lir != zc::none);
    const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
    ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
    ZC_EXPECT(lirModule.functions().size() == 1);

    LlvmTranslator translator;
    auto result = translator.translate(lirModule);
    ZC_EXPECT(result.verified());
    if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

    ZC_EXPECT(result.textualIr().contains(widthCase.expectedReturn));

    const auto object = result.objectCode();
    ZC_EXPECT(object.size() > 0);
    ZC_REQUIRE(object.size() >= 4);
    ZC_EXPECT(object[0] == 0x7f);
    ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
    ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
    ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
  }
}

// Build the verified four-block boolean-conditional return MIR shape:
//   fn f(cond: bool) -> i32 { if cond { return thenValue } else { return elseValue } }
//   local#1 = cond : bool (Parameter); local#2 = result : i32 (FunctionResult)
//   bb1: StorageLive(local#2); SwitchInt(copy local#1) [true -> bb2, false -> bb3], default bb3
//   bb2: local#2 = const thenValue; Goto(bb4)
//   bb3: local#2 = const elseValue; Goto(bb4)
//   bb4: return move local#2
mir::MirFunction buildConditionalReturn(identity::DefId owner, identity::SemanticTypeId boolType,
                                        identity::SemanticTypeId i32, uint8_t thenValue,
                                        uint8_t elseValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, boolType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  // Entry block: StorageLive(result) then SwitchInt on the boolean parameter.
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), blockId(3)});
  auto entryTerminator = mir::MirTerminator::switchInt(
      mir::MirOperand::copy(resultPlace(localId(1), boolType)), zc::mv(arms), blockId(3), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(
      mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(entryStatements), zc::mv(entryTerminator)});

  // Then/else blocks: assign the result constant, then jump to the join.
  auto armBlock = [&](uint32_t id, uint8_t value) {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        resultPlace(localId(2), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(value))),
        mir::MirInitializationKind::Initialize, span()));
    return mir::MirBasicBlock{blockId(id), scopeId(1), zc::mv(statements),
                              mir::MirTerminator::gotoTarget(blockId(4), span())};
  };
  blocks.add(armBlock(2, thenValue));
  blocks.add(armBlock(3, elseValue));

  // Join block: return the result local.
  zc::Vector<mir::MirStatement> joinStatements;
  blocks.add(mir::MirBasicBlock{blockId(4), scopeId(1), zc::mv(joinStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(2), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// O5/KR5.2 multi-block widening: a boolean-conditional `if cond { return A } else
// { return B }` diamond lowers MIR -> LIR -> verified LLVM IR -> a native ELF
// object. The backend grows from one block to a four-block diamond: an i1
// parameter, an alloca for the result, a conditional branch, a store per arm,
// and a load + return at the join.
ZC_TEST("Boolean-conditional diamond lowers to a verified multi-block LLVM function") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function = buildConditionalReturn(owner, boolType, i32, 7, 9);

  auto lir = lir::MirToLirLowering::lowerConditionalReturn(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].blocks().size() == 4);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 1);

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The diamond emits an i1 parameter, a conditional branch, an alloca, and the
  // two arm constants stored into it.
  ZC_EXPECT(ir.contains("i1 "_zc));
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("alloca"_zc));
  ZC_EXPECT(ir.contains("store i32 7"_zc));
  ZC_EXPECT(ir.contains("store i32 9"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// Builds one shared-receiver method callee with a four-block literal-arm
// conditional: receiver pointer local 1, bool condition parameter local 2,
// and FunctionResult local 3. The entry switches on the condition and each
// arm Initialize-assigns its literal before the join returns the result.
mir::MirFunction buildReceiverConditionalCallee(identity::DefId calleeOwner,
                                                identity::SemanticTypeId i32,
                                                identity::SemanticTypeId boolType,
                                                identity::SemanticTypeId receiverType,
                                                uint8_t thenValue, uint8_t elseValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, boolType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), blockId(3)});
  auto entryTerminator = mir::MirTerminator::switchInt(
      mir::MirOperand::copy(resultPlace(localId(2), boolType)), zc::mv(arms), blockId(3), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(
      mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(entryStatements), zc::mv(entryTerminator)});
  auto armBlock = [&](uint32_t id, uint8_t value) {
    zc::Vector<mir::MirStatement> statements;
    zc::Vector<mir::MirProjection> projections;
    statements.add(mir::MirStatement::assign(
        mir::MirPlace(localId(3), i32, zc::mv(projections), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(value))),
        mir::MirInitializationKind::Initialize, span()));
    return mir::MirBasicBlock{blockId(id), scopeId(1), zc::mv(statements),
                              mir::MirTerminator::gotoTarget(blockId(4), span())};
  };
  blocks.add(armBlock(2, thenValue));
  blocks.add(armBlock(3, elseValue));
  zc::Vector<mir::MirStatement> joinStatements;
  blocks.add(mir::MirBasicBlock{blockId(4), scopeId(1), zc::mv(joinStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  return mir::MirFunction{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Build the verified four-block comparison-driven conditional return MIR shape:
//   fn f(a: i32, b: i32) -> i32 { if a == b { return thenValue } else { return elseValue } }
//   local#1 = a : i32 (Parameter); local#2 = b : i32 (Parameter)
//   local#3 = result : i32 (FunctionResult); local#4 = temp : bool (Temporary)
//   bb1 entry: StorageLive(#3); StorageLive(#4); #4 = (copy #1 == copy #2);
//              SwitchInt(copy #4) [true -> bb2], default bb3
//   bb2 then:  #3 = const thenValue; Goto(bb4)
//   bb3 else:  #3 = const elseValue; Goto(bb4)
//   bb4 join:  return move #3
mir::MirFunction buildComparisonConditionalReturn(identity::DefId owner,
                                                  identity::SemanticTypeId boolType,
                                                  identity::SemanticTypeId integerType,
                                                  mir::MirComparisonOperator op, uint8_t thenValue,
                                                  uint8_t elseValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, integerType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, integerType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, integerType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(4), mir::MirLocalKind::Temporary, boolType,
                                      scopeId(1), span()});

  zc::Vector<mir::MirBasicBlock> blocks;

  // Entry: StorageLive(result), StorageLive(temp), temp = compare(a, b), SwitchInt(temp).
  auto tempPlace = [&]() {
    return mir::MirPlace(localId(4), boolType, zc::Vector<mir::MirProjection>(), boolType);
  };
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(3), span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(4), span()));
  entryStatements.add(mir::MirStatement::assign(
      tempPlace(),
      mir::MirRvalue::comparison(op, mir::MirOperand::copy(resultPlace(localId(1), integerType)),
                                 mir::MirOperand::copy(resultPlace(localId(2), integerType)),
                                 boolType),
      mir::MirInitializationKind::Initialize, span()));
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), blockId(3)});
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(entryStatements),
                                mir::MirTerminator::switchInt(mir::MirOperand::copy(tempPlace()),
                                                              zc::mv(arms), blockId(3), span())});

  auto armBlock = [&](uint32_t id, uint8_t value) {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        resultPlace(localId(3), integerType),
        mir::MirRvalue::use(mir::MirOperand::constant(integerType, integerConstant(value))),
        mir::MirInitializationKind::Initialize, span()));
    return mir::MirBasicBlock{blockId(id), scopeId(1), zc::mv(statements),
                              mir::MirTerminator::gotoTarget(blockId(4), span())};
  };
  blocks.add(armBlock(2, thenValue));
  blocks.add(armBlock(3, elseValue));

  zc::Vector<mir::MirStatement> joinStatements;
  blocks.add(
      mir::MirBasicBlock{blockId(4), scopeId(1), zc::mv(joinStatements),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), integerType)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          integerType,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// O5/KR5.2 multi-block widening (comparison-driven condition): an
// `if a == b { return X } else { return Y }` diamond lowers MIR -> LIR ->
// verified LLVM IR -> a native ELF object. This exercises the LIR Compare
// statement (-> LLVM icmp), integer value parameters threaded as LLVM args, and
// a CondBranch on a computed boolean temporary (not a parameter).
ZC_TEST("Comparison-driven conditional lowers to a verified multi-block LLVM function") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function =
      buildComparisonConditionalReturn(owner, boolType, i32, mir::MirComparisonOperator::Eq, 3, 4);

  auto lir =
      lir::MirToLirLowering::lowerEqualityConditionalReturn(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 2);

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("icmp eq"_zc));
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("store i32 3"_zc));
  ZC_EXPECT(ir.contains("store i32 4"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Integer ordering selects signed and unsigned LLVM predicates from MIR operand types") {
  struct ComparisonCase {
    mir::MirComparisonOperator mirOp;
    zc::StringPtr signedIr;
    zc::StringPtr unsignedIr;
  };
  const ComparisonCase cases[] = {
      {mir::MirComparisonOperator::Lt, "icmp slt i32"_zc, "icmp ult i32"_zc},
      {mir::MirComparisonOperator::Le, "icmp sle i32"_zc, "icmp ule i32"_zc},
      {mir::MirComparisonOperator::Gt, "icmp sgt i32"_zc, "icmp ugt i32"_zc},
      {mir::MirComparisonOperator::Ge, "icmp sge i32"_zc, "icmp uge i32"_zc},
  };
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto u32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::U32);
  for (const auto& compare : cases) {
    for (const auto type : {i32, u32}) {
      auto function = buildComparisonConditionalReturn(tests::testDefinition(0), boolType, type,
                                                       compare.mirOp, 3, 4);
      auto lowered = lir::MirToLirLowering::lowerEqualityConditionalReturn(
          function, typeContext.semanticTypes());
      ZC_REQUIRE(lowered != zc::none);
      const auto& module = ZC_REQUIRE_NONNULL(lowered);
      ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
      ZC_EXPECT(lir::TranslationValidator::validate(function, module,
                                                    typeContext.semanticTypes()) == zc::none);

      LlvmTranslator translator;
      auto result = translator.translate(module);
      ZC_REQUIRE(result.verified(), result.diagnostic());
      ZC_EXPECT(result.textualIr().contains(type == u32 ? compare.unsignedIr : compare.signedIr));
    }
  }
}

// Build the verified one-block arithmetic MIR shape:
//   fn f(a: i32) -> i32 { let r: i32 = a + 1; return r; }
//   local#1 = a : i32 (Parameter); local#2 = r : i32 (FunctionResult)
//   bb1: StorageLive(#2); #2 = copy #1 Add const 1; return move #2
mir::MirFunction buildArithmeticReturn(identity::DefId owner, identity::SemanticTypeId i32,
                                       mir::MirArithmeticOperator op) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(2), span()));
  statements.add(mir::MirStatement::assign(
      resultPlace(localId(2), i32),
      mir::MirRvalue::arithmetic(op, mir::MirOperand::copy(resultPlace(localId(1), i32)),
                                 mir::MirOperand::constant(i32, integerConstant(1)), i32),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::move(resultPlace(localId(2), i32)), span());

  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), zc::mv(terminator)});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST(
    "Sequential integer arithmetic lowers MIR -> LIR -> a verified LLVM add and an ELF object") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(60);

  auto function = buildArithmeticReturn(owner, i32, mir::MirArithmeticOperator::Add);

  auto lir = lir::MirToLirLowering::lowerArithmeticReturn(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 1);

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("add i32"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Integer division and remainder select signed and unsigned LLVM operations from MIR") {
  struct ArithmeticCase {
    mir::MirArithmeticOperator mirOp;
    zc::StringPtr signedIr;
    zc::StringPtr unsignedIr;
  };
  const ArithmeticCase cases[] = {
      {mir::MirArithmeticOperator::Div, "sdiv i32"_zc, "udiv i32"_zc},
      {mir::MirArithmeticOperator::Rem, "srem i32"_zc, "urem i32"_zc},
  };
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto u32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::U32);
  for (const auto& arithmetic : cases) {
    for (const auto type : {i32, u32}) {
      auto function = buildArithmeticReturn(tests::testDefinition(60), type, arithmetic.mirOp);
      auto lowered =
          lir::MirToLirLowering::lowerArithmeticReturn(function, typeContext.semanticTypes());
      ZC_REQUIRE(lowered != zc::none);
      const auto& module = ZC_REQUIRE_NONNULL(lowered);
      ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
      ZC_EXPECT(lir::TranslationValidator::validate(function, module,
                                                    typeContext.semanticTypes()) == zc::none);

      LlvmTranslator translator;
      auto result = translator.translate(module);
      ZC_REQUIRE(result.verified(), result.diagnostic());
      ZC_EXPECT(
          result.textualIr().contains(type == u32 ? arithmetic.unsignedIr : arithmetic.signedIr));
    }
  }
}

// Build the verified four-block conditional whose then-arm returns a parameter:
//   fn f(cond: bool, v: i32) -> i32 { if cond { return v } else { return elseValue } }
//   local#1 = cond : bool (Parameter); local#2 = v : i32 (Parameter)
//   local#3 = result : i32 (FunctionResult)
//   bb1: StorageLive(#3); SwitchInt(copy #1) [true -> bb2], default bb3
//   bb2: #3 = copy #2 (parameter place-use); Goto(bb4)
//   bb3: #3 = const elseValue; Goto(bb4)
//   bb4: return move #3
mir::MirFunction buildParameterArmConditional(identity::DefId owner,
                                              identity::SemanticTypeId boolType,
                                              identity::SemanticTypeId i32, uint8_t elseValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, boolType,
                                      scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::switchInt(mir::MirOperand::copy(resultPlace(localId(1), boolType)),
                                    zc::mv(arms), blockId(3), span())});

  // Then arm returns the integer parameter v (a place-use).
  zc::Vector<mir::MirStatement> thenStatements;
  thenStatements.add(mir::MirStatement::assign(
      resultPlace(localId(3), i32),
      mir::MirRvalue::use(mir::MirOperand::copy(resultPlace(localId(2), i32))),
      mir::MirInitializationKind::Initialize, span()));
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(thenStatements),
                                mir::MirTerminator::gotoTarget(blockId(4), span())});

  // Else arm returns a constant.
  zc::Vector<mir::MirStatement> elseStatements;
  elseStatements.add(mir::MirStatement::assign(
      resultPlace(localId(3), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(elseValue))),
      mir::MirInitializationKind::Initialize, span()));
  blocks.add(mir::MirBasicBlock{blockId(3), scopeId(1), zc::mv(elseStatements),
                                mir::MirTerminator::gotoTarget(blockId(4), span())});

  zc::Vector<mir::MirStatement> joinStatements;
  blocks.add(mir::MirBasicBlock{blockId(4), scopeId(1), zc::mv(joinStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(3), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// O5/KR5.2 multi-block widening (parameter-valued arm): a conditional whose arm
// returns an integer parameter lowers MIR -> LIR -> verified LLVM -> native ELF
// object. This exercises the `localUse` operand loading a parameter argument's
// alloca slot in an arm store.
ZC_TEST("Conditional with a parameter-returning arm lowers to a verified function") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function = buildParameterArmConditional(owner, boolType, i32, 8);

  auto lir = lir::MirToLirLowering::lowerConditionalReturn(function, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 2);

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("store i32 8"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// Build a verified callee (scalar constant-return) and caller (two-block
// Call+Return) pair for a same-module zero-argument direct call:
//   fn g() -> i32 { return calleeValue }
//   fn f() -> i32 { let x = g(); return x }
mir::MirFunction buildScalarReturnCallee(identity::DefId owner, identity::SemanticTypeId i32,
                                         uint8_t calleeValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;  // no locals
  zc::Vector<mir::MirStatement> statements;     // no statements
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(statements),
      mir::MirTerminator::returnValue(mir::MirOperand::constant(i32, integerConstant(calleeValue)),
                                      span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

mir::MirFunction buildLocalCallCaller(identity::DefId owner, identity::DefId callee,
                                      identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, i32, scopeId(1), span()});

  zc::Vector<mir::MirBasicBlock> blocks;
  // Entry: StorageLive(local); Call(g, [], dest=local, normalTarget=bb2).
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(1), span()));
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(callee),
                               zc::Vector<mir::MirOperand>(), mir::MirCallEffect::noActivation(),
                               resultPlace(localId(1), i32), blockId(2), zc::none, span())});
  // Continuation: return the result local.
  zc::Vector<mir::MirStatement> contStatements;
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(contStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(1), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// O5/KR5.2 multi-block widening (same-module call): a zero-argument direct call
// `fn f() -> i32 { let x = g(); return x }` with a defined callee
// `fn g() -> i32 { return 5 }` lowers to a two-function LIR module that
// translates to verified LLVM IR (a `call` to a module-local defined function)
// and a native ELF object. Both functions are defined; no external/synthetic
// callee symbol is invented.
ZC_TEST("Same-module direct call lowers to a verified two-function LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildScalarReturnCallee(calleeOwner, i32, 5);
  auto caller = buildLocalCallCaller(callerOwner, calleeOwner, i32);

  auto lir = lir::MirToLirLowering::lowerCallModule(caller, callee, typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.callee"_zc));
  ZC_EXPECT(ir.contains("ret i32 5"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// O5/KR5.2 argument-carrying call: a same-module direct call passing one integer
// constant to a one-parameter callee that returns its parameter
// `fn id(x: i32) -> i32 { return x }`, `fn f() -> i32 { let r = id(9); return
// r }`, lowers to a two-function LIR module that translates to verified LLVM IR
// (a `call i32 @zom.callee(i32 9)`) and a native ELF object.
mir::MirFunction buildParameterReturnCallee(identity::DefId owner, identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> statements;  // no statements
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(1), i32)), span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

mir::MirFunction buildArgumentCallCaller(identity::DefId owner, identity::DefId callee,
                                         identity::SemanticTypeId i32, uint8_t argumentValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, i32, scopeId(1), span()});

  zc::Vector<mir::MirBasicBlock> blocks;
  // Entry: StorageLive(local); Call(id, [const argumentValue], dest=local, bb2).
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirOperand> arguments;
  arguments.add(mir::MirOperand::constant(i32, integerConstant(argumentValue)));
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(callee), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(1), i32),
                               blockId(2), zc::none, span())});
  // Continuation: return the result local.
  zc::Vector<mir::MirStatement> contStatements;
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(contStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(1), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Same-module call with one integer argument lowers to a verified LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildParameterReturnCallee(calleeOwner, i32);
  auto caller = buildArgumentCallCaller(callerOwner, calleeOwner, i32, 9);

  auto lir = lir::MirToLirLowering::lowerCallModuleWithArgument(caller, callee,
                                                                typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("i32 9"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.callee"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// By-value aggregate call:
//   fn first(p: Point) -> i32 { return p.x; }
//   fn entry() -> i32 { let p = Point { x: 40, y: 2 }; return first(p); }
// The nominal by-value argument flattens to two integer call arguments and the
// callee returns the projected field's parameter slot. The caller folds to the
// reserved no-argument zom.module_init entry, so the module is runnable.
mir::MirFunction buildByValueFieldCallee(identity::DefId owner, identity::SemanticTypeId structType,
                                         identity::SemanticTypeId i32, identity::DefId fieldX) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, structType,
                                      scopeId(1), span()});
  zc::Vector<mir::MirStatement> statements;  // no statements
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::field(fieldX, structType, i32));
  auto fieldPlace = mir::MirPlace(localId(1), structType, zc::mv(projections), i32);
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(statements),
      mir::MirTerminator::returnValue(mir::MirOperand::copy(zc::mv(fieldPlace)), span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

mir::MirFunction buildByValueAggregateCaller(identity::DefId owner, identity::DefId callee,
                                             identity::SemanticTypeId structType,
                                             identity::SemanticTypeId i32,
                                             identity::DefId aggregate, identity::DefId fieldX,
                                             identity::DefId fieldY) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, structType,
                                      scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});

  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(
      mir::MirNominalAggregateElement{fieldX, mir::MirOperand::constant(i32, integerConstant(40))});
  elements.add(
      mir::MirNominalAggregateElement{fieldY, mir::MirOperand::constant(i32, integerConstant(2))});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(1), span()));
  entryStatements.add(mir::MirStatement::assign(
      resultPlace(localId(1), structType),
      mir::MirRvalue::nominalAggregate(aggregate, structType, zc::mv(elements)),
      mir::MirInitializationKind::Initialize, span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  zc::Vector<mir::MirOperand> arguments;
  arguments.add(mir::MirOperand::copy(resultPlace(localId(1), structType)));
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(callee), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(2), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> contStatements;
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(contStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(2), i32)), span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("By-value aggregate call flattens fields to a verified two-function LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  // A stand-in nominal carrier: the lowering only inspects the i32 element and
  // result carriers, never the struct layout itself.
  const auto structType = typeContext.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  const auto aggregate = tests::testDefinition(2);
  const auto fieldX = tests::testDefinition(3);
  const auto fieldY = tests::testDefinition(4);

  auto callee = buildByValueFieldCallee(calleeOwner, structType, i32, fieldX);
  auto caller = buildByValueAggregateCaller(callerOwner, calleeOwner, structType, i32, aggregate,
                                            fieldX, fieldY);

  auto lir = lir::MirToLirLowering::lowerByValueAggregateCallModule(caller, callee,
                                                                    typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_REQUIRE(lirModule.functions().size() == 2);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.callee"_zc));
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("i32 40"_zc));
  ZC_EXPECT(ir.contains("i32 2"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// Parameter-argument call: `fn id(x: i32) -> i32 { return x }`,
// `fn f(input: i32) -> i32 { let r = id(input); return r }` lowers to a
// two-function LIR module whose call passes a load of the caller's parameter
// slot (not a constant), translating to verified LLVM IR (`call i32 ... %n`
// with no constant argument) and a native ELF object.
mir::MirFunction buildParameterArgumentCallCaller(identity::DefId owner, identity::DefId callee,
                                                  identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  // Local 1 is the caller's parameter; local 2 is the call-initialized result.
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::UserLocal, i32, scopeId(1), span()});

  zc::Vector<mir::MirBasicBlock> blocks;
  // Entry: StorageLive(result); Call(id, [copy param 1], dest=result, bb2).
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  zc::Vector<mir::MirOperand> arguments;
  arguments.add(mir::MirOperand::copy(resultPlace(localId(1), i32)));
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(callee), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(2), i32),
                               blockId(2), zc::none, span())});
  // Continuation: return the result local.
  zc::Vector<mir::MirStatement> contStatements;
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(contStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(2), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Same-module call forwarding its parameter argument lowers to verified LLVM") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildParameterReturnCallee(calleeOwner, i32);
  auto caller = buildParameterArgumentCallCaller(callerOwner, calleeOwner, i32);

  auto lir = lir::MirToLirLowering::lowerCallModuleWithArgument(caller, callee,
                                                                typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  // The caller loads its incoming parameter slot and forwards the loaded value,
  // so the call takes an SSA register argument rather than an integer constant.
  ZC_EXPECT(ir.contains("load"_zc));
  ZC_EXPECT(!ir.contains("(i32 0)"_zc));
  ZC_EXPECT(ir.contains("zom.caller"_zc));
  ZC_EXPECT(ir.contains("zom.callee"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// Return-position parameter-argument call: `fn id(x: i32) -> i32 { return x }`,
// `fn f(input: i32) -> i32 { return id(input) }` lowers to a two-function
// LIR module. The caller is one Parameter local, a Temporary (the call
// destination), and a FunctionResult: entry StorageLive(temp) + Call(dest=temp),
// continuation StorageLive(result) + Assign(result = move temp) + StorageDead(temp)
// + Return(result). The call argument is a copy of the parameter slot.
mir::MirFunction buildParameterArgumentReturnCaller(identity::DefId owner, identity::DefId callee,
                                                    identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirBasicBlock> blocks;
  // Entry: StorageLive(temporary); Call(id, [copy param 1], dest=temporary, bb2).
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  zc::Vector<mir::MirOperand> arguments;
  arguments.add(mir::MirOperand::copy(resultPlace(localId(1), i32)));
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(callee), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(2), i32),
                               blockId(2), zc::none, span())});
  // Continuation: materialize the function result from the temporary and return it.
  zc::Vector<mir::MirStatement> continuationStatements;
  continuationStatements.add(mir::MirStatement::storageLive(localId(3), span()));
  continuationStatements.add(mir::MirStatement::assign(
      resultPlace(localId(3), i32),
      mir::MirRvalue::use(mir::MirOperand::move(resultPlace(localId(2), i32))),
      mir::MirInitializationKind::Initialize, span()));
  continuationStatements.add(mir::MirStatement::storageDead(localId(2), span()));
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuationStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::copy(resultPlace(localId(3), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Same-module return call forwarding its parameter argument lowers to verified LLVM") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(2);
  const auto calleeOwner = tests::testDefinition(3);

  auto callee = buildParameterReturnCallee(calleeOwner, i32);
  auto caller = buildParameterArgumentReturnCaller(callerOwner, calleeOwner, i32);

  auto lir = lir::MirToLirLowering::lowerCallModuleWithArgument(caller, callee,
                                                                typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  // The argument is the incoming parameter slot, never an integer constant.
  ZC_EXPECT(ir.contains("load"_zc));
  ZC_EXPECT(!ir.contains("(i32 0)"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Zero-argument call lowering rejects a callee whose owner differs from the call target") {
  // Regression: the caller's call targets a DIFFERENT definition than the callee
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  const auto wrongCallee = tests::testDefinition(2);

  auto callee = buildScalarReturnCallee(calleeOwner, i32, 5);
  // Caller's call.callee is wrongCallee, not calleeOwner.
  auto caller = buildLocalCallCaller(callerOwner, wrongCallee, i32);

  auto lir = lir::MirToLirLowering::lowerCallModule(caller, callee, typeContext.semanticTypes());
  ZC_EXPECT(lir == zc::none);
}

ZC_TEST("Argument call lowering rejects a callee whose owner differs from the call target") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  const auto wrongCallee = tests::testDefinition(2);

  auto callee = buildParameterReturnCallee(calleeOwner, i32);
  auto caller = buildArgumentCallCaller(callerOwner, wrongCallee, i32, 9);

  auto lir = lir::MirToLirLowering::lowerCallModuleWithArgument(caller, callee,
                                                                typeContext.semanticTypes());
  ZC_EXPECT(lir == zc::none);
}

ZC_TEST("MIR -> LIR lowering fails closed on a non-integer scalar initializer") {
  tests::TestSemanticTypeContext typeContext;
  // Bool is a scalar but not an integer carrier in this slice.
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = tests::testDefinition(0);

  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::ModuleInitializerResult,
                                      boolType, scopeId(1), span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(1), span()));
  statements.add(mir::MirStatement::assign(
      resultPlace(localId(1), boolType),
      mir::MirRvalue::use(mir::MirOperand::constant(
          boolType, checker::checked::CanonicalConstValue::boolean(true))),
      mir::MirInitializationKind::Initialize, span()));
  auto terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::move(resultPlace(localId(1), boolType)), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), zc::mv(terminator)});
  mir::MirFunction function{owner,
                            mir::MirFunctionKind::ModuleInitializer,
                            identity::DefinitionKind::Static,
                            boolType,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  auto lir = lir::MirToLirLowering::lowerScalarInitializer(function, typeContext.semanticTypes());
  ZC_EXPECT(lir == zc::none);
}

// Builds a single-block LIR function that returns a multi-slot integer bundle
// directly (the RFC 0021 carrier-bundle shape). The slots are i32 constants in
// the given order.
lir::Module buildAggregateReturnModule(zc::ArrayPtr<const uint64_t> slotValues) {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  const auto carrier = ZC_REQUIRE_NONNULL(i32);

  zc::Vector<lir::IntegerConstant> slots(slotValues.size());
  for (const auto value : slotValues) {
    auto constant = lir::IntegerConstant::from(carrier, value);
    ZC_REQUIRE(constant != zc::none);
    slots.add(ZC_REQUIRE_NONNULL(constant));
  }
  auto terminator = lir::Terminator::returnAggregate(zc::mv(slots));
  ZC_REQUIRE(terminator != zc::none);

  auto blockId = lir::LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(blockId != zc::none);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(blockId), ZC_REQUIRE_NONNULL(zc::mv(terminator))));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(70), zc::heapString("zom.module_init"), carrier,
                              zc::mv(blocks)));
  return lir::Module(zc::mv(functions));
}

ZC_TEST("Multi-slot aggregate return lowers to a verified LLVM literal struct") {
  const uint64_t values[] = {42, 7};
  auto module = buildAggregateReturnModule(zc::arrayPtr(values));

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  // Assert the structural shape (a literal two-field i32 struct built by two
  // insertvalue instructions and returned) rather than one brittle string.
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("insertvalue"_zc));
  ZC_EXPECT(ir.contains("i32 42, 0"_zc));
  ZC_EXPECT(ir.contains("i32 7, 1"_zc));
  ZC_EXPECT(ir.contains("ret { i32, i32 }"_zc));
}

ZC_TEST("Single-slot aggregate return lowers to a verified one-field struct") {
  const uint64_t values[] = {99};
  auto module = buildAggregateReturnModule(zc::arrayPtr(values));

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }
  ZC_EXPECT(result.textualIr().contains("{ i32 }"_zc));
  ZC_EXPECT(result.textualIr().contains("insertvalue"_zc));
}

ZC_TEST("Scalar integer return is unchanged by the aggregate return path") {
  // A single-block ReturnInteger function still returns a bare i32, proving the
  // literal-struct path does not perturb the scalar return.
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  const auto carrier = ZC_REQUIRE_NONNULL(i32);
  auto constant = lir::IntegerConstant::from(carrier, 5);
  ZC_REQUIRE(constant != zc::none);
  auto blockId = lir::LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(blockId != zc::none);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(blockId),
                             lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(constant))));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(70), zc::heapString("zom.module_init"), carrier,
                              zc::mv(blocks)));
  lir::Module module(zc::mv(functions));

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  ZC_EXPECT(result.textualIr().contains("ret i32 5"_zc));
  ZC_EXPECT(!result.textualIr().contains("insertvalue"_zc));
}

// KR1.4 fail-closed coverage: each production multi-block lowering must reject a
// structurally near-miss MIR function that violates exactly one of its own shape
// gates. The near-miss is otherwise a complete four-block function, so these
// prove genuine shape rejection rather than trivial empty-input handling.

// Diamond boundary: the entry block must hold exactly one statement (the result
// StorageLive). A near-miss with a second entry statement -- still a four-block
// SwitchInt diamond -- must be rejected (mir-to-lir.cc entry.statements.size()
// check). One statement is the diamond; three is the comparison shape; two is
// neither.
ZC_TEST("Boolean-conditional lowering fails closed on a two-statement entry block") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, boolType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  // The single injected violation: a second entry statement (a duplicate
  // StorageLive) that the one-statement diamond gate must reject.
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::switchInt(mir::MirOperand::copy(resultPlace(localId(1), boolType)),
                                    zc::mv(arms), blockId(3), span())});
  auto armBlock = [&](uint32_t id, uint8_t value) {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        resultPlace(localId(2), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(value))),
        mir::MirInitializationKind::Initialize, span()));
    return mir::MirBasicBlock{blockId(id), scopeId(1), zc::mv(statements),
                              mir::MirTerminator::gotoTarget(blockId(4), span())};
  };
  blocks.add(armBlock(2, 7));
  blocks.add(armBlock(3, 9));
  zc::Vector<mir::MirStatement> joinStatements;
  blocks.add(mir::MirBasicBlock{blockId(4), scopeId(1), zc::mv(joinStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(2), i32)), span())});
  mir::MirFunction function{owner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  ZC_EXPECT(lir::MirToLirLowering::lowerConditionalReturn(function, typeContext.semanticTypes()) ==
            zc::none);
}

// Comparison boundary: the entry's third statement must assign the boolean
// temporary from a Comparison rvalue. A near-miss that assigns the temporary from
// a plain Use (a copy) -- still a four-block, three-entry-statement diamond with
// the temporary local -- must be rejected (mir-to-lir.cc tempAssign.value.kind()
// check).
ZC_TEST("Comparison-driven conditional lowering fails closed on a non-comparison temporary") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(4), mir::MirLocalKind::Temporary, boolType,
                                      scopeId(1), span()});
  auto tempPlace = [&]() {
    return mir::MirPlace(localId(4), boolType, zc::Vector<mir::MirProjection>(), boolType);
  };
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(3), span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(4), span()));
  // The single injected violation: the boolean temporary is assigned from a Use
  // (a boolean constant) instead of the required Comparison rvalue. The local
  // layout is otherwise identical to the lowerable comparison shape (two i32
  // parameters, an i32 result, and a bool temporary), so only the rvalue kind
  // differs.
  entryStatements.add(mir::MirStatement::assign(
      tempPlace(),
      mir::MirRvalue::use(mir::MirOperand::constant(
          boolType, checker::checked::CanonicalConstValue::boolean(true))),
      mir::MirInitializationKind::Initialize, span()));
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(entryStatements),
                                mir::MirTerminator::switchInt(mir::MirOperand::copy(tempPlace()),
                                                              zc::mv(arms), blockId(3), span())});
  auto armBlock = [&](uint32_t id, uint8_t value) {
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        resultPlace(localId(3), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(value))),
        mir::MirInitializationKind::Initialize, span()));
    return mir::MirBasicBlock{blockId(id), scopeId(1), zc::mv(statements),
                              mir::MirTerminator::gotoTarget(blockId(4), span())};
  };
  blocks.add(armBlock(2, 3));
  blocks.add(armBlock(3, 4));
  zc::Vector<mir::MirStatement> joinStatements;
  blocks.add(mir::MirBasicBlock{blockId(4), scopeId(1), zc::mv(joinStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction function{owner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  ZC_EXPECT(lir::MirToLirLowering::lowerEqualityConditionalReturn(
                function, typeContext.semanticTypes()) == zc::none);
}

// KR5.2 S-call: a three-function LIR module (a same-module direct-call caller, its
// constant-return callee, and one standalone leaf that no call references)
// translates to a verified LLVM module. This pins, at the translator unit level,
// two properties the object-emission CLI (which only checks ELF magic) cannot:
// the leaf is emitted as its own defined function, and the caller's single call
// targets the callee, never the leaf. The module is built directly to isolate the
// translator from the MIR -> LIR selector. The `calleeIndex` is the callee's
// emission-order position (1), not the MIR array position.
lir::Module buildCallWithLeafModule() {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  const auto carrier = ZC_REQUIRE_NONNULL(i32);

  auto callerEntry = lir::LirBlockId::fromOrdinal(1);
  auto callerCont = lir::LirBlockId::fromOrdinal(2);
  auto calleeEntry = lir::LirBlockId::fromOrdinal(1);
  auto leafEntry = lir::LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(callerEntry != zc::none && callerCont != zc::none && calleeEntry != zc::none &&
             leafEntry != zc::none);

  auto calleeConstant = lir::IntegerConstant::from(carrier, 42);
  auto leafConstant = lir::IntegerConstant::from(carrier, 9);
  ZC_REQUIRE(calleeConstant != zc::none && leafConstant != zc::none);

  zc::Vector<lir::Function> functions;

  // Function 0: the caller. Its entry block calls emission-order index 1 (the
  // callee) storing the result into local ordinal 1, then continues to a return
  // of that local. The leaf at index 2 is never referenced.
  {
    zc::Vector<lir::BasicBlock> callerBlocks;
    zc::Vector<lir::Statement> entryStatements;
    zc::Vector<lir::Operand> noArguments;
    callerBlocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(callerEntry), zc::mv(entryStatements),
                                     ZC_REQUIRE_NONNULL(lir::Terminator::callFunction(
                                         /*calleeIndex=*/1, /*destinationOrdinal=*/1,
                                         zc::mv(noArguments), ZC_REQUIRE_NONNULL(callerCont)))));
    zc::Vector<lir::Statement> contStatements;
    callerBlocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(callerCont), zc::mv(contStatements),
                                     lir::Terminator::returnLocal(1)));
    zc::Vector<lir::Local> parameters;
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, carrier));
    functions.add(lir::Function(tests::testDefinition(71), zc::heapString("zom.caller"), carrier,
                                zc::mv(parameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning its integer constant.
  {
    zc::Vector<lir::BasicBlock> calleeBlocks;
    calleeBlocks.add(
        lir::BasicBlock(ZC_REQUIRE_NONNULL(calleeEntry),
                        lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    functions.add(lir::Function(tests::testDefinition(72), zc::heapString("zom.callee"), carrier,
                                zc::mv(calleeBlocks)));
  }

  // Function 2: the standalone leaf, a single block returning its integer
  // constant. It calls nothing and is called by nothing.
  {
    zc::Vector<lir::BasicBlock> leafBlocks;
    leafBlocks.add(
        lir::BasicBlock(ZC_REQUIRE_NONNULL(leafEntry),
                        lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    functions.add(lir::Function(tests::testDefinition(73), zc::heapString("zom.leaf"), carrier,
                                zc::mv(leafBlocks)));
  }

  return lir::Module(zc::mv(functions));
}

// Counts non-overlapping occurrences of `needle` in `haystack`.
size_t countOccurrences(zc::StringPtr haystack, zc::StringPtr needle) {
  size_t count = 0;
  size_t from = 0;
  const zc::ArrayPtr<const char> hay = haystack.asArray();
  const zc::ArrayPtr<const char> pin = needle.asArray();
  if (pin.size() == 0 || hay.size() < pin.size()) { return 0; }
  for (size_t i = 0; i + pin.size() <= hay.size(); ++i) {
    if (i < from) { continue; }
    bool match = true;
    for (size_t j = 0; j < pin.size(); ++j) {
      if (hay[i + j] != pin[j]) {
        match = false;
        break;
      }
    }
    if (match) {
      ++count;
      from = i + pin.size();
    }
  }
  return count;
}

ZC_TEST("Three-function call-with-leaf module translates with the leaf uncalled") {
  auto module = buildCallWithLeafModule();

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // All three functions are defined in the module.
  ZC_EXPECT(ir.contains("zom.caller"_zc));
  ZC_EXPECT(ir.contains("zom.callee"_zc));
  ZC_EXPECT(ir.contains("zom.leaf"_zc));

  // Exactly one call is emitted, and it targets the callee, never the leaf.
  ZC_EXPECT(countOccurrences(ir, "call i32"_zc) == 1);
  ZC_EXPECT(ir.contains("call i32 @zom.callee("_zc));
  ZC_EXPECT(!ir.contains("call i32 @zom.leaf("_zc));

  // The callee and the leaf each return their own integer constant.
  ZC_EXPECT(ir.contains("ret i32 42"_zc));
  ZC_EXPECT(ir.contains("ret i32 9"_zc));
}

// Shared-receiver inherent method call: a Method-sourced callee with one
// shared-reference receiver parameter returning a scalar constant 7, and a
// caller that initializes a one-field owner local, takes its address, calls the
// method with that pointer, and returns the result. Lowers to a verified LLVM
// module (`call i32 @zom.callee(ptr)`, `alloca ptr`, `ret i32 7`) and an ELF
// object; the caller folds to the runnable `zom.module_init` entry.
namespace {
identity::SemanticTypeId internTypeData(type::SemanticTypeStore& types,
                                        type::semantic::TypeData data) {
  auto canonical = types.canonicalizeClosed(zc::mv(data));
  ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
  auto interned = types.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  return interned.get<type::SemanticTypeInterned>().id;
}
}  // namespace

// Builds the callee half of a shared-receiver call. When fieldRead is true the
// callee returns a copy place-use of its receiver parameter reached through
// [Dereference, Field]; otherwise it returns a scalar constant.
mir::MirFunction buildSharedReceiverCallee(identity::DefId calleeOwner,
                                           identity::SemanticTypeId i32,
                                           identity::SemanticTypeId receiverType,
                                           identity::DefId fieldDef, bool fieldRead) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                      scopeId(1), span()});
  zc::Vector<mir::MirStatement> statements;
  mir::MirOperand returnOperand =
      mir::MirOperand::constant(i32, integerConstant(fieldRead ? 42 : 7));
  if (fieldRead) {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::dereference(receiverType, i32));
    projections.add(mir::MirProjection::field(fieldDef, i32, i32));
    returnOperand =
        mir::MirOperand::copy(mir::MirPlace(localId(1), receiverType, zc::mv(projections), i32));
  }
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                                mir::MirTerminator::returnValue(zc::mv(returnOperand), span())});
  return mir::MirFunction{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Builds one mutable-receiver callee that overwrites the receiver field with a
// constant and returns the same field: one projected Overwrite Assign followed
// by a [Dereference, Field] place-use return.
mir::MirFunction buildReceiverFieldWriteCallee(identity::DefId calleeOwner,
                                               identity::SemanticTypeId i32,
                                               identity::SemanticTypeId receiverType,
                                               identity::SemanticTypeId cellType,
                                               identity::DefId fieldDef) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                      scopeId(1), span()});
  zc::Vector<mir::MirBasicBlock> blocks;
  zc::Vector<mir::MirStatement> statements;
  {
    zc::Vector<mir::MirProjection> writeProjections;
    writeProjections.add(mir::MirProjection::dereference(receiverType, cellType));
    writeProjections.add(mir::MirProjection::field(fieldDef, cellType, i32));
    statements.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), receiverType, zc::mv(writeProjections), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(42))),
        mir::MirInitializationKind::Overwrite, span()));
  }
  zc::Vector<mir::MirProjection> returnProjections;
  returnProjections.add(mir::MirProjection::dereference(receiverType, cellType));
  returnProjections.add(mir::MirProjection::field(fieldDef, cellType, i32));
  auto returnOperand = mir::MirOperand::copy(
      mir::MirPlace(localId(1), receiverType, zc::mv(returnProjections), i32));
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                                mir::MirTerminator::returnValue(zc::mv(returnOperand), span())});
  return mir::MirFunction{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Builds one shared-receiver callee that binds one user local from a constant
// and returns it: one receiver parameter local, one user local, a StorageLive
// and an Initialize Assign of the constant, and a bare place-use return of the
// user local. The local folds away at LIR, leaving a constant-return callee.
mir::MirFunction buildReceiverScalarLocalCallee(identity::DefId calleeOwner,
                                                identity::SemanticTypeId i32,
                                                identity::SemanticTypeId receiverType) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                      scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::UserLocal, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> projections;
    statements.add(mir::MirStatement::assign(
        mir::MirPlace(localId(2), i32, zc::mv(projections), i32),
        mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(42))),
        mir::MirInitializationKind::Initialize, span()));
  }
  zc::Vector<mir::MirProjection> returnProjections;
  auto returnOperand =
      mir::MirOperand::copy(mir::MirPlace(localId(2), i32, zc::mv(returnProjections), i32));
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                                mir::MirTerminator::returnValue(zc::mv(returnOperand), span())});
  return mir::MirFunction{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Shared-receiver method call lowers MIR -> LIR -> verified LLVM with a pointer argument") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  // The pointer lowering is referent-agnostic; a shared reference to the folded
  // element carrier exercises the exact same LIR/LLVM pointer path as `&Cell`.
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: one receiver parameter local, single block returning constant 7.
  {
    mir::MirFunction callee =
        buildSharedReceiverCallee(calleeOwner, i32, receiverType, fieldDef, /*fieldRead=*/false);

    // Caller: owner local, shared borrow temporary, result temporary.
    zc::Vector<mir::MirSourceScope> callerScopes;
    callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> callerLocals;
    callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                              scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary,
                                              receiverType, scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32,
                                              scopeId(1), span()});
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        fieldDef, mir::MirOperand::constant(i32, integerConstant(0))});
    {
      zc::Vector<mir::MirProjection> projections;
      entry.add(mir::MirStatement::assign(
          mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
          mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
          mir::MirInitializationKind::Initialize, span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    {
      zc::Vector<mir::MirProjection> destinationProjections;
      zc::Vector<mir::MirProjection> sourceProjections;
      entry.add(mir::MirStatement::borrowCreation(
          mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
          mir::MirBorrowKind::Shared,
          mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    {
      zc::Vector<mir::MirProjection> projections;
      arguments.add(mir::MirOperand::copy(
          mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
    }
    zc::Vector<mir::MirBasicBlock> callerBlocks;
    callerBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                                 mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                                 blockId(2), zc::none, span())});
    zc::Vector<mir::MirStatement> continuation;
    callerBlocks.add(
        mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
    mir::MirFunction caller{callerOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(callerScopes),
                            zc::mv(callerLocals),
                            zc::mv(callerBlocks)};

    auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
    ZC_REQUIRE(lir != zc::none);
    const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
    {
      auto functions = zc::heapArray<const mir::MirFunction*>(2);
      functions[0] = &caller;
      functions[1] = &callee;
      ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) ==
                zc::none);
    }

    LlvmTranslator translator;
    auto result = translator.translate(lirModule);
    ZC_EXPECT(result.verified());
    if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("call i32"_zc));
    ZC_EXPECT(ir.contains("@zom.callee(ptr"_zc));
    ZC_EXPECT(ir.contains("alloca ptr"_zc));
    ZC_EXPECT(ir.contains("zom.module_init"_zc));
    ZC_EXPECT(ir.contains("ret i32 7"_zc));

    const auto object = result.objectCode();
    ZC_REQUIRE(object.size() >= 4);
    ZC_EXPECT(object[0] == 0x7f);
    ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
    ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
    ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
  }
}

ZC_TEST("Shared-receiver self-call chain lowers MIR -> LIR -> verified LLVM") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto forwarderOwner = tests::testDefinition(1);
  const auto leafOwner = tests::testDefinition(4);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Leaf: a shared-receiver Method with one pointer parameter whose single
  // block returns constant 42. Built directly so the constant is independent
  // of the fieldRead helper default.
  mir::MirFunction leaf = [&] {
    zc::Vector<mir::MirSourceScope> scopes;
    scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> locals;
    locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                        scopeId(1), span()});
    zc::Vector<mir::MirStatement> statements;
    zc::Vector<mir::MirBasicBlock> blocks;
    blocks.add(
        mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::constant(i32, integerConstant(42)), span())});
    return mir::MirFunction{leafOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Method,
                            i32,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};
  }();

  // Forwarder: one receiver Parameter and one result Temporary; storage-live the
  // result, call the leaf forwarding the receiver local, then return it.
  mir::MirFunction forwarder = [&] {
    zc::Vector<mir::MirSourceScope> scopes;
    scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> locals;
    locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                        scopeId(1), span()});
    locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, i32, scopeId(1),
                                        span()});
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    zc::Vector<mir::MirOperand> arguments;
    {
      zc::Vector<mir::MirProjection> projections;
      arguments.add(mir::MirOperand::copy(
          mir::MirPlace(localId(1), receiverType, zc::mv(projections), receiverType)));
    }
    zc::Vector<mir::MirBasicBlock> blocks;
    blocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(leafOwner), zc::mv(arguments),
                                 mir::MirCallEffect::noActivation(), resultPlace(localId(2), i32),
                                 blockId(2), zc::none, span())});
    zc::Vector<mir::MirStatement> continuation;
    blocks.add(
        mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::move(resultPlace(localId(2), i32)), span())});
    return mir::MirFunction{forwarderOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Method,
                            i32,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};
  }();

  // Caller: the standard owner/borrow/result receiver-call shape targeting the
  // forwarder.
  mir::MirFunction caller = [&] {
    zc::Vector<mir::MirSourceScope> callerScopes;
    callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> callerLocals;
    callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                              scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary,
                                              receiverType, scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32,
                                              scopeId(1), span()});
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        fieldDef, mir::MirOperand::constant(i32, integerConstant(0))});
    {
      zc::Vector<mir::MirProjection> projections;
      entry.add(mir::MirStatement::assign(
          mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
          mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
          mir::MirInitializationKind::Initialize, span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    {
      zc::Vector<mir::MirProjection> destinationProjections;
      zc::Vector<mir::MirProjection> sourceProjections;
      entry.add(mir::MirStatement::borrowCreation(
          mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
          mir::MirBorrowKind::Shared,
          mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    {
      zc::Vector<mir::MirProjection> projections;
      arguments.add(mir::MirOperand::copy(
          mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
    }
    zc::Vector<mir::MirBasicBlock> callerBlocks;
    callerBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(forwarderOwner),
                                 zc::mv(arguments), mir::MirCallEffect::noActivation(),
                                 resultPlace(localId(3), i32), blockId(2), zc::none, span())});
    zc::Vector<mir::MirStatement> continuation;
    callerBlocks.add(
        mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
    return mir::MirFunction{callerOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(callerScopes),
                            zc::mv(callerLocals),
                            zc::mv(callerBlocks)};
  }();

  auto lir = lir::MirToLirLowering::lowerReceiverSelfCallModule(caller, forwarder, leaf, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(3);
    functions[0] = &caller;
    functions[1] = &forwarder;
    functions[2] = &leaf;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.forwarder"_zc));
  ZC_EXPECT(ir.contains("zom.leaf"_zc));
  // Exactly two calls: module_init -> forwarder, forwarder -> leaf.
  ZC_EXPECT(countOccurrences(ir, "call i32"_zc) == 2);
  ZC_EXPECT(ir.contains("call i32 @zom.forwarder(ptr"_zc));
  ZC_EXPECT(ir.contains("call i32 @zom.leaf(ptr"_zc));
  ZC_EXPECT(ir.contains("ret i32 42"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver field read lowers MIR -> LIR -> verified LLVM through a pointer load") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  mir::MirFunction callee = buildSharedReceiverCallee(calleeOwner, i32, receiverType, fieldDef,
                                                      /*fieldRead=*/true);

  // Caller mirrors the pointer-argument test but stores the field value 42.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      fieldDef, mir::MirOperand::constant(i32, integerConstant(42))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.callee(ptr"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  // The callee loads the receiver pointer then the field; it has no literal
  // return.
  ZC_EXPECT(ir.contains("load ptr, ptr"_zc));
  ZC_EXPECT(ir.contains("load i32, ptr"_zc));
  ZC_EXPECT(!ir.contains("ret i32 7"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver method with one integer argument returns the argument") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: receiver parameter local 1 (pointer) and explicit i32 parameter
  // local 2; one empty block returning a bare place-use of local 2.
  zc::Vector<mir::MirSourceScope> calleeScopes;
  calleeScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> calleeLocals;
  calleeLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                            scopeId(1), span()});
  calleeLocals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> calleeStatements;
  {
    zc::Vector<mir::MirProjection> projections;
    zc::Vector<mir::MirBasicBlock> calleeBlocks;
    calleeBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(calleeStatements),
        mir::MirTerminator::returnValue(
            mir::MirOperand::copy(mir::MirPlace(localId(2), i32, zc::mv(projections), i32)),
            span())});
    mir::MirFunction callee{calleeOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Method,
                            i32,
                            span(),
                            zc::mv(calleeScopes),
                            zc::mv(calleeLocals),
                            zc::mv(calleeBlocks)};

    // Caller: owner local, shared borrow temporary, result temporary; the call
    // carries the receiver pointer and the constant argument 42.
    zc::Vector<mir::MirSourceScope> callerScopes;
    callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> callerLocals;
    callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                              scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary,
                                              receiverType, scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32,
                                              scopeId(1), span()});
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        fieldDef, mir::MirOperand::constant(i32, integerConstant(7))});
    {
      zc::Vector<mir::MirProjection> projections;
      entry.add(mir::MirStatement::assign(
          mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
          mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
          mir::MirInitializationKind::Initialize, span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    {
      zc::Vector<mir::MirProjection> destinationProjections;
      zc::Vector<mir::MirProjection> sourceProjections;
      entry.add(mir::MirStatement::borrowCreation(
          mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
          mir::MirBorrowKind::Shared,
          mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    {
      zc::Vector<mir::MirProjection> projections;
      arguments.add(mir::MirOperand::copy(
          mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
    }
    arguments.add(mir::MirOperand::constant(i32, integerConstant(42)));
    zc::Vector<mir::MirBasicBlock> callerBlocks;
    callerBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                                 mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                                 blockId(2), zc::none, span())});
    zc::Vector<mir::MirStatement> continuation;
    callerBlocks.add(
        mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
    mir::MirFunction caller{callerOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(callerScopes),
                            zc::mv(callerLocals),
                            zc::mv(callerBlocks)};

    auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
    ZC_REQUIRE(lir != zc::none);
    const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
    {
      auto functions = zc::heapArray<const mir::MirFunction*>(2);
      functions[0] = &caller;
      functions[1] = &callee;
      ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) ==
                zc::none);
    }

    LlvmTranslator translator;
    auto result = translator.translate(lirModule);
    ZC_EXPECT(result.verified());
    if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("call i32"_zc));
    ZC_EXPECT(ir.contains("@zom.callee(ptr %0, i32 %1)"_zc));
    ZC_EXPECT(ir.contains("i32 42"_zc));
    ZC_EXPECT(ir.contains("zom.module_init"_zc));
    // The callee returns its incoming argument slot, not a literal.
    ZC_EXPECT(!ir.contains("ret i32 42"_zc));

    const auto object = result.objectCode();
    ZC_REQUIRE(object.size() >= 4);
    ZC_EXPECT(object[0] == 0x7f);
    ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
    ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
    ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
  }
}

ZC_TEST("Shared-receiver method with parameter arithmetic returns the computed result") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: receiver pointer local 1, ordinary i32 parameter local 2, and
  // FunctionResult local 3; StorageLive(3), 3 = copy 2 Add const 1; return 3.
  zc::Vector<mir::MirSourceScope> calleeScopes;
  calleeScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> calleeLocals;
  calleeLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                            scopeId(1), span()});
  calleeLocals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  calleeLocals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, i32,
                                            scopeId(1), span()});
  zc::Vector<mir::MirStatement> calleeStatements;
  calleeStatements.add(mir::MirStatement::storageLive(localId(3), span()));
  {
    zc::Vector<mir::MirProjection> projections;
    calleeStatements.add(mir::MirStatement::assign(
        mir::MirPlace(localId(3), i32, zc::mv(projections), i32),
        mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Add,
                                   mir::MirOperand::copy(resultPlace(localId(2), i32)),
                                   mir::MirOperand::constant(i32, integerConstant(1)), i32),
        mir::MirInitializationKind::Initialize, span()));
  }
  zc::Vector<mir::MirBasicBlock> calleeBlocks;
  calleeBlocks.add(
      mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(calleeStatements),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction callee{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i32,
                          span(),
                          zc::mv(calleeScopes),
                          zc::mv(calleeLocals),
                          zc::mv(calleeBlocks)};

  // Caller: owner local, shared borrow temporary, result temporary; the call
  // carries the receiver pointer and the constant argument 41.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{fieldDef,
                                               mir::MirOperand::constant(i32, integerConstant(0))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  arguments.add(mir::MirOperand::constant(i32, integerConstant(41)));
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("add i32"_zc));
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.callee(ptr %0, i32 %1)"_zc));
  ZC_EXPECT(ir.contains("i32 41"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver method with receiver-field arithmetic returns the computed result") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: receiver pointer local 1 and FunctionResult local 2;
  // StorageLive(2), 2 = (copy [Dereference, Field] local 1) Add const 1;
  // return 2.
  zc::Vector<mir::MirSourceScope> calleeScopes;
  calleeScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> calleeLocals;
  calleeLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, receiverType,
                                            scopeId(1), span()});
  calleeLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::FunctionResult, i32,
                                            scopeId(1), span()});
  zc::Vector<mir::MirStatement> calleeStatements;
  calleeStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> projections;
    projections.add(mir::MirProjection::dereference(receiverType, cellType));
    projections.add(mir::MirProjection::field(fieldDef, cellType, i32));
    auto fieldOperand =
        mir::MirOperand::copy(mir::MirPlace(localId(1), receiverType, zc::mv(projections), i32));
    calleeStatements.add(mir::MirStatement::assign(
        mir::MirPlace(localId(2), i32, {}, i32),
        mir::MirRvalue::arithmetic(mir::MirArithmeticOperator::Add, zc::mv(fieldOperand),
                                   mir::MirOperand::constant(i32, integerConstant(1)), i32),
        mir::MirInitializationKind::Initialize, span()));
  }
  zc::Vector<mir::MirBasicBlock> calleeBlocks;
  calleeBlocks.add(
      mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(calleeStatements),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(2), i32)), span())});
  mir::MirFunction callee{calleeOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i32,
                          span(),
                          zc::mv(calleeScopes),
                          zc::mv(calleeLocals),
                          zc::mv(calleeBlocks)};

  // Caller: owner local initialized to 41, shared borrow temporary, result
  // temporary; the call carries only the receiver pointer.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      fieldDef, mir::MirOperand::constant(i32, integerConstant(41))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The callee loads the receiver field and increments it; the call carries
  // only the receiver pointer and there is no ordinary i32 argument.
  ZC_EXPECT(ir.contains("load i32, ptr"_zc));
  ZC_EXPECT(ir.contains("add i32"_zc));
  ZC_EXPECT(ir.contains("@zom.callee(ptr %0)"_zc));
  ZC_EXPECT(!ir.contains("@zom.callee(ptr %0, i32"_zc));
  ZC_EXPECT(ir.contains("i32 41"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST(
    "Mutating-receiver method call lowers MIR -> LIR -> verified LLVM with a pointer argument") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Mutable, cellType}));

  // Callee: one mutable receiver parameter local, single block returning
  // constant 7.
  mir::MirFunction callee =
      buildSharedReceiverCallee(calleeOwner, i32, receiverType, fieldDef, /*fieldRead=*/false);

  // Caller: owner local, mutable borrow temporary, result temporary; the call
  // effect activates the receiver borrow temporary.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{
      fieldDef, mir::MirOperand::constant(i32, integerConstant(42))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Mutable,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::activateMutableReceiver(localId(2)),
                               resultPlace(localId(3), i32), blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.callee(ptr"_zc));
  ZC_EXPECT(ir.contains("alloca ptr"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("ret i32 7"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Mutating-receiver field write-read lowers StoreField then LoadField") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Mutable, cellType}));

  // Callee: one mutable receiver parameter, one projected overwrite of the
  // field, one projected field read return.
  mir::MirFunction callee =
      buildReceiverFieldWriteCallee(calleeOwner, i32, receiverType, cellType, fieldDef);

  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{fieldDef,
                                               mir::MirOperand::constant(i32, integerConstant(0))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Mutable,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::activateMutableReceiver(localId(2)),
                               resultPlace(localId(3), i32), blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@zom.callee"_zc));
  // The write statement stores the immediate through the receiver pointer, and
  // the synthesized result slot then loads the same field.
  ZC_EXPECT(ir.contains("store i32 42, ptr"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Mutating unit receiver call lowers a void call before the field read") {
  // The void vertical: the caller aggregate-initializes one owner local, invokes
  // the mutating unit setter (its parameter is stored through the receiver and
  // it returns void), then invokes the shared getter and returns the field. The
  // MIR unit call-destination temporary is dropped by dense LIR renumbering, so
  // the setter call has no SSA result and lowers to `call void` / `ret void`.
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto unit = typeContext.internPrimitive(type::semantic::PrimitiveKind::Unit);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto setterOwner = tests::testDefinition(1);
  const auto getterOwner = tests::testDefinition(4);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto mutableReceiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Mutable, cellType}));
  const auto sharedReceiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Setter: mutable receiver plus i32 parameter, one projected Overwrite Assign
  // copying the parameter into the field, then a value-less unit Return.
  mir::MirFunction setter = [&] {
    zc::Vector<mir::MirSourceScope> scopes;
    scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> locals;
    locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter,
                                        mutableReceiverType, scopeId(1), span()});
    locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, i32, scopeId(1),
                                        span()});
    zc::Vector<mir::MirStatement> statements;
    {
      zc::Vector<mir::MirProjection> writeProjections;
      writeProjections.add(mir::MirProjection::dereference(mutableReceiverType, cellType));
      writeProjections.add(mir::MirProjection::field(fieldDef, cellType, i32));
      zc::Vector<mir::MirProjection> rhsProjections;
      statements.add(mir::MirStatement::assign(
          mir::MirPlace(localId(1), mutableReceiverType, zc::mv(writeProjections), i32),
          mir::MirRvalue::use(
              mir::MirOperand::copy(mir::MirPlace(localId(2), i32, zc::mv(rhsProjections), i32))),
          mir::MirInitializationKind::Overwrite, span()));
    }
    zc::Vector<mir::MirBasicBlock> blocks;
    blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                                  mir::MirTerminator::returnVoid(span())});
    return mir::MirFunction{setterOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Method,
                            unit,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};
  }();

  // Getter: shared receiver, zero statements, projected field-copy return.
  mir::MirFunction getter =
      buildSharedReceiverCallee(getterOwner, i32, sharedReceiverType, fieldDef,
                                /*fieldRead=*/true);

  // Caller: five MIR locals across three blocks; the unit destination temporary
  // (local 3) is dropped during lowering.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary,
                                            mutableReceiverType, scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, unit, scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(4), mir::MirLocalKind::Temporary,
                                            sharedReceiverType, scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(5), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});

  zc::Vector<mir::MirBasicBlock> callerBlocks;
  {
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        fieldDef, mir::MirOperand::constant(i32, integerConstant(0))});
    entry.add(mir::MirStatement::assign(
        resultPlace(localId(1), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), mutableReceiverType, zc::Vector<mir::MirProjection>{},
                      mutableReceiverType),
        mir::MirBorrowKind::Mutable,
        mir::MirPlace(localId(1), cellType, zc::Vector<mir::MirProjection>{}, cellType), span()));
    entry.add(mir::MirStatement::storageLive(localId(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    arguments.add(mir::MirOperand::copy(mir::MirPlace(
        localId(2), mutableReceiverType, zc::Vector<mir::MirProjection>{}, mutableReceiverType)));
    arguments.add(mir::MirOperand::constant(i32, integerConstant(42)));
    callerBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(setterOwner), zc::mv(arguments),
                                 mir::MirCallEffect::activateMutableReceiver(localId(2)),
                                 resultPlace(localId(3), unit), blockId(2), zc::none, span())});
  }
  {
    zc::Vector<mir::MirStatement> middle;
    middle.add(mir::MirStatement::storageLive(localId(4), span()));
    middle.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(4), sharedReceiverType, zc::Vector<mir::MirProjection>{},
                      sharedReceiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::Vector<mir::MirProjection>{}, cellType), span()));
    middle.add(mir::MirStatement::storageLive(localId(5), span()));
    zc::Vector<mir::MirOperand> arguments;
    arguments.add(mir::MirOperand::copy(mir::MirPlace(
        localId(4), sharedReceiverType, zc::Vector<mir::MirProjection>{}, sharedReceiverType)));
    callerBlocks.add(mir::MirBasicBlock{
        blockId(2), scopeId(1), zc::mv(middle),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(getterOwner), zc::mv(arguments),
                                 mir::MirCallEffect::noActivation(), resultPlace(localId(5), i32),
                                 blockId(3), zc::none, span())});
  }
  callerBlocks.add(
      mir::MirBasicBlock{blockId(3), scopeId(1), zc::Vector<mir::MirStatement>{},
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(5), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir =
      lir::MirToLirLowering::lowerReceiverVoidThenValueCallModule(caller, setter, getter, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(3);
    functions[0] = &caller;
    functions[1] = &setter;
    functions[2] = &getter;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The setter call carries no SSA result and the setter returns void; its
  // parameter (42 at the call site) is stored through the receiver pointer.
  ZC_EXPECT(ir.contains("call void"_zc));
  ZC_EXPECT(ir.contains("@zom.setter"_zc));
  ZC_EXPECT(ir.contains("i32 42"_zc));
  ZC_EXPECT(ir.contains("ret void"_zc));
  // The getter loads the field and the entry returns its i32 result.
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.getter"_zc));
  ZC_EXPECT(ir.contains("load i32"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver scalar local method folds the callee to a constant return") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: receiver parameter plus one constant-initialized user local.
  mir::MirFunction callee = buildReceiverScalarLocalCallee(calleeOwner, i32, receiverType);

  // Caller: owner local, shared borrow temporary, result temporary.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{fieldDef,
                                               mir::MirOperand::constant(i32, integerConstant(0))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  // The user local never becomes an LIR slot: the callee body is the constant
  // return, and the unused receiver pointer is its only parameter.
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@zom.callee"_zc));
  ZC_EXPECT(ir.contains("ret i32 42"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver scalar local mismatches fail closed before LIR emission") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // The callee Overwrites the user local instead of Initialize-assigning it;
  // that is not the admitted constant-local fold and must be rejected.
  mir::MirFunction callee = buildReceiverScalarLocalCallee(calleeOwner, i32, receiverType);
  callee.blocks[0].statements[1] = mir::MirStatement::assign(
      [&] {
        zc::Vector<mir::MirProjection> projections;
        return mir::MirPlace(localId(2), i32, zc::mv(projections), i32);
      }(),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(42))),
      mir::MirInitializationKind::Overwrite, span());

  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{fieldDef,
                                               mir::MirOperand::constant(i32, integerConstant(0))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};
  ZC_EXPECT(lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types) == zc::none);
}

ZC_TEST("Shared-receiver method conditional lowers to a verified multi-block callee") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: receiver pointer, bool condition parameter, and the four-block
  // literal-arm diamond.
  mir::MirFunction callee =
      buildReceiverConditionalCallee(calleeOwner, i32, boolType, receiverType, 42, 0);

  // Caller: owner local, shared borrow temporary, result temporary; the call
  // passes the receiver pointer and the constant bool argument.
  zc::Vector<mir::MirSourceScope> callerScopes;
  callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> callerLocals;
  callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                            scopeId(1), span()});
  callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary, receiverType,
                                            scopeId(1), span()});
  callerLocals.add(
      mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});
  zc::Vector<mir::MirStatement> entry;
  entry.add(mir::MirStatement::storageLive(localId(1), span()));
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{fieldDef,
                                               mir::MirOperand::constant(i32, integerConstant(0))});
  {
    zc::Vector<mir::MirProjection> projections;
    entry.add(mir::MirStatement::assign(
        mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
        mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
        mir::MirInitializationKind::Initialize, span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(2), span()));
  {
    zc::Vector<mir::MirProjection> destinationProjections;
    zc::Vector<mir::MirProjection> sourceProjections;
    entry.add(mir::MirStatement::borrowCreation(
        mir::MirPlace(localId(2), receiverType, zc::mv(destinationProjections), receiverType),
        mir::MirBorrowKind::Shared,
        mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
  }
  entry.add(mir::MirStatement::storageLive(localId(3), span()));
  zc::Vector<mir::MirOperand> arguments;
  {
    zc::Vector<mir::MirProjection> projections;
    arguments.add(mir::MirOperand::copy(
        mir::MirPlace(localId(2), receiverType, zc::mv(projections), receiverType)));
  }
  arguments.add(
      mir::MirOperand::constant(boolType, checker::checked::CanonicalConstValue::boolean(true)));
  zc::Vector<mir::MirBasicBlock> callerBlocks;
  callerBlocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entry),
      mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                               mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                               blockId(2), zc::none, span())});
  zc::Vector<mir::MirStatement> continuation;
  callerBlocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
  mir::MirFunction caller{callerOwner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(callerScopes),
                          zc::mv(callerLocals),
                          zc::mv(callerBlocks)};

  auto lir = lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule, types) == zc::none);
  }
  ZC_EXPECT(lirModule.functions()[1].blocks().size() == 4);
  ZC_EXPECT(lirModule.functions()[1].parameters().size() == 2);

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@zom.callee"_zc));
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("store i32 42"_zc));
  ZC_EXPECT(ir.contains("store i32 0"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Mutating-receiver mismatches fail closed before LIR emission") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = tests::testDefinition(2);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = i32;
  const auto sharedReceiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));
  const auto mutableReceiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Mutable, cellType}));

  // Case 1: a shared caller borrow handed to a mutable-receiver callee is a
  // caller/callee mutability disagreement; the producer refuses to lower it.
  {
    mir::MirFunction callee = buildSharedReceiverCallee(calleeOwner, i32, mutableReceiverType,
                                                        fieldDef, /*fieldRead=*/false);
    zc::Vector<mir::MirSourceScope> callerScopes;
    callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> callerLocals;
    callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                              scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary,
                                              sharedReceiverType, scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32,
                                              scopeId(1), span()});
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        fieldDef, mir::MirOperand::constant(i32, integerConstant(42))});
    {
      zc::Vector<mir::MirProjection> projections;
      entry.add(mir::MirStatement::assign(
          mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
          mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
          mir::MirInitializationKind::Initialize, span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    {
      zc::Vector<mir::MirProjection> destinationProjections;
      zc::Vector<mir::MirProjection> sourceProjections;
      entry.add(mir::MirStatement::borrowCreation(
          mir::MirPlace(localId(2), sharedReceiverType, zc::mv(destinationProjections),
                        sharedReceiverType),
          mir::MirBorrowKind::Shared,
          mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    {
      zc::Vector<mir::MirProjection> projections;
      arguments.add(mir::MirOperand::copy(
          mir::MirPlace(localId(2), sharedReceiverType, zc::mv(projections), sharedReceiverType)));
    }
    zc::Vector<mir::MirBasicBlock> callerBlocks;
    callerBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                                 mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                                 blockId(2), zc::none, span())});
    zc::Vector<mir::MirStatement> continuation;
    callerBlocks.add(
        mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
    mir::MirFunction caller{callerOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(callerScopes),
                            zc::mv(callerLocals),
                            zc::mv(callerBlocks)};

    ZC_EXPECT(lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types) == zc::none);
  }

  // Case 2: a mutable receiver borrow whose call carries no activation agrees on
  // carrier but disagrees on the call effect; the independent validator rejects
  // the malformed pair even though the LIR module itself is structurally valid.
  {
    mir::MirFunction callee = buildSharedReceiverCallee(calleeOwner, i32, mutableReceiverType,
                                                        fieldDef, /*fieldRead=*/false);
    zc::Vector<mir::MirSourceScope> callerScopes;
    callerScopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
    zc::Vector<mir::MirLocalDeclaration> callerLocals;
    callerLocals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, cellType,
                                              scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Temporary,
                                              mutableReceiverType, scopeId(1), span()});
    callerLocals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, i32,
                                              scopeId(1), span()});
    zc::Vector<mir::MirStatement> entry;
    entry.add(mir::MirStatement::storageLive(localId(1), span()));
    zc::Vector<mir::MirNominalAggregateElement> elements;
    elements.add(mir::MirNominalAggregateElement{
        fieldDef, mir::MirOperand::constant(i32, integerConstant(42))});
    {
      zc::Vector<mir::MirProjection> projections;
      entry.add(mir::MirStatement::assign(
          mir::MirPlace(localId(1), cellType, zc::mv(projections), cellType),
          mir::MirRvalue::nominalAggregate(structDef, cellType, zc::mv(elements)),
          mir::MirInitializationKind::Initialize, span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(2), span()));
    {
      zc::Vector<mir::MirProjection> destinationProjections;
      zc::Vector<mir::MirProjection> sourceProjections;
      entry.add(mir::MirStatement::borrowCreation(
          mir::MirPlace(localId(2), mutableReceiverType, zc::mv(destinationProjections),
                        mutableReceiverType),
          mir::MirBorrowKind::Mutable,
          mir::MirPlace(localId(1), cellType, zc::mv(sourceProjections), cellType), span()));
    }
    entry.add(mir::MirStatement::storageLive(localId(3), span()));
    zc::Vector<mir::MirOperand> arguments;
    {
      zc::Vector<mir::MirProjection> projections;
      arguments.add(mir::MirOperand::copy(mir::MirPlace(localId(2), mutableReceiverType,
                                                        zc::mv(projections), mutableReceiverType)));
    }
    zc::Vector<mir::MirBasicBlock> callerBlocks;
    // The malformed part: mutable borrow, but NoActivation on the call.
    callerBlocks.add(mir::MirBasicBlock{
        blockId(1), scopeId(1), zc::mv(entry),
        mir::MirTerminator::call(mir::MirCallableIdentity::source(calleeOwner), zc::mv(arguments),
                                 mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32),
                                 blockId(2), zc::none, span())});
    zc::Vector<mir::MirStatement> continuation;
    callerBlocks.add(
        mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuation),
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::move(resultPlace(localId(3), i32)), span())});
    mir::MirFunction caller{callerOwner,
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i32,
                            span(),
                            zc::mv(callerScopes),
                            zc::mv(callerLocals),
                            zc::mv(callerBlocks)};

    // The producer must already refuse this disagreement.
    ZC_EXPECT(lir::MirToLirLowering::lowerReceiverCallModule(caller, callee, types) == zc::none);
  }
}

// --- LIR aggregate SSA lowering to LLVM ----------------------------------
//
// The aggregate SSA carrier (ValueTypeKind::Aggregate), AggregateConstant,
// and the ExtractField / InsertField statements lower to LLVM first-class
// aggregates: a literal StructType, a ConstantStruct, and extractvalue /
// insertvalue. These tests build the LIR module directly (the same shapes the
// LIR structural verifier accepts in lir-aggregate-test.cc) and assert the
// translator emits a verified module plus a native ELF object. Production
// MIR -> LIR lowering does not yet emit aggregates; this is the translator's
// readiness for the enum-destructure and dyn live-erase tracks.

// A two-field aggregate carrier {x: i32, y: i32}.
lir::ValueType aggregatePairCarrier() {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  zc::Vector<lir::AggregateField> fields;
  fields.add(lir::AggregateField{zc::heapString("x"), ZC_REQUIRE_NONNULL(i32)});
  fields.add(lir::AggregateField{zc::heapString("y"), ZC_REQUIRE_NONNULL(i32)});
  auto aggregate = lir::ValueType::aggregate(zc::mv(fields));
  ZC_REQUIRE(aggregate != zc::none);
  return ZC_REQUIRE_NONNULL(aggregate);
}

lir::IntegerConstant constantI32(uint64_t bits) {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  auto value = lir::IntegerConstant::from(ZC_REQUIRE_NONNULL(i32), bits);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

lir::LirBlockId entryBlockId() {
  auto id = lir::LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(id != zc::none);
  return ZC_REQUIRE_NONNULL(id);
}

ZC_TEST("NaN inequality emits an unordered LLVM comparison") {
  const auto boolean = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit1));
  const auto floating = ZC_REQUIRE_NONNULL(lir::ValueType::floating(lir::FloatFormat::Binary64));
  const auto nan = ZC_REQUIRE_NONNULL(lir::FloatConstant::from(floating, 0x7ff8000000000000ULL));
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::compare(1, lir::ComparisonOp::Ne, lir::Operand::constant(nan),
                                         lir::Operand::constant(nan)));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(statements), lir::Terminator::returnLocal(1)));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, boolean));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("nan.inequality"), boolean,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  const lir::Module module(zc::mv(functions));
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_REQUIRE(result.verified(), result.diagnostic());
  ZC_EXPECT(
      result.textualIr().contains("fcmp une double 0x7FF8000000000000, 0x7FF8000000000000"_zc));
}

// Asserts the translation succeeded and the object bytes begin with the ELF
// magic, the same host-object contract the scalar translation tests pin.
void expectVerifiedElf(const LlvmTranslationResult& result) {
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }
  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("ExtractField on an aggregate parameter lowers to LLVM extractvalue") {
  auto aggregate = aggregatePairCarrier();
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);

  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, zc::mv(aggregate)));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(2, ZC_REQUIRE_NONNULL(i32)));
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::extractField(/*destinationOrdinal=*/2, /*sourceOrdinal=*/1,
                                              /*fieldIndex=*/0));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(statements), lir::Terminator::returnLocal(2)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(80), zc::heapString("zom.extract"),
                              ZC_REQUIRE_NONNULL(i32), zc::mv(parameters), zc::mv(locals),
                              zc::mv(blocks)));
  lir::Module module(zc::mv(functions));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  expectVerifiedElf(result);

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("extractvalue"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));
}

ZC_TEST("InsertField on an aggregate parameter lowers to insertvalue and an aggregate return") {
  auto aggregate = aggregatePairCarrier();
  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, aggregate));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(2, aggregate));
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::insertField(/*destinationOrdinal=*/2, /*aggregateOrdinal=*/1,
                                             /*fieldIndex=*/0,
                                             lir::Operand::constant(constantI32(42))));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(statements), lir::Terminator::returnLocal(2)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(81), zc::heapString("zom.insert"), aggregate,
                              zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  lir::Module module(zc::mv(functions));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  expectVerifiedElf(result);

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("insertvalue"_zc));
  ZC_EXPECT(ir.contains("i32 42, 0"_zc));
  ZC_EXPECT(ir.contains("ret { i32, i32 }"_zc));
}

ZC_TEST("AggregateConstant assign lowers to a literal LLVM struct then extractvalue") {
  auto aggregate = aggregatePairCarrier();
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);

  zc::Vector<lir::Operand> fields;
  fields.add(lir::Operand::constant(constantI32(42)));
  fields.add(lir::Operand::constant(constantI32(7)));
  auto constant = lir::AggregateConstant::from(aggregate, zc::mv(fields));
  ZC_REQUIRE(constant != zc::none);

  zc::Vector<lir::Local> noParameters;
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, aggregate));
  locals.add(lir::Local(2, ZC_REQUIRE_NONNULL(i32)));
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::assign(
      /*destinationOrdinal=*/1, lir::Operand::constant(ZC_REQUIRE_NONNULL(zc::mv(constant)))));
  statements.add(lir::Statement::extractField(/*destinationOrdinal=*/2, /*sourceOrdinal=*/1,
                                              /*fieldIndex=*/0));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(statements), lir::Terminator::returnLocal(2)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(82), zc::heapString("zom.constant"),
                              ZC_REQUIRE_NONNULL(i32), zc::mv(noParameters), zc::mv(locals),
                              zc::mv(blocks)));
  lir::Module module(zc::mv(functions));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  expectVerifiedElf(result);

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32 42, i32 7 }"_zc));
  ZC_EXPECT(ir.contains("extractvalue"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));
}

// MIR float scalar return shape, two variants of the same slice:
//   fn f() -> f64 { return 1.5; }                 (no local; direct constant)
//   fn f() -> f64 { let x: f64 = 1.5; return x; }  (one folded UserLocal)
// The literal is 1.5 = 0x3FF8000000000000 in Binary64.
mir::MirFunction buildFloatReturn(identity::DefId owner, identity::SemanticTypeId floatType,
                                  uint64_t bits, bool binary32, bool withLocal) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  zc::Vector<mir::MirStatement> statements;
  mir::MirOperand returned = mir::MirOperand::constant(floatType, floatConstant(binary32, bits));
  if (withLocal) {
    locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::UserLocal, floatType,
                                        scopeId(1), span()});
    statements.add(mir::MirStatement::storageLive(localId(1), span()));
    statements.add(mir::MirStatement::assign(
        resultPlace(localId(1), floatType),
        mir::MirRvalue::use(mir::MirOperand::constant(floatType, floatConstant(binary32, bits))),
        mir::MirInitializationKind::Initialize, span()));
    returned = mir::MirOperand::move(resultPlace(localId(1), floatType));
  }

  auto terminator = mir::MirTerminator::returnValue(zc::mv(returned), span());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), zc::mv(terminator)});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          floatType,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Float scalar return lowers MIR -> LIR -> verified LLVM double and float") {
  struct FloatCase {
    type::semantic::PrimitiveKind kind;
    uint64_t bits;
    bool binary32;
    zc::StringPtr expectedCarrier;
    zc::StringPtr expectedReturn;
  };
  const FloatCase cases[] = {
      // 1.5 in Binary64 / Binary32.
      {type::semantic::PrimitiveKind::F64, 0x3ff8000000000000ULL, false, "double"_zc,
       "ret double"_zc},
      {type::semantic::PrimitiveKind::F32, 0x3fc00000ULL, true, "float"_zc, "ret float"_zc},
  };

  for (const auto& floatCase : cases) {
    for (const bool withLocal : {false, true}) {
      tests::TestSemanticTypeContext typeContext;
      const auto floatType = typeContext.internPrimitive(floatCase.kind);
      const auto owner = tests::testDefinition(0);
      auto function =
          buildFloatReturn(owner, floatType, floatCase.bits, floatCase.binary32, withLocal);

      auto lir =
          lir::MirToLirLowering::lowerScalarConstantReturn(function, typeContext.semanticTypes());
      if (lir == zc::none) {
        lir = lir::MirToLirLowering::lowerScalarReturn(function, typeContext.semanticTypes());
      }
      ZC_REQUIRE(lir != zc::none);
      const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
      ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
      ZC_EXPECT(lir::TranslationValidator::validate(function, lirModule,
                                                    typeContext.semanticTypes()) == zc::none);
      ZC_REQUIRE(lirModule.functions().size() == 1);
      const auto& lirFunction = lirModule.functions()[0];
      ZC_EXPECT(lirFunction.returnCarrier().kind() == lir::ValueTypeKind::Float);
      ZC_EXPECT(lirFunction.locals().size() == 0);
      ZC_REQUIRE(lirFunction.blocks().size() == 1);
      ZC_EXPECT(lirFunction.blocks()[0].terminator().kind() == lir::TerminatorKind::ReturnFloat);
      ZC_EXPECT(lirFunction.blocks()[0].terminator().returnFloatValue().bits() == floatCase.bits);

      LlvmTranslator translator;
      auto result = translator.translate(lirModule);
      expectVerifiedElf(result);
      const auto ir = result.textualIr();
      ZC_EXPECT(ir.contains(floatCase.expectedCarrier));
      ZC_EXPECT(ir.contains(floatCase.expectedReturn));
    }
  }
}

ZC_TEST("Float scalar return rejects a canonical width that does not match the carrier") {
  // A Bits32 canonical float for an F64 result must fail closed: the bits are
  // only meaningful in the format the canonical width names, and
  // FloatConstant::from checks the carrier kind alone.
  tests::TestSemanticTypeContext typeContext;
  const auto f64 = typeContext.internPrimitive(type::semantic::PrimitiveKind::F64);
  const auto owner = tests::testDefinition(0);
  auto function = buildFloatReturn(owner, f64, 0x3fc00000ULL, /*binary32=*/true,
                                   /*withLocal=*/false);

  ZC_EXPECT(lir::MirToLirLowering::lowerScalarReturn(function, typeContext.semanticTypes()) ==
            zc::none);
  ZC_EXPECT(lir::MirToLirLowering::lowerScalarConstantReturn(
                function, typeContext.semanticTypes()) == zc::none);
}

// RFC 0057 slice 1b LIR carrier primitive: a one-parameter leaf returns its i32
// parameter, and the entry materializes the leaf's function address into a
// pointer body slot, calls through that slot with one i32 constant, and returns
// the result. `targetFunctionOrdinal` selects the FunctionSymbolAddr ordinal so
// the fail-closed out-of-range branch shares one builder.
lir::Module buildFunctionSymbolAddressModule(uint32_t targetFunctionOrdinal) {
  auto i32Maybe = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32Maybe != zc::none);
  const auto i32 = ZC_REQUIRE_NONNULL(i32Maybe);
  const auto pointerCarrier = lir::ValueType::pointer(0);

  auto entryBlockOne = lir::LirBlockId::fromOrdinal(1);
  auto entryBlockTwo = lir::LirBlockId::fromOrdinal(2);
  ZC_REQUIRE(entryBlockOne != zc::none);
  ZC_REQUIRE(entryBlockTwo != zc::none);

  zc::Vector<lir::Function> functions;
  {
    auto fortyTwo = lir::IntegerConstant::from(i32, 42);
    ZC_REQUIRE(fortyTwo != zc::none);
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::functionSymbolAddr(/*destinationOrdinal=*/1, targetFunctionOrdinal));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(ZC_REQUIRE_NONNULL(fortyTwo)));
    zc::Vector<lir::ValueType> parameterCarriers;
    parameterCarriers.add(i32);
    auto indirect = lir::Terminator::indirectCall(
        /*functionPointerOrdinal=*/1, /*destinationOrdinal=*/2, zc::mv(arguments), i32,
        zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(entryBlockTwo));
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(entryBlockOne), zc::mv(statements),
                               ZC_ASSERT_NONNULL(zc::mv(indirect))));
    blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(entryBlockTwo),
                               lir::Terminator::returnLocal(/*localOrdinal=*/2)));
    zc::Vector<lir::Local> parameters;
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, pointerCarrier));
    locals.add(lir::Local(2, i32));
    functions.add(lir::Function(tests::testDefinition(0), zc::heapString("zom.module_init"), i32,
                                zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(entryBlockOne),
                               lir::Terminator::returnLocal(/*localOrdinal=*/1)));
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, i32));
    zc::Vector<lir::Local> locals;
    functions.add(lir::Function(tests::testDefinition(1), zc::heapString("zom.closure_callee"), i32,
                                zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  return lir::Module(zc::mv(functions));
}

ZC_TEST("Function symbol address materializes a function pointer for a verified indirect call") {
  auto module = buildFunctionSymbolAddressModule(/*targetFunctionOrdinal=*/2);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The leaf is materialized by address and the call goes through the loaded
  // pointer slot, never a direct symbol call.
  ZC_EXPECT(ir.contains("store ptr @zom.closure_callee"_zc));
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(!ir.contains("call i32 @"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Function symbol address fails closed on an ordinal outside the module range") {
  // Structural verification rejects this first; the translator must also fail
  // closed when handed the malformed module directly.
  auto module = buildFunctionSymbolAddressModule(/*targetFunctionOrdinal=*/3);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) != zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(!result.verified());
}

// RFC 0057 slice 1b MIR -> LIR code-pointer call: a non-capturing closure value
// materialized with FunctionAddress and invoked through a CodePointerCall
// terminator. The callee has P i32 parameters and one block returning
// parameter 0; the caller stores the callee address in a pointer local, passes
// P i32 constants through the pointer, and returns the result.
mir::MirFunction buildParameterReturnCalleeP(identity::DefId owner, identity::SemanticTypeId i32,
                                             uint32_t parameterCount) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  for (uint32_t index = 1; index <= parameterCount; ++index) {
    locals.add(mir::MirLocalDeclaration{localId(index), mir::MirLocalKind::Parameter, i32,
                                        scopeId(1), span()});
  }
  zc::Vector<mir::MirStatement> statements;
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(1), i32)), span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Interns the structural function type `fn(i32) -> i32` (with one parameter)
// or `fn(i32, i32) -> i32` for the two-argument shape; the closure value carrier
// lowers to an opaque pointer.
// Builds the zero-argument code-pointer callee: no locals and one empty block
// returning a scalar constant, the MIR shape of a parameterless scalar-literal
// closure.
mir::MirFunction buildConstantReturnCalleeP0(identity::DefId owner, identity::SemanticTypeId i32,
                                             uint8_t constantValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  zc::Vector<mir::MirStatement> statements;
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(statements),
      mir::MirTerminator::returnValue(
          mir::MirOperand::constant(i32, integerConstant(constantValue)), span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Interns the structural function type `fn(i32) -> i32` (with one parameter)
static identity::SemanticTypeId internI32FunctionType(tests::TestSemanticTypeContext& context,
                                                      uint32_t parameterCount) {
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  zc::Vector<identity::SemanticTypeId> parameters;
  for (uint32_t index = 0; index < parameterCount; ++index) { parameters.add(i32); }
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = context.semanticTypes().canonicalizeClosed(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::mv(parameters), i32, zc::mv(noRaises)}));
  ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
  auto result =
      context.semanticTypes().intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(result.is<type::SemanticTypeInterned>());
  return result.get<type::SemanticTypeInterned>().id;
}

mir::MirFunction buildCodePointerCallCaller(identity::DefId owner, identity::DefId calleeOwner,
                                            identity::SemanticTypeId i32,
                                            identity::SemanticTypeId functionType,
                                            zc::Vector<uint8_t>&& argumentValues) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  // The pointer slot carries the closure's structural function type, which
  // lowers to the opaque pointer carrier.
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Temporary, functionType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(1), span()));
  entryStatements.add(
      mir::MirStatement::assign(resultPlace(localId(1), functionType),
                                mir::MirRvalue::functionAddress(calleeOwner, functionType),
                                mir::MirInitializationKind::Initialize, span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));

  zc::Vector<mir::MirOperand> arguments;
  for (const uint8_t value : argumentValues) {
    arguments.add(mir::MirOperand::constant(i32, integerConstant(value)));
  }
  zc::Maybe<mir::MirBlockId> unwindTarget;
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::codePointerCall(
          mir::MirOperand::copy(resultPlace(localId(1), functionType)), zc::mv(arguments),
          mir::MirCallEffect::noActivation(), resultPlace(localId(2), i32), blockId(2),
          zc::mv(unwindTarget), span())});
  zc::Vector<mir::MirStatement> continuationStatements;
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuationStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(2), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Builds the two-parameter relational-comparison callee shape: two by-value i32
// parameter locals (ordinals 1 and 2) plus one boolean temporary (ordinal 3)
// initialized from a less-than comparison over the parameters and returned as
// the function result. The boolean result carrier is independent of the i32
// parameter carriers, the mixed-carrier shape the scalar-body callee lowering
// admits once its result/parameter type-equality gate is removed.
mir::MirFunction buildComparisonCalleeP2(identity::DefId owner, identity::SemanticTypeId boolType,
                                         identity::SemanticTypeId i32) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(
      mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::Parameter, i32, scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::Temporary, boolType,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(localId(3), span()));
  statements.add(mir::MirStatement::assign(
      resultPlace(localId(3), boolType),
      mir::MirRvalue::comparison(mir::MirComparisonOperator::Lt,
                                 mir::MirOperand::copy(resultPlace(localId(1), i32)),
                                 mir::MirOperand::copy(resultPlace(localId(2), i32)), boolType),
      mir::MirInitializationKind::Initialize, span()));
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(
      mir::MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(3), boolType)), span())});
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          boolType,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

// Builds the code-pointer caller for a relational closure: one pointer local
// holding the callee address and a boolean function-result local, with two i32
// constant arguments threaded through the indirect call. Mirrors
// buildCodePointerCallCaller but separates the boolean result carrier from the
// i32 argument carriers.
mir::MirFunction buildComparisonCodePointerCallCaller(identity::DefId owner,
                                                      identity::DefId calleeOwner,
                                                      identity::SemanticTypeId boolType,
                                                      identity::SemanticTypeId i32,
                                                      identity::SemanticTypeId functionType,
                                                      zc::Vector<uint8_t>&& argumentValues) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Temporary, functionType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::FunctionResult, boolType,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(1), span()));
  entryStatements.add(
      mir::MirStatement::assign(resultPlace(localId(1), functionType),
                                mir::MirRvalue::functionAddress(calleeOwner, functionType),
                                mir::MirInitializationKind::Initialize, span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));

  zc::Vector<mir::MirOperand> arguments;
  for (const uint8_t value : argumentValues) {
    arguments.add(mir::MirOperand::constant(i32, integerConstant(value)));
  }
  zc::Maybe<mir::MirBlockId> unwindTarget;
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::codePointerCall(
          mir::MirOperand::copy(resultPlace(localId(1), functionType)), zc::mv(arguments),
          mir::MirCallEffect::noActivation(), resultPlace(localId(2), boolType), blockId(2),
          zc::mv(unwindTarget), span())});
  zc::Vector<mir::MirStatement> continuationStatements;
  blocks.add(
      mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuationStatements),
                         mir::MirTerminator::returnValue(
                             mir::MirOperand::move(resultPlace(localId(2), boolType)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          boolType,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Code pointer call through a function address lowers to a verified LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildParameterReturnCalleeP(calleeOwner, i32, /*parameterCount=*/1);
  const auto functionType = internI32FunctionType(typeContext, 1);
  zc::Vector<uint8_t> arguments;
  arguments.add(42);
  auto caller =
      buildCodePointerCallCaller(callerOwner, calleeOwner, i32, functionType, zc::mv(arguments));

  auto lir = lir::MirToLirLowering::lowerCodePointerCallModule(caller, callee,
                                                               typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("store ptr @zom.callee"_zc));
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(!ir.contains("call i32 @"_zc));
  ZC_EXPECT(ir.contains("i32 42"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Code pointer call with two arguments lowers to a verified LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildParameterReturnCalleeP(calleeOwner, i32, /*parameterCount=*/2);
  const auto functionType = internI32FunctionType(typeContext, 2);
  zc::Vector<uint8_t> arguments;
  arguments.add(40);
  arguments.add(2);
  auto caller =
      buildCodePointerCallCaller(callerOwner, calleeOwner, i32, functionType, zc::mv(arguments));

  auto lir = lir::MirToLirLowering::lowerCodePointerCallModule(caller, callee,
                                                               typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("store ptr @zom.callee"_zc));
  ZC_EXPECT(ir.contains("i32 40"_zc));
  ZC_EXPECT(ir.contains("i32 2"_zc));
}

// A relational closure called through its function pointer returns a boolean
// over two i32 parameters. The callee signature mixes carriers (i32 params,
// i1 result) and the comparison lowers to an LLVM icmp; the indirect call and
// return use the boolean carrier while the arguments stay i32.
ZC_TEST("Code pointer call with a boolean comparison result lowers to a verified LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildComparisonCalleeP2(calleeOwner, boolType, i32);
  zc::Vector<identity::SemanticTypeId> parameterTypes;
  parameterTypes.add(i32);
  parameterTypes.add(i32);
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = typeContext.semanticTypes().canonicalizeClosed(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::mv(parameterTypes), boolType, zc::mv(noRaises)}));
  ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
  auto functionTypeInterned = typeContext.semanticTypes().intern(
      zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(functionTypeInterned.is<type::SemanticTypeInterned>());
  const auto functionType = functionTypeInterned.get<type::SemanticTypeInterned>().id;
  zc::Vector<uint8_t> arguments;
  arguments.add(1);
  arguments.add(2);
  auto caller = buildComparisonCodePointerCallCaller(callerOwner, calleeOwner, boolType, i32,
                                                     functionType, zc::mv(arguments));

  auto lir = lir::MirToLirLowering::lowerCodePointerCallModule(caller, callee,
                                                               typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("store ptr @zom.callee"_zc));
  ZC_EXPECT(ir.contains("icmp slt"_zc));
  ZC_EXPECT(ir.contains("i32 1"_zc));
  ZC_EXPECT(ir.contains("i32 2"_zc));
  ZC_EXPECT(ir.contains("ret i1"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// A zero-argument code-pointer call (a parameterless scalar-literal closure
// reached through its stored function address) lowers to a verified LLVM
// module: the callee is a parameterless constant-return function and the
// caller invokes it through the pointer with an empty argument vector.
ZC_TEST("Code pointer call with zero arguments lowers to a verified LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildConstantReturnCalleeP0(calleeOwner, i32, /*constantValue=*/42);
  const auto functionType = internI32FunctionType(typeContext, 0);
  zc::Vector<uint8_t> arguments;
  auto caller =
      buildCodePointerCallCaller(callerOwner, calleeOwner, i32, functionType, zc::mv(arguments));

  auto lir = lir::MirToLirLowering::lowerCodePointerCallModule(caller, callee,
                                                               typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("store ptr @zom.callee"_zc));
  // An empty indirect call carries no argument list: `call i32 %...` with no
  // following operands, never a direct `call i32 @`.
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(!ir.contains("call i32 @"_zc));
  ZC_EXPECT(ir.contains("ret i32 42"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

// Code-pointer call through one whole-local copy of the closure value:
//   let f = fn(n) { return n; }; let g = f; return g(42);
// The entry materializes the address into local 1, copies it to local 2,
// stores the result in local 3, and calls through local 2.
mir::MirFunction buildCopiedCodePointerCallCaller(identity::DefId owner,
                                                  identity::DefId calleeOwner,
                                                  identity::SemanticTypeId i32,
                                                  identity::SemanticTypeId functionType) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Temporary, functionType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(2), mir::MirLocalKind::UserLocal, functionType,
                                      scopeId(1), span()});
  locals.add(mir::MirLocalDeclaration{localId(3), mir::MirLocalKind::FunctionResult, i32,
                                      scopeId(1), span()});

  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(mir::MirStatement::storageLive(localId(1), span()));
  entryStatements.add(
      mir::MirStatement::assign(resultPlace(localId(1), functionType),
                                mir::MirRvalue::functionAddress(calleeOwner, functionType),
                                mir::MirInitializationKind::Initialize, span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(2), span()));
  entryStatements.add(mir::MirStatement::assign(
      resultPlace(localId(2), functionType),
      mir::MirRvalue::use(mir::MirOperand::copy(resultPlace(localId(1), functionType))),
      mir::MirInitializationKind::Initialize, span()));
  entryStatements.add(mir::MirStatement::storageLive(localId(3), span()));

  zc::Vector<mir::MirOperand> arguments;
  arguments.add(mir::MirOperand::constant(i32, integerConstant(42)));
  zc::Maybe<mir::MirBlockId> unwindTarget;
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(entryStatements),
      mir::MirTerminator::codePointerCall(
          mir::MirOperand::copy(resultPlace(localId(2), functionType)), zc::mv(arguments),
          mir::MirCallEffect::noActivation(), resultPlace(localId(3), i32), blockId(2),
          zc::mv(unwindTarget), span())});
  zc::Vector<mir::MirStatement> continuationStatements;
  blocks.add(mir::MirBasicBlock{blockId(2), scopeId(1), zc::mv(continuationStatements),
                                mir::MirTerminator::returnValue(
                                    mir::MirOperand::move(resultPlace(localId(3), i32)), span())});

  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Code pointer call through a copied pointer local lowers to a verified LLVM module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);

  auto callee = buildParameterReturnCalleeP(calleeOwner, i32, /*parameterCount=*/1);
  const auto functionType = internI32FunctionType(typeContext, 1);
  auto caller = buildCopiedCodePointerCallCaller(callerOwner, calleeOwner, i32, functionType);

  auto lir = lir::MirToLirLowering::lowerCodePointerCallModule(caller, callee,
                                                               typeContext.semanticTypes());
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  {
    auto functions = zc::heapArray<const mir::MirFunction*>(2);
    functions[0] = &caller;
    functions[1] = &callee;
    ZC_EXPECT(lir::TranslationValidator::validate(functions.asPtr(), lirModule,
                                                  typeContext.semanticTypes()) == zc::none);
  }

  LlvmTranslator translator;
  auto result = translator.translate(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("store ptr @zom.callee"_zc));
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(!ir.contains("call i32 @"_zc));
  ZC_EXPECT(ir.contains("i32 42"_zc));
}

ZC_TEST("Code pointer call lowering fails closed when the address names another function") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  const auto otherOwner = tests::testDefinition(2);

  auto callee = buildParameterReturnCalleeP(calleeOwner, i32, /*parameterCount=*/1);
  const auto functionType = internI32FunctionType(typeContext, 1);
  zc::Vector<uint8_t> arguments;
  arguments.add(42);
  auto caller =
      buildCodePointerCallCaller(callerOwner, otherOwner, i32, functionType, zc::mv(arguments));

  ZC_EXPECT(lir::MirToLirLowering::lowerCodePointerCallModule(
                caller, callee, typeContext.semanticTypes()) == zc::none);
}

// RFC 0066 G4-4: a two-block LIR function whose entry is an ExternCall to the
// task-join runtime entry. The lazy extern declaration must appear in the
// verified module and the call stores the i64 result before branching.
lir::Module buildTaskJoinExternCallModule() {
  auto i64Maybe = lir::ValueType::integer(lir::IntegerBitWidth::Bit64);
  ZC_REQUIRE(i64Maybe != zc::none);
  const auto i64 = ZC_REQUIRE_NONNULL(i64Maybe);

  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, i64));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(2, i64));

  zc::Vector<lir::Operand> arguments;
  arguments.add(lir::Operand::localUse(1));
  zc::Vector<lir::ValueType> parameterCarriers;
  parameterCarriers.add(i64);
  auto block2 = lir::LirBlockId::fromOrdinal(2);
  ZC_REQUIRE(block2 != zc::none);
  auto externCall = lir::Terminator::externCall(
      zc::heapString("__zom_task_join"), /*destinationOrdinal=*/2, zc::mv(arguments), i64,
      zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(block2));
  ZC_REQUIRE(externCall != zc::none);

  auto block1 = lir::LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(block1 != zc::none);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block1), ZC_ASSERT_NONNULL(zc::mv(externCall))));
  blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block2), lir::Terminator::returnLocal(2)));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(71), zc::heapString("zom.task_join_owner"), i64,
                              zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  return lir::Module(zc::mv(functions));
}

ZC_TEST("Extern call emits a lazy runtime declaration and a verified call") {
  auto module = buildTaskJoinExternCallModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The freestanding runtime entry is declared, not defined, with the i64 ABI.
  ZC_EXPECT(ir.contains("declare i64 @__zom_task_join(i64)"_zc));
  // The block invokes it and branches to the continuation.
  ZC_EXPECT(ir.contains("call i64 @__zom_task_join(i64"_zc));
}

// RFC 0066 G4-4: the two-function task-spawn module. The caller materializes
// the thunk (function 2) address into a synthesized pointer slot and invokes
// the runtime spawn entry with [thunk pointer, constant argument]; the thunk
// is an ordinary i64 identity function.
lir::Module buildTaskSpawnModule() {
  auto i64Maybe = lir::ValueType::integer(lir::IntegerBitWidth::Bit64);
  ZC_REQUIRE(i64Maybe != zc::none);
  const auto i64 = ZC_REQUIRE_NONNULL(i64Maybe);
  const auto pointerCarrier = lir::ValueType::pointer(0);
  auto block1 = lir::LirBlockId::fromOrdinal(1);
  auto block2 = lir::LirBlockId::fromOrdinal(2);
  ZC_REQUIRE(block1 != zc::none && block2 != zc::none);
  auto twentyOne = lir::IntegerConstant::from(i64, 21);
  ZC_REQUIRE(twentyOne != zc::none);

  zc::Vector<lir::Function> functions;
  {
    // Caller: local 1 is the i64 handle, local 2 the synthesized thunk pointer.
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::functionSymbolAddr(/*destinationOrdinal=*/2,
                                                      /*functionOrdinal=*/2));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(2));
    arguments.add(lir::Operand::constant(ZC_REQUIRE_NONNULL(twentyOne)));
    zc::Vector<lir::ValueType> parameterCarriers;
    parameterCarriers.add(pointerCarrier);
    parameterCarriers.add(i64);
    auto externCall = lir::Terminator::externCall(
        zc::heapString("__zom_task_spawn"), /*destinationOrdinal=*/1, zc::mv(arguments), i64,
        zc::mv(parameterCarriers), ZC_REQUIRE_NONNULL(block2));
    ZC_REQUIRE(externCall != zc::none);
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block1), zc::mv(statements),
                               ZC_ASSERT_NONNULL(zc::mv(externCall))));
    auto zero = lir::IntegerConstant::from(i64, 0);
    ZC_REQUIRE(zero != zc::none);
    blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block2),
                               lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(zero))));
    zc::Vector<lir::Local> parameters;
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, i64));
    locals.add(lir::Local(2, pointerCarrier));
    functions.add(lir::Function(tests::testDefinition(0), zc::heapString("zom.task_spawn_owner"),
                                i64, zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  }
  {
    // Thunk: one i64 parameter returned directly.
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block1),
                               lir::Terminator::returnLocal(/*localOrdinal=*/1)));
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, i64));
    zc::Vector<lir::Local> locals;
    functions.add(lir::Function(tests::testDefinition(1), zc::heapString("zom.task_thunk"), i64,
                                zc::mv(parameters), zc::mv(locals), zc::mv(blocks))
                      .withLinkage(lir::FunctionLinkage::Internal));
  }
  return lir::Module(zc::mv(functions));
}

ZC_TEST("Task spawn module emits a thunk address and a verified runtime extern call") {
  auto module = buildTaskSpawnModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  LlvmTranslator translator;
  auto result = translator.translate(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The freestanding spawn entry is a lazy external i64(pointer, i64) declaration.
  ZC_EXPECT(ir.contains("declare i64 @__zom_task_spawn(ptr, i64)"_zc));
  // The thunk address feeds the runtime call as the first argument.
  ZC_EXPECT(ir.contains("call i64 @__zom_task_spawn(ptr"_zc));
  // The thunk is emitted with internal linkage and never exported, while the
  // module entry caller stays an externally visible definition.
  ZC_EXPECT(ir.contains("define internal i64 @zom.task_thunk("_zc));
  ZC_EXPECT(ir.contains("define i64 @zom.task_spawn_owner("_zc));
}

}  // namespace
}  // namespace zomlang::compiler::backend::llvm
