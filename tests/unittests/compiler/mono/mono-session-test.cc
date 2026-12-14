// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/sort.h"
#include "compiler/ir/diagnostics/ir-capability-failure-projector.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-set-builder.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::mono {
namespace {

constexpr char kIdentityProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return identity(42);\n"
    "}\n";

// Initializer position: the monomorphized instance call writes the local that
// is then returned (the LIR trailing-count-one initializer shape).
constexpr char kIdentityInitializerProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    let y = identity(42);\n"
    "    return y;\n"
    "}\n";

// Explicit i64 instantiation in direct-return position. The inferred literal
// form stays rejected (the literal defaults to i32 and cannot bootstrap from
// the return context); an explicit argument selects i64 for this literal.
constexpr char kIdentityI64Program[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i64 {\n"
    "    return identity<i64>(42);\n"
    "}\n";

// Two parameter-free roots instantiate identity at two distinct scalar types;
// the i64 instance needs an explicit type argument while i32 is inferred from
// the literal.
constexpr char kTwoDistinctInstancesProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return identity(42);\n"
    "}\n"
    "fn other() -> i64 {\n"
    "    return identity<i64>(7);\n"
    "}\n";

// Generic integer binary: the template body is one arithmetic rvalue over two
// same-key type-parameter parameters. Its substituted i32 instance body lowers
// to the one-block arithmetic callee shape with two parameters.
constexpr char kAddProgram[] =
    "fn add<T>(a: T, b: T) -> T {\n"
    "    return a + b;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return add(40, 2);\n"
    "}\n";

// Phase E4: a generic trait method on a closed concrete nominal receiver. The
// receiver is a borrowed &Dog reference; the method-level T is explicit and
// inferred at the call site. The call edge must become an Instance identity
// and the substituted method body must pass the mono carrier predicate.
constexpr char kGenericMethodProgram[] =
    "interface Echo {\n"
    "    fn identity<T>(this, x: T) -> T;\n"
    "}\n"
    "struct Dog { count: i32 }\n"
    "impl Echo for Dog {\n"
    "    fn identity<T>(this, x: T) -> T {\n"
    "        return x;\n"
    "    }\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    let d = Dog { count: 7 };\n"
    "    let explicit = d.identity<i32>(3);\n"
    "    let inferred = d.identity(4);\n"
    "    return explicit + inferred;\n"
    "}\n";

// The generic method reads a scalar field through its borrowed concrete
// receiver, exercising the receiver-reference and projection slots in the
// mono body predicate.
constexpr char kGenericMethodFieldProgram[] =
    "interface Counted {\n"
    "    fn taggedCount<T>(this, marker: T) -> i32;\n"
    "}\n"
    "struct Box { value: i32 }\n"
    "impl Counted for Box {\n"
    "    fn taggedCount<T>(this, marker: T) -> i32 {\n"
    "        return this.value;\n"
    "    }\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    let b = Box { value: 9 };\n"
    "    return b.taggedCount<i32>(0);\n"
    "}\n";

// Two parameter-free roots instantiate identity at the same type, so both call
// edges name one shared InstanceId and the joined module emits the instance
// body exactly once.
constexpr char kTwoRootsSharedInstanceProgram[] =
    "fn identity<T>(value: T) -> T {\n"
    "    return value;\n"
    "}\n"
    "fn entry() -> i32 {\n"
    "    return identity(42);\n"
    "}\n"
    "fn other() -> i32 {\n"
    "    return identity(7);\n"
    "}\n";

}  // namespace

ZC_TEST("MonoSession.publishesEmptyVerifiedInstanceSetForModuleWithNoInstanceEdges") {
  mir::MirPipelineFixture fixture("let value = 0;"_zc);
  const auto monoSets = fixture.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 0);
}

ZC_TEST("MonoSession.publishesOneInstanceForAdmittedGenericIdentityCall") {
  mir::MirPipelineFixture fixture(kIdentityProgram);
  const auto monoSets = fixture.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 1);
  const auto& instance = monoSets[0].instances()[0];
  ZC_EXPECT(instance.identity.isValid());
  ZC_EXPECT(instance.identityFrame.size() > 0);
  ZC_EXPECT(instance.body.blocks.size() >= 1);

  bool foundDemand = false;
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Call) continue;
      const auto& callee = block.terminator.callValue().callee;
      if (callee.kind() != mir::MirCallableIdentityKind::Instance ||
          callee.instanceValue() != instance.identity)
        continue;
      ZC_EXPECT(instance.callSiteSpan == block.terminator.sourceSpan());
      const auto demand = fixture.builtMir().sourceFiles().expand(block.terminator.sourceSpan());
      const auto published = monoSets[0].sourceFiles().expand(instance.callSiteSpan);
      ZC_EXPECT(published.source() == demand.source());
      foundDemand = true;
    }
  }
  ZC_EXPECT(foundDemand);

  // The canonical object symbol uses a stable frame across independent sessions.
  mir::MirPipelineFixture rebuilt(kIdentityProgram);
  const auto rebuiltMono = rebuilt.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(rebuiltMono.size() == 1 && rebuiltMono[0].instances().size() == 1);
  ZC_EXPECT(rebuiltMono[0].instances()[0].identityFrame.asPtr() == instance.identityFrame.asPtr());
}

namespace {

lir::Module lowerConcreteModule(const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  zc::Vector<lir::InstanceBody> instances;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      instances.add(
          lir::InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  auto result = lir::MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_ASSERT_NONNULL(types), zc::none, instances.asPtr(),
      lir::LoweringMetadata{session.getVerifiedSignatureFacts(), zc::none, zc::none});
  ZC_REQUIRE(result.is<lir::Module>());
  auto module = zc::mv(result.get<lir::Module>());
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

void expectInstanceCallLowersAndValidates(zc::StringPtr program) {
  mir::MirPipelineFixture fixture(program);
  auto module = lowerConcreteModule(fixture);
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_EXPECT(module.functions()[1].symbolName().startsWith("zom.mono."));
}

}  // namespace

ZC_TEST("MonoSession.instanceCallLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kIdentityProgram);
}

ZC_TEST("MonoSession.initializerInstanceCallLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kIdentityInitializerProgram);
}

ZC_TEST("MonoSession.i64InstanceCallLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kIdentityI64Program);
}

ZC_TEST("MonoSession.inferredAndExplicitCallsLowerI64LocalArguments") {
  expectInstanceCallLowersAndValidates(
      "fn identity<T>(x: T) -> T { return x; }\n"
      "fn entry() -> i64 { let n: i64 = 42; return identity(n); }\n"_zc);
  expectInstanceCallLowersAndValidates(
      "fn identity<T>(x: T) -> T { return x; }\n"
      "fn entry() -> i64 { let n: i64 = 42; return identity<i64>(n); }\n"_zc);
}

ZC_TEST("MonoSession.genericArithmeticInstanceLowersAndValidatesUnderInstanceIdentity") {
  expectInstanceCallLowersAndValidates(kAddProgram);
}

ZC_TEST("MonoSession.genericTraitMethodOnConcreteReceiverPublishesInstance") {
  mir::MirPipelineFixture fixture(kGenericMethodProgram);
  const auto monoSets = fixture.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 1);
  const auto& instance = monoSets[0].instances()[0];
  ZC_EXPECT(instance.identity.isValid());
  ZC_EXPECT(instance.identityFrame.size() > 0);

  // Both the explicit and inferred i32 call edges name the same InstanceId.
  size_t instanceEdges = 0;
  for (const auto& function : fixture.builtMir().functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Call) continue;
      const auto& callee = block.terminator.callValue().callee;
      if (callee.kind() == mir::MirCallableIdentityKind::Instance &&
          callee.instanceValue() == instance.identity) {
        ++instanceEdges;
      }
    }
  }
  ZC_EXPECT(instanceEdges == 2);

  auto module = lowerConcreteModule(fixture);
  ZC_EXPECT(module.functions().size() == 2);
  ZC_EXPECT(module.functions()[1].symbolName().startsWith("zom.mono."));
}

ZC_TEST("MonoSession.genericMethodReadingReceiverFieldLowersAndValidates") {
  expectInstanceCallLowersAndValidates(kGenericMethodFieldProgram);
}

// A bounded generic method's bound carries an associated type. The selected
// impl's non-empty associated-type binding must match the frozen witness row
// under the independent mono verifier; a mismatch would reject the instance.
ZC_TEST("MonoSession.boundedGenericMethodCarriesAssociatedTypeBinding") {
  constexpr char kProgram[] =
      "interface HasAssoc { type Assoc; }\n"
      "impl HasAssoc for i32 { type Assoc = i64; }\n"
      "interface Boxed { fn pick<T: HasAssoc>(this, x: T) -> T; }\n"
      "struct Box { value: i32 }\n"
      "impl Boxed for Box { fn pick<T: HasAssoc>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> i32 {\n"
      "  let b = Box { value: 5 };\n"
      "  return b.pick<i32>(1);\n"
      "}\n";
  expectInstanceCallLowersAndValidates(kProgram);
}

namespace {

// Verify that every concrete caller and each distinct reachable instance is emitted.
lir::Module expectJoinedPlanLowersAndValidates(zc::StringPtr program, size_t expectedCallerCount,
                                               size_t expectedMonoSetSize) {
  mir::MirPipelineFixture fixture(program);
  const auto monoSets = fixture.sessionRef().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == expectedMonoSetSize);
  auto module = lowerConcreteModule(fixture);
  ZC_EXPECT(module.functions().size() == expectedCallerCount + expectedMonoSetSize);
  return module;
}

}  // namespace

ZC_TEST("MonoSession.twoDistinctInstancesJoinOneModuleWithPositionalEdges") {
  auto module = expectJoinedPlanLowersAndValidates(kTwoDistinctInstancesProgram,
                                                   /*expectedCallerCount=*/2,
                                                   /*expectedMonoSetSize=*/2);
  // [entry caller, other caller, i32 instance, i64 instance].
  ZC_EXPECT(module.functions().size() == 4);
  ZC_EXPECT(module.functions()[0].symbolName() == "zom.module_init");
  ZC_EXPECT(module.functions()[1].symbolName() == "zom.function.1");
  ZC_EXPECT(module.functions()[2].symbolName().startsWith("zom.mono."));
  ZC_EXPECT(module.functions()[3].symbolName().startsWith("zom.mono."));
  ZC_EXPECT(module.functions()[2].symbolName() != module.functions()[3].symbolName());
  const auto& firstBlocks = module.functions()[0].blocks();
  const auto& secondBlocks = module.functions()[1].blocks();
  ZC_EXPECT(firstBlocks.size() == 2 && secondBlocks.size() == 2);
  ZC_EXPECT(firstBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(secondBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(firstBlocks[0].terminator().calleeIndex() == 2);
  ZC_EXPECT(secondBlocks[0].terminator().calleeIndex() == 3);
}

ZC_TEST("MonoSession.twoRootsShareOneEmittedInstanceBody") {
  auto module = expectJoinedPlanLowersAndValidates(kTwoRootsSharedInstanceProgram,
                                                   /*expectedCallerCount=*/2,
                                                   /*expectedMonoSetSize=*/1);
  // [entry caller, other caller, shared instance].
  ZC_EXPECT(module.functions().size() == 3);
  ZC_EXPECT(module.functions()[0].symbolName() == "zom.module_init");
  ZC_EXPECT(module.functions()[1].symbolName() == "zom.function.1");
  ZC_EXPECT(module.functions()[2].symbolName().startsWith("zom.mono."));
  const auto& firstBlocks = module.functions()[0].blocks();
  const auto& secondBlocks = module.functions()[1].blocks();
  ZC_EXPECT(firstBlocks.size() == 2 && secondBlocks.size() == 2);
  ZC_EXPECT(firstBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(secondBlocks[0].terminator().kind() == lir::TerminatorKind::Call);
  ZC_EXPECT(firstBlocks[0].terminator().calleeIndex() == 2);
  ZC_EXPECT(secondBlocks[0].terminator().calleeIndex() == 2);
}

namespace {

checker::checked::CheckedFactsRecordView monoRecords(const driver::CompilerSession& session) {
  const auto leases = session.getCheckedEvidenceLeases();
  ZC_REQUIRE(leases.size() == 1);
  return {ZC_REQUIRE_NONNULL(session.getCheckedFactsRepository()), leases[0]};
}

// Each fixture varies the final type argument in source order. Follow the MIR
// edge through its frozen substitution and check the actual LIR target.
void expectScalarInstanceCalls(zc::StringPtr program, size_t roots, size_t arity,
                               zc::ArrayPtr<const type::semantic::PrimitiveKind> lastArguments) {
  const mir::MirPipelineFixture fixture(program);
  const auto& session = fixture.sessionRef();
  const auto records = monoRecords(session);
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto sets = session.getVerifiedMonoInstanceSets();
  ZC_REQUIRE(sets.size() == 1);
  const auto instances = sets[0].instances();
  ZC_REQUIRE(instances.size() == 2);
  const auto module = lowerConcreteModule(fixture);
  const auto functions = module.functions();
  ZC_REQUIRE(functions.size() == roots + 2);
  ZC_EXPECT(functions[roots].symbolName() != functions[roots + 1].symbolName());

  struct ArgumentAtSite final {
    uint64_t start;
    type::semantic::PrimitiveKind kind;
  };
  zc::Vector<ArgumentAtSite> calls;
  size_t root = 0;
  for (const auto& source : fixture.builtMir().functions()) {
    if (source.owner == instances[0].body.owner) continue;
    ZC_REQUIRE(root < roots && functions[root].owner() == source.owner);
    const auto blocks = functions[root++].blocks();
    ZC_REQUIRE(blocks.size() == source.blocks.size());
    for (size_t i = 0; i < blocks.size(); ++i) {
      const auto& term = source.blocks[i].terminator;
      if (term.kind() != mir::MirTerminatorKind::Call) continue;
      const auto& call = term.callValue();
      ZC_REQUIRE(call.callee.kind() == mir::MirCallableIdentityKind::Instance);
      const auto id = call.callee.instanceValue();
      const auto& data = ZC_REQUIRE_NONNULL(records.substitution(id.substitution()));
      ZC_REQUIRE(data.arguments.size() == arity);
      const auto last = types.get(data.arguments.back());
      ZC_REQUIRE(last.is<type::SemanticTypeLookup>());
      const auto site = fixture.builtMir().sourceFiles().expand(term.sourceSpan());
      const auto kind = last.get<type::SemanticTypeLookup>().data().primitiveKind();
      calls.add(ArgumentAtSite{site.byteStart(), ZC_REQUIRE_NONNULL(kind)});

      const auto& instance = instances[0].identity == id ? instances[0] : instances[1];
      ZC_REQUIRE(instance.identity == id);
      ZC_EXPECT(instance.body.resultType == data.arguments[0]);
      ZC_EXPECT(instance.body.resultType == call.destination.resultType());
      const auto& lowered = blocks[i].terminator();
      ZC_REQUIRE(lowered.kind() == lir::TerminatorKind::Call);
      ZC_REQUIRE(lowered.calleeIndex() >= roots && lowered.calleeIndex() < functions.size());
      const auto symbol = ir::deriveMonoInstanceSymbol(instance.identityFrame.asPtr());
      ZC_EXPECT(functions[lowered.calleeIndex()].symbolName() == ZC_REQUIRE_NONNULL(symbol));
    }
  }
  // MIR functions use canonical definition order. Compare calls in source order.
  basic::stableSort(calls.asPtr(), [](const auto& a, const auto& b) { return a.start < b.start; });
  ZC_REQUIRE(root == roots && calls.size() == lastArguments.size());
  for (size_t i = 0; i < calls.size(); ++i) { ZC_EXPECT(calls[i].kind == lastArguments[i]); }
}

void expectBudgetDiagnostic(const diagnostics::SemanticDiagnosticFactBatch& batch, size_t index,
                            const ir::IrFailureFact& root) {
  const auto& diagnostic = batch.facts[index];
  const auto& occurrence = diagnostic.occurrence();
  const auto& location = ZC_REQUIRE_NONNULL(root.sourceSpan());
  ZC_EXPECT(diagnostic.code() == diagnostics::DiagID::InstantiationBudgetExceeded);
  ZC_EXPECT(diagnostic.arguments().size() == 0);
  ZC_REQUIRE(occurrence.isSemantic());
  ZC_EXPECT(occurrence.semanticDomain() == diagnostics::SemanticDiagnosticDomain::IrCapability);
  ZC_EXPECT(occurrence.source() == location.source());
  ZC_EXPECT(occurrence.semanticOwnerBytes() == root.canonicalSortKey());
  const auto path = occurrence.semanticEventPath();
  ZC_REQUIRE(path.size() == 2);
  ZC_EXPECT(path[0] == static_cast<uint32_t>(ir::IrFailurePhase::Monomorphization));
  ZC_EXPECT(path[1] == static_cast<uint32_t>(ir::IrFailureKind::InstantiationBudgetExceeded));
  const auto secondary = diagnostic.secondary();
  ZC_REQUIRE(secondary.size() == 1);
  ZC_EXPECT(secondary[0].role() == diagnostics::DiagnosticSecondaryRole::Highlight);
  ZC_EXPECT(secondary[0].code() == zc::none);
  const auto expectRange = [&](const diagnostics::DiagnosticProvenanceKey& key) {
    size_t matches = 0;
    for (const auto& entry : batch.provenance) {
      if (entry.key != key) continue;
      ZC_EXPECT(entry.range.byteStart == location.byteStart());
      ZC_EXPECT(entry.range.byteEnd == location.byteEnd());
      ++matches;
    }
    ZC_EXPECT(matches == 1);
  };
  expectRange(diagnostic.primary());
  expectRange(secondary[0].provenance());
}

class PublishedIdentityResolver final : public ir::IrFailureIdentityResolver {
public:
  explicit PublishedIdentityResolver(zc::ArrayPtr<const MonoInstance> instances)
      : instances(instances) {}

  ir::ExpandedIrIdentityResult expand(identity::ModuleId) const override {
    ZC_FAIL_REQUIRE("instance-owned failure unexpectedly requested a module key");
  }

  ir::ExpandedIrIdentityResult expand(identity::DefId) const override {
    ZC_FAIL_REQUIRE("instance-owned failure unexpectedly requested a definition key");
  }

  ir::ExpandedIrIdentityResult expand(ir::InstanceId identity) const override {
    for (const auto& instance : instances) {
      if (instance.identity == identity)
        return expanded(zc::heapArray(instance.identityFrame.asPtr()));
    }
    ZC_FAIL_REQUIRE("expected a published instance identity");
  }

private:
  static ir::ExpandedIrIdentityResult expanded(zc::Array<uint8_t>&& bytes) {
    auto value = ir::ExpandedIrIdentity::from(zc::mv(bytes));
    return ir::ExpandedIrIdentityValue{zc::mv(ZC_REQUIRE_NONNULL(value))};
  }

  zc::ArrayPtr<const MonoInstance> instances;
};

ir::IrFailureFact admitCapability(const PublishedIdentityResolver& identities,
                                  ir::IrFailureKind kind, ir::InstanceId owner,
                                  ir::IrFailureDetail&& detail, const identity::SourceSpan& span,
                                  uint32_t ordinal) {
  constexpr auto phase = ir::IrFailurePhase::Monomorphization;
  auto fallback = ir::IrFailureFallbackContext::from(phase, ir::IrFailureOwner::instance(owner));
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::CapabilityRejected, phase, kind, ir::IrFailureOwner::instance(owner),
      zc::none, zc::mv(detail), span.clone(), {}, ordinal);
  auto result =
      ir::IrFailureFactory::admit(zc::mv(descriptor), ZC_REQUIRE_NONNULL(fallback), identities);
  ZC_REQUIRE(result.is<ir::AcceptedIrFailureDescriptor>());
  return zc::mv(result.get<ir::AcceptedIrFailureDescriptor>().fact);
}

}  // namespace

ZC_TEST("MonoSession.genericAndErasureWitnessesResolveToTheirOwnRecords") {
  mir::MirPipelineFixture fixture(
      "interface Tagged { fn tag(this) -> i32; }\n"
      "struct Cell { value: i32, }\n"
      "impl Tagged for Cell { fn tag(this) -> i32 { return this.value; } }\n"
      "fn identity<T>(x: T) -> T { return x; }\n"
      "fn erase(cell: Cell) -> dyn Tagged { return cell; }\n"
      "fn entry() -> i32 { return identity(42); }\n"_zc);
  const auto& session = fixture.sessionRef();
  const auto records = monoRecords(session);
  const auto& facts = ZC_REQUIRE_NONNULL(records.facts());
  const auto& store = facts.witnessStore();
  ZC_REQUIRE(store.records().size() == 2);
  const auto sets = session.getVerifiedMonoInstanceSets();
  ZC_REQUIRE(sets.size() == 1 && sets[0].instances().size() == 1);
  const auto generic = sets[0].instances()[0].identity.witnesses();
  ZC_EXPECT(generic == ZC_REQUIRE_NONNULL(store.idAt(0)));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(records.witnesses(generic)).entries.empty());

  ZC_REQUIRE(facts.coercions().size() == 1);
  const auto& adjustment = facts.coercions().entries()[0].value;
  ZC_REQUIRE(adjustment.steps.size() == 1);
  const auto& step = adjustment.steps[0].variant();
  ZC_REQUIRE(step.is<checker::checked::DynEraseStep>());
  const auto& erase = step.get<checker::checked::DynEraseStep>();
  ZC_EXPECT(erase.witnesses == ZC_REQUIRE_NONNULL(store.idAt(1)));
  const auto& concrete = ZC_REQUIRE_NONNULL(records.witnesses(erase.witnesses));
  ZC_REQUIRE(concrete.entries.size() == 1);
  ZC_EXPECT(concrete.entries[0].subject == adjustment.source);
  ZC_EXPECT(concrete.entries[0].interface.interface == erase.interface.interface);
  ZC_EXPECT(concrete.entries[0].impl == erase.impl);
}

ZC_TEST("MonoSession.reversedScalarRootsCallTheirOwnResultTypes") {
  using type::semantic::PrimitiveKind;
  expectScalarInstanceCalls(
      "fn identity<T>(x: T) -> T { return x; }\n"
      "fn entry() -> i64 { return identity<i64>(42); }\n"
      "fn other() -> i32 { return identity<i32>(7); }\n"_zc,
      2, 1, {PrimitiveKind::I64, PrimitiveKind::I32});
}

ZC_TEST("MonoSession.repeatedSubstitutionSharesItsTargetAcrossAnUnusedArgumentChange") {
  using type::semantic::PrimitiveKind;
  expectScalarInstanceCalls(
      "fn keep<T, U>(x: T) -> T { return x; }\n"
      "fn entry() -> i32 { let first = keep<i32, bool>(1); "
      "let second = keep<i32, i64>(2); return keep<i32, bool>(42); }\n"_zc,
      1, 2, {PrimitiveKind::Bool, PrimitiveKind::I64, PrimitiveKind::Bool});
}

ZC_TEST("MonoInstanceSet reports instance and substitution budgets at the demanding call") {
  mir::MirPipelineFixture fixture(kTwoDistinctInstancesProgram);
  const auto& session = fixture.sessionRef();
  const auto checked = session.getOwnershipCheckedMirModules();
  const auto published = session.getVerifiedMonoInstanceSets();
  ZC_REQUIRE(checked.size() == 1 && published.size() == 1);
  const auto expectedInstances = published[0].instances();
  ZC_REQUIRE(expectedInstances.size() == 2);
  auto overlay = session.getOwnershipEventOverlayInput(checked[0].module());
  const auto& body = ZC_REQUIRE_NONNULL(overlay).body;
  const auto records = monoRecords(session);
  const auto nodeCount = countFunctionTypeCarriers(expectedInstances[0].body);

  ZC_REQUIRE(countFunctionTypeCarriers(expectedInstances[1].body) == nodeCount);
  ZC_REQUIRE(nodeCount > 1);

  struct BudgetCase final {
    uint64_t instances;
    uint64_t nodes;
    uint64_t requestedNodes;
    uint64_t requestedInstances;
  };
  const BudgetCase cases[] = {{1, 2 * nodeCount, nodeCount, 2}, {2, nodeCount - 1, nodeCount, 1}};
  zc::Vector<ir::IrFailureFact> budgetFacts;
  for (const auto& limit : cases) {
    const MonomorphizationInput input{checked[0],      body.signatureFacts, records,
                                      body.identities, body.semanticTypes,  limit.instances,
                                      limit.nodes};
    const auto result = MonoInstanceSetBuilder::build(input);
    ZC_REQUIRE(result.isCapabilityRejected());
    const auto facts = result.capabilityFailures().facts();
    ZC_REQUIRE(facts.size() == 1);
    const auto& failure = facts[0];
    ZC_EXPECT(failure.phase() == ir::IrFailurePhase::Monomorphization);
    ZC_EXPECT(failure.kind() == ir::IrFailureKind::InstantiationBudgetExceeded);
    const auto demanded = ZC_REQUIRE_NONNULL(failure.owner().instanceId());
    const auto& instance =
        demanded == expectedInstances[0].identity ? expectedInstances[0] : expectedInstances[1];
    ZC_EXPECT(demanded == instance.identity);
    const auto& location = ZC_REQUIRE_NONNULL(failure.sourceSpan());
    const auto expected = checked[0].builtMir().sourceFiles().expand(instance.callSiteSpan);
    ZC_EXPECT(location.source() == expected.source());
    ZC_EXPECT(location.byteStart() == expected.byteStart());
    ZC_EXPECT(location.byteEnd() == expected.byteEnd());
    const auto& detail = failure.detail().budgetValue();
    ZC_EXPECT(detail.root == instance.identity);
    ZC_REQUIRE(detail.expansionChain.size() == 1);
    ZC_EXPECT(detail.expansionChain[0] == instance.identity);
    ZC_EXPECT(detail.requestedInstanceCount == limit.requestedInstances);
    ZC_EXPECT(detail.requestedSubstitutionNodeCount == limit.requestedNodes);
    ZC_EXPECT(detail.instanceLimit == limit.instances);
    ZC_EXPECT(detail.substitutionNodeLimit == limit.nodes);
    budgetFacts.add(failure.clone());
    budgetFacts.add(failure.clone());
  }

  auto sortedBudgetFacts = ir::SortedCapabilityFailureFacts::from(zc::mv(budgetFacts));
  const auto& sorted = ZC_REQUIRE_NONNULL(sortedBudgetFacts);
  auto groups = ir::groupIrCapabilityFailures(sorted);
  ZC_REQUIRE(groups.size() == 2);
  for (const auto& group : groups) {
    ZC_EXPECT(group.occurrenceCount() == 2);
    ZC_EXPECT(group.kind() == ir::IrFailureKind::InstantiationBudgetExceeded);
  }
  ZC_EXPECT(groups[0].facts()[0].detail().budgetValue().root !=
            groups[1].facts()[0].detail().budgetValue().root);
  auto projected = ir::projectIrCapabilityFailures(sorted, body.identities);
  ZC_REQUIRE(projected.is<ir::IrCapabilityFailureProjection>());
  const auto& projection = projected.get<ir::IrCapabilityFailureProjection>();
  ZC_EXPECT(projection.operationalFailures.size() == 0);
  ZC_REQUIRE(projection.sourceDiagnostics.facts.size() == groups.size());
  ZC_EXPECT(projection.sourceDiagnostics.provenance.size() == 2 * groups.size());
  for (size_t index = 0; index < groups.size(); ++index) {
    expectBudgetDiagnostic(projection.sourceDiagnostics, index, groups[index].facts()[0]);
  }

  const MonomorphizationInput exact{checked[0],      body.signatureFacts, records,
                                    body.identities, body.semanticTypes,  2,
                                    2 * nodeCount};
  auto candidate = MonoInstanceSetBuilder::build(exact);
  ZC_REQUIRE(candidate.isVerified());
  auto verified = MonoInstanceSetVerifier::verify(zc::mv(candidate).takeVerified(), exact);
  ZC_REQUIRE(verified.isVerified());
  const auto instances = verified.verifiedValue().instances();
  ZC_REQUIRE(instances.size() == expectedInstances.size());
  for (size_t index = 0; index < instances.size(); ++index) {
    ZC_EXPECT(instances[index].identityFrame.asPtr() ==
              expectedInstances[index].identityFrame.asPtr());
    ZC_EXPECT(instances[index].callSiteSpan == expectedInstances[index].callSiteSpan);
  }
}

ZC_TEST("IR capability grouping separates instances and cycle roots at one span") {
  mir::MirPipelineFixture fixture(kTwoDistinctInstancesProgram);
  const auto& session = fixture.sessionRef();
  const auto sets = session.getVerifiedMonoInstanceSets();
  ZC_REQUIRE(sets.size() == 1);
  const auto instances = sets[0].instances();
  ZC_REQUIRE(instances.size() == 2);
  const auto& built = fixture.builtMir();
  const PublishedIdentityResolver resolver(instances);
  const auto span = built.sourceFiles().expand(instances[0].callSiteSpan);
  const auto owner = instances[0].identity;
  zc::Vector<ir::IrFailureFact> unsupported;
  zc::Vector<ir::IrFailureFact> recursive;
  for (uint32_t ordinal : {7, 3}) {
    for (const auto& instance : instances) {
      unsupported.add(admitCapability(resolver, ir::IrFailureKind::UnsupportedSourceConstruct,
                                      instance.identity, ir::IrFailureDetail::none(), span,
                                      ordinal));
      zc::Vector<ir::InstanceId> chain;
      chain.add(instance.identity);
      if (owner != instance.identity) chain.add(owner);
      chain.add(instance.identity);
      auto cycle = ir::IrFailureDetail::instantiationCycle(instance.identity, zc::mv(chain));
      recursive.add(admitCapability(resolver, ir::IrFailureKind::RecursiveInstantiation, owner,
                                    zc::mv(ZC_REQUIRE_NONNULL(cycle)), span, ordinal));
    }
  }

  const auto groupPairs = [](zc::Vector<ir::IrFailureFact>&& facts, ir::IrFailureKind kind) {
    auto sorted = ir::SortedCapabilityFailureFacts::from(zc::mv(facts));
    auto groups = ir::groupIrCapabilityFailures(ZC_REQUIRE_NONNULL(sorted));
    ZC_REQUIRE(groups.size() == 2);
    for (const auto& group : groups) {
      ZC_EXPECT(group.kind() == kind);
      ZC_REQUIRE(group.occurrenceCount() == 2 && group.facts().size() == 2);
      ZC_EXPECT(group.facts()[0].traversalOrdinal() == 3);
      ZC_EXPECT(group.facts()[1].traversalOrdinal() == 7);
    }
    return groups;
  };

  const auto instanceGroups =
      groupPairs(zc::mv(unsupported), ir::IrFailureKind::UnsupportedSourceConstruct);
  ZC_EXPECT(instanceGroups[0].facts()[0].owner().instanceId() !=
            instanceGroups[1].facts()[0].owner().instanceId());
  for (const auto& group : instanceGroups) {
    ZC_EXPECT(group.facts()[0].owner().instanceId() == group.facts()[1].owner().instanceId());
  }
  const auto cycleGroups = groupPairs(zc::mv(recursive), ir::IrFailureKind::RecursiveInstantiation);
  ZC_EXPECT(cycleGroups[0].facts()[0].detail().cycleValue().root !=
            cycleGroups[1].facts()[0].detail().cycleValue().root);
  for (const auto& group : cycleGroups) {
    ZC_EXPECT(group.facts()[0].detail().cycleValue().root ==
              group.facts()[1].detail().cycleValue().root);
  }
}

ZC_TEST("MonoInstanceSet rejects foreign MIR and evidence before publishing instances") {
  mir::MirPipelineFixture fixture(kIdentityProgram);
  mir::MirPipelineFixture other(kIdentityProgram);
  const auto& session = fixture.sessionRef();
  const auto& foreignSession = other.sessionRef();
  const auto checked = session.getOwnershipCheckedMirModules();
  const auto foreignChecked = foreignSession.getOwnershipCheckedMirModules();
  ZC_REQUIRE(checked.size() == 1 && foreignChecked.size() == 1);
  auto overlay = session.getOwnershipEventOverlayInput(checked[0].module());
  const auto& body = ZC_REQUIRE_NONNULL(overlay).body;
  const auto records = monoRecords(session);
  const auto foreignRecords = monoRecords(foreignSession);

  const MonomorphizationInput original{checked[0], body.signatureFacts, records, body.identities,
                                       body.semanticTypes};
  auto candidate = MonoInstanceSetBuilder::build(original);
  ZC_REQUIRE(candidate.isVerified());

  const MonomorphizationInput wrongMir{foreignChecked[0], body.signatureFacts, records,
                                       body.identities, body.semanticTypes};
  auto rejected = MonoInstanceSetVerifier::verify(zc::mv(candidate).takeVerified(), wrongMir);
  ZC_REQUIRE(rejected.isIdentityInvariantRejected());
  ZC_REQUIRE(rejected.identityFailures().facts().size() == 1);
  ZC_EXPECT(rejected.identityFailures().facts()[0].kind() ==
            identity::IdentityInvariantKind::InvalidHandle);

  const MonomorphizationInput wrongRecords{checked[0], body.signatureFacts, foreignRecords,
                                           body.identities, body.semanticTypes};
  const auto missingEdge = MonoInstanceSetBuilder::build(wrongRecords);
  ZC_REQUIRE(missingEdge.isIdentityInvariantRejected());
  ZC_REQUIRE(missingEdge.identityFailures().facts().size() == 1);
  ZC_EXPECT(missingEdge.identityFailures().facts()[0].kind() ==
            identity::IdentityInvariantKind::InvalidHandle);
}

}  // namespace zomlang::compiler::mono
