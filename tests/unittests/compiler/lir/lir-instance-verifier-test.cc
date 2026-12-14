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

// RFC 0056/0053: the structural LIR verifier pins per-instance identity.
//
// A function lowered from a verified monomorphized instance carries the
// published InstanceId and its canonical identity frame. The verifier rejects
// invalid, duplicate, or symbol/owner-inconsistent instance identities and
// propagates the owning function's instance into every function-, block-, and
// statement-level finding. Module-level findings never read a function.

#include "compiler/ir/instance-identity.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

ValueType carrier(IntegerBitWidth width) { return ZC_REQUIRE_NONNULL(ValueType::integer(width)); }

IntegerConstant constant(ValueType type, uint64_t bits) {
  return ZC_REQUIRE_NONNULL(IntegerConstant::from(type, bits));
}

LirBlockId blockId(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(ordinal));
}

constexpr char kGenericProgram[] = R"zom(
fn identity<T>(value: T) -> T { return value; }
fn entry() -> i32 { return identity(42); }
)zom";

/// \brief One published instance identity paired with its canonical frame.
struct PublishedInstance final {
  ir::InstanceId identity;
  zc::Array<uint8_t> frame;
};

PublishedInstance publishedInstance(const mir::MirPipelineFixture& fixture) {
  for (const auto& set : fixture.sessionRef().getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      return PublishedInstance{instance.identity, zc::heapArray(instance.identityFrame.asPtr())};
    }
  }
  ZC_FAIL_REQUIRE("generic fixture published no monomorphized instance");
}

zc::Vector<BasicBlock> scalarBlocks() {
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1),
                        Terminator::returnInteger(constant(carrier(IntegerBitWidth::Bit32), 7))));
  return blocks;
}

Module singleFunctionModule(identity::DefId owner, zc::String&& symbol,
                            zc::Vector<BasicBlock>&& blocks, zc::Maybe<ir::InstanceId> instance,
                            zc::ArrayPtr<const uint8_t> frame) {
  zc::Vector<Function> functions;
  auto function = Function(owner, zc::mv(symbol), carrier(IntegerBitWidth::Bit32), zc::mv(blocks));
  if (instance != zc::none) {
    function = zc::mv(function).withInstance(ZC_ASSERT_NONNULL(instance), zc::heapArray(frame));
  }
  functions.add(zc::mv(function));
  return Module(zc::mv(functions));
}

zc::String derivedSymbol(const PublishedInstance& published) {
  auto symbol = ZC_REQUIRE_NONNULL(ir::deriveMonoInstanceSymbol(published.frame.asPtr()));
  return zc::heapString(symbol.asPtr());
}

}  // namespace

ZC_TEST("LIR structural verifier accepts a function carrying its published instance identity") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  auto module = singleFunctionModule(published.identity.definition(), derivedSymbol(published),
                                     scalarBlocks(), published.identity, published.frame.asPtr());
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("LIR structural verifier rejects an invalid instance identity") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  auto module = singleFunctionModule(published.identity.definition(), derivedSymbol(published),
                                     scalarBlocks(), ir::InstanceId{}, published.frame.asPtr());
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::InvalidInstanceId);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).functionIndex == 0);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).blockOrdinal == 0);
}

ZC_TEST("LIR structural verifier rejects a duplicate instance identity") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  zc::Vector<Function> functions;
  // Distinct symbols keep the module-level symbol check out of the way; the
  // shared instance identity is the only duplicated fact.
  for (auto name : {"zom.mono.first"_zc, "zom.mono.second"_zc}) {
    auto function = Function(published.identity.definition(), zc::heapString(name),
                             carrier(IntegerBitWidth::Bit32), scalarBlocks())
                        .withInstance(published.identity, zc::heapArray(published.frame.asPtr()));
    functions.add(zc::mv(function));
  }
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::DuplicateInstanceId);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).functionIndex == 1);
}

ZC_TEST("LIR structural verifier rejects a mono symbol without an instance identity") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  auto module = singleFunctionModule(published.identity.definition(), derivedSymbol(published),
                                     scalarBlocks(), zc::none, {});
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::MonoInstanceSymbolMismatch);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).instance == zc::none);
}

ZC_TEST("LIR structural verifier rejects an instance identity without a mono symbol") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  auto module = singleFunctionModule(published.identity.definition(), zc::heapString("zom.callee"),
                                     scalarBlocks(), published.identity, published.frame.asPtr());
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault ==
            LirVerificationFaultKind::MonoInstanceSymbolMismatch);
}

ZC_TEST("LIR structural verifier rejects an instance owned by another definition") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  auto module = singleFunctionModule(tests::testDefinition(0), derivedSymbol(published),
                                     scalarBlocks(), published.identity, published.frame.asPtr());
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::InstanceOwnerMismatch);
}

ZC_TEST("LIR block-level findings carry the owning function's instance identity") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  zc::Vector<Statement> statements;
  statements.add(
      Statement::assign(1, Operand::constant(constant(carrier(IntegerBitWidth::Bit32), 1))));
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(blockId(1), zc::mv(statements), Terminator::returnLocal(1)));
  zc::Vector<Local> locals;
  locals.add(Local(1, carrier(IntegerBitWidth::Bit8)));
  zc::Vector<Function> functions;
  functions.add(Function(published.identity.definition(), derivedSymbol(published),
                         carrier(IntegerBitWidth::Bit32), {}, zc::mv(locals), zc::mv(blocks))
                    .withInstance(published.identity, zc::heapArray(published.frame.asPtr())));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  ZC_REQUIRE(ZC_ASSERT_NONNULL(finding).instance != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(finding).instance) == published.identity);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).instanceFrame.size() == published.frame.size());
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).blockOrdinal == 1);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).statementIndex == 1);
}

ZC_TEST("LIR module-level findings never read a function instance identity") {
  const mir::MirPipelineFixture fixture(kGenericProgram);
  const auto published = publishedInstance(fixture);
  zc::Vector<Function> functions;
  functions.add(Function(published.identity.definition(), derivedSymbol(published),
                         carrier(IntegerBitWidth::Bit32), scalarBlocks())
                    .withInstance(published.identity, zc::heapArray(published.frame.asPtr())));
  functions.add(Function(published.identity.definition(), derivedSymbol(published),
                         carrier(IntegerBitWidth::Bit32), scalarBlocks()));
  Module module(zc::mv(functions));
  auto finding = LirStructuralVerifier::verify(module);
  ZC_REQUIRE(finding != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::EmptyOrDuplicateSymbol);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).functionIndex == 1);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).instance == zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(finding).instanceFrame.size() == 0);
}

}  // namespace zomlang::compiler::lir
