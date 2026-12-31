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

// RFC 0021 O2/KR2.4 first vertical slice: build one verified scalar entry
// Built MIR shape, lower it to LIR, translate it to an LLVM module,
// and assert llvm::verifyModule reports no broken module (success) and the IR
// carries the expected `ret i32 42`. This test links LLVM and is built ONLY when
// ZOM_ENABLE_LLVM_BACKEND is ON.

#include <cstdio>
#include <cstdlib>
#include <string>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/source/source-snapshot.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/lir-store.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/target/target-registry.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/filesystem.h"
#include "zc/core/subprocess.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::backend::llvm {
namespace {

template <typename Name>
Name targetName(zc::StringPtr text) {
  auto name = Name::fromCanonical(text);
  return zc::mv(ZC_REQUIRE_NONNULL(name));
}

struct TestTarget final {
  zc::StringPtr architecture;
  zc::StringPtr vendor;
  zc::StringPtr os;
  zc::StringPtr environment;
  zc::StringPtr triple;
  zc::StringPtr layout;
  zc::StringPtr cpu;
  target::ObjectFormat format;
};

constexpr TestTarget x86Elf{
    "x86_64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "x86_64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::Elf};

constexpr TestTarget x86Mach{
    "x86_64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "x86_64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::MachO};

constexpr TestTarget armElf{
    "aarch64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "aarch64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "generic"_zc,
    target::ObjectFormat::Elf};

constexpr TestTarget armMach{
    "aarch64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "aarch64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "apple-m1"_zc,
    target::ObjectFormat::MachO};

target::VerifiedTargetSelection verifiedTarget(const TestTarget& target) {
  using identity::TargetComponentName;
  auto semanticFeatures = identity::SortedTargetFeatureSet::from({});
  auto projection = identity::CanonicalTargetSpecificationKey::from(
      targetName<TargetComponentName>(target.architecture),
      targetName<TargetComponentName>(target.vendor), targetName<TargetComponentName>(target.os),
      targetName<TargetComponentName>(target.environment),
      targetName<TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
      zc::mv(ZC_REQUIRE_NONNULL(semanticFeatures)));
  auto spec =
      target::CanonicalTargetSpec::from(target.triple, target.layout, target.cpu, {}, "zom"_zc,
                                        target::BackendPanicStrategy::Abort, target.format);
  zc::Vector<target::CanonicalTargetSpec> specs;
  specs.add(zc::mv(ZC_REQUIRE_NONNULL(spec)));
  auto host = target::RegisteredTargetProfileName::from("host"_zc);
  auto profile = target::RegisteredTargetProfileRecord::from(
      ZC_REQUIRE_NONNULL(host).clone(), zc::mv(ZC_REQUIRE_NONNULL(projection)), {}, zc::mv(specs));
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  profiles.add(zc::mv(ZC_REQUIRE_NONNULL(profile)));
  auto registry =
      target::TargetRegistrySnapshot::from(zc::mv(ZC_REQUIRE_NONNULL(host)), zc::mv(profiles));
  auto service = ZC_REQUIRE_NONNULL(registry).packageTargetService();
  auto selected = ZC_REQUIRE_NONNULL(service).select(zc::none, target::PackagePanicStrategy::Abort);
  auto verified = ZC_REQUIRE_NONNULL(registry).verify(ZC_REQUIRE_NONNULL(selected));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified.get<target::VerifiedTargetSelection>());
}

LlvmTranslationResult translateFixture(const lir::Module& module, const TestTarget& target = x86Elf,
                                       OptLevel optLevel = OptLevel::O0) {
  return LlvmTranslator().translate(module, verifiedTarget(target), optLevel);
}

bool objectContains(zc::ArrayPtr<const uint8_t> object, zc::StringPtr text) {
  if (text.size() == 0 || object.size() < text.size()) return false;
  for (size_t offset = 0; offset + text.size() <= object.size(); ++offset) {
    bool matches = true;
    for (size_t index = 0; index < text.size(); ++index) {
      if (object[offset + index] != static_cast<uint8_t>(text[index])) {
        matches = false;
        break;
      }
    }
    if (matches) return true;
  }
  return false;
}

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

ir::CompactSpan span() { return {ir::SourceFileId::ModuleSource, 1, 7}; }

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

mir::MirFunction copyFixtureBody(const mir::MirFunction& body) {
  zc::Vector<mir::MirSourceScope> scopes;
  for (const auto& scope : body.sourceScopes) { scopes.add(scope); }
  zc::Vector<mir::MirLocalDeclaration> locals;
  for (const auto& local : body.locals) { locals.add(local); }
  zc::Vector<mir::MirBasicBlock> blocks;
  for (const auto& block : body.blocks) {
    zc::Vector<mir::MirStatement> statements;
    for (const auto& item : block.statements) { statements.add(item.clone()); }
    blocks.add(mir::MirBasicBlock{block.id, block.sourceScope, zc::mv(statements),
                                  block.terminator.clone()});
  }
  return {body.owner,      body.kind,       body.sourceDefinitionKind,
          body.resultType, body.sourceSpan, zc::mv(scopes),
          zc::mv(locals),  zc::mv(blocks)};
}

template <typename... Bodies>
zc::Maybe<lir::Module> lowerFixture(const type::SemanticTypeStore& semanticTypes,
                                    const Bodies&... bodies) {
  zc::Vector<mir::MirFunction> functions;
  (functions.add(copyFixtureBody(bodies)), ...);
  auto result = lir::MirToLirLowering::lowerModule(functions.asPtr(), semanticTypes, zc::none);
  if (!result.is<lir::Module>() ||
      lir::LirStructuralVerifier::verify(result.get<lir::Module>()) != zc::none) {
    return zc::none;
  }
  return zc::mv(result.get<lir::Module>());
}

mir::MirPlace resultPlace(mir::MirLocalId local, identity::SemanticTypeId type) {
  zc::Vector<mir::MirProjection> projections;
  return mir::MirPlace(local, type, zc::mv(projections), type);
}

// Build the verified scalar entry MIR shape:
//   scope#1; local#1 : i32 temporary;
//   block#1: StorageLive(local#1); local#1 = const 42; return move local#1;
mir::MirFunction buildScalarEntry(identity::DefId owner, identity::SemanticTypeId i32,
                                  uint8_t constantValue) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Temporary, i32, scopeId(1), span()});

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
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          i32,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
}

ZC_TEST("Scalar entry keeps its i32 value and return") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function = buildScalarEntry(owner, i32, 42);

  // MIR -> LIR.
  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].returnCarrier().integerWidth() == lir::IntegerBitWidth::Bit32);

  // LIR -> LLVM, with mandatory verifyModule.
  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("ret i32 42"_zc));
  ZC_EXPECT(!ir.contains("alloca"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));

  // RFC 0021 ObjectEmission: the verified module lowers to a non-empty native
  // object file with the explicitly selected x86-64 ELF format.
  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

void expectVerifiedObject(const LlvmTranslationResult& result, const TestTarget& target) {
  ZC_REQUIRE(result.verified(), result.diagnostic());
  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  if (target.format == target::ObjectFormat::Elf) {
    ZC_EXPECT(object[0] == 0x7f);
    ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
    ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
    ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
  } else {
    ZC_EXPECT(object[0] == 0xcf);
    ZC_EXPECT(object[1] == 0xfa);
    ZC_EXPECT(object[2] == 0xed);
    ZC_EXPECT(object[3] == 0xfe);
  }
}

ZC_TEST("LLVM lowers raising calls, canonical residual switches and forced unwrap from source") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fetch(value: i32) -> i32 raises str | bool { return value; }
fn apply(reader: fn(i32) -> i32 raises str | bool, value: i32) -> i32 raises bool | str {
  return reader(value)?!;
}
fn first() -> i32 raises str { return 1; }
fn second(value: str) -> str raises i32 { return value; }
fn entry() -> i32 { return apply(fetch, 41)!!; }
)zom"_zc);
  const auto& session = fixture.sessionRef();
  auto identities = session.materializeCheckerIdentityAuthority();
  const auto source = fixture.sourceText();
  const auto target = verifiedTarget(x86Elf);
  auto lowered = lir::MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(session.getSemanticTypeStore()),
      target.targetSpec(), {},
      lir::LoweringMetadata{session.getVerifiedSignatureFacts(),
                            ZC_REQUIRE_NONNULL(identities),
                            session.getFrozenCoherenceView(),
                            session.getImportedSignatureViews(),
                            {},
                            {"main.zom"_zc, zc::arrayPtr(source.begin(), source.size())}},
      fixture.builtMir().globals());
  if (lowered.is<lir::UnsupportedFeature>())
    ZC_FAIL_REQUIRE(lowered.get<lir::UnsupportedFeature>().reason.cStr());
  ZC_REQUIRE(lowered.is<lir::Module>());
  const auto& module = lowered.get<lir::Module>();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    const auto required = result.requiredRuntimeSymbols();
    ZC_REQUIRE(required.size() == 1);
    ZC_EXPECT(required[0].asPtr() == "__zom_panic"_zc);
    ZC_EXPECT(ir.contains("declare void @__zom_panic(ptr)"_zc));
    const auto call = ir.slice(ZC_REQUIRE_NONNULL(ir.find("call void @__zom_panic(ptr "_zc)));
    const auto next = call.slice(ZC_REQUIRE_NONNULL(call.findFirst('\n')) + 1);
    ZC_EXPECT(next.startsWith("  unreachable\n"_zc));
    ZC_EXPECT(ir.contains("noreturn"_zc));
    ZC_EXPECT(ir.contains("c\"main.zom\\00\""_zc));
    ZC_EXPECT(ir.contains("{ i8, ptr, i32, i32, i32, i32, ptr, ptr, ptr, i64 }"_zc));
    ZC_EXPECT(ir.contains("switch i32"_zc));
    ZC_EXPECT(ir.contains("call { i32, i32, i1, ptr } %"_zc));
    ZC_EXPECT(ir.contains("define { i32, i32, ptr }"_zc));
    ZC_EXPECT(ir.contains("define { i32, ptr, i32 }"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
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
  const auto owner = tests::testDefinition(0);
  const auto aggregate = typeContext.declareStruct("Data"_zc);
  const auto structType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{aggregate, {}}));
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto function =
      buildAggregateReturnFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);

  // MIR -> LIR: the whole struct lowers to a two-slot aggregate return.
  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_REQUIRE(lirModule.functions().size() == 1);
  ZC_REQUIRE(lirModule.functions()[0].blocks().size() == 1);
  const auto& body = lirModule.functions()[0];
  const auto& block = body.blocks()[0];
  ZC_EXPECT(block.terminator().kind() == lir::TerminatorKind::ReturnLocal);
  ZC_REQUIRE(block.statements().size() == 1);
  const auto& initializer = block.statements()[0].value();
  ZC_REQUIRE(initializer.isAggregateConstant());
  const auto fields = initializer.aggregateConstantValue().fields();
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].constantValue().bits() == 42);
  ZC_EXPECT(fields[1].constantValue().bits() == 7);

  // LIR -> LLVM: end-to-end verified literal struct.
  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("{ i32 42, i32 7 }"_zc));
  ZC_EXPECT(ir.contains("ret { i32, i32 }"_zc));
}

ZC_TEST("Aggregate layout discovery retains field identities and their supplied values") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = typeContext.declareStruct("Data"_zc);
  const auto structType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{aggregate, {}}));
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto function =
      buildAggregateReturnFunction(owner, structType, i32, aggregate, fieldX, fieldY, 100, 3);

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(ZC_REQUIRE_NONNULL(lir)) == zc::none);
  const auto& body = ZC_REQUIRE_NONNULL(lir).functions()[0];
  const auto& block = body.blocks()[0];
  ZC_EXPECT(block.terminator().kind() == lir::TerminatorKind::ReturnLocal);
  ZC_REQUIRE(block.statements().size() == 1);
  const auto& initializer = block.statements()[0].value();
  ZC_REQUIRE(initializer.isAggregateConstant());
  const auto fields = initializer.aggregateConstantValue().fields();
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].constantValue().bits() == 100);
  ZC_EXPECT(fields[1].constantValue().bits() == 3);
}

ZC_TEST("Projected field and whole-aggregate bodies compose in one module") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = typeContext.declareStruct("Data"_zc);
  const auto structType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{aggregate, {}}));
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto field =
      buildAggregateFieldFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);
  auto whole = buildAggregateReturnFunction(tests::testDefinition(5), structType, i32, aggregate,
                                            fieldX, fieldY, 42, 7);
  auto module = lowerFixture(typeContext.semanticTypes(), field, whole);
  ZC_REQUIRE(module != zc::none);
  const auto functions = ZC_ASSERT_NONNULL(module).functions();
  ZC_REQUIRE(functions.size() == 2);
  ZC_EXPECT(functions[0].returnCarrier().kind() == lir::ValueTypeKind::Integer);
  ZC_EXPECT(functions[1].returnCarrier().kind() == lir::ValueTypeKind::Aggregate);
}

ZC_TEST("Aggregate lowering rejects field identities missing from construction layout") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = typeContext.declareStruct("Data"_zc);
  const auto structType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{aggregate, {}}));
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto whole =
      buildAggregateFieldFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);
  auto wrongField = resultPlace(localId(1), structType);
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::field(tests::testDefinition(9), structType, i32));
  whole.blocks[0].terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::copy(
          mir::MirPlace(wrongField.local(), structType, zc::mv(projections), i32)),
      span());
  ZC_EXPECT(lowerFixture(typeContext.semanticTypes(), whole) == zc::none);
}

ZC_TEST("The scalar entry uses its declared scalar carrier") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto scalar = buildScalarEntry(owner, i32, 42);
  ZC_EXPECT(lowerFixture(typeContext.semanticTypes(), scalar) != zc::none);
}

ZC_TEST("Struct-local field load lowers MIR -> LIR -> verified LLVM") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);
  const auto aggregate = typeContext.declareStruct("Data"_zc);
  const auto structType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{aggregate, {}}));
  const auto fieldX = tests::testDefinition(2);
  const auto fieldY = tests::testDefinition(3);

  auto function =
      buildAggregateFieldFunction(owner, structType, i32, aggregate, fieldX, fieldY, 42, 7);

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].returnCarrier().integerWidth() == lir::IntegerBitWidth::Bit32);

  // LIR -> LLVM, with mandatory verifyModule.
  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("load i32"_zc) && ir.contains("ret i32"_zc));
}

ZC_TEST("An unknown result carrier reports an unsupported feature explicitly") {
  tests::TestSemanticTypeContext typeContext;
  const auto type = typeContext.internPrimitive(type::semantic::PrimitiveKind::Any);
  zc::Vector<mir::MirFunction> functions;
  functions.add(buildScalarEntry(tests::testDefinition(0), type, 42));
  auto result =
      lir::MirToLirLowering::lowerModule(functions.asPtr(), typeContext.semanticTypes(), zc::none);
  ZC_REQUIRE(result.is<lir::UnsupportedFeature>());
  ZC_EXPECT(result.get<lir::UnsupportedFeature>().reason.contains("return type"_zc));
}

ZC_TEST("The native process entry adapts narrow and wide integer results to i32") {
  struct WidthCase {
    type::semantic::PrimitiveKind kind;
    uint8_t value;
    zc::StringPtr expectedReturn;
    zc::StringPtr expectedConversion;
  };
  const WidthCase cases[] = {
      {type::semantic::PrimitiveKind::I16, 7, "ret i16 7"_zc, "zext i16"_zc},
      {type::semantic::PrimitiveKind::I64, 9, "ret i64 9"_zc, "trunc i64"_zc},
  };

  for (const auto& widthCase : cases) {
    tests::TestSemanticTypeContext typeContext;
    const auto carrier = typeContext.internPrimitive(widthCase.kind);
    const auto owner = tests::testDefinition(0);

    auto function = buildScalarEntry(owner, carrier, widthCase.value);

    auto lir = lowerFixture(typeContext.semanticTypes(), function);
    ZC_REQUIRE(lir != zc::none);
    const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
    ZC_EXPECT(lirModule.functions().size() == 1);

    auto result = translateFixture(lirModule);
    ZC_EXPECT(result.verified());
    if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

    ZC_EXPECT(result.textualIr().contains(widthCase.expectedReturn));
    ZC_EXPECT(result.textualIr().contains(widthCase.expectedConversion));
    ZC_EXPECT(
        result.textualIr().contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));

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

ZC_TEST("Slot promotion gives a conditional diamond an SSA phi and O2 simplifies it") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function = buildConditionalReturn(owner, boolType, i32, 7, 9);

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].blocks().size() == 4);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 1);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // O0 promotes the slot into a phi without folding the branch.
  ZC_EXPECT(ir.contains("i1 "_zc));
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(!ir.contains("alloca"_zc));
  ZC_EXPECT(ir.contains("phi i32"_zc));
  ZC_EXPECT(ir.contains("[ 7,"_zc));
  ZC_EXPECT(ir.contains("[ 9,"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  auto optimized = translateFixture(lirModule, x86Elf, OptLevel::O2);
  ZC_REQUIRE(optimized.verified(), optimized.diagnostic());
  ZC_EXPECT(!optimized.textualIr().contains("alloca"_zc));
  ZC_EXPECT(optimized.textualIr().contains("select i1"_zc));
  ZC_EXPECT(optimized.textualIr().contains("i32 7, i32 9"_zc));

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

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("icmp eq"_zc));
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("phi i32"_zc));
  ZC_EXPECT(ir.contains("[ 3,"_zc));
  ZC_EXPECT(ir.contains("[ 4,"_zc));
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
      auto lowered = lowerFixture(typeContext.semanticTypes(), function);
      ZC_REQUIRE(lowered != zc::none);
      const auto& module = ZC_REQUIRE_NONNULL(lowered);
      ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

      auto result = translateFixture(module);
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

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 1);

  auto result = translateFixture(lirModule);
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

ZC_TEST("Integer division, remainder, and shift select signed or unsigned LLVM operations") {
  struct ArithmeticCase {
    mir::MirArithmeticOperator mirOp;
    zc::StringPtr signedIr;
    zc::StringPtr unsignedIr;
  };
  const ArithmeticCase cases[] = {
      {mir::MirArithmeticOperator::Div, "sdiv i32"_zc, "udiv i32"_zc},
      {mir::MirArithmeticOperator::Rem, "srem i32"_zc, "urem i32"_zc},
      {mir::MirArithmeticOperator::Shr, "ashr i32"_zc, "lshr i32"_zc},
  };
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto u32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::U32);
  for (const auto& arithmetic : cases) {
    for (const auto type : {i32, u32}) {
      auto function = buildArithmeticReturn(tests::testDefinition(60), type, arithmetic.mirOp);
      auto lowered = lowerFixture(typeContext.semanticTypes(), function);
      ZC_REQUIRE(lowered != zc::none);
      const auto& module = ZC_REQUIRE_NONNULL(lowered);
      ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

      auto result = translateFixture(module);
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

// One branch contributes the incoming parameter to the result phi.
ZC_TEST("Conditional with a parameter-returning arm lowers to a verified function") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto owner = tests::testDefinition(0);

  auto function = buildParameterArmConditional(owner, boolType, i32, 8);

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 1);
  ZC_EXPECT(lirModule.functions()[0].parameters().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("phi i32"_zc));
  ZC_EXPECT(ir.contains("[ 8,"_zc));
  ZC_EXPECT(ir.contains("[ %1,"_zc));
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.function.1"_zc));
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
// (a `call i32 @zom.function.1(i32 9)`) and a native ELF object.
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("i32 9"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.function.1"_zc));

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

ZC_TEST("By-value aggregate call uses the module layout in both functions") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  // A stand-in nominal carrier: the lowering only inspects the i32 element and
  // result carriers, never the struct layout itself.
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  const auto aggregate = typeContext.declareStruct("Data"_zc);
  const auto structType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{aggregate, {}}));
  const auto fieldX = tests::testDefinition(3);
  const auto fieldY = tests::testDefinition(4);

  auto callee = buildByValueFieldCallee(calleeOwner, structType, i32, fieldX);
  auto caller = buildByValueAggregateCaller(callerOwner, calleeOwner, structType, i32, aggregate,
                                            fieldX, fieldY);

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_REQUIRE(lirModule.functions().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.function.1"_zc));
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
// two-function LIR module whose call passes the caller's parameter.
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  // The incoming SSA parameter feeds the call directly after promotion.
  ZC_EXPECT(ir.contains("call i32 @zom.function.1(i32 %0)"_zc));
  ZC_EXPECT(ir.contains("zom.function.0"_zc));
  ZC_EXPECT(ir.contains("zom.function.1"_zc));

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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  // The return-position call forwards the incoming SSA parameter.
  ZC_EXPECT(ir.contains("call i32 @zom.function.1(i32 %0)"_zc));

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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_EXPECT(lir == zc::none);
}

ZC_TEST("Boolean scalar entry uses the one-bit ABI carrier") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto owner = tests::testDefinition(0);

  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{localId(1), mir::MirLocalKind::Temporary, boolType,
                                      scopeId(1), span()});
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
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            boolType,
                            span(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  ZC_REQUIRE(lir != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(lir).functions()[0].returnCarrier().integerWidth() ==
            lir::IntegerBitWidth::Bit1);
}

// Builds a single-block LIR function that returns a multi-slot integer bundle
// directly (the RFC 0021 carrier-bundle shape). The slots are i32 constants in
// the given order.
lir::Module buildAggregateReturnModule(zc::ArrayPtr<const uint64_t> slotValues) {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  const auto carrier = ZC_REQUIRE_NONNULL(i32);

  lir::AggregateTypeTable layouts;
  zc::Vector<lir::AggregateField> fields;
  zc::Vector<lir::IntegerConstant> slots(slotValues.size());
  for (const auto value : slotValues) {
    fields.add(lir::AggregateField(zc::str("field", fields.size()), carrier));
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

  auto aggregate = layouts.intern(zc::mv(fields));
  ZC_REQUIRE(aggregate != zc::none);
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(70), zc::heapString("zom.module_init"),
                              ZC_ASSERT_NONNULL(aggregate), zc::mv(blocks)));
  return lir::Module(zc::mv(layouts), zc::mv(functions));
}

ZC_TEST("Multi-slot aggregate return lowers to a verified LLVM literal struct") {
  const uint64_t values[] = {42, 7};
  auto module = buildAggregateReturnModule(zc::arrayPtr(values));

  auto result = translateFixture(module);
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

  auto result = translateFixture(module);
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

  auto result = translateFixture(module);
  ZC_EXPECT(result.verified());
  ZC_EXPECT(result.textualIr().contains("ret i32 5"_zc));
  ZC_EXPECT(!result.textualIr().contains("insertvalue"_zc));
}

ZC_TEST("Conditional lowering accepts a preceding assignment in its entry block") {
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
  entryStatements.add(mir::MirStatement::assign(
      resultPlace(localId(2), i32),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(5))),
      mir::MirInitializationKind::Initialize, span()));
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

  ZC_EXPECT(lowerFixture(typeContext.semanticTypes(), function) != zc::none);
}

ZC_TEST("Conditional lowering accepts a locally assigned boolean value") {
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

  ZC_EXPECT(lowerFixture(typeContext.semanticTypes(), function) != zc::none);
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
    functions.add(lir::Function(tests::testDefinition(71), zc::heapString("zom.function.0"),
                                carrier, zc::mv(parameters), zc::mv(locals), zc::mv(callerBlocks)));
  }

  // Function 1: the callee, a single block returning its integer constant.
  {
    zc::Vector<lir::BasicBlock> calleeBlocks;
    calleeBlocks.add(
        lir::BasicBlock(ZC_REQUIRE_NONNULL(calleeEntry),
                        lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(calleeConstant))));
    functions.add(lir::Function(tests::testDefinition(72), zc::heapString("zom.function.1"),
                                carrier, zc::mv(calleeBlocks)));
  }

  // Function 2: the standalone leaf, a single block returning its integer
  // constant. It calls nothing and is called by nothing.
  {
    zc::Vector<lir::BasicBlock> leafBlocks;
    leafBlocks.add(
        lir::BasicBlock(ZC_REQUIRE_NONNULL(leafEntry),
                        lir::Terminator::returnInteger(ZC_REQUIRE_NONNULL(leafConstant))));
    functions.add(lir::Function(tests::testDefinition(73), zc::heapString("zom.function.2"),
                                carrier, zc::mv(leafBlocks)));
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

  auto result = translateFixture(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // All three functions are defined in the module.
  ZC_EXPECT(ir.contains("zom.function.0"_zc));
  ZC_EXPECT(ir.contains("zom.function.1"_zc));
  ZC_EXPECT(ir.contains("zom.function.2"_zc));

  // Exactly one call is emitted, and it targets the callee, never the leaf.
  ZC_EXPECT(countOccurrences(ir, "call i32"_zc) == 1);
  ZC_EXPECT(ir.contains("call i32 @zom.function.1("_zc));
  ZC_EXPECT(!ir.contains("call i32 @zom.function.2("_zc));

  // The callee and the leaf each return their own integer constant.
  ZC_EXPECT(ir.contains("ret i32 42"_zc));
  ZC_EXPECT(ir.contains("ret i32 9"_zc));
}

// Shared-receiver inherent method call: a Method-sourced callee with one
// shared-reference receiver parameter returning a scalar constant 7, and a
// caller that initializes a one-field owner local, takes its address, calls the
// method with that pointer, and returns the result. The addressed owner stays
// in memory and the receiver pointer flows through SSA.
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
                                           identity::SemanticTypeId cellType,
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
    projections.add(mir::MirProjection::dereference(receiverType, cellType));
    projections.add(mir::MirProjection::field(fieldDef, cellType, i32));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  // The pointer lowering is referent-agnostic; a shared reference to the folded
  // element carrier exercises the exact same LIR/LLVM pointer path as `&Cell`.
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  // Callee: one receiver parameter local, single block returning constant 7.
  {
    mir::MirFunction callee = buildSharedReceiverCallee(calleeOwner, i32, receiverType, cellType,
                                                        fieldDef, /*fieldRead=*/false);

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

    auto lir = lowerFixture(types, caller, callee);
    ZC_REQUIRE(lir != zc::none);
    const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

    auto result = translateFixture(lirModule);
    ZC_EXPECT(result.verified());
    if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("call i32"_zc));
    ZC_EXPECT(ir.contains("@zom.function.1(ptr"_zc));
    ZC_EXPECT(ir.contains("alloca { i32 }"_zc));
    ZC_EXPECT(!ir.contains("alloca ptr"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto forwarderOwner = tests::testDefinition(1);
  const auto leafOwner = tests::testDefinition(4);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

  auto lir = lowerFixture(types, caller, forwarder, leaf);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  ZC_EXPECT(ir.contains("zom.function.1"_zc));
  ZC_EXPECT(ir.contains("zom.function.2"_zc));
  // Exactly three calls: the hosted entry adapter -> module_init body, then
  // module_init -> forwarder and forwarder -> leaf.
  ZC_EXPECT(countOccurrences(ir, "call i32"_zc) == 3);
  ZC_EXPECT(ir.contains("call i32 @zom.function.1(ptr"_zc));
  ZC_EXPECT(ir.contains("call i32 @zom.function.2(ptr"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  mir::MirFunction callee =
      buildSharedReceiverCallee(calleeOwner, i32, receiverType, cellType, fieldDef,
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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.function.1(ptr"_zc));
  ZC_EXPECT(ir.contains("zom.module_init"_zc));
  // The callee loads the field through its SSA receiver argument.
  ZC_EXPECT(ir.contains("load i32, ptr %0"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

    auto lir = lowerFixture(types, caller, callee);
    ZC_REQUIRE(lir != zc::none);
    const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
    ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

    auto result = translateFixture(lirModule);
    ZC_EXPECT(result.verified());
    if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("call i32"_zc));
    ZC_EXPECT(ir.contains("@zom.function.1(ptr nonnull align 4 dereferenceable(4) %0, i32 %1)"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("add i32"_zc));
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.function.1(ptr nonnull align 4 dereferenceable(4) %0, i32 %1)"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The callee loads the receiver field and increments it; the call carries
  // only the receiver pointer and there is no ordinary i32 argument.
  ZC_EXPECT(ir.contains("load i32, ptr"_zc));
  ZC_EXPECT(ir.contains("add i32"_zc));
  ZC_EXPECT(ir.contains("@zom.function.1(ptr nonnull align 4 dereferenceable(4) %0)"_zc));
  ZC_EXPECT(!ir.contains("@zom.function.1(ptr %0, i32"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Mutable, cellType}));

  // Callee: one mutable receiver parameter local, single block returning
  // constant 7.
  mir::MirFunction callee = buildSharedReceiverCallee(calleeOwner, i32, receiverType, cellType,
                                                      fieldDef, /*fieldRead=*/false);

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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.function.1(ptr"_zc));
  ZC_EXPECT(ir.contains("alloca { i32 }"_zc));
  ZC_EXPECT(!ir.contains("alloca ptr"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@zom.function.1"_zc));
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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto setterOwner = tests::testDefinition(1);
  const auto getterOwner = tests::testDefinition(4);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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
      buildSharedReceiverCallee(getterOwner, i32, sharedReceiverType, cellType, fieldDef,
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

  auto lir = lowerFixture(types, caller, setter, getter);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The setter call carries no SSA result and the setter returns void; its
  // parameter (42 at the call site) is stored through the receiver pointer.
  ZC_EXPECT(ir.contains("call void"_zc));
  ZC_EXPECT(ir.contains("@zom.function.1"_zc));
  ZC_EXPECT(ir.contains("i32 42"_zc));
  ZC_EXPECT(ir.contains("ret void"_zc));
  // The getter loads the field and the entry returns its i32 result.
  ZC_EXPECT(ir.contains("call i32"_zc));
  ZC_EXPECT(ir.contains("@zom.function.2"_zc));
  ZC_EXPECT(ir.contains("load i32"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver scalar-local return preserves the local in LIR") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@zom.function.1"_zc));
  ZC_EXPECT(ir.contains("ret i32 42"_zc));

  const auto object = result.objectCode();
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("Shared-receiver scalar local supports initialization followed by overwrite") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
  const auto receiverType =
      internTypeData(types, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                type::semantic::Mutability::Const, cellType}));

  mir::MirFunction callee = buildReceiverScalarLocalCallee(calleeOwner, i32, receiverType);
  callee.blocks[0].statements.add(mir::MirStatement::assign(
      [&] {
        zc::Vector<mir::MirProjection> projections;
        return mir::MirPlace(localId(2), i32, zc::mv(projections), i32);
      }(),
      mir::MirRvalue::use(mir::MirOperand::constant(i32, integerConstant(11))),
      mir::MirInitializationKind::Overwrite, span()));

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
  auto module = lowerFixture(types, caller, callee);
  ZC_REQUIRE(module != zc::none);
  auto result = translateFixture(ZC_ASSERT_NONNULL(module));
  ZC_REQUIRE(result.verified());
  ZC_EXPECT(result.textualIr().contains("ret i32 11"_zc));
}

ZC_TEST("Shared-receiver method conditional lowers to a verified multi-block callee") {
  tests::TestSemanticTypeContext typeContext;
  const auto boolType = typeContext.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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

  auto lir = lowerFixture(types, caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
  ZC_EXPECT(lirModule.functions()[1].blocks().size() == 4);
  ZC_EXPECT(lirModule.functions()[1].parameters().size() == 2);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("@zom.function.1"_zc));
  ZC_EXPECT(ir.contains("br i1"_zc));
  ZC_EXPECT(ir.contains("phi i32"_zc));
  ZC_EXPECT(ir.contains("[ 42,"_zc));
  ZC_EXPECT(ir.contains("[ 0,"_zc));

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
  const auto structDef = typeContext.declareStruct("Cell"_zc);
  const auto fieldDef = tests::testDefinition(3);
  const auto callerOwner = tests::testDefinition(0);
  const auto calleeOwner = tests::testDefinition(1);
  auto& types = typeContext.semanticTypes();
  const auto cellType = typeContext.internType(
      type::semantic::TypeData(type::semantic::NominalTypeData{structDef, {}}));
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
                                                        cellType, fieldDef, /*fieldRead=*/false);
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

    ZC_EXPECT(lowerFixture(types, caller, callee) == zc::none);
  }

  // Case 2: a mutable receiver borrow whose call carries no activation agrees on
  // carrier but disagrees on the call effect; the independent validator rejects
  // the malformed pair even though the LIR module itself is structurally valid.
  {
    mir::MirFunction callee = buildSharedReceiverCallee(calleeOwner, i32, mutableReceiverType,
                                                        cellType, fieldDef, /*fieldRead=*/false);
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
    ZC_EXPECT(lowerFixture(types, caller, callee) == zc::none);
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
lir::ValueType aggregatePairCarrier(lir::AggregateTypeTable& types) {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);
  zc::Vector<lir::AggregateField> fields;
  fields.add(lir::AggregateField{zc::heapString("x"), ZC_REQUIRE_NONNULL(i32)});
  fields.add(lir::AggregateField{zc::heapString("y"), ZC_REQUIRE_NONNULL(i32)});
  auto aggregate = types.intern(zc::mv(fields));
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

  auto result = translateFixture(module);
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

ZC_TEST("Explicit AArch64 targets emit ELF and Mach-O relocatable objects") {
  tests::TestSemanticTypeContext typeContext;
  const auto i32 = typeContext.internPrimitive(type::semantic::PrimitiveKind::I32);
  auto function = buildScalarEntry(tests::testDefinition(0), i32, 42);
  auto lir = lowerFixture(typeContext.semanticTypes(), function);
  const auto& module = ZC_REQUIRE_NONNULL(lir);

  auto elf = translateFixture(module, armElf);
  expectVerifiedElf(elf);
  ZC_EXPECT(elf.textualIr().contains(armElf.triple));
  ZC_EXPECT(elf.textualIr().contains(armElf.layout));
  const auto elfObject = elf.objectCode();
  ZC_REQUIRE(elfObject.size() >= 64);
  ZC_EXPECT(elfObject[4] == 2 && elfObject[5] == 1);      // Little-endian ELF64.
  ZC_EXPECT(elfObject[16] == 1 && elfObject[17] == 0);    // ET_REL.
  ZC_EXPECT(elfObject[18] == 183 && elfObject[19] == 0);  // EM_AARCH64.

  auto mach = translateFixture(module, armMach, OptLevel::O2);
  ZC_REQUIRE(mach.verified(), mach.diagnostic());
  ZC_EXPECT(mach.textualIr().contains(armMach.triple));
  ZC_EXPECT(mach.textualIr().contains(armMach.layout));
  const auto machObject = mach.objectCode();
  ZC_REQUIRE(machObject.size() >= 32);
  ZC_EXPECT(machObject[0] == 0xcf && machObject[1] == 0xfa && machObject[2] == 0xed &&
            machObject[3] == 0xfe);  // MH_MAGIC_64.
  ZC_EXPECT(machObject[4] == 12 && machObject[5] == 0 && machObject[6] == 0 &&
            machObject[7] == 1);  // CPU_TYPE_ARM64.
  ZC_EXPECT(machObject[12] == 1 && machObject[13] == 0 && machObject[14] == 0 &&
            machObject[15] == 0);  // MH_OBJECT.

  auto mismatch = armElf;
  mismatch.layout = "e-m:e-i64:64"_zc;
  auto rejected = translateFixture(module, mismatch);
  ZC_EXPECT(!rejected.verified());
  ZC_EXPECT(rejected.diagnostic().contains("verified data layout differs"_zc));
  ZC_EXPECT(rejected.objectCode().size() == 0);
}

lir::ValueType lirIntegerCarrier(lir::IntegerBitWidth width) {
  auto value = lir::ValueType::integer(width);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

lir::ValueType lirFloatCarrier(lir::FloatFormat format) {
  auto value = lir::ValueType::floating(format);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

lir::IntegerConstant lirIntegerConstant(lir::ValueType carrier, uint64_t bits) {
  auto value = lir::IntegerConstant::from(carrier, bits);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

lir::Operand lirIntegerOperand(lir::ValueType carrier, uint64_t bits) {
  return lir::Operand::constant(lirIntegerConstant(carrier, bits));
}

lir::Operand lirFloatOperand(lir::ValueType carrier, uint64_t bits) {
  auto value = lir::FloatConstant::from(carrier, bits);
  ZC_REQUIRE(value != zc::none);
  return lir::Operand::constant(ZC_REQUIRE_NONNULL(value));
}

uint32_t lirFloat32Bits(float value) {
  uint32_t bits = 0;
  __builtin_memcpy(&bits, &value, sizeof(bits));
  return bits;
}

uint64_t lirFloat64Bits(double value) {
  uint64_t bits = 0;
  __builtin_memcpy(&bits, &value, sizeof(bits));
  return bits;
}

lir::ValueType lirInternAggregate(lir::AggregateTypeTable& types,
                                  zc::Vector<lir::AggregateField>&& fields) {
  auto value = types.intern(zc::mv(fields));
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(value);
}

lir::Operand lirAggregateOperand(lir::AggregateTypeTable& types, lir::ValueType carrier,
                                 zc::Vector<lir::Operand>&& fields) {
  auto value = lir::AggregateConstant::from(types, carrier, zc::mv(fields));
  ZC_REQUIRE(value != zc::none);
  return lir::Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(value)));
}

uint32_t lirAddCExternal(zc::Vector<lir::ExternalSymbol>& externals, zc::String&& name,
                         lir::ValueType result, zc::Vector<lir::ValueType>&& parameters,
                         lir::NarrowInteger resultInteger = lir::NarrowInteger::None,
                         zc::Vector<lir::NarrowInteger>&& parameterIntegers = {},
                         bool variadic = false) {
  externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::C, zc::mv(name), result,
                                    zc::mv(parameters), resultInteger, zc::mv(parameterIntegers),
                                    variadic));
  return static_cast<uint32_t>(externals.size());
}

lir::Function lirReturnCallFunction(identity::DefId owner, zc::String&& name,
                                    lir::ValueType resultCarrier, uint32_t symbolOrdinal,
                                    zc::Vector<lir::Operand>&& arguments,
                                    zc::Vector<lir::NarrowInteger>&& annotations = {}) {
  const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  const bool hasResult = resultCarrier.kind() != lir::ValueTypeKind::Unit;
  zc::Vector<lir::Local> locals;
  if (hasResult) locals.add(lir::Local(1, resultCarrier));
  auto call = lir::Terminator::externCall(symbolOrdinal, hasResult ? 1 : 0, zc::mv(arguments), done,
                                          zc::mv(annotations));
  ZC_REQUIRE(call != zc::none);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
  if (hasResult) {
    blocks.add(
        lir::BasicBlock(done, zc::Vector<lir::Statement>(), lir::Terminator::returnLocal(1)));
  } else {
    blocks.add(lir::BasicBlock(done, zc::Vector<lir::Statement>(), lir::Terminator::returnVoid()));
  }
  return lir::Function(owner, zc::mv(name), resultCarrier, zc::Vector<lir::Local>(), zc::mv(locals),
                       zc::mv(blocks));
}

lir::Function lirScalarCheckFunction(identity::DefId owner, zc::String&& name,
                                     lir::ValueType resultCarrier, uint32_t symbolOrdinal,
                                     zc::Vector<lir::Operand>&& arguments, lir::Operand expected,
                                     zc::Vector<lir::NarrowInteger>&& annotations = {}) {
  const auto checkBlock = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  const auto passBlock = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(3));
  const auto failBlock = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(4));
  const auto i32 = lirIntegerCarrier(lir::IntegerBitWidth::Bit32);
  const auto boolean = lirIntegerCarrier(lir::IntegerBitWidth::Bit1);
  auto call = lir::Terminator::externCall(symbolOrdinal, 1, zc::mv(arguments), checkBlock,
                                          zc::mv(annotations));
  ZC_REQUIRE(call != zc::none);
  zc::Vector<lir::Statement> statements;
  statements.add(lir::Statement::compare(2, lir::ComparisonOp::Eq, lir::Operand::localUse(1),
                                         zc::mv(expected)));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
  blocks.add(lir::BasicBlock(checkBlock, zc::mv(statements),
                             lir::Terminator::condBranch(2, passBlock, failBlock)));
  blocks.add(lir::BasicBlock(passBlock, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(lirIntegerConstant(i32, 1))));
  blocks.add(lir::BasicBlock(failBlock, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(lirIntegerConstant(i32, 0))));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, resultCarrier));
  locals.add(lir::Local(2, boolean));
  return lir::Function(owner, zc::mv(name), i32, zc::Vector<lir::Local>(), zc::mv(locals),
                       zc::mv(blocks));
}

struct LirExpectedAggregateField final {
  uint32_t index = 0;
  uint32_t subIndex = UINT32_MAX;
  lir::ValueType parentCarrier;
  lir::ValueType carrier;
  lir::Operand expected;

  LirExpectedAggregateField(uint32_t fieldIndex, lir::ValueType fieldCarrier,
                            lir::Operand expectedValue)
      : index(fieldIndex), carrier(fieldCarrier), expected(zc::mv(expectedValue)) {}

  LirExpectedAggregateField(uint32_t parentIndex, uint32_t fieldIndex, lir::ValueType nestedParent,
                            lir::ValueType fieldCarrier, lir::Operand expectedValue)
      : index(parentIndex),
        subIndex(fieldIndex),
        parentCarrier(nestedParent),
        carrier(fieldCarrier),
        expected(zc::mv(expectedValue)) {}
};

lir::Function lirAggregateCheckFunction(identity::DefId owner, zc::String&& name,
                                        lir::ValueType aggregateCarrier, uint32_t symbolOrdinal,
                                        zc::Vector<lir::Operand>&& arguments,
                                        zc::Vector<LirExpectedAggregateField>&& expectations) {
  const auto checkBlock = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  const auto passBlock = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(3));
  const auto failBlock = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(4));
  const auto i32 = lirIntegerCarrier(lir::IntegerBitWidth::Bit32);
  const auto boolean = lirIntegerCarrier(lir::IntegerBitWidth::Bit1);
  auto call = lir::Terminator::externCall(symbolOrdinal, 1, zc::mv(arguments), checkBlock);
  ZC_REQUIRE(call != zc::none);
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, aggregateCarrier));
  zc::Vector<lir::Statement> statements;
  uint32_t accumulator = 0;
  for (auto& expectation : expectations) {
    uint32_t sourceOrdinal = 1;
    uint32_t fieldIndex = expectation.index;
    if (expectation.subIndex != UINT32_MAX) {
      const uint32_t parentOrdinal = static_cast<uint32_t>(locals.size()) + 1;
      locals.add(lir::Local(parentOrdinal, expectation.parentCarrier));
      statements.add(lir::Statement::extractField(parentOrdinal, sourceOrdinal, expectation.index));
      sourceOrdinal = parentOrdinal;
      fieldIndex = expectation.subIndex;
    }
    const uint32_t extractedOrdinal = static_cast<uint32_t>(locals.size()) + 1;
    locals.add(lir::Local(extractedOrdinal, expectation.carrier));
    statements.add(lir::Statement::extractField(extractedOrdinal, sourceOrdinal, fieldIndex));
    const uint32_t conditionOrdinal = static_cast<uint32_t>(locals.size()) + 1;
    locals.add(lir::Local(conditionOrdinal, boolean));
    statements.add(lir::Statement::compare(conditionOrdinal, lir::ComparisonOp::Eq,
                                           lir::Operand::localUse(extractedOrdinal),
                                           zc::mv(expectation.expected)));
    if (accumulator == 0) {
      accumulator = conditionOrdinal;
    } else {
      const uint32_t mergedOrdinal = static_cast<uint32_t>(locals.size()) + 1;
      locals.add(lir::Local(mergedOrdinal, boolean));
      statements.add(lir::Statement::arithmetic(mergedOrdinal, lir::ArithmeticOp::BitAnd,
                                                lir::Operand::localUse(accumulator),
                                                lir::Operand::localUse(conditionOrdinal)));
      accumulator = mergedOrdinal;
    }
  }
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
  blocks.add(lir::BasicBlock(checkBlock, zc::mv(statements),
                             lir::Terminator::condBranch(accumulator, passBlock, failBlock)));
  blocks.add(lir::BasicBlock(passBlock, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(lirIntegerConstant(i32, 1))));
  blocks.add(lir::BasicBlock(failBlock, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(lirIntegerConstant(i32, 0))));
  return lir::Function(owner, zc::mv(name), i32, zc::Vector<lir::Local>(), zc::mv(locals),
                       zc::mv(blocks));
}

lir::Module buildCAggregateCalls() {
  auto integer = [](lir::IntegerBitWidth width) {
    auto result = lir::ValueType::integer(width);
    return ZC_REQUIRE_NONNULL(result);
  };
  auto constant = [](lir::ValueType type, uint64_t bits) {
    auto value = lir::IntegerConstant::from(type, bits);
    return lir::Operand::constant(ZC_REQUIRE_NONNULL(value));
  };
  const auto i8 = integer(lir::IntegerBitWidth::Bit8);
  const auto i16 = integer(lir::IntegerBitWidth::Bit16);
  const auto i32 = integer(lir::IntegerBitWidth::Bit32);
  const auto i64 = integer(lir::IntegerBitWidth::Bit64);
  const auto boolean = integer(lir::IntegerBitWidth::Bit1);
  const auto f32 = lirFloatCarrier(lir::FloatFormat::Binary32);
  const auto f64 = lirFloatCarrier(lir::FloatFormat::Binary64);
  const zc::StringPtr names[] = {"abi_registers"_zc, "abi_register_pressure"_zc, "abi_memory"_zc};
  const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  lir::AggregateTypeTable types;
  zc::Vector<lir::Function> functions;
  zc::Vector<lir::ExternalSymbol> externals;
  for (uint32_t i = 0; i < zc::size(names); ++i) {
    const auto middle = i == 2 ? i64 : i32;
    zc::Vector<lir::AggregateField> fields;
    fields.add(lir::AggregateField(zc::str("first"), i32));
    fields.add(lir::AggregateField(zc::str("second"), middle));
    fields.add(lir::AggregateField(zc::str("third"), i32));
    auto interned = types.intern(zc::mv(fields));
    const auto aggregate = ZC_REQUIRE_NONNULL(interned);

    zc::Vector<lir::ValueType> carriers;
    zc::Vector<lir::Operand> arguments;
    if (i == 1) {
      for (uint64_t value = 1; value <= 5; ++value) {
        carriers.add(i64);
        arguments.add(constant(i64, value));
      }
    }
    carriers.add(aggregate);
    zc::Vector<lir::Operand> values;
    values.add(constant(i32, 10));
    values.add(constant(middle, 11));
    values.add(constant(i32, 21));
    auto parameter = lir::AggregateConstant::from(types, aggregate, zc::mv(values));
    arguments.add(lir::Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(parameter))));
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::C, zc::str(names[i]), aggregate,
                                      zc::mv(carriers)));
    auto call = lir::Terminator::externCall(i + 1, 1, zc::mv(arguments), done);
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(ZC_REQUIRE_NONNULL(call))));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::extractField(2, 1, 2));
    blocks.add(lir::BasicBlock(done, zc::mv(statements), lir::Terminator::returnLocal(2)));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, aggregate));
    locals.add(lir::Local(2, i32));
    functions.add(lir::Function(tests::testDefinition(i), zc::str("zom_", names[i]), i32, {},
                                zc::mv(locals), zc::mv(blocks)));
  }

  zc::Vector<lir::AggregateField> floatPairFields;
  floatPairFields.add(lir::AggregateField(zc::str("first"), f32));
  floatPairFields.add(lir::AggregateField(zc::str("second"), f32));
  const auto floatPair = lirInternAggregate(types, zc::mv(floatPairFields));
  zc::Vector<lir::AggregateField> floatQuadFields;
  floatQuadFields.add(lir::AggregateField(zc::str("first"), f32));
  floatQuadFields.add(lir::AggregateField(zc::str("second"), f32));
  floatQuadFields.add(lir::AggregateField(zc::str("third"), f32));
  floatQuadFields.add(lir::AggregateField(zc::str("fourth"), f32));
  const auto floatQuad = lirInternAggregate(types, zc::mv(floatQuadFields));
  zc::Vector<lir::AggregateField> doublePairFields;
  doublePairFields.add(lir::AggregateField(zc::str("first"), f64));
  doublePairFields.add(lir::AggregateField(zc::str("second"), f64));
  const auto doublePair = lirInternAggregate(types, zc::mv(doublePairFields));
  zc::Vector<lir::AggregateField> nestedFields;
  nestedFields.add(lir::AggregateField(zc::str("inner"), floatPair));
  nestedFields.add(lir::AggregateField(zc::str("outer"), floatPair));
  const auto nestedFloat = lirInternAggregate(types, zc::mv(nestedFields));
  zc::Vector<lir::AggregateField> mixedIntFloatFields;
  mixedIntFloatFields.add(lir::AggregateField(zc::str("integer"), i32));
  mixedIntFloatFields.add(lir::AggregateField(zc::str("floating"), f32));
  const auto mixedIntFloat = lirInternAggregate(types, zc::mv(mixedIntFloatFields));
  zc::Vector<lir::AggregateField> mixedIntDoubleFields;
  mixedIntDoubleFields.add(lir::AggregateField(zc::str("integer"), i64));
  mixedIntDoubleFields.add(lir::AggregateField(zc::str("floating"), f64));
  const auto mixedIntDouble = lirInternAggregate(types, zc::mv(mixedIntDoubleFields));
  zc::Vector<lir::AggregateField> bigFloatFields;
  const zc::StringPtr bigNames[] = {"a"_zc, "b"_zc, "c"_zc, "d"_zc, "e"_zc};
  for (const auto name : bigNames) bigFloatFields.add(lir::AggregateField(zc::str(name), f64));
  const auto bigFloat = lirInternAggregate(types, zc::mv(bigFloatFields));

  uint32_t ownerIndex = 3;
  auto nextOwner = [&]() { return tests::testDefinition(ownerIndex++); };

  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(floatPair);
    lirAddCExternal(externals, zc::str("abi_hfa_pair"), floatPair, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> fields;
    fields.add(lirFloatOperand(f32, lirFloat32Bits(1.0f)));
    fields.add(lirFloatOperand(f32, lirFloat32Bits(2.0f)));
    arguments.add(lirAggregateOperand(types, floatPair, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(
        LirExpectedAggregateField(0, f32, lirFloatOperand(f32, lirFloat32Bits(11.0f))));
    expectations.add(
        LirExpectedAggregateField(1, f32, lirFloatOperand(f32, lirFloat32Bits(22.0f))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_hfa_pair"), floatPair, 4,
                                            zc::mv(arguments), zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(floatQuad);
    lirAddCExternal(externals, zc::str("abi_hfa_quad"), floatQuad, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> fields;
    fields.add(lirFloatOperand(f32, lirFloat32Bits(1.0f)));
    fields.add(lirFloatOperand(f32, lirFloat32Bits(2.0f)));
    fields.add(lirFloatOperand(f32, lirFloat32Bits(3.0f)));
    fields.add(lirFloatOperand(f32, lirFloat32Bits(4.0f)));
    arguments.add(lirAggregateOperand(types, floatQuad, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, f32, lirFloatOperand(f32, lirFloat32Bits(2.0f))));
    expectations.add(LirExpectedAggregateField(1, f32, lirFloatOperand(f32, lirFloat32Bits(4.0f))));
    expectations.add(LirExpectedAggregateField(2, f32, lirFloatOperand(f32, lirFloat32Bits(6.0f))));
    expectations.add(LirExpectedAggregateField(3, f32, lirFloatOperand(f32, lirFloat32Bits(8.0f))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_hfa_quad"), floatQuad, 5,
                                            zc::mv(arguments), zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(doublePair);
    lirAddCExternal(externals, zc::str("abi_hfa_double_pair"), doublePair, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> fields;
    fields.add(lirFloatOperand(f64, lirFloat64Bits(1.0)));
    fields.add(lirFloatOperand(f64, lirFloat64Bits(2.0)));
    arguments.add(lirAggregateOperand(types, doublePair, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, f64, lirFloatOperand(f64, lirFloat64Bits(2.5))));
    expectations.add(LirExpectedAggregateField(1, f64, lirFloatOperand(f64, lirFloat64Bits(4.5))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_hfa_double_pair"),
                                            doublePair, 6, zc::mv(arguments),
                                            zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(nestedFloat);
    lirAddCExternal(externals, zc::str("abi_hfa_nested"), nestedFloat, zc::mv(parameters));
    zc::Vector<lir::Operand> innerFields;
    innerFields.add(lirFloatOperand(f32, lirFloat32Bits(1.0f)));
    innerFields.add(lirFloatOperand(f32, lirFloat32Bits(2.0f)));
    zc::Vector<lir::Operand> outerFields;
    outerFields.add(lirFloatOperand(f32, lirFloat32Bits(3.0f)));
    outerFields.add(lirFloatOperand(f32, lirFloat32Bits(4.0f)));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> nestedFieldsValues;
    nestedFieldsValues.add(lirAggregateOperand(types, floatPair, zc::mv(innerFields)));
    nestedFieldsValues.add(lirAggregateOperand(types, floatPair, zc::mv(outerFields)));
    arguments.add(lirAggregateOperand(types, nestedFloat, zc::mv(nestedFieldsValues)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, 0, floatPair, f32,
                                               lirFloatOperand(f32, lirFloat32Bits(2.0f))));
    expectations.add(LirExpectedAggregateField(0, 1, floatPair, f32,
                                               lirFloatOperand(f32, lirFloat32Bits(4.0f))));
    expectations.add(LirExpectedAggregateField(1, 0, floatPair, f32,
                                               lirFloatOperand(f32, lirFloat32Bits(6.0f))));
    expectations.add(LirExpectedAggregateField(1, 1, floatPair, f32,
                                               lirFloatOperand(f32, lirFloat32Bits(8.0f))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_hfa_nested"), nestedFloat,
                                            7, zc::mv(arguments), zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(mixedIntFloat);
    lirAddCExternal(externals, zc::str("abi_mixed_int_float"), mixedIntFloat, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> fields;
    fields.add(lirIntegerOperand(i32, 7));
    fields.add(lirFloatOperand(f32, lirFloat32Bits(2.5f)));
    arguments.add(lirAggregateOperand(types, mixedIntFloat, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, i32, lirIntegerOperand(i32, 12)));
    expectations.add(LirExpectedAggregateField(1, f32, lirFloatOperand(f32, lirFloat32Bits(4.0f))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_mixed_int_float"),
                                            mixedIntFloat, 8, zc::mv(arguments),
                                            zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(mixedIntDouble);
    lirAddCExternal(externals, zc::str("abi_mixed_int_double"), mixedIntDouble, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> fields;
    fields.add(lirIntegerOperand(i64, 7));
    fields.add(lirFloatOperand(f64, lirFloat64Bits(2.5)));
    arguments.add(lirAggregateOperand(types, mixedIntDouble, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, i64, lirIntegerOperand(i64, 14)));
    expectations.add(LirExpectedAggregateField(1, f64, lirFloatOperand(f64, lirFloat64Bits(4.75))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_mixed_int_double"),
                                            mixedIntDouble, 9, zc::mv(arguments),
                                            zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(bigFloat);
    lirAddCExternal(externals, zc::str("abi_big_float"), bigFloat, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    zc::Vector<lir::Operand> fields;
    for (uint32_t index = 1; index <= 5; ++index) {
      fields.add(lirFloatOperand(f64, lirFloat64Bits(static_cast<double>(index))));
    }
    arguments.add(lirAggregateOperand(types, bigFloat, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, f64, lirFloatOperand(f64, lirFloat64Bits(2.0))));
    expectations.add(LirExpectedAggregateField(1, f64, lirFloatOperand(f64, lirFloat64Bits(4.0))));
    expectations.add(LirExpectedAggregateField(2, f64, lirFloatOperand(f64, lirFloat64Bits(6.0))));
    expectations.add(LirExpectedAggregateField(3, f64, lirFloatOperand(f64, lirFloat64Bits(8.0))));
    expectations.add(LirExpectedAggregateField(4, f64, lirFloatOperand(f64, lirFloat64Bits(10.0))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_big_float"), bigFloat, 10,
                                            zc::mv(arguments), zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    for (uint32_t index = 0; index < 7; ++index) parameters.add(f64);
    parameters.add(doublePair);
    lirAddCExternal(externals, zc::str("abi_sse_pressure"), doublePair, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    for (uint32_t index = 1; index <= 7; ++index) {
      arguments.add(lirFloatOperand(f64, lirFloat64Bits(static_cast<double>(index))));
    }
    zc::Vector<lir::Operand> fields;
    fields.add(lirFloatOperand(f64, lirFloat64Bits(10.0)));
    fields.add(lirFloatOperand(f64, lirFloat64Bits(20.0)));
    arguments.add(lirAggregateOperand(types, doublePair, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, f64, lirFloatOperand(f64, lirFloat64Bits(18.0))));
    expectations.add(LirExpectedAggregateField(1, f64, lirFloatOperand(f64, lirFloat64Bits(28.0))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_sse_pressure"),
                                            doublePair, 11, zc::mv(arguments),
                                            zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    for (uint32_t index = 0; index < 5; ++index) parameters.add(i64);
    parameters.add(mixedIntFloat);
    lirAddCExternal(externals, zc::str("abi_gp_pressure"), mixedIntFloat, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    for (uint64_t index = 1; index <= 5; ++index) { arguments.add(lirIntegerOperand(i64, index)); }
    zc::Vector<lir::Operand> fields;
    fields.add(lirIntegerOperand(i32, 100));
    fields.add(lirFloatOperand(f32, lirFloat32Bits(1.5f)));
    arguments.add(lirAggregateOperand(types, mixedIntFloat, zc::mv(fields)));
    zc::Vector<LirExpectedAggregateField> expectations;
    expectations.add(LirExpectedAggregateField(0, i32, lirIntegerOperand(i32, 115)));
    expectations.add(LirExpectedAggregateField(1, f32, lirFloatOperand(f32, lirFloat32Bits(4.5f))));
    functions.add(lirAggregateCheckFunction(nextOwner(), zc::str("zom_abi_gp_pressure"),
                                            mixedIntFloat, 12, zc::mv(arguments),
                                            zc::mv(expectations)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i8);
    parameters.add(i8);
    parameters.add(i16);
    parameters.add(i16);
    parameters.add(boolean);
    zc::Vector<lir::NarrowInteger> parameterIntegers;
    parameterIntegers.add(lir::NarrowInteger::Signed);
    parameterIntegers.add(lir::NarrowInteger::Unsigned);
    parameterIntegers.add(lir::NarrowInteger::Signed);
    parameterIntegers.add(lir::NarrowInteger::Unsigned);
    parameterIntegers.add(lir::NarrowInteger::None);
    lirAddCExternal(externals, zc::str("abi_narrow_mix"), i32, zc::mv(parameters),
                    lir::NarrowInteger::None, zc::mv(parameterIntegers));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i8, 251));
    arguments.add(lirIntegerOperand(i8, 250));
    arguments.add(lirIntegerOperand(i16, 65236));
    arguments.add(lirIntegerOperand(i16, 65000));
    arguments.add(lirIntegerOperand(boolean, 1));
    functions.add(lirReturnCallFunction(nextOwner(), zc::str("zom_abi_narrow_mix"), i32, 13,
                                        zc::mv(arguments)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i8);
    zc::Vector<lir::NarrowInteger> parameterIntegers;
    parameterIntegers.add(lir::NarrowInteger::Signed);
    lirAddCExternal(externals, zc::str("abi_narrow_s8"), i8, zc::mv(parameters),
                    lir::NarrowInteger::Signed, zc::mv(parameterIntegers));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i8, 251));
    functions.add(lirScalarCheckFunction(nextOwner(), zc::str("zom_abi_narrow_s8"), i8, 14,
                                         zc::mv(arguments), lirIntegerOperand(i8, 251)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i8);
    zc::Vector<lir::NarrowInteger> parameterIntegers;
    parameterIntegers.add(lir::NarrowInteger::Unsigned);
    lirAddCExternal(externals, zc::str("abi_narrow_u8"), i8, zc::mv(parameters),
                    lir::NarrowInteger::Unsigned, zc::mv(parameterIntegers));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i8, 250));
    functions.add(lirScalarCheckFunction(nextOwner(), zc::str("zom_abi_narrow_u8"), i8, 15,
                                         zc::mv(arguments), lirIntegerOperand(i8, 250)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i16);
    zc::Vector<lir::NarrowInteger> parameterIntegers;
    parameterIntegers.add(lir::NarrowInteger::Signed);
    lirAddCExternal(externals, zc::str("abi_narrow_s16"), i16, zc::mv(parameters),
                    lir::NarrowInteger::Signed, zc::mv(parameterIntegers));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i16, 65236));
    functions.add(lirScalarCheckFunction(nextOwner(), zc::str("zom_abi_narrow_s16"), i16, 16,
                                         zc::mv(arguments), lirIntegerOperand(i16, 65236)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i16);
    zc::Vector<lir::NarrowInteger> parameterIntegers;
    parameterIntegers.add(lir::NarrowInteger::Unsigned);
    lirAddCExternal(externals, zc::str("abi_narrow_u16"), i16, zc::mv(parameters),
                    lir::NarrowInteger::Unsigned, zc::mv(parameterIntegers));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i16, 65000));
    functions.add(lirScalarCheckFunction(nextOwner(), zc::str("zom_abi_narrow_u16"), i16, 17,
                                         zc::mv(arguments), lirIntegerOperand(i16, 65000)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(boolean);
    zc::Vector<lir::NarrowInteger> parameterIntegers;
    parameterIntegers.add(lir::NarrowInteger::None);
    lirAddCExternal(externals, zc::str("abi_narrow_bool"), boolean, zc::mv(parameters),
                    lir::NarrowInteger::None, zc::mv(parameterIntegers));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(boolean, 1));
    functions.add(lirScalarCheckFunction(nextOwner(), zc::str("zom_abi_narrow_bool"), boolean, 18,
                                         zc::mv(arguments), lirIntegerOperand(boolean, 1)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i32);
    lirAddCExternal(externals, zc::str("abi_variadic_mix"), i64, zc::mv(parameters),
                    lir::NarrowInteger::None, zc::Vector<lir::NarrowInteger>(),
                    /*variadic=*/true);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i32, 9));
    arguments.add(lirIntegerOperand(i8, 249));
    arguments.add(lirIntegerOperand(i8, 251));
    arguments.add(lirIntegerOperand(i16, 65236));
    arguments.add(lirIntegerOperand(i16, 65000));
    arguments.add(lirIntegerOperand(boolean, 1));
    arguments.add(lirFloatOperand(f32, lirFloat32Bits(3.5f)));
    arguments.add(lirFloatOperand(f64, lirFloat64Bits(4.5)));
    arguments.add(lirIntegerOperand(i64, 1234567890123ULL));
    zc::Vector<lir::Operand> pairFields;
    pairFields.add(lirFloatOperand(f32, lirFloat32Bits(1.5f)));
    pairFields.add(lirFloatOperand(f32, lirFloat32Bits(2.5f)));
    arguments.add(lirAggregateOperand(types, floatPair, zc::mv(pairFields)));
    zc::Vector<lir::NarrowInteger> annotations;
    annotations.add(lir::NarrowInteger::Signed);
    annotations.add(lir::NarrowInteger::Unsigned);
    annotations.add(lir::NarrowInteger::Signed);
    annotations.add(lir::NarrowInteger::Unsigned);
    annotations.add(lir::NarrowInteger::None);
    annotations.add(lir::NarrowInteger::None);
    annotations.add(lir::NarrowInteger::None);
    annotations.add(lir::NarrowInteger::None);
    annotations.add(lir::NarrowInteger::None);
    functions.add(lirScalarCheckFunction(nextOwner(), zc::str("zom_abi_variadic_mix"), i64, 19,
                                         zc::mv(arguments), lirIntegerOperand(i64, 1),
                                         zc::mv(annotations)));
  }
  return lir::Module(zc::mv(types), zc::mv(functions), {}, {}, zc::mv(externals));
}

lir::Module buildCAbiShapeModule() {
  const auto i32 = lirIntegerCarrier(lir::IntegerBitWidth::Bit32);
  const auto i64 = lirIntegerCarrier(lir::IntegerBitWidth::Bit64);
  const auto f32 = lirFloatCarrier(lir::FloatFormat::Binary32);
  const auto f64 = lirFloatCarrier(lir::FloatFormat::Binary64);
  const auto pointer = lir::ValueType::pointer(0);
  lir::AggregateTypeTable types;
  zc::Vector<lir::Function> functions;
  zc::Vector<lir::ExternalSymbol> externals;
  uint32_t ownerIndex = 0;
  auto nextOwner = [&]() { return tests::testDefinition(ownerIndex++); };

  const auto addAggregateShape = [&](zc::String&& symbolName, zc::String&& functionName,
                                     zc::Vector<lir::AggregateField>&& fields,
                                     zc::Vector<lir::Operand>&& values) {
    const auto aggregate = lirInternAggregate(types, zc::mv(fields));
    zc::Vector<lir::ValueType> parameters;
    parameters.add(aggregate);
    const uint32_t ordinal =
        lirAddCExternal(externals, zc::mv(symbolName), aggregate, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirAggregateOperand(types, aggregate, zc::mv(values)));
    functions.add(lirReturnCallFunction(nextOwner(), zc::mv(functionName), aggregate, ordinal,
                                        zc::mv(arguments)));
  };

  for (uint32_t count = 1; count <= 4; ++count) {
    zc::Vector<lir::AggregateField> f32Fields;
    zc::Vector<lir::Operand> f32Values;
    zc::Vector<lir::AggregateField> f64Fields;
    zc::Vector<lir::Operand> f64Values;
    for (uint32_t index = 0; index < count; ++index) {
      f32Fields.add(lir::AggregateField(zc::str("f", index), f32));
      f32Values.add(lirFloatOperand(f32, 0));
      f64Fields.add(lir::AggregateField(zc::str("d", index), f64));
      f64Values.add(lirFloatOperand(f64, 0));
    }
    addAggregateShape(zc::str("abi_shape_f", count), zc::str("zom_abi_shape_f", count),
                      zc::mv(f32Fields), zc::mv(f32Values));
    addAggregateShape(zc::str("abi_shape_d", count), zc::str("zom_abi_shape_d", count),
                      zc::mv(f64Fields), zc::mv(f64Values));
  }

  {
    zc::Vector<lir::AggregateField> fields;
    fields.add(lir::AggregateField(zc::str("a"), f32));
    fields.add(lir::AggregateField(zc::str("b"), f64));
    zc::Vector<lir::Operand> values;
    values.add(lirFloatOperand(f32, 0));
    values.add(lirFloatOperand(f64, 0));
    addAggregateShape(zc::str("abi_shape_f32_f64"), zc::str("zom_abi_shape_f32_f64"),
                      zc::mv(fields), zc::mv(values));
  }
  {
    zc::Vector<lir::AggregateField> fields;
    fields.add(lir::AggregateField(zc::str("a"), f64));
    fields.add(lir::AggregateField(zc::str("b"), i64));
    zc::Vector<lir::Operand> values;
    values.add(lirFloatOperand(f64, 0));
    values.add(lirIntegerOperand(i64, 0));
    addAggregateShape(zc::str("abi_shape_f64_i64"), zc::str("zom_abi_shape_f64_i64"),
                      zc::mv(fields), zc::mv(values));
  }
  {
    zc::Vector<lir::AggregateField> fields;
    zc::Vector<lir::Operand> values;
    for (uint32_t index = 0; index < 5; ++index) {
      fields.add(lir::AggregateField(zc::str("f", index), f32));
      values.add(lirFloatOperand(f32, 0));
    }
    addAggregateShape(zc::str("abi_shape_f5"), zc::str("zom_abi_shape_f5"), zc::mv(fields),
                      zc::mv(values));
  }
  {
    zc::Vector<lir::AggregateField> fields;
    fields.add(lir::AggregateField(zc::str("a"), f32));
    fields.add(lir::AggregateField(zc::str("b"), f32));
    fields.add(lir::AggregateField(zc::str("c"), f64));
    zc::Vector<lir::Operand> values;
    values.add(lirFloatOperand(f32, 0));
    values.add(lirFloatOperand(f32, 0));
    values.add(lirFloatOperand(f64, 0));
    addAggregateShape(zc::str("abi_shape_f32x2_f64"), zc::str("zom_abi_shape_f32x2_f64"),
                      zc::mv(fields), zc::mv(values));
  }
  {
    zc::Vector<lir::AggregateField> fields;
    fields.add(lir::AggregateField(zc::str("address"), pointer));
    fields.add(lir::AggregateField(zc::str("tag"), i32));
    zc::Vector<uint8_t> bytes;
    bytes.add(static_cast<uint8_t>('p'));
    auto stringConstant = lir::StringConstant::from(pointer, zc::mv(bytes));
    ZC_REQUIRE(stringConstant != zc::none);
    zc::Vector<lir::Operand> values;
    values.add(lir::Operand::constant(zc::mv(ZC_REQUIRE_NONNULL(stringConstant))));
    values.add(lirIntegerOperand(i32, 0));
    addAggregateShape(zc::str("abi_shape_pointer"), zc::str("zom_abi_shape_pointer"),
                      zc::mv(fields), zc::mv(values));
  }
  {
    zc::Vector<lir::AggregateField> triFields;
    triFields.add(lir::AggregateField(zc::str("a"), i64));
    triFields.add(lir::AggregateField(zc::str("b"), i64));
    triFields.add(lir::AggregateField(zc::str("c"), i64));
    const auto tri = lirInternAggregate(types, zc::mv(triFields));
    zc::Vector<lir::AggregateField> mixedFields;
    mixedFields.add(lir::AggregateField(zc::str("integer"), i32));
    mixedFields.add(lir::AggregateField(zc::str("floating"), f32));
    const auto mixed = lirInternAggregate(types, zc::mv(mixedFields));
    zc::Vector<lir::ValueType> parameters;
    for (uint32_t index = 0; index < 5; ++index) parameters.add(i64);
    parameters.add(mixed);
    const uint32_t ordinal =
        lirAddCExternal(externals, zc::str("abi_sret_pressure"), tri, zc::mv(parameters));
    zc::Vector<lir::Operand> arguments;
    for (uint32_t index = 0; index < 5; ++index) arguments.add(lirIntegerOperand(i64, 0));
    zc::Vector<lir::Operand> mixedFieldsValues;
    mixedFieldsValues.add(lirIntegerOperand(i32, 0));
    mixedFieldsValues.add(lirFloatOperand(f32, 0));
    arguments.add(lirAggregateOperand(types, mixed, zc::mv(mixedFieldsValues)));
    functions.add(lirReturnCallFunction(nextOwner(), zc::str("zom_abi_sret_pressure"), tri, ordinal,
                                        zc::mv(arguments)));
  }
  {
    zc::Vector<lir::AggregateField> bigFields;
    zc::Vector<lir::Operand> bigValues;
    for (uint32_t index = 0; index < 5; ++index) {
      bigFields.add(lir::AggregateField(zc::str("d", index), f64));
      bigValues.add(lirFloatOperand(f64, 0));
    }
    const auto big = lirInternAggregate(types, zc::mv(bigFields));
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i32);
    const uint32_t ordinal = lirAddCExternal(externals, zc::str("abi_vsum_big"), i32,
                                             zc::mv(parameters), lir::NarrowInteger::None,
                                             zc::Vector<lir::NarrowInteger>(), /*variadic=*/true);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i32, 1));
    arguments.add(lirAggregateOperand(types, big, zc::mv(bigValues)));
    functions.add(lirReturnCallFunction(nextOwner(), zc::str("zom_abi_vsum_big"), i32, ordinal,
                                        zc::mv(arguments)));
  }
  {
    zc::Vector<lir::AggregateField> pairFields;
    pairFields.add(lir::AggregateField(zc::str("first"), f64));
    pairFields.add(lir::AggregateField(zc::str("second"), f64));
    const auto doublePair = lirInternAggregate(types, zc::mv(pairFields));
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i32);
    const uint32_t ordinal = lirAddCExternal(externals, zc::str("abi_vsum_pair"), i32,
                                             zc::mv(parameters), lir::NarrowInteger::None,
                                             zc::Vector<lir::NarrowInteger>(), /*variadic=*/true);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i32, 1));
    zc::Vector<lir::Operand> pairValues;
    pairValues.add(lirFloatOperand(f64, 0));
    pairValues.add(lirFloatOperand(f64, 0));
    arguments.add(lirAggregateOperand(types, doublePair, zc::mv(pairValues)));
    functions.add(lirReturnCallFunction(nextOwner(), zc::str("zom_abi_vsum_pair"), i32, ordinal,
                                        zc::mv(arguments)));
  }
  {
    zc::Vector<lir::AggregateField> mixedFields;
    mixedFields.add(lir::AggregateField(zc::str("integer"), i32));
    mixedFields.add(lir::AggregateField(zc::str("floating"), f32));
    const auto mixed = lirInternAggregate(types, zc::mv(mixedFields));
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i32);
    const uint32_t ordinal = lirAddCExternal(externals, zc::str("abi_vsum_mixed"), i32,
                                             zc::mv(parameters), lir::NarrowInteger::None,
                                             zc::Vector<lir::NarrowInteger>(), /*variadic=*/true);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i32, 1));
    zc::Vector<lir::Operand> mixedValues;
    mixedValues.add(lirIntegerOperand(i32, 0));
    mixedValues.add(lirFloatOperand(f32, 0));
    arguments.add(lirAggregateOperand(types, mixed, zc::mv(mixedValues)));
    functions.add(lirReturnCallFunction(nextOwner(), zc::str("zom_abi_vsum_mixed"), i32, ordinal,
                                        zc::mv(arguments)));
  }
  return lir::Module(zc::mv(types), zc::mv(functions), {}, {}, zc::mv(externals));
}

ZC_TEST("C extern declarations and calls use the target aggregate convention") {
  auto module = buildCAggregateCalls();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& target : {x86Elf, x86Mach, armElf, armMach}) {
    auto result = translateFixture(module, target);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("sret({ i32, i64, i32 })"_zc));
    if (target.architecture == "x86_64"_zc) {
      ZC_EXPECT(ir.contains("declare { i64, i32 } @abi_registers(i64, i32)"_zc));
      ZC_EXPECT(ir.contains("@abi_register_pressure(i64, i64, i64, i64, i64, ptr byval"_zc));
      ZC_EXPECT(ir.contains("byval({ i32, i64, i32 })"_zc));
    } else {
      ZC_EXPECT(ir.contains("declare [2 x i64] @abi_registers([2 x i64])"_zc));
      ZC_EXPECT(ir.contains("@abi_register_pressure(i64, i64, i64, i64, i64, [2 x i64])"_zc));
      ZC_EXPECT(!ir.contains("byval("_zc));
    }
  }
}

#if defined(ZOM_ABI_FIXTURE_CC)
#if defined(__x86_64__) && defined(__APPLE__)
constexpr auto& nativeAbiTarget = x86Mach;
#elif defined(__x86_64__)
constexpr auto& nativeAbiTarget = x86Elf;
#elif defined(__APPLE__)
constexpr auto& nativeAbiTarget = armMach;
#else
constexpr auto& nativeAbiTarget = armElf;
#endif

ZC_TEST("C aggregate interoperability gives the same native result at O0 and O2") {
  auto module = buildCAggregateCalls();
  auto disk = zc::newDiskFilesystem();
  char scratch[] = "/tmp/zom-llvm-abi-XXXXXX";
  ZC_REQUIRE(mkdtemp(scratch) != nullptr);
  const auto path = zc::Path::parse(zc::StringPtr(scratch).slice(1));
  ZC_DEFER((void)disk->getRoot().tryRemove(path));
  auto directory = disk->getRoot().openSubdir(path, zc::WriteMode::MODIFY);

  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto result = translateFixture(module, nativeAbiTarget, level);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    directory->openFile(zc::Path::parse("zom.o"_zc), zc::WriteMode::CREATE | zc::WriteMode::MODIFY)
        ->writeAll(result.objectCode());
    auto link = zc::SubprocessCommand(ZOM_ABI_FIXTURE_CC)
                    .cwd(scratch)
                    .arg(ZOM_ABI_FIXTURE_SOURCE)
                    .arg("zom.o"_zc)
                    .arg("-o"_zc)
                    .arg("call"_zc)
                    .run();
    ZC_REQUIRE(link.spawned(), link.spawnErrno());
    ZC_REQUIRE(link.output().succeeded(), link.output().capturedStderr.asChars());
    auto execution = zc::SubprocessCommand(zc::str(scratch, "/call")).run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().succeeded(), execution.output().code);
    ZC_REQUIRE(directory->tryRemove(zc::Path::parse("zom.o"_zc)));
  }
}
#endif

ZC_TEST("C ABI aggregate declarations follow SysV and AAPCS64 target rules") {
  auto module = buildCAggregateCalls();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& target : {x86Elf, x86Mach}) {
    auto result = translateFixture(module, target);
    expectVerifiedObject(result, target);
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("declare <2 x float> @abi_hfa_pair(<2 x float>)"_zc));
    ZC_EXPECT(ir.contains(
        "declare { <2 x float>, <2 x float> } @abi_hfa_quad(<2 x float>, <2 x float>)"_zc));
    ZC_EXPECT(ir.contains("declare { double, double } @abi_hfa_double_pair(double, double)"_zc));
    ZC_EXPECT(ir.contains(
        "declare { <2 x float>, <2 x float> } @abi_hfa_nested(<2 x float>, <2 x float>)"_zc));
    ZC_EXPECT(ir.contains("declare i64 @abi_mixed_int_float(i64)"_zc));
    ZC_EXPECT(ir.contains("declare { i64, double } @abi_mixed_int_double(i64, double)"_zc));
    ZC_EXPECT(ir.contains(
        "@abi_big_float(ptr sret({ double, double, double, double, double }) align 8, ptr "
        "byval({ double, double, double, double, double }) align 8)"_zc));
    ZC_EXPECT(
        ir.contains("@abi_sse_pressure(double, double, double, double, double, double, double, ptr "
                    "byval({ double, double }) align 8)"_zc));
    ZC_EXPECT(ir.contains("declare i64 @abi_gp_pressure(i64, i64, i64, i64, i64, i64)"_zc));
    ZC_EXPECT(ir.contains("declare signext i8 @abi_narrow_s8(i8 signext)"_zc));
    ZC_EXPECT(ir.contains("declare zeroext i8 @abi_narrow_u8(i8 zeroext)"_zc));
    ZC_EXPECT(ir.contains("declare signext i16 @abi_narrow_s16(i16 signext)"_zc));
    ZC_EXPECT(ir.contains("declare zeroext i16 @abi_narrow_u16(i16 zeroext)"_zc));
    ZC_EXPECT(ir.contains("declare zeroext i1 @abi_narrow_bool(i1 zeroext)"_zc));
    ZC_EXPECT(ir.contains("declare i64 @abi_variadic_mix(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("call i64 (i32, ...) @abi_variadic_mix(i32 9"_zc));
    ZC_EXPECT(ir.contains("call signext i8 @abi_narrow_s8(i8 signext"_zc));
    ZC_EXPECT(ir.contains("call zeroext i16 @abi_narrow_u16(i16 zeroext"_zc));
  }
  for (const auto& target : {armElf, armMach}) {
    auto result = translateFixture(module, target);
    expectVerifiedObject(result, target);
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("declare [2 x float] @abi_hfa_pair([2 x float])"_zc));
    ZC_EXPECT(ir.contains("declare [4 x float] @abi_hfa_quad([4 x float])"_zc));
    ZC_EXPECT(ir.contains("declare [2 x double] @abi_hfa_double_pair([2 x double])"_zc));
    ZC_EXPECT(ir.contains("declare [4 x float] @abi_hfa_nested([4 x float])"_zc));
    ZC_EXPECT(ir.contains("declare i64 @abi_mixed_int_float(i64)"_zc));
    ZC_EXPECT(ir.contains("declare [2 x i64] @abi_mixed_int_double([2 x i64])"_zc));
    ZC_EXPECT(ir.contains(
        "@abi_big_float(ptr sret({ double, double, double, double, double }) align 8, ptr)"_zc));
    ZC_EXPECT(ir.contains(
        "declare [2 x double] @abi_sse_pressure(double, double, double, double, double, "
        "double, double, [2 x double])"_zc));
    ZC_EXPECT(!ir.contains("byval("_zc));
    ZC_EXPECT(ir.contains("declare i64 @abi_variadic_mix(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("call i64 (i32, ...) @abi_variadic_mix(i32 9"_zc));
    if (target.os == "darwin"_zc) {
      ZC_EXPECT(ir.contains("declare signext i8 @abi_narrow_s8(i8 signext)"_zc));
      ZC_EXPECT(ir.contains("declare zeroext i16 @abi_narrow_u16(i16 zeroext)"_zc));
      ZC_EXPECT(ir.contains("declare zeroext i1 @abi_narrow_bool(i1 zeroext)"_zc));
    } else {
      ZC_EXPECT(!ir.contains("signext"_zc));
      ZC_EXPECT(!ir.contains("zeroext"_zc));
    }
  }
}

ZC_TEST("C ABI shape probes cover HFA sizes, mixed eightbytes, and register fallback") {
  auto module = buildCAbiShapeModule();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& target : {x86Elf, x86Mach}) {
    auto result = translateFixture(module, target);
    expectVerifiedObject(result, target);
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("declare float @abi_shape_f1(float)"_zc));
    ZC_EXPECT(ir.contains("declare <2 x float> @abi_shape_f2(<2 x float>)"_zc));
    ZC_EXPECT(ir.contains("declare { <2 x float>, float } @abi_shape_f3(<2 x float>, float)"_zc));
    ZC_EXPECT(ir.contains(
        "declare { <2 x float>, <2 x float> } @abi_shape_f4(<2 x float>, <2 x float>)"_zc));
    ZC_EXPECT(ir.contains("declare double @abi_shape_d1(double)"_zc));
    ZC_EXPECT(ir.contains("declare { double, double } @abi_shape_d2(double, double)"_zc));
    ZC_EXPECT(
        ir.contains("@abi_shape_d3(ptr sret({ double, double, double }) align 8, ptr "
                    "byval({ double, double, double }) align 8)"_zc));
    ZC_EXPECT(ir.contains("declare { float, double } @abi_shape_f32_f64(float, double)"_zc));
    ZC_EXPECT(ir.contains("declare { double, i64 } @abi_shape_f64_i64(double, i64)"_zc));
    ZC_EXPECT(ir.contains(
        "declare { <2 x float>, double } @abi_shape_f32x2_f64(<2 x float>, double)"_zc));
    ZC_EXPECT(
        ir.contains("@abi_shape_f5(ptr sret({ float, float, float, float, float }) "
                    "align 4, ptr byval({ float, float, float, float, float }) align 8)"_zc));
    ZC_EXPECT(ir.contains("declare { i64, i64 } @abi_shape_pointer(i64, i64)"_zc));
    ZC_EXPECT(ir.contains(
        "declare void @abi_sret_pressure(ptr sret({ i64, i64, i64 }) align 8, i64, i64, "
        "i64, i64, i64, ptr byval({ i32, float }) align 8)"_zc));
    ZC_EXPECT(ir.contains("declare i32 @abi_vsum_big(i32, ...)"_zc));
    ZC_EXPECT(
        ir.contains("call i32 (i32, ...) @abi_vsum_big(i32 1, ptr byval({ double, "
                    "double, double, double, double }) align 8"_zc));
    ZC_EXPECT(ir.contains("declare i32 @abi_vsum_pair(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("declare i32 @abi_vsum_mixed(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("call i32 (i32, ...) @abi_vsum_pair(i32 1, double"_zc));
  }
  for (const auto& target : {armElf, armMach}) {
    auto result = translateFixture(module, target);
    expectVerifiedObject(result, target);
    const auto ir = result.textualIr();
    for (uint32_t count = 1; count <= 4; ++count) {
      ZC_EXPECT(ir.contains(
          zc::str("declare [", count, " x float] @abi_shape_f", count, "([", count, " x float])")));
      ZC_EXPECT(ir.contains(zc::str("declare [", count, " x double] @abi_shape_d", count, "([",
                                    count, " x double])")));
    }
    ZC_EXPECT(ir.contains("declare [2 x i64] @abi_shape_f32_f64([2 x i64])"_zc));
    ZC_EXPECT(ir.contains("declare [2 x i64] @abi_shape_f64_i64([2 x i64])"_zc));
    ZC_EXPECT(ir.contains("declare [2 x i64] @abi_shape_f32x2_f64([2 x i64])"_zc));
    ZC_EXPECT(ir.contains(
        "@abi_shape_f5(ptr sret({ float, float, float, float, float }) align 4, ptr)"_zc));
    ZC_EXPECT(ir.contains("declare [2 x i64] @abi_shape_pointer([2 x i64])"_zc));
    ZC_EXPECT(ir.contains(
        "declare void @abi_sret_pressure(ptr sret({ i64, i64, i64 }) align 8, i64, i64, "
        "i64, i64, i64, i64)"_zc));
    ZC_EXPECT(ir.contains("declare i32 @abi_vsum_big(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("declare i32 @abi_vsum_pair(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("declare i32 @abi_vsum_mixed(i32, ...)"_zc));
    ZC_EXPECT(!ir.contains("byval("_zc));
  }
}

ZC_TEST("Variadic C call sites apply ISO C default argument promotions") {
  const auto i32 = lirIntegerCarrier(lir::IntegerBitWidth::Bit32);
  const auto i64 = lirIntegerCarrier(lir::IntegerBitWidth::Bit64);
  const auto i8 = lirIntegerCarrier(lir::IntegerBitWidth::Bit8);
  const auto boolean = lirIntegerCarrier(lir::IntegerBitWidth::Bit1);
  const auto f32 = lirFloatCarrier(lir::FloatFormat::Binary32);
  const auto f64 = lirFloatCarrier(lir::FloatFormat::Binary64);
  const auto pointer = lir::ValueType::pointer(0);
  lir::AggregateTypeTable types;
  zc::Vector<lir::ExternalSymbol> externals;
  zc::Vector<lir::ValueType> fixedParameters;
  fixedParameters.add(i32);
  lirAddCExternal(externals, zc::str("vsum"), i32, zc::mv(fixedParameters),
                  lir::NarrowInteger::None, zc::Vector<lir::NarrowInteger>(),
                  /*variadic=*/true);
  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, i32));
  parameters.add(lir::Local(2, i8));
  parameters.add(lir::Local(3, i8));
  parameters.add(lir::Local(4, boolean));
  parameters.add(lir::Local(5, f32));
  parameters.add(lir::Local(6, f64));
  parameters.add(lir::Local(7, i64));
  parameters.add(lir::Local(8, pointer));
  const uint32_t destination = 9;
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(destination, i32));
  zc::Vector<lir::Operand> arguments;
  for (uint32_t ordinal = 1; ordinal <= 8; ++ordinal) {
    arguments.add(lir::Operand::localUse(ordinal));
  }
  zc::Vector<lir::NarrowInteger> annotations;
  annotations.add(lir::NarrowInteger::Signed);
  annotations.add(lir::NarrowInteger::Unsigned);
  annotations.add(lir::NarrowInteger::None);
  annotations.add(lir::NarrowInteger::None);
  annotations.add(lir::NarrowInteger::None);
  annotations.add(lir::NarrowInteger::None);
  annotations.add(lir::NarrowInteger::None);
  const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  auto call =
      lir::Terminator::externCall(1, destination, zc::mv(arguments), done, zc::mv(annotations));
  ZC_REQUIRE(call != zc::none);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
  blocks.add(lir::BasicBlock(done, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnLocal(destination)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.variadic_promote"), i32,
                              zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  lir::Module module(zc::mv(types), zc::mv(functions), {}, {}, zc::mv(externals));
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& target : {x86Elf, x86Mach, armElf, armMach}) {
    auto result = translateFixture(module, target);
    expectVerifiedObject(result, target);
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("declare i32 @vsum(i32, ...)"_zc));
    ZC_EXPECT(ir.contains("sext i8"_zc));
    ZC_EXPECT(ir.contains("zext i8"_zc));
    ZC_EXPECT(ir.contains("zext i1"_zc));
    ZC_EXPECT(ir.contains("fpext float"_zc));
    ZC_EXPECT(ir.contains("call i32 (i32, ...) @vsum("_zc));
  }
}

ZC_TEST("LLVM translator rejects unsupported C ABI shapes and malformed variadic LIR") {
  const auto i32 = lirIntegerCarrier(lir::IntegerBitWidth::Bit32);
  const auto buildCall = [](lir::AggregateTypeTable&& types, lir::ValueType result,
                            lir::ValueType parameter, zc::String&& symbol, bool variadic,
                            zc::Vector<lir::Operand>&& arguments,
                            zc::Vector<lir::NarrowInteger>&& annotations) {
    zc::Vector<lir::ExternalSymbol> externals;
    zc::Vector<lir::ValueType> parameters;
    parameters.add(parameter);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::C, zc::mv(symbol), result,
                                      zc::mv(parameters), lir::NarrowInteger::None, {}, variadic));
    zc::Vector<lir::Local> parameterLocals;
    parameterLocals.add(lir::Local(1, parameter));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, result));
    const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
    auto call = lir::Terminator::externCall(1, 2, zc::mv(arguments), done, zc::mv(annotations));
    ZC_REQUIRE(call != zc::none);
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
    blocks.add(
        lir::BasicBlock(done, zc::Vector<lir::Statement>(), lir::Terminator::returnLocal(2)));
    zc::Vector<lir::Function> functions;
    functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.unsupported_c"), result,
                                zc::mv(parameterLocals), zc::mv(locals), zc::mv(blocks)));
    return lir::Module(zc::mv(types), zc::mv(functions), {}, {}, zc::mv(externals));
  };

  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    auto module = buildCall({}, i32, lir::ValueType::pointer(1), zc::str("unsupported_c"), false,
                            zc::mv(arguments), zc::Vector<lir::NarrowInteger>());
    for (const auto& target : {x86Elf, armMach}) {
      auto result = translateFixture(module, target);
      ZC_EXPECT(!result.verified());
      ZC_EXPECT(result.diagnostic().contains("unsupported C ABI signature"_zc));
      ZC_EXPECT(result.objectCode().size() == 0);
    }
  }
  {
    lir::AggregateTypeTable types;
    zc::Vector<lir::AggregateField> fields;
    fields.add(lir::AggregateField(zc::str("pointer"), lir::ValueType::pointer(1)));
    auto aggregate = types.intern(zc::mv(fields));
    ZC_REQUIRE(aggregate != zc::none);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    auto module = buildCall(zc::mv(types), i32, ZC_REQUIRE_NONNULL(aggregate),
                            zc::str("unsupported_aggregate"), false, zc::mv(arguments),
                            zc::Vector<lir::NarrowInteger>());
    for (const auto& target : {x86Elf, armMach}) {
      auto result = translateFixture(module, target);
      ZC_EXPECT(!result.verified());
      ZC_EXPECT(result.diagnostic().contains("unsupported C ABI signature"_zc));
    }
  }
  {
    lir::AggregateTypeTable types;
    auto aggregate = types.intern(zc::Vector<lir::AggregateField>());
    ZC_REQUIRE(aggregate != zc::none);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    auto module =
        buildCall(zc::mv(types), i32, ZC_REQUIRE_NONNULL(aggregate), zc::str("unsupported_empty"),
                  false, zc::mv(arguments), zc::Vector<lir::NarrowInteger>());
    for (const auto& target : {x86Elf, armMach}) {
      auto result = translateFixture(module, target);
      ZC_EXPECT(!result.verified());
      ZC_EXPECT(result.diagnostic().contains("unsupported C ABI signature"_zc));
    }
  }
  {
    lir::AggregateTypeTable types;
    zc::Vector<lir::ExternalSymbol> externals;
    zc::Vector<lir::ValueType> fixedParameters;
    fixedParameters.add(i32);
    lirAddCExternal(externals, zc::str("vsum"), i32, zc::mv(fixedParameters),
                    lir::NarrowInteger::None, zc::Vector<lir::NarrowInteger>(),
                    /*variadic=*/true);
    const auto i8 = lirIntegerCarrier(lir::IntegerBitWidth::Bit8);
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i32, 1));
    arguments.add(lirIntegerOperand(i8, 1));
    const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
    auto call = lir::Terminator::externCall(1, 1, zc::mv(arguments), done);
    ZC_REQUIRE(call != zc::none);
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(1, i32));
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
    blocks.add(
        lir::BasicBlock(done, zc::Vector<lir::Statement>(), lir::Terminator::returnLocal(1)));
    zc::Vector<lir::Function> functions;
    functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.bad_variadic"), i32, {},
                                zc::mv(locals), zc::mv(blocks)));
    lir::Module module(zc::mv(types), zc::mv(functions), {}, {}, zc::mv(externals));
    auto result = translateFixture(module, x86Elf);
    ZC_EXPECT(!result.verified());
    ZC_EXPECT(result.diagnostic().contains("invalid LIR structure"_zc));
  }
  {
    lir::AggregateTypeTable types;
    zc::Vector<lir::ExternalSymbol> externals;
    zc::Vector<lir::ValueType> fixedParameters;
    fixedParameters.add(i32);
    lirAddCExternal(externals, zc::str("vsum"), i32, zc::mv(fixedParameters),
                    lir::NarrowInteger::None, zc::Vector<lir::NarrowInteger>(),
                    /*variadic=*/true);
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, lir::ValueType::pointer(1)));
    zc::Vector<lir::Local> locals;
    locals.add(lir::Local(2, i32));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lirIntegerOperand(i32, 1));
    arguments.add(lir::Operand::localUse(1));
    zc::Vector<lir::NarrowInteger> annotations;
    annotations.add(lir::NarrowInteger::None);
    const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
    auto call = lir::Terminator::externCall(1, 2, zc::mv(arguments), done, zc::mv(annotations));
    ZC_REQUIRE(call != zc::none);
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(entryBlockId(), ZC_ASSERT_NONNULL(zc::mv(call))));
    blocks.add(
        lir::BasicBlock(done, zc::Vector<lir::Statement>(), lir::Terminator::returnLocal(2)));
    zc::Vector<lir::Function> functions;
    functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.bad_variadic_pointer"), i32,
                                zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
    lir::Module module(zc::mv(types), zc::mv(functions), {}, {}, zc::mv(externals));
    for (const auto& target : {x86Elf, armMach}) {
      auto result = translateFixture(module, target);
      ZC_EXPECT(!result.verified());
      ZC_EXPECT(result.diagnostic().contains("unsupported C ABI call"_zc));
    }
  }
}

ZC_TEST("LLVM translator rejects an aggregate carrier from another LIR module") {
  lir::AggregateTypeTable foreignTypes;
  const auto foreignCarrier = aggregatePairCarrier(foreignTypes);
  lir::AggregateTypeTable localTypes;
  const auto localCarrier = aggregatePairCarrier(localTypes);
  ZC_REQUIRE(foreignCarrier != localCarrier);

  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, foreignCarrier));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), lir::Terminator::returnLocal(1)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(79), zc::heapString("zom.foreign"),
                              foreignCarrier, zc::mv(parameters), {}, zc::mv(blocks)));
  const lir::Module module(zc::mv(localTypes), zc::mv(functions));

  auto result = translateFixture(module);
  ZC_EXPECT(!result.verified());
  ZC_EXPECT(result.textualIr().size() == 0);
  ZC_EXPECT(result.objectCode().size() == 0);
  ZC_EXPECT(result.diagnostic() ==
            "LIR aggregate carrier does not name a layout in this module"_zc);
}

ZC_TEST("LLVM translator rejects unit parameters and nested unit fields") {
  auto check = [](lir::AggregateTypeTable&& layouts, lir::ValueType carrier) {
    zc::Vector<lir::Local> parameters;
    parameters.add(lir::Local(1, carrier));
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(entryBlockId(), lir::Terminator::returnVoid()));
    zc::Vector<lir::Function> functions;
    functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.unit_argument"),
                                lir::ValueType::unit(), zc::mv(parameters), {}, zc::mv(blocks)));
    lir::Module module(zc::mv(layouts), zc::mv(functions));
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
    ZC_EXPECT(result.objectCode().size() == 0);
    ZC_EXPECT(result.diagnostic().contains("LIR unit carrier"_zc));
  };
  check({}, lir::ValueType::unit());
  lir::AggregateTypeTable layouts;
  zc::Vector<lir::AggregateField> fields;
  fields.add(lir::AggregateField(zc::str("unit"), lir::ValueType::unit()));
  auto inner = layouts.intern(zc::mv(fields));
  zc::Vector<lir::AggregateField> nested;
  nested.add(lir::AggregateField(zc::str("nested"), ZC_REQUIRE_NONNULL(inner)));
  auto outer = layouts.intern(zc::mv(nested));
  check(zc::mv(layouts), ZC_REQUIRE_NONNULL(outer));
}

ZC_TEST("ExtractField on an aggregate parameter lowers to LLVM extractvalue") {
  lir::AggregateTypeTable types;
  auto aggregate = aggregatePairCarrier(types);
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
  lir::Module module(zc::mv(types), zc::mv(functions));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  auto result = translateFixture(module);
  expectVerifiedElf(result);

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("extractvalue"_zc));
  ZC_EXPECT(ir.contains("ret i32"_zc));
}

ZC_TEST("InsertField on an aggregate parameter lowers to insertvalue and an aggregate return") {
  lir::AggregateTypeTable types;
  auto aggregate = aggregatePairCarrier(types);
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
  lir::Module module(zc::mv(types), zc::mv(functions));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  auto result = translateFixture(module);
  expectVerifiedElf(result);

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("{ i32, i32 }"_zc));
  ZC_EXPECT(ir.contains("insertvalue"_zc));
  ZC_EXPECT(ir.contains("i32 42, 0"_zc));
  ZC_EXPECT(ir.contains("ret { i32, i32 }"_zc));
}

ZC_TEST("AggregateConstant assign lowers to a literal LLVM struct then extractvalue") {
  lir::AggregateTypeTable types;
  auto aggregate = aggregatePairCarrier(types);
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  ZC_REQUIRE(i32 != zc::none);

  zc::Vector<lir::Operand> fields;
  fields.add(lir::Operand::constant(constantI32(42)));
  fields.add(lir::Operand::constant(constantI32(7)));
  auto constant = lir::AggregateConstant::from(types, aggregate, zc::mv(fields));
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
  lir::Module module(zc::mv(types), zc::mv(functions));

  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  auto result = translateFixture(module);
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

      auto lir = lowerFixture(typeContext.semanticTypes(), function);

      ZC_REQUIRE(lir != zc::none);
      const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
      ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);
      ZC_REQUIRE(lirModule.functions().size() == 1);
      const auto& lirFunction = lirModule.functions()[0];
      ZC_EXPECT(lirFunction.returnCarrier().kind() == lir::ValueTypeKind::Float);
      ZC_REQUIRE(lirFunction.blocks().size() == 1);
      const auto& block = lirFunction.blocks()[0];
      if (withLocal) {
        ZC_REQUIRE(lirFunction.locals().size() == 1);
        ZC_REQUIRE(block.statements().size() == 1);
        ZC_REQUIRE(block.statements()[0].value().isFloatConstant());
        ZC_EXPECT(block.statements()[0].value().floatConstantValue().bits() == floatCase.bits);
        ZC_EXPECT(block.terminator().kind() == lir::TerminatorKind::ReturnLocal);
      } else {
        ZC_REQUIRE(lirFunction.locals().size() == 0);
        ZC_REQUIRE(block.terminator().kind() == lir::TerminatorKind::ReturnFloat);
        ZC_EXPECT(block.terminator().returnFloatValue().bits() == floatCase.bits);
      }

      auto result = translateFixture(lirModule);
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

  ZC_EXPECT(lowerFixture(typeContext.semanticTypes(), function) == zc::none);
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

ZC_TEST("Slot promotion resolves a statically known function address") {
  auto module = buildFunctionSymbolAddressModule(/*targetFunctionOrdinal=*/2);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  auto result = translateFixture(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // Promotion resolves the single known function address at the call.
  ZC_EXPECT(ir.contains("call i32 @zom.closure_callee("_zc));
  ZC_EXPECT(!ir.contains("alloca"_zc));

  const auto object = result.objectCode();
  ZC_EXPECT(object.size() > 0);
  ZC_REQUIRE(object.size() >= 4);
  ZC_EXPECT(object[0] == 0x7f);
  ZC_EXPECT(object[1] == static_cast<uint8_t>('E'));
  ZC_EXPECT(object[2] == static_cast<uint8_t>('L'));
  ZC_EXPECT(object[3] == static_cast<uint8_t>('F'));
}

ZC_TEST("A function pointer parameter survives slot promotion as an indirect call") {
  auto i32 = lir::ValueType::integer(lir::IntegerBitWidth::Bit32);
  const auto carrier = ZC_REQUIRE_NONNULL(i32);
  const auto done = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  auto indirect = lir::Terminator::indirectCall(1, 2, {}, carrier, {}, done);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(ZC_REQUIRE_NONNULL(indirect))));
  blocks.add(lir::BasicBlock(done, lir::Terminator::returnLocal(2)));
  zc::Vector<lir::Local> parameters;
  parameters.add(lir::Local(1, lir::ValueType::pointer(0)));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(2, carrier));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.indirect"), carrier,
                              zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  const lir::Module module(zc::mv(functions));
  auto result = translateFixture(module);
  ZC_REQUIRE(result.verified(), result.diagnostic());
  ZC_EXPECT(result.textualIr().contains("call i32 %0()"_zc));
  ZC_EXPECT(!result.textualIr().contains("alloca"_zc));
}

ZC_TEST("Function symbol address fails closed on an ordinal outside the module range") {
  // Structural verification rejects this first; the translator must also fail
  // closed when handed the malformed module directly.
  auto module = buildFunctionSymbolAddressModule(/*targetFunctionOrdinal=*/3);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) != zc::none);

  auto result = translateFixture(module);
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32 @zom.function.1(i32 42)"_zc));
  ZC_EXPECT(!ir.contains("alloca"_zc));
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32 @zom.function.1(i32 40, i32 2)"_zc));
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i1 @zom.function.1(i32 1, i32 2)"_zc));
  ZC_EXPECT(ir.contains("icmp slt"_zc));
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32 @zom.function.1()"_zc));
  ZC_EXPECT(!ir.contains("alloca"_zc));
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

  auto lir = lowerFixture(typeContext.semanticTypes(), caller, callee);
  ZC_REQUIRE(lir != zc::none);
  const auto& lirModule = ZC_REQUIRE_NONNULL(lir);
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lirModule) == zc::none);

  auto result = translateFixture(lirModule);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("call i32 @zom.function.1(i32 42)"_zc));
  ZC_EXPECT(!ir.contains("alloca"_zc));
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

  ZC_EXPECT(lowerFixture(typeContext.semanticTypes(), caller, callee) == zc::none);
}

// RFC 0066 G4-4: a two-block LIR function whose entry is an ExternCall to the
// declared task-join runtime entry.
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
  auto externCall = lir::Terminator::externCall(1, /*destinationOrdinal=*/2, zc::mv(arguments),
                                                ZC_REQUIRE_NONNULL(block2));
  ZC_REQUIRE(externCall != zc::none);

  auto block1 = lir::LirBlockId::fromOrdinal(1);
  ZC_REQUIRE(block1 != zc::none);
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block1), ZC_ASSERT_NONNULL(zc::mv(externCall))));
  blocks.add(lir::BasicBlock(ZC_REQUIRE_NONNULL(block2), lir::Terminator::returnLocal(2)));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(71), zc::heapString("zom.task_join_owner"), i64,
                              zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
  zc::Vector<lir::ExternalSymbol> externals;
  externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                    zc::heapString("__zom_task_join"), i64,
                                    zc::mv(parameterCarriers)));
  return lir::Module({}, zc::mv(functions), {}, {}, zc::mv(externals));
}

ZC_TEST("Extern call uses the module's runtime declaration") {
  auto module = buildTaskJoinExternCallModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  auto result = translateFixture(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The freestanding runtime declaration and call share the i64 ABI.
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

  zc::Vector<lir::ExternalSymbol> externals;
  zc::Vector<lir::ValueType> parameterCarriers;
  parameterCarriers.add(pointerCarrier);
  parameterCarriers.add(i64);
  externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                    zc::heapString("__zom_task_spawn"), i64,
                                    zc::mv(parameterCarriers)));
  zc::Vector<lir::Function> functions;
  {
    // Caller: local 1 is the i64 handle, local 2 the synthesized thunk pointer.
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::functionSymbolAddr(/*destinationOrdinal=*/2,
                                                      /*functionOrdinal=*/2));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(2));
    arguments.add(lir::Operand::constant(ZC_REQUIRE_NONNULL(twentyOne)));
    auto externCall = lir::Terminator::externCall(1, /*destinationOrdinal=*/1, zc::mv(arguments),
                                                  ZC_REQUIRE_NONNULL(block2));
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
  return lir::Module({}, zc::mv(functions), {}, {}, zc::mv(externals));
}

ZC_TEST("Task spawn module emits a thunk address and a verified runtime extern call") {
  auto module = buildTaskSpawnModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);

  auto result = translateFixture(module);
  ZC_EXPECT(result.verified());
  if (!result.verified()) { ZC_FAIL_EXPECT(result.diagnostic().cStr()); }

  const auto ir = result.textualIr();
  // The freestanding spawn entry has the ABI i64(pointer, i64).
  ZC_EXPECT(ir.contains("declare i64 @__zom_task_spawn(ptr, i64)"_zc));
  // The thunk address feeds the runtime call as the first argument.
  ZC_EXPECT(ir.contains("call i64 @__zom_task_spawn(ptr"_zc));
  // The thunk is emitted with internal linkage and never exported, while the
  // module entry caller stays an externally visible definition.
  ZC_EXPECT(ir.contains("define internal i64 @zom.task_thunk("_zc));
  ZC_EXPECT(ir.contains("define i64 @zom.task_spawn_owner("_zc));
}

ZC_TEST("A nullary task entry uses an internal i64 runtime adapter") {
  tests::TestSemanticTypeContext context;
  const auto i64 = context.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto owner = tests::testDefinition(0);
  const auto entry = tests::testDefinition(1);
  const auto scope = scopeId(1);
  const auto handle = localId(1);
  const auto answer = localId(2);
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scope, zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{handle, mir::MirLocalKind::UserLocal, i64, scope, span()});
  locals.add(mir::MirLocalDeclaration{answer, mir::MirLocalKind::UserLocal, i64, scope, span()});
  zc::Vector<mir::MirBasicBlock> blocks;
  zc::Vector<mir::MirStatement> spawnStatements;
  spawnStatements.add(mir::MirStatement::storageLive(handle, span()));
  blocks.add(mir::MirBasicBlock{
      blockId(1), scope, zc::mv(spawnStatements),
      mir::MirTerminator::taskSpawn(mir::MirCallableIdentity::source(entry),
                                    mir::MirOperand::constant(i64, integerConstant(0)),
                                    resultPlace(handle, i64), blockId(2), span())});
  zc::Vector<mir::MirStatement> joinStatements;
  joinStatements.add(mir::MirStatement::storageLive(answer, span()));
  blocks.add(mir::MirBasicBlock{
      blockId(2), scope, zc::mv(joinStatements),
      mir::MirTerminator::taskJoin(mir::MirOperand::move(resultPlace(handle, i64)),
                                   resultPlace(answer, i64), blockId(3), span())});
  blocks.add(mir::MirBasicBlock{
      blockId(3),
      scope,
      {},
      mir::MirTerminator::returnValue(mir::MirOperand::move(resultPlace(answer, i64)), span())});
  mir::MirFunction runner{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Method,
                          i64,
                          span(),
                          zc::mv(scopes),
                          zc::mv(locals),
                          zc::mv(blocks)};
  auto sourceEntry = buildScalarReturnCallee(entry, i64, 42);

  auto lowered = lowerFixture(context.semanticTypes(), runner, sourceEntry);
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_ASSERT_NONNULL(lowered);
  const auto functions = module.functions();
  ZC_REQUIRE(functions.size() == 3);
  ZC_EXPECT(functions[0].symbolName() == "zom.module_init"_zc);
  const auto& spawn = functions[0].blocks()[0];
  const auto symbols = module.externalSymbols();
  const auto symbol = spawn.terminator().externSymbolOrdinal();
  ZC_REQUIRE(symbol > 0 && symbol <= symbols.size());
  ZC_EXPECT(symbols[symbol - 1].symbol() == "__zom_task_spawn"_zc);
  ZC_REQUIRE(spawn.statements().size() == 1);
  ZC_EXPECT(spawn.statements()[0].functionSymbolOrdinal() == 3);
  const auto& thunk = functions[2];
  ZC_REQUIRE(thunk.parameters().size() == 1);
  ZC_EXPECT(thunk.parameters()[0].carrier().integerWidth() == lir::IntegerBitWidth::Bit64);
  ZC_EXPECT(thunk.linkage() == lir::FunctionLinkage::Internal);
  ZC_EXPECT(thunk.blocks()[0].terminator().calleeIndex() == 1);
  expectVerifiedElf(translateFixture(module));
}

ZC_TEST("Integer switch preserves multiple arm values and their default edge") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto scope = scopeId(1);
  const auto discriminant = localId(1);
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{scope, zc::none, span()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(
      mir::MirLocalDeclaration{discriminant, mir::MirLocalKind::Parameter, i32, scope, span()});
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{integerConstant(3), blockId(2)});
  arms.add(mir::MirSwitchIntArm{integerConstant(5), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{
      blockId(1),
      scope,
      {},
      mir::MirTerminator::switchInt(mir::MirOperand::copy(resultPlace(discriminant, i32)),
                                    zc::mv(arms), blockId(4), span())});
  for (uint8_t value = 2; value <= 4; ++value) {
    blocks.add(
        mir::MirBasicBlock{blockId(value),
                           scope,
                           {},
                           mir::MirTerminator::returnValue(
                               mir::MirOperand::constant(i32, integerConstant(value)), span())});
  }
  mir::MirFunction body{tests::testDefinition(0),
                        mir::MirFunctionKind::Function,
                        identity::DefinitionKind::Function,
                        i32,
                        span(),
                        zc::mv(scopes),
                        zc::mv(locals),
                        zc::mv(blocks)};

  auto lowered = lowerFixture(context.semanticTypes(), body);
  ZC_REQUIRE(lowered != zc::none);
  const auto& module = ZC_ASSERT_NONNULL(lowered);
  const auto& branch = module.functions()[0].blocks()[0].terminator();
  ZC_REQUIRE(branch.kind() == lir::TerminatorKind::SwitchInt);
  ZC_EXPECT(branch.switchDefaultTarget().ordinal() == 4);
  const auto cases = branch.switchArms();
  ZC_REQUIRE(cases.size() == 2);
  ZC_EXPECT(cases[0].bits == 3 && cases[0].target.ordinal() == 2);
  ZC_EXPECT(cases[1].bits == 5 && cases[1].target.ordinal() == 3);
  expectVerifiedElf(translateFixture(module));
}

lir::Module requireSourceModule(const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  auto identities = session.materializeCheckerIdentityAuthority();
  const auto source = fixture.sourceText();
  const auto target = verifiedTarget(x86Elf);
  lir::LoweringMetadata metadata{session.getVerifiedSignatureFacts(),
                                 ZC_REQUIRE_NONNULL(identities),
                                 session.getFrozenCoherenceView(),
                                 session.getImportedSignatureViews(),
                                 {},
                                 {"main.zom"_zc, zc::arrayPtr(source.begin(), source.size())}};
  for (const auto& global : fixture.builtMir().globals()) {
    if (global.runtimeInitialized && global.constantValue == zc::none) {
      metadata.authority.requester = fixture.builtMir().module();
      break;
    }
  }
  auto lowered = lir::MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(session.getSemanticTypeStore()),
      target.targetSpec(), {}, zc::mv(metadata), fixture.builtMir().globals());
  if (lowered.is<lir::UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(lowered.get<lir::UnsupportedFeature>().reason.cStr());
  }
  if (lowered.is<lir::InvalidMir>()) {
    ZC_FAIL_REQUIRE(lowered.get<lir::InvalidMir>().reason.cStr());
  }
  auto& module = lowered.get<lir::Module>();
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  return zc::mv(module);
}

ZC_TEST("LLVM translates constant integer powers into verified multiplication chains") {
  const mir::MirPipelineFixture fixture(R"zom(
fn base(value: i32) -> i32 { return value + 1; }
fn power(value: i32) -> i32 { return base(value) ** 5; }
fn square(value: i32) -> i32 { return value ** 2; }
fn zero(value: i32) -> i32 { return value ** 0; }
fn wide(value: u64) -> u64 { return value ** 13; }
fn mutate(value: i32) -> i32 {
  mut result: i32 = value;
  result = result ** 3;
  return result;
}
fn entry() -> i32 { return power(2); }
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("mul i32"_zc));
    ZC_EXPECT(ir.contains("mul i64"_zc));
    ZC_EXPECT(ir.contains("ret i32"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
  const mir::MirPipelineFixture dynamicFixture(
      "fn power(a: i32, b: i32) -> i32 { let z: i32 = a ** b; return z; }"_zc);
  const auto& session = dynamicFixture.sessionRef();
  auto identities = session.materializeCheckerIdentityAuthority();
  const auto source = dynamicFixture.sourceText();
  const auto target = verifiedTarget(x86Elf);
  auto lowered = lir::MirToLirLowering::lowerModule(
      dynamicFixture.builtMir().functions(), ZC_REQUIRE_NONNULL(session.getSemanticTypeStore()),
      target.targetSpec(), {},
      lir::LoweringMetadata{session.getVerifiedSignatureFacts(),
                            ZC_REQUIRE_NONNULL(identities),
                            session.getFrozenCoherenceView(),
                            session.getImportedSignatureViews(),
                            {},
                            {"main.zom"_zc, zc::arrayPtr(source.begin(), source.size())}},
      dynamicFixture.builtMir().globals());
  ZC_REQUIRE(lowered.is<lir::UnsupportedFeature>());
  ZC_EXPECT(lowered.get<lir::UnsupportedFeature>().reason.contains(
      "non-negative constant integer exponent"_zc));
}

ZC_TEST("LLVM translates zero-sized aggregates and unit error unions without unit fields") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
struct Holder { mut marker: (), value: i32 }
fn makeHolder() -> Holder { return Holder { marker: (), value: 41 }; }
fn readHolder() -> i32 {
  let h = Holder { marker: (), value: 41 };
  return h.value;
}
fn zeroArray() -> i32 {
  let values: [i32; 0] = [];
  return 3;
}
fn unitArray() -> i32 {
  let values: [(); 2] = [(), ()];
  return 4;
}
fn give() -> i32 raises Empty { return 42; }
fn unitGive() -> () raises i32 { return (); }
fn bothGive() -> () raises Empty { return (); }
fn entry() -> i32 {
  unitGive()!!;
  bothGive()!!;
  return give()!!;
}
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("{ i32 }"_zc));
    ZC_EXPECT(ir.contains("declare void @__zom_panic(ptr)"_zc));
    ZC_EXPECT(!ir.contains("void, "_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
}

ZC_TEST("LLVM translates unit and unit-raising process entry wrappers") {
  {
    const mir::MirPipelineFixture fixture("fn entry() -> () { return (); }"_zc);
    const auto module = requireSourceModule(fixture);
    auto result = translateFixture(module);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("call void @"_zc));
    ZC_EXPECT(ir.contains("ret i32 0"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
  {
    const mir::MirPipelineFixture fixture(
        "struct Empty {}\nfn entry() -> () raises Empty { return (); }"_zc);
    const auto module = requireSourceModule(fixture);
    auto result = translateFixture(module);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("ret i32 0"_zc));
    ZC_EXPECT(ir.contains("ret i32 1"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
}

ZC_TEST("LLVM emits the hosted entry ABI for integer, unit, and raising main entries") {
  {
    const mir::MirPipelineFixture fixture(R"zom(
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> i32 { return argc; }
)zom"_zc);
    const auto module = requireSourceModule(fixture);
    auto result = translateFixture(module);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(!ir.contains("zom.module_init.body"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> i64 { return 9; }
)zom"_zc);
    const auto module = requireSourceModule(fixture);
    auto result = translateFixture(module);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("define internal i64 @zom.module_init.body(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("call i64 @zom.module_init.body(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("trunc i64"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
  {
    const mir::MirPipelineFixture fixture(R"zom(
fn main(argc: i32, argv: *const *const u8, envp: *const *const u8) -> () { return (); }
)zom"_zc);
    const auto module = requireSourceModule(fixture);
    auto result = translateFixture(module);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("call void @"_zc));
    ZC_EXPECT(ir.contains("ret i32 0"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
  {
    const mir::MirPipelineFixture fixture(
        "struct Failure {}\nfn main(argc: i32, argv: *const *const u8, "
        "envp: *const *const u8) -> i32 raises Failure { return argc; }"_zc);
    const auto module = requireSourceModule(fixture);
    auto result = translateFixture(module);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("define i32 @zom.module_init(i32 %0, ptr %1, ptr %2)"_zc));
    ZC_EXPECT(ir.contains("ret i32 1"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
}

ZC_TEST("LLVM translates multi-variant enum payload extraction and error-union staging") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Mixed { Number(i32), Fraction(f64), Pair(str, i16) }
fn classify(value: Mixed) -> i32 {
  return match (value) {
    when Mixed::Number(number) => number;
    when Mixed::Fraction(_) => 2;
    when Mixed::Pair(_, _) => 3;
  };
}
fn fractionValue(value: Mixed) -> f64 {
  return match (value) {
    when Mixed::Fraction(amount) => amount;
    when Mixed::Number(_) => 0.0;
    when Mixed::Pair(_, _) => 1.0;
  };
}
fn fetch() -> i32 raises str { return 42; }
fn refetch() -> i32 raises str { return fetch()!!; }
fn entry() -> i32 {
  let mixed = Mixed::Pair("hi", 4);
  let value = classify(mixed);
  let fraction = fractionValue(Mixed::Fraction(1.5));
  if (fraction > 0.0) { return value + refetch()!!; }
  return 0;
}
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const auto ir = result.textualIr();
    ZC_EXPECT(ir.contains("load double"_zc));
    ZC_EXPECT(ir.contains("getelementptr i8"_zc));
    ZC_EXPECT(ir.contains("switch i32"_zc));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
}

// Phase G1: the managed allocator runtime ABI is exercised through the same
// verified LIR -> LLVM -> object path as every other runtime extern. The probe
// allocates, stores a value, allocates zeroed storage, reallocates while
// preserving the stored value, and releases both allocations. The C fixture
// links the emitted object against the delivered runtime archive and returns 0
// only when the probe reports success; sanitizer builds additionally link the
// fixture with AddressSanitizer so the exit check verifies no allocation leaks.
lir::Module buildAllocatorProbeModule() {
  const auto i64 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit64));
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i1 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit1));
  const auto pointer = lir::ValueType::pointer(0);
  const auto i64Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i64, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto i32Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i32, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto block = [](uint32_t ordinal) {
    auto id = lir::LirBlockId::fromOrdinal(ordinal);
    ZC_REQUIRE(id != zc::none);
    return ZC_REQUIRE_NONNULL(id);
  };

  const auto block1 = block(1);
  const auto block2 = block(2);
  const auto block3 = block(3);
  const auto block4 = block(4);
  const auto block5 = block(5);
  const auto block6 = block(6);
  const auto block7 = block(7);
  const auto block8 = block(8);
  const auto block9 = block(9);

  zc::Vector<lir::ExternalSymbol> externals;
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_alloc"), pointer,
                                      zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_alloc_zeroed"), pointer,
                                      zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_dealloc"), lir::ValueType::unit(),
                                      zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_realloc"), pointer,
                                      zc::mv(parameters)));
  }

  zc::Vector<lir::BasicBlock> blocks;
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(i64Constant(16)));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    auto call = lir::Terminator::externCall(1, /*destinationOrdinal=*/1, zc::mv(arguments), block2);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block1, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::storeField(
        /*basePointerOrdinal=*/1, lir::Operand::constant(i32Constant(0x11223344)), 0));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(i64Constant(8)));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(2, /*destinationOrdinal=*/3, zc::mv(arguments), block3);
    ZC_REQUIRE(call != zc::none);
    blocks.add(lir::BasicBlock(block2, zc::mv(statements), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/3, 0));
    statements.add(lir::Statement::compare(4, lir::ComparisonOp::Eq, lir::Operand::localUse(2),
                                           lir::Operand::constant(i32Constant(0))));
    blocks.add(lir::BasicBlock(block3, zc::mv(statements),
                               lir::Terminator::condBranch(4, block4, block9)));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(3));
    arguments.add(lir::Operand::constant(i64Constant(8)));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(3, /*destinationOrdinal=*/0, zc::mv(arguments), block5);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block4, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    auto call = lir::Terminator::externCall(4, /*destinationOrdinal=*/5, zc::mv(arguments), block6);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block5, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/5, 0));
    statements.add(lir::Statement::compare(4, lir::ComparisonOp::Eq, lir::Operand::localUse(2),
                                           lir::Operand::constant(i32Constant(0x11223344))));
    blocks.add(lir::BasicBlock(block6, zc::mv(statements),
                               lir::Terminator::condBranch(4, block7, block9)));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(5));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    auto call = lir::Terminator::externCall(3, /*destinationOrdinal=*/0, zc::mv(arguments), block8);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block7, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  blocks.add(lir::BasicBlock(block8, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(42))));
  blocks.add(lir::BasicBlock(block9, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(1))));

  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, pointer));
  locals.add(lir::Local(2, i32));
  locals.add(lir::Local(3, pointer));
  locals.add(lir::Local(4, i1));
  locals.add(lir::Local(5, pointer));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("zom_allocator_probe"), i32,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  return lir::Module({}, zc::mv(functions), {}, {}, zc::mv(externals));
}

// Phase G2.1: the RFC 0063 Slice 0 freestanding allocator runtime ABI is
// exercised through the same verified LIR -> LLVM -> object path. The probe
// allocates 64 bytes, stores and checks a value, and releases the block.
lir::Module buildFreestandingAllocatorProbeModule() {
  const auto i64 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit64));
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i1 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit1));
  const auto pointer = lir::ValueType::pointer(0);
  const auto i64Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i64, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto i32Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i32, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto block = [](uint32_t ordinal) {
    auto id = lir::LirBlockId::fromOrdinal(ordinal);
    ZC_REQUIRE(id != zc::none);
    return ZC_REQUIRE_NONNULL(id);
  };

  const auto block1 = block(1);
  const auto block2 = block(2);
  const auto block3 = block(3);
  const auto block4 = block(4);
  const auto block5 = block(5);

  zc::Vector<lir::ExternalSymbol> externals;
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_alloc"), pointer, zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_free"), lir::ValueType::unit(),
                                      zc::mv(parameters)));
  }

  zc::Vector<lir::BasicBlock> blocks;
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(1, /*destinationOrdinal=*/1, zc::mv(arguments), block2);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block1, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::storeField(
        /*basePointerOrdinal=*/1, lir::Operand::constant(i32Constant(0x11223344)), 0));
    statements.add(
        lir::Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/1, 0));
    statements.add(lir::Statement::compare(3, lir::ComparisonOp::Eq, lir::Operand::localUse(2),
                                           lir::Operand::constant(i32Constant(0x11223344))));
    blocks.add(lir::BasicBlock(block2, zc::mv(statements),
                               lir::Terminator::condBranch(3, block3, block5)));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(2, /*destinationOrdinal=*/0, zc::mv(arguments), block4);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block3, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  blocks.add(lir::BasicBlock(block4, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(42))));
  blocks.add(lir::BasicBlock(block5, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(1))));

  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, pointer));
  locals.add(lir::Local(2, i32));
  locals.add(lir::Local(3, i1));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0),
                              zc::heapString("zom_freestanding_allocator_probe"), i32,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  return lir::Module({}, zc::mv(functions), {}, {}, zc::mv(externals));
}

ZC_TEST("Allocator runtime extern calls declare and require the managed ABI") {
  auto module = buildAllocatorProbeModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
  auto result = translateFixture(module);
  ZC_REQUIRE(result.verified(), result.diagnostic());
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("declare ptr @__zom_heap_alloc(i64, i64)"_zc));
  ZC_EXPECT(ir.contains("declare ptr @__zom_heap_alloc_zeroed(i64, i64)"_zc));
  ZC_EXPECT(ir.contains("declare ptr @__zom_heap_realloc(ptr, i64, i64, i64)"_zc));
  ZC_EXPECT(ir.contains("declare void @__zom_heap_dealloc(ptr, i64, i64)"_zc));
  ZC_EXPECT(ir.contains("call ptr @__zom_heap_alloc(i64 16, i64 16)"_zc));
  ZC_EXPECT(ir.contains("call ptr @__zom_heap_realloc(ptr"_zc));
  ZC_EXPECT(ir.contains("call void @__zom_heap_dealloc(ptr"_zc));
  const auto required = result.requiredRuntimeSymbols();
  ZC_REQUIRE(required.size() == 4);
  ZC_EXPECT(required[0].asPtr() == "__zom_heap_alloc"_zc);
  ZC_EXPECT(required[1].asPtr() == "__zom_heap_alloc_zeroed"_zc);
  ZC_EXPECT(required[2].asPtr() == "__zom_heap_dealloc"_zc);
  ZC_EXPECT(required[3].asPtr() == "__zom_heap_realloc"_zc);
}

ZC_TEST("Freestanding allocator runtime extern calls declare and require the closed ABI") {
  auto module = buildFreestandingAllocatorProbeModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
  auto result = translateFixture(module);
  ZC_REQUIRE(result.verified(), result.diagnostic());
  const auto ir = result.textualIr();
  ZC_EXPECT(ir.contains("declare ptr @__zom_alloc(i64)"_zc));
  ZC_EXPECT(ir.contains("declare void @__zom_free(ptr, i64)"_zc));
  ZC_EXPECT(ir.contains("call ptr @__zom_alloc(i64 64)"_zc));
  ZC_EXPECT(ir.contains("call void @__zom_free(ptr"_zc));
  const auto required = result.requiredRuntimeSymbols();
  ZC_REQUIRE(required.size() == 2);
  ZC_EXPECT(required[0].asPtr() == "__zom_alloc"_zc);
  ZC_EXPECT(required[1].asPtr() == "__zom_free"_zc);
}

#if defined(ZOM_ABI_FIXTURE_CC) && defined(ZOM_ALLOCATOR_FIXTURE_SOURCE) && \
    defined(ZOM_RUNTIME_ARCHIVE_PATH)
#if defined(__x86_64__) && defined(__APPLE__)
constexpr auto& nativeAllocatorTarget = x86Mach;
#elif defined(__x86_64__)
constexpr auto& nativeAllocatorTarget = x86Elf;
#elif defined(__APPLE__)
constexpr auto& nativeAllocatorTarget = armMach;
#else
constexpr auto& nativeAllocatorTarget = armElf;
#endif

ZC_TEST("Allocator runtime extern calls link and execute at O0 and O2") {
  auto module = buildAllocatorProbeModule();
  auto disk = zc::newDiskFilesystem();
  char scratch[] = "/tmp/zom-llvm-g1-XXXXXX";
  ZC_REQUIRE(mkdtemp(scratch) != nullptr);
  const auto path = zc::Path::parse(zc::StringPtr(scratch).slice(1));
  ZC_DEFER((void)disk->getRoot().tryRemove(path));
  auto directory = disk->getRoot().openSubdir(path, zc::WriteMode::MODIFY);

  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto result = LlvmTranslator().translate(module, verifiedTarget(nativeAllocatorTarget), level);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    directory->openFile(zc::Path::parse("zom.o"_zc), zc::WriteMode::CREATE | zc::WriteMode::MODIFY)
        ->writeAll(result.objectCode());
    zc::SubprocessCommand linkCommand(ZOM_ABI_FIXTURE_CC);
    linkCommand.cwd(scratch)
        .arg(ZOM_ALLOCATOR_FIXTURE_SOURCE)
        .arg("zom.o"_zc)
        .arg(ZOM_RUNTIME_ARCHIVE_PATH);
#if defined(ZOM_ALLOCATOR_FIXTURE_ASAN)
    linkCommand.arg("-fsanitize=address"_zc);
#endif
    linkCommand.arg("-o"_zc).arg("call"_zc);
    auto link = linkCommand.run();
    ZC_REQUIRE(link.spawned(), link.spawnErrno());
    ZC_REQUIRE(link.output().succeeded(), link.output().capturedStderr.asChars());
    zc::SubprocessCommand executionCommand(zc::str(scratch, "/call"));
#if defined(ZOM_ALLOCATOR_FIXTURE_ASAN)
    // macOS AddressSanitizer disables leak detection by default; request it
    // explicitly where the platform supports LeakSanitizer.
    executionCommand.env("ASAN_OPTIONS"_zc, "detect_leaks=1"_zc);
#endif
    auto execution = executionCommand.run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().succeeded(),
              zc::str("allocator fixture failed with code ", execution.output().code, ": ",
                      execution.output().capturedStderr.asChars()));
    ZC_REQUIRE(directory->tryRemove(zc::Path::parse("zom.o"_zc)));
  }
}

#if defined(ZOM_FREESTANDING_ALLOCATOR_FIXTURE_SOURCE)
ZC_TEST("Freestanding allocator runtime extern calls link and execute at O0 and O2") {
  auto module = buildFreestandingAllocatorProbeModule();
  auto disk = zc::newDiskFilesystem();
  char scratch[] = "/tmp/zom-llvm-g21-XXXXXX";
  ZC_REQUIRE(mkdtemp(scratch) != nullptr);
  const auto path = zc::Path::parse(zc::StringPtr(scratch).slice(1));
  ZC_DEFER((void)disk->getRoot().tryRemove(path));
  auto directory = disk->getRoot().openSubdir(path, zc::WriteMode::MODIFY);

  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto result = LlvmTranslator().translate(module, verifiedTarget(nativeAllocatorTarget), level);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    directory->openFile(zc::Path::parse("zom.o"_zc), zc::WriteMode::CREATE | zc::WriteMode::MODIFY)
        ->writeAll(result.objectCode());
    zc::SubprocessCommand linkCommand(ZOM_ABI_FIXTURE_CC);
    linkCommand.cwd(scratch)
        .arg(ZOM_FREESTANDING_ALLOCATOR_FIXTURE_SOURCE)
        .arg("zom.o"_zc)
        .arg(ZOM_RUNTIME_ARCHIVE_PATH);
    linkCommand.arg("-o"_zc).arg("call"_zc);
    auto link = linkCommand.run();
    ZC_REQUIRE(link.spawned(), link.spawnErrno());
    ZC_REQUIRE(link.output().succeeded(), link.output().capturedStderr.asChars());
    zc::SubprocessCommand executionCommand(zc::str(scratch, "/call"));
    auto execution = executionCommand.run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().succeeded(),
              zc::str("freestanding allocator fixture failed with code ", execution.output().code,
                      ": ", execution.output().capturedStderr.asChars()));
    ZC_REQUIRE(directory->tryRemove(zc::Path::parse("zom.o"_zc)));
  }
}
#endif
#endif

ZC_TEST("LLVM translates read-only source globals without constructors") {
  const mir::MirPipelineFixture fixture(R"zom(
let private_value: i64 = 7;
let exported_value: i32 = 9;
export { exported_value };
const folded: i32 = 11;
fn main() -> i64 { return private_value; }
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  ZC_REQUIRE(module.globals().size() == 2u);
  const auto& privateGlobal = module.globals()[0];
  const auto& exportedGlobal = module.globals()[1];
  ZC_EXPECT(privateGlobal.isSourceBinding());
  ZC_EXPECT(exportedGlobal.isSourceBinding());
  ZC_EXPECT(privateGlobal.linkage() == lir::GlobalLinkage::Internal);
  ZC_EXPECT(privateGlobal.visibility() == lir::GlobalVisibility::Module);
  ZC_EXPECT(exportedGlobal.linkage() == lir::GlobalLinkage::External);
  ZC_EXPECT(exportedGlobal.visibility() == lir::GlobalVisibility::External);
  ZC_EXPECT(privateGlobal.symbol().startsWith("zom.global."_zc));
  ZC_EXPECT(exportedGlobal.symbol().startsWith("zom.global."_zc));
  ZC_EXPECT(privateGlobal.symbol() != exportedGlobal.symbol());
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const std::string text(result.textualIr().cStr());
    const auto lineOf = [&](zc::StringPtr symbol) {
      const std::string needle = std::string("@") + std::string(symbol.cStr());
      const auto at = text.find(needle);
      ZC_REQUIRE(at != std::string::npos, needle.c_str());
      const auto start = text.rfind('\n', at) + 1;
      const auto end = text.find('\n', at);
      return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
    };
    const std::string privateLine = lineOf(privateGlobal.symbol());
    ZC_EXPECT(privateLine.find("internal constant i64 7, align 8") != std::string::npos,
              privateLine.c_str());
    const std::string exportedLine = lineOf(exportedGlobal.symbol());
    ZC_EXPECT(exportedLine.find(" = constant i32 9, align 4") != std::string::npos,
              exportedLine.c_str());
    ZC_EXPECT(exportedLine.find("internal") == std::string::npos, exportedLine.c_str());
    ZC_EXPECT(text.find("llvm.global_ctors") == std::string::npos);
    ZC_EXPECT(text.find(".init_array") == std::string::npos);
    ZC_EXPECT(text.find("__mod_init_func") == std::string::npos);
    ZC_EXPECT(text.find("undef") == std::string::npos);
    ZC_EXPECT(text.find("poison") == std::string::npos);
    ZC_EXPECT(objectContains(result.objectCode(), exportedGlobal.symbol()));
    ZC_EXPECT(result.objectCode().size() > 0);
  }
}

ZC_TEST("LLVM emits only an addressed zero-sized immutable sentinel global") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Empty {}
let unaddressed: Empty = Empty {};
let addressed: Empty = Empty {};
fn main() -> i32 {
  let reference = &addressed;
  return 0;
}
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  ZC_REQUIRE(module.globals().size() == 1u);
  const auto& sentinel = module.globals()[0];
  ZC_EXPECT(sentinel.isSourceBinding());
  ZC_EXPECT(sentinel.isZeroSizedSentinel());
  ZC_EXPECT(sentinel.sizeBytes() == 1u);
  ZC_EXPECT(sentinel.alignmentBytes() == 1u);
  ZC_EXPECT(sentinel.symbol().startsWith("zom.global."_zc));
  auto result = translateFixture(module);
  if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
  const auto ir = result.textualIr();
  const std::string text(ir.cStr());
  const std::string needle = std::string("@") + std::string(sentinel.symbol().cStr());
  const auto at = text.find(needle);
  ZC_REQUIRE(at != std::string::npos);
  const auto start = text.rfind('\n', at) + 1;
  const auto end = text.find('\n', at);
  const std::string line =
      text.substr(start, end == std::string::npos ? std::string::npos : end - start);
  ZC_EXPECT(line.find("internal constant i8 0, align 1") != std::string::npos, line.c_str());
  ZC_EXPECT(text.find(".init_array") == std::string::npos);
  ZC_EXPECT(text.find("llvm.global_ctors") == std::string::npos);
  ZC_EXPECT(text.find("undef") == std::string::npos);
  ZC_EXPECT(text.find("poison") == std::string::npos);
  ZC_EXPECT(result.objectCode().size() > 0);
}

namespace {
lir::Module globalGuardModule(zc::Vector<lir::GlobalData>&& globals, bool sentinelLoad,
                              bool sentinelFieldLoad, bool sentinelStoreField) {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i8 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit8));
  const auto pointer = lir::ValueType::pointer(0);
  zc::Vector<lir::Local> locals;
  zc::Vector<lir::Statement> statements;
  if (sentinelLoad) {
    locals.add(lir::Local(1, i8));
    statements.add(lir::Statement::globalLoad(1, 1));
  } else if (sentinelFieldLoad || sentinelStoreField) {
    locals.add(lir::Local(1, pointer));
    statements.add(lir::Statement::globalAddr(1, 1));
    if (sentinelStoreField) {
      statements.add(lir::Statement::storeField(1, lir::Operand::constant(constantI32(0)), 0));
    } else {
      locals.add(lir::Local(2, i32));
      statements.add(lir::Statement::loadField(2, 1, 0));
    }
  } else {
    locals.add(lir::Local(1, i32));
  }
  zc::Vector<lir::BasicBlock> blocks;
  lir::Terminator ending = sentinelLoad ? lir::Terminator::returnLocal(1)
                                        : lir::Terminator::returnInteger(constantI32(0));
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(statements), zc::mv(ending)));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.global_guard"),
                              sentinelLoad ? i8 : i32, zc::Vector<lir::Local>(), zc::mv(locals),
                              zc::mv(blocks)));
  return lir::Module(lir::AggregateTypeTable(), zc::mv(functions), {}, zc::mv(globals));
}

lir::GlobalData sourceGuardGlobal(uint32_t ordinal, zc::String&& symbol, lir::Operand value,
                                  uint32_t size, uint32_t alignment, lir::GlobalLinkage linkage,
                                  lir::GlobalVisibility visibility, bool sentinel = false) {
  return lir::GlobalData(ordinal, zc::mv(value), zc::mv(symbol), lir::GlobalStorageClass::ReadOnly,
                         size, alignment, tests::testSemanticType(0), linkage, visibility,
                         tests::testDefinition(ordinal), sentinel);
}
}  // namespace

ZC_TEST("LLVM translation rejects malformed global metadata and sentinel accesses fail closed") {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i8 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit8));
  constexpr auto hexA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_zc;
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(sourceGuardGlobal(1, zc::str("zom.global.short"),
                                  lir::Operand::constant(constantI32(1)), 4, 4,
                                  lir::GlobalLinkage::Internal, lir::GlobalVisibility::Module));
    auto module = globalGuardModule(zc::mv(globals), false, false, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(sourceGuardGlobal(1, zc::str("zom.global.", hexA),
                                  lir::Operand::constant(constantI32(1)), 4, 4,
                                  lir::GlobalLinkage::Internal, lir::GlobalVisibility::Module));
    globals.add(lir::GlobalData(2, lir::Operand::constant(constantI32(2)),
                                zc::str("zom.global.", hexA), lir::GlobalStorageClass::ReadOnly, 4,
                                4, tests::testSemanticType(0), lir::GlobalLinkage::Internal,
                                lir::GlobalVisibility::Module, {}, false));
    auto module = globalGuardModule(zc::mv(globals), false, false, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(sourceGuardGlobal(1, zc::str("zom.global.", hexA),
                                  lir::Operand::constant(constantI32(1)), 4, 4,
                                  lir::GlobalLinkage::External, lir::GlobalVisibility::Module));
    auto module = globalGuardModule(zc::mv(globals), false, false, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(lir::GlobalData(
        1, lir::Operand::constant(ZC_REQUIRE_NONNULL(lir::IntegerConstant::from(i8, 0))),
        zc::str("zom.global.", hexA), lir::GlobalStorageClass::ReadOnly, 1, 1,
        tests::testSemanticType(0), lir::GlobalLinkage::Internal, lir::GlobalVisibility::Module,
        tests::testDefinition(1), true));
    auto module = globalGuardModule(zc::mv(globals), true, false, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(sourceGuardGlobal(
        1, zc::str("zom.global.", hexA),
        lir::Operand::constant(ZC_REQUIRE_NONNULL(lir::IntegerConstant::from(i8, 0))), 1, 1,
        lir::GlobalLinkage::Internal, lir::GlobalVisibility::Module, true));
    auto module = globalGuardModule(zc::mv(globals), false, true, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(sourceGuardGlobal(
        1, zc::str("zom.global.", hexA),
        lir::Operand::constant(ZC_REQUIRE_NONNULL(lir::IntegerConstant::from(i8, 0))), 1, 1,
        lir::GlobalLinkage::Internal, lir::GlobalVisibility::Module, true));
    auto module = globalGuardModule(zc::mv(globals), false, false, true);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(lir::GlobalData(1, lir::Operand::constant(constantI32(0)),
                                zc::str("llvm.global_ctors"), lir::GlobalStorageClass::ReadOnly, 4,
                                4));
    auto module = globalGuardModule(zc::mv(globals), false, false, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
    ZC_EXPECT(result.diagnostic().contains("forbidden"_zc));
  }
  {
    zc::Vector<lir::GlobalData> globals;
    globals.add(lir::GlobalData(1, lir::Operand::constant(constantI32(0)),
                                zc::str("__mod_init_func"), lir::GlobalStorageClass::ReadOnly, 4,
                                4));
    auto module = globalGuardModule(zc::mv(globals), false, false, false);
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  (void)i32;
}

namespace {
lir::ExternalGlobal externalGlobalForTest(uint32_t ordinal, lir::ValueType carrier) {
  constexpr auto digest = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_zc;
  return lir::ExternalGlobal(ordinal, zc::str("zom.global.", digest), carrier, 4, 4,
                             tests::testSemanticType(0), tests::testDefinition(ordinal));
}

lir::Module externalGlobalModuleForTest(zc::Vector<lir::ExternalGlobal>&& externals,
                                        lir::ValueType localCarrier,
                                        zc::Vector<lir::Statement>&& statements) {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, localCarrier));
  if (statements.size() > 1) { locals.add(lir::Local(2, i32)); }
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::mv(statements),
                             lir::Terminator::returnInteger(constantI32(0))));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::str("zom.external_global_unit"), i32,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  return lir::Module(lir::AggregateTypeTable(), zc::mv(functions), zc::Vector<lir::Vtable>(),
                     zc::Vector<lir::GlobalData>(), zc::Vector<lir::ExternalSymbol>(),
                     zc::Vector<lir::InterfaceVtableLayout>(), zc::Vector<lir::DropRecipeBinding>(),
                     lir::ModuleAbiMetadata(), zc::mv(externals));
}
}  // namespace

ZC_TEST("LLVM translation rejects an empty LIR module") {
  const lir::Module module;
  auto result = translateFixture(module);
  ZC_EXPECT(!result.verified());
}

ZC_TEST("LLVM translates external read-only globals and rejects malformed declarations") {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i64 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit64));
  const auto pointer = lir::ValueType::pointer(0);
  {
    zc::Vector<lir::ExternalGlobal> externals;
    externals.add(externalGlobalForTest(1, i32));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::externalGlobalAddr(1, 1));
    statements.add(lir::Statement::externalGlobalLoad(2, 1));
    auto module = externalGlobalModuleForTest(zc::mv(externals), pointer, zc::mv(statements));
    auto result = translateFixture(module);
    if (!result.verified()) { ZC_FAIL_REQUIRE(result.diagnostic().cStr()); }
    const std::string text(result.textualIr().cStr());
    ZC_EXPECT(text.find("external constant i32") != std::string::npos);
    ZC_EXPECT(text.find("load i32, ptr @zom.global.") != std::string::npos);
    ZC_EXPECT(result.objectCode().size() > 0);
  }
  {
    zc::Vector<lir::ExternalGlobal> externals;
    externals.add(externalGlobalForTest(1, lir::ValueType::unit()));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::externalGlobalLoad(1, 1));
    auto module = externalGlobalModuleForTest(zc::mv(externals), i32, zc::mv(statements));
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::ExternalGlobal> externals;
    externals.add(externalGlobalForTest(1, i32));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::externalGlobalLoad(1, 2));
    auto module = externalGlobalModuleForTest(zc::mv(externals), i32, zc::mv(statements));
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::ExternalGlobal> externals;
    externals.add(externalGlobalForTest(1, i32));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::externalGlobalAddr(1, 2));
    auto module = externalGlobalModuleForTest(zc::mv(externals), pointer, zc::mv(statements));
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
  {
    zc::Vector<lir::ExternalGlobal> externals;
    externals.add(externalGlobalForTest(1, i32));
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::externalGlobalLoad(1, 1));
    auto module = externalGlobalModuleForTest(zc::mv(externals), i64, zc::mv(statements));
    auto result = translateFixture(module);
    ZC_EXPECT(!result.verified());
  }
}

ZC_TEST("LLVM O2 translation accepts optimizer-generated poison in vectorized code") {
  const mir::MirPipelineFixture fixture(R"zom(
fn fact(n: i32) -> i32 {
  if (n <= 1) { return 1; }
  return n * fact(n - 1);
}
fn entry() -> i32 { return fact(5); }
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform, OptLevel::O2);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    ZC_EXPECT(result.objectCode().size() > 0);
  }
}

ZC_TEST("LLVM translation rejects a function definition in the runtime domain") {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(entryBlockId(), zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(constantI32(0))));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("__zom_heap_alloc"), i32,
                              zc::mv(blocks)));
  const lir::Module module({}, zc::mv(functions), {}, {}, {});
  auto result = translateFixture(module);
  ZC_EXPECT(!result.verified());
}

ZC_TEST(
    "LLVM translation rejects function symbols that project into ELF or Mach-O reserved domains") {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto makeModule = [&i32](zc::String name) {
    zc::Vector<lir::BasicBlock> blocks;
    blocks.add(lir::BasicBlock(entryBlockId(), zc::Vector<lir::Statement>(),
                               lir::Terminator::returnInteger(constantI32(0))));
    zc::Vector<lir::Function> functions;
    functions.add(lir::Function(tests::testDefinition(0), zc::mv(name), i32, zc::mv(blocks)));
    return lir::Module({}, zc::mv(functions), {}, {}, {});
  };
  for (const auto& target : {x86Elf, x86Mach}) {
    for (const char* symbol : {"__zom_heap_alloc",
                               "\x01"
                               "__zom_heap_alloc",
                               "\x01"
                               "___zom_heap_alloc",
                               "bad name", "bad-name"}) {
      auto module = makeModule(zc::heapString(symbol));
      auto result = translateFixture(module, target);
      ZC_EXPECT(!result.verified());
      ZC_EXPECT(result.objectCode().size() == 0);
    }
  }
  for (const auto& target : {x86Elf, x86Mach}) {
    auto module = makeModule(zc::heapString("zom.symbol_projection"));
    auto result = translateFixture(module, target);
    ZC_REQUIRE(result.verified(), result.diagnostic());
    const auto expected = target.format == target::ObjectFormat::Elf
                              ? zc::str("zom.symbol_projection")
                              : zc::str("_zom.symbol_projection");
    ZC_EXPECT(objectContains(result.objectCode(), expected));
  }
}

ZC_TEST("LLVM lowers hidden module initializers writable globals and global stores") {
  const mir::MirPipelineFixture fixture(R"zom(
mut seed: i32 = 1;
mut derived: i32 = seed + 1;
fn main() -> i32 { return 0; }
)zom"_zc);
  const auto module = requireSourceModule(fixture);
  const auto& info = module.moduleInitialization();
  ZC_REQUIRE(info.definesModuleInit);
  ZC_REQUIRE(info.emitsCoordinator);
  const std::string initSymbol(info.moduleInitSymbol.cStr());
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const std::string text(result.textualIr().cStr());
    const std::string definition = "define hidden i32 @" + initSymbol + "(";
    ZC_EXPECT(text.find(definition) != std::string::npos);
    ZC_EXPECT(text.find("@zom.module_init(") != std::string::npos);
    ZC_EXPECT(text.find("global i32") != std::string::npos);
    ZC_EXPECT(text.find("store i32") != std::string::npos);
    ZC_EXPECT(text.find("llvm.global_ctors") == std::string::npos);
    ZC_EXPECT(text.find(".init_array") == std::string::npos);
    ZC_EXPECT(text.find("__mod_init_func") == std::string::npos);
    ZC_EXPECT(result.objectCode().size() > 0);
    ZC_EXPECT(objectContains(result.objectCode(), initSymbol));
  }
}

ZC_TEST("LLVM declares hidden external module initializers for the coordinator") {
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const std::string externalSymbol =
      "zom.module.init.bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  const auto block1 = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(1));
  const auto block2 = ZC_REQUIRE_NONNULL(lir::LirBlockId::fromOrdinal(2));
  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, i32));
  zc::Vector<lir::BasicBlock> blocks;
  blocks.add(lir::BasicBlock(
      block1, zc::Vector<lir::Statement>(),
      ZC_REQUIRE_NONNULL(lir::Terminator::externCall(1, 1, zc::Vector<lir::Operand>(), block2))));
  blocks.add(lir::BasicBlock(block2, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(constantI32(0))));
  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("zom.module_init"), i32,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  zc::Vector<lir::ExternalSymbol> externals;
  externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::ModuleInitializer,
                                    zc::heapString(externalSymbol.c_str()), i32,
                                    zc::Vector<lir::ValueType>()));
  lir::ModuleInitializationInfo info;
  info.emitsCoordinator = true;
  info.coordinatorOrder.add(zc::heapString(externalSymbol.c_str()));
  auto module =
      lir::Module(lir::AggregateTypeTable(), zc::mv(functions), zc::Vector<lir::Vtable>(),
                  zc::Vector<lir::GlobalData>(), zc::mv(externals),
                  zc::Vector<lir::InterfaceVtableLayout>(), zc::Vector<lir::DropRecipeBinding>(),
                  lir::ModuleAbiMetadata(), zc::Vector<lir::ExternalGlobal>(), zc::mv(info));
  ZC_REQUIRE(lir::LirStructuralVerifier::verify(module) == zc::none);
  for (const auto& platform : {x86Elf, armMach}) {
    auto result = translateFixture(module, platform);
    if (!result.verified()) ZC_FAIL_REQUIRE(result.diagnostic().cStr());
    const std::string text(result.textualIr().cStr());
    const std::string declaration = "declare hidden i32 @" + externalSymbol + "()";
    ZC_EXPECT(text.find(declaration) != std::string::npos);
    ZC_EXPECT(text.find("call i32 @" + externalSymbol + "()") != std::string::npos);
    ZC_EXPECT(text.find("llvm.global_ctors") == std::string::npos);
    ZC_EXPECT(text.find(".init_array") == std::string::npos);
    ZC_EXPECT(text.find("__mod_init_func") == std::string::npos);
  }
}

}  // namespace
}  // namespace zomlang::compiler::backend::llvm
