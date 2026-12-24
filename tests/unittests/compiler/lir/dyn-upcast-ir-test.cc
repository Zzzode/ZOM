// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::lir {
namespace {

LoweringResult lowerSource(const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  const auto identities = session.materializeCheckerIdentityAuthority();
  return MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, {},
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
}

Module requireVerified(LoweringResult&& result) {
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

Module lowerVerified(const mir::MirPipelineFixture& fixture) {
  return requireVerified(lowerSource(fixture));
}

const mir::MirFunction& builtFunction(const mir::MirPipelineFixture& fixture, zc::StringPtr name) {
  const auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  for (const auto& function : fixture.builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner)) {
      if (definition.record().name() == name) return function;
    }
  }
  ZC_FAIL_REQUIRE("missing Built MIR function", name);
}

const Function& loweredFunction(const Module& module, identity::DefId owner) {
  for (const auto& function : module.functions()) {
    if (function.owner() == owner) return function;
  }
  ZC_FAIL_REQUIRE("missing LIR function");
}

zc::Vector<uint32_t> loadedSlots(const Function& function) {
  zc::Vector<uint32_t> slots;
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::VtableSlotLoad) slots.add(statement.vtableSlotIndex());
    }
  }
  return slots;
}

void expectVtableReuse(const Function& function) {
  ZC_EXPECT(loadedSlots(function).empty());
  uint32_t sourceTable = 0;
  uint32_t targetTable = 0;
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::ExtractField && statement.fieldIndex() == 1) {
        sourceTable = statement.destinationOrdinal();
      }
      if (statement.kind() == StatementKind::InsertField && statement.fieldIndex() == 1) {
        targetTable = statement.storedValue().localOrdinal();
      }
    }
  }
  ZC_EXPECT(sourceTable != 0 && sourceTable == targetTable);
}

uint32_t erasedOrdinal(const Function& function) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::VtableAddr) return statement.vtableOrdinal();
    }
  }
  ZC_FAIL_REQUIRE("missing vtable address");
}

const type::semantic::ExistentialTypeData& existential(const mir::MirPipelineFixture& fixture,
                                                       identity::SemanticTypeId id) {
  const auto types = fixture.sessionRef().getSemanticTypeStore();
  const auto lookup = ZC_REQUIRE_NONNULL(types).get(id);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  return data.get<type::semantic::ExistentialTypeData>();
}

const Vtable& superVtable(const Module& module, const Vtable& source, uint32_t slot) {
  const auto methodCount = source.functionIndices().size();
  const auto ancestors = source.superVtableOrdinals();
  ZC_REQUIRE(slot >= methodCount && slot - methodCount < ancestors.size());
  const auto ordinal = ancestors[slot - methodCount];
  ZC_REQUIRE(ordinal > 0 && ordinal <= module.vtables().size());
  return module.vtables()[ordinal - 1];
}

ZC_TEST("Same-principal upcast moves an owned Copy carrier and reuses its vtable") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct Sprite { tag: i32, }
impl Drawable for Sprite { fn draw(this) -> i32 { return 17; } }
fn drop_send(value: dyn Drawable + Send) -> dyn Drawable { return value as dyn Drawable; }
fn drop_copy(value: dyn Drawable + Copy) -> dyn Drawable { return value as dyn Drawable; }
fn draw_bare(value: dyn Drawable) -> i32 { return value.draw(); }
fn entry() -> i32 {
  let value: dyn Drawable + Send = Sprite { tag: 0 };
  let plain = drop_send(value);
  return draw_bare(plain);
}
)zom"_zc);
  const auto module = lowerVerified(fixture);
  ZC_REQUIRE(module.vtables().size() == 1);
  ZC_EXPECT(module.vtables()[0].superVtableOrdinals().size() == 0);
  for (const auto name : {"drop_send"_zc, "drop_copy"_zc}) {
    const auto& built = builtFunction(fixture, name);
    size_t erasures = 0;
    for (const auto& block : built.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() != mir::MirRvalueKind::Erase) continue;
        const auto& cast = rvalue.eraseValue();
        const auto& from = existential(fixture, cast.sourceType);
        const auto& to = existential(fixture, cast.targetType);
        ++erasures;
        ZC_EXPECT(from.principal.definition == to.principal.definition);
        ZC_EXPECT(from.markers.size() == 1 && to.markers.empty());
        ZC_REQUIRE(cast.source.kind() == mir::MirOperandKind::Move);
        ZC_EXPECT(cast.source.place().local().ordinal() == 1);
      }
    }
    ZC_EXPECT(erasures == 1);
    expectVtableReuse(loweredFunction(module, built.owner));
  }
}

LoweringResult lowerSyntheticErase(const type::SemanticTypeStore& types,
                                   identity::SemanticTypeId source,
                                   identity::SemanticTypeId target) {
  constexpr ir::CompactSpan span{ir::SourceFileId::ModuleSource, 1, 7};
  const auto scope = ZC_REQUIRE_NONNULL(mir::MirSourceScopeId::fromOrdinal(1));
  const auto block = ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(1));
  const auto parameter = ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(1));
  const auto result = ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(2));
  const mir::MirPlace resultPlace(result, target, {}, target);
  mir::MirFunction body{tests::testDefinition(0),
                        mir::MirFunctionKind::Function,
                        identity::DefinitionKind::Function,
                        target,
                        span,
                        {},
                        {},
                        {}};
  body.sourceScopes.add(mir::MirSourceScope{scope, zc::none, span});
  body.locals.add(
      mir::MirLocalDeclaration{parameter, mir::MirLocalKind::Parameter, source, scope, span});
  body.locals.add(
      mir::MirLocalDeclaration{result, mir::MirLocalKind::FunctionResult, target, scope, span});
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(result, span));
  statements.add(mir::MirStatement::assign(
      resultPlace.clone(),
      mir::MirRvalue::erase(mir::MirOperand::move(mir::MirPlace(parameter, source, {}, source)),
                            source, target),
      mir::MirInitializationKind::Initialize, span));
  body.blocks.add(mir::MirBasicBlock{
      block, scope, zc::mv(statements),
      mir::MirTerminator::returnValue(mir::MirOperand::move(resultPlace.clone()), span)});
  ZC_REQUIRE(mir::verifyMirStructure(body, types));
  return MirToLirLowering::lowerModule(zc::arrayPtr(&body, 1), types, zc::none);
}

ZC_TEST("Binding-only same-principal MIR upcast reuses the incoming vtable") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext types;
  const auto interface = types.declareType("Drawable"_zc, identity::DefinitionKind::Interface);
  const auto pixel =
      types.declareType("Pixel"_zc, identity::DefinitionKind::AssociatedType, interface);
  zc::Vector<AssociatedTypeBindingData> bindings;
  bindings.add(AssociatedTypeBindingData{pixel, types.internPrimitive(PrimitiveKind::I32)});
  const auto source =
      types.internType(TypeData(ExistentialTypeData{{interface, {}}, {}, {}, zc::mv(bindings)}));
  const auto target = types.internType(TypeData(ExistentialTypeData{{interface, {}}, {}, {}, {}}));
  ZC_REQUIRE(source != target);

  const auto module = requireVerified(lowerSyntheticErase(types.semanticTypes(), source, target));
  ZC_EXPECT(module.vtables().size() == 0);
  ZC_REQUIRE(module.functions().size() == 1);
  expectVtableReuse(module.functions()[0]);
}

ZC_TEST("LIR lowering rejects an erase without a valid existential target and layout") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext types;
  const auto interface = types.declareType("Drawable"_zc, identity::DefinitionKind::Interface);
  const auto other = types.declareType("Readable"_zc, identity::DefinitionKind::Interface);
  const auto source = types.internType(TypeData(ExistentialTypeData{{interface, {}}, {}, {}, {}}));
  const auto target = types.internType(TypeData(ExistentialTypeData{{other, {}}, {}, {}, {}}));
  const auto integer = types.internPrimitive(PrimitiveKind::I32);
  const auto& store = types.semanticTypes();
  ZC_EXPECT(lowerSyntheticErase(store, source, integer).is<UnsupportedFeature>());
  ZC_EXPECT(lowerSyntheticErase(store, integer, integer).is<UnsupportedFeature>());
  const auto missingLayout = lowerSyntheticErase(store, source, target);
  ZC_REQUIRE(missingLayout.is<UnsupportedFeature>());
  ZC_EXPECT(missingLayout.get<UnsupportedFeature>().reason.endsWith(
      ": the existential does not have a super vtable slot in this module"_zc));
}

ZC_TEST("Chained upcasts share canonical diamond ancestors after the method slots") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Marker {}
interface Base : Marker { fn read(this) -> i32; }
interface Left : Base { fn left(this) -> i32; }
interface Right : Base { fn right(this) -> i32; }
interface Child : Left + Right { fn child(this) -> i32; }
struct Sprite { tag: i32, }
unsafe impl Marker for Sprite;
impl Base for Sprite { fn read(this) -> i32 { return 41; } }
impl Left for Sprite { fn left(this) -> i32 { return 11; } }
impl Right for Sprite { fn right(this) -> i32 { return 23; } }
impl Child for Sprite { fn child(this) -> i32 { return 29; } }
fn to_left(value: dyn Child) -> dyn Left { return value as dyn Left; }
fn to_right(value: dyn Child) -> dyn Right { return value as dyn Right; }
fn to_base(value: dyn Left) -> dyn Base { return value as dyn Base; }
fn dispatch(value: dyn Base) -> i32 { return value.read(); }
fn entry() -> i32 {
  let value: dyn Child = Sprite { tag: 0 };
  let base = (value as dyn Left) as dyn Base;
  return dispatch(base);
}
)zom"_zc);
  const auto module = lowerVerified(fixture);
  const auto function = [&](zc::StringPtr name) -> const Function& {
    return loweredFunction(module, builtFunction(fixture, name).owner);
  };
  const auto entryOrdinal = erasedOrdinal(function("entry"_zc));
  ZC_REQUIRE(entryOrdinal > 0 && entryOrdinal <= module.vtables().size());
  const auto& child = module.vtables()[entryOrdinal - 1];
  ZC_REQUIRE(module.vtables().size() == 5);
  ZC_REQUIRE(child.functionIndices().size() == 4);
  ZC_REQUIRE(child.superVtableOrdinals().size() == 4);
  const auto leftSlots = loadedSlots(function("to_left"_zc));
  const auto rightSlots = loadedSlots(function("to_right"_zc));
  const auto baseSlots = loadedSlots(function("to_base"_zc));
  const auto dispatchSlots = loadedSlots(function("dispatch"_zc));
  ZC_REQUIRE(leftSlots.size() == 1 && rightSlots.size() == 1 && baseSlots.size() == 1);
  ZC_REQUIRE(dispatchSlots.size() == 1 && dispatchSlots[0] == 0);
  const auto entrySlots = loadedSlots(function("entry"_zc));
  ZC_REQUIRE(entrySlots.size() == 2);
  ZC_EXPECT(entrySlots[0] == leftSlots[0] && entrySlots[1] == baseSlots[0]);
  const auto& left = superVtable(module, child, leftSlots[0]);
  const auto& right = superVtable(module, child, rightSlots[0]);
  const auto& base = superVtable(module, left, baseSlots[0]);
  ZC_EXPECT(left.ordinal() != right.ordinal());
  ZC_EXPECT(right.superVtableOrdinals().size() == 2);
  ZC_REQUIRE(left.functionIndices().size() == 2 && right.functionIndices().size() == 2);
  ZC_EXPECT(left.functionIndices()[0] != right.functionIndices()[0]);
  ZC_REQUIRE(base.functionIndices().size() == 1);
  ZC_EXPECT(left.functionIndices()[1] == base.functionIndices()[0]);
  ZC_EXPECT(right.functionIndices()[1] == base.functionIndices()[0]);
  ZC_REQUIRE(base.functionIndices()[0] < module.functions().size());
  const auto& returned = module.functions()[base.functionIndices()[0]].blocks()[0].terminator();
  ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnInteger);
  ZC_EXPECT(returned.returnIntegerValue().bits() == 41);
  uint32_t marker = 0;
  size_t baseOccurrences = 0;
  for (const auto ordinal : child.superVtableOrdinals()) {
    if (ordinal == base.ordinal()) ++baseOccurrences;
    const auto& ancestor = module.vtables()[ordinal - 1];
    if (ancestor.functionIndices().size() == 0) {
      ZC_EXPECT(ancestor.superVtableOrdinals().size() == 0);
      ZC_EXPECT(marker == 0);
      marker = ordinal;
    }
  }
  ZC_EXPECT(marker != 0 && baseOccurrences == 1);
  ZC_REQUIRE(left.superVtableOrdinals().size() == 2);
  ZC_EXPECT(left.superVtableOrdinals()[1] == marker);
}

ZC_TEST("Upcast to a dispatched ancestor requires its implementation body") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Base { fn read(this) -> i32; }
interface Mid : Base { fn mid(this) -> i32; }
interface Child : Mid { fn child(this) -> i32; }
struct Sprite { tag: i32, }
impl Base for Sprite {}
impl Mid for Sprite { fn mid(this) -> i32 { return 20; } }
impl Child for Sprite { fn child(this) -> i32 { return 30; } }
fn upcast(value: dyn Child) -> dyn Base { return (value as dyn Mid) as dyn Base; }
fn dispatch(value: dyn Base) -> i32 { return value.read(); }
fn entry() -> i32 {
  let value: dyn Child = Sprite { tag: 0 };
  return dispatch((value as dyn Mid) as dyn Base);
}
)zom"_zc);
  const auto result = lowerSource(fixture);
  ZC_REQUIRE(result.is<UnsupportedFeature>());
  ZC_EXPECT(result.get<UnsupportedFeature>().reason.endsWith(
      ": the existential does not have a concrete vtable in this module"_zc));
}

ZC_TEST("Upcast values dispatch as receivers or pass through a direct call") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Base { fn read(this, bonus: i32) -> i32; }
interface Child : Base { fn child(this) -> i32; }
struct Sprite { tag: i32, }
impl Base for Sprite { fn read(this, bonus: i32) -> i32 { return bonus; } }
impl Child for Sprite { fn child(this) -> i32 { return 29; } }
fn dispatch(value: dyn Base) -> i32 { return value.read(1); }

fn inline_receiver(value: dyn Child) -> i32 {
  return (value as dyn Base).read(2);
}

fn local_receiver() -> i32 {
  let value: dyn Child = Sprite { tag: 0 };
  let base = value as dyn Base;
  return base.read(3);
}

fn inline_argument() -> i32 {
  let value: dyn Child = Sprite { tag: 0 };
  return dispatch(value as dyn Base);
}
)zom"_zc);
  const auto hirModules = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hirModules.size() == 1);
  const auto& hir = hirModules[0];
  const auto dump = hir.dump();
  const auto& text = ZC_REQUIRE_NONNULL(dump);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  ZC_REQUIRE(hir.dynUpcasts().size() == 3);
  for (const auto& upcast : hir.dynUpcasts()) {
    const auto source = types.get(upcast.sourceType);
    const auto target = types.get(upcast.type);
    ZC_REQUIRE(source.is<type::SemanticTypeLookup>() && target.is<type::SemanticTypeLookup>());
    ZC_EXPECT(text.contains(zc::str(
        "dyn-upcast h", upcast.node.ordinal(), " operand=h", upcast.operand.ordinal(),
        " source=", zc::encodeHex(source.get<type::SemanticTypeLookup>().key().bytes()),
        " target=", zc::encodeHex(target.get<type::SemanticTypeLookup>().key().bytes()), "\n")));
  }
  ZC_REQUIRE(hir.calls().size() == 1 && hir.calls()[0].arguments.size() == 1);
  const auto argument = ZC_REQUIRE_NONNULL(hir.calls()[0].arguments[0].expression);
  ZC_EXPECT(hir.dynUpcasts(argument) != zc::none);
  ZC_EXPECT(text.contains(zc::str(" arg0-expr=h", argument.ordinal(), "\n")));

  const auto module = lowerVerified(fixture);
  const auto slots = [&](zc::StringPtr name) {
    return loadedSlots(loweredFunction(module, builtFunction(fixture, name).owner));
  };
  for (const auto name : {"inline_receiver"_zc, "local_receiver"_zc}) {
    const auto receiverSlots = slots(name);
    ZC_REQUIRE(receiverSlots.size() == 2);
    ZC_EXPECT(receiverSlots[0] == 2 && receiverSlots[1] == 0);
  }
  const auto argumentSlots = slots("inline_argument"_zc);
  ZC_REQUIRE(argumentSlots.size() == 1);
  ZC_EXPECT(argumentSlots[0] == 2);
}

ZC_TEST("An upcast binding can end a Unit body without an explicit return") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Base {}
interface Child : Base {}
fn discard(value: dyn Child) {
  let local = value as dyn Base;
}
)zom"_zc);
  const auto hir = fixture.sessionRef().getVerifiedHirModules();
  ZC_REQUIRE(hir.size() == 1);
  ZC_EXPECT(hir[0].dynUpcasts().size() == 1);
  ZC_EXPECT(hir[0].returns().size() == 0);
  const auto module = lowerVerified(fixture);
  const auto& function = loweredFunction(module, builtFunction(fixture, "discard"_zc).owner);
  ZC_REQUIRE(function.blocks().size() == 1);
  ZC_EXPECT(function.blocks()[0].terminator().kind() == TerminatorKind::ReturnVoid);
  ZC_EXPECT(loadedSlots(function).size() == 1);
}

ZC_TEST("Unsupported upcast bodies reject native lowering without publishing IR") {
  constexpr zc::StringPtr mixedUpcastAndErasure = R"zom(
interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
struct Sprite { tag: i32, }
impl Base for Sprite { fn read(this) -> i32 { return 41; } }
impl Child for Sprite { fn child(this) -> i32 { return 29; } }
fn consume(value: dyn Base) -> i32 { return value.read(); }
fn upcast(tag: i32) -> i32 {
  let child: dyn Child = Sprite { tag: tag };
  let base = child as dyn Base;
  let extra = consume(Sprite { tag: tag });
  return base.read() + extra;
}
)zom"_zc;
  mir::MirPipelineProbe probe(mixedUpcastAndErasure);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0 && probe.mirModuleCount() == 0);
}

ZC_TEST("Computed aggregate erasure composes with native upcast dispatch") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
struct Sprite { tag: i32, }
impl Base for Sprite { fn read(this) -> i32 { return 41; } }
impl Child for Sprite { fn child(this) -> i32 { return 29; } }
fn upcast(tag: i32) -> i32 {
  let child: dyn Child = Sprite { tag: tag };
  let base = child as dyn Base;
  return base.read();
}
)zom"_zc);
  const auto module = lowerVerified(fixture);
  const auto& upcast = loweredFunction(module, builtFunction(fixture, "upcast"_zc).owner);
  size_t indirectCalls = 0;
  for (const auto& block : upcast.blocks()) {
    if (block.terminator().kind() == TerminatorKind::IndirectCall) { ++indirectCalls; }
  }
  ZC_EXPECT(indirectCalls == 1);
}

ZC_TEST("Generic ancestor upcast selects the substituted concrete implementation") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Mapping<T> { fn map(this) -> i32; }
interface Derived<T> : Mapping<T> { fn derived(this) -> i32; }
struct Sprite { tag: i32, }
impl Mapping<i32> for Sprite { fn map(this) -> i32 { return 17; } }
impl Mapping<i64> for Sprite { fn map(this) -> i32 { return 29; } }
impl Derived<i32> for Sprite { fn derived(this) -> i32 { return 41; } }
fn narrow(value: dyn Mapping<i32>) -> i32 { return value.map(); }
fn wide(value: dyn Mapping<i64>) -> i32 { return value.map(); }
fn wide_entry() -> i32 {
  let value: dyn Mapping<i64> = Sprite { tag: 0 };
  return wide(value);
}
fn entry() -> i32 {
  let value: dyn Derived<i32> = Sprite { tag: 0 };
  return narrow(value as dyn Mapping<i32>);
}
)zom"_zc);
  const auto module = lowerVerified(fixture);
  ZC_REQUIRE(module.vtables().size() == 3);
  const auto& entry = loweredFunction(module, builtFunction(fixture, "entry"_zc).owner);
  const auto& wideEntry = loweredFunction(module, builtFunction(fixture, "wide_entry"_zc).owner);
  const auto& derived = module.vtables()[erasedOrdinal(entry) - 1];
  const auto slots = loadedSlots(entry);
  ZC_REQUIRE(slots.size() == 1 && slots[0] == 2);
  const auto& narrow = superVtable(module, derived, slots[0]);
  const auto& wide = module.vtables()[erasedOrdinal(wideEntry) - 1];
  ZC_EXPECT(narrow.interface() == wide.interface());
  ZC_EXPECT(narrow.ordinal() != wide.ordinal());
  ZC_REQUIRE(narrow.functionIndices().size() == 1 && wide.functionIndices().size() == 1);
  ZC_EXPECT(narrow.functionIndices()[0] != wide.functionIndices()[0]);
  const auto returnBits = [&](const Vtable& vtable) {
    const auto index = vtable.functionIndices()[0];
    ZC_REQUIRE(index < module.functions().size());
    const auto& returned = module.functions()[index].blocks()[0].terminator();
    ZC_REQUIRE(returned.kind() == TerminatorKind::ReturnInteger);
    return returned.returnIntegerValue().bits();
  };
  ZC_EXPECT(returnBits(narrow) == 17);
  ZC_EXPECT(returnBits(wide) == 29);
}

ZC_TEST("LIR verification rejects invalid ancestor ordinals") {
  const auto verifyAncestor = [](uint32_t table, uint32_t ancestor) {
    zc::Vector<uint32_t> ancestors;
    ancestors.add(ancestor);
    zc::Vector<Vtable> tables;
    tables.add(Vtable(table, InterfaceInstanceId(), identity::ImplId(), zc::Vector<uint32_t>(),
                      zc::mv(ancestors), 0, 1, MarkerBitmapProof(), 0));
    tables.add(Vtable(2, InterfaceInstanceId(), identity::ImplId(), zc::Vector<uint32_t>(),
                      zc::Vector<uint32_t>(), 0, 1, MarkerBitmapProof(), 0));
    return LirStructuralVerifier::verify(Module(zc::Vector<Function>(), zc::mv(tables)));
  };
  for (const auto ordinal : {0u, 3u}) {
    const auto finding = verifyAncestor(1, ordinal);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(finding).fault ==
              LirVerificationFaultKind::VtableOrdinalOutOfRange);
  }
  const auto self = verifyAncestor(1, 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(self).fault == LirVerificationFaultKind::SelfReferentialSuperVtable);
  const auto sparse = verifyAncestor(2, 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(sparse).fault == LirVerificationFaultKind::NonDenseVtableOrdinals);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(verifyAncestor(1, 2)).fault ==
            LirVerificationFaultKind::VtableLayoutMismatch);
}

}  // namespace
}  // namespace zomlang::compiler::lir
