// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/hir/hir-module.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

namespace fixture = tests::checker_fixture;
using checked::CoercionSite;
using diagnostics::DiagID;
using type::semantic::ExistentialTypeData;
using type::semantic::PrimitiveKind;
using type::semantic::PrimitiveTypeData;

// A capability rejection aborts session publication. Verify the same local
// checked-fact transaction separately to inspect the evidence before HIR.
checked::VerifiedCheckedFacts verifyLocalErasureFacts(fixture::CheckerAuthoritySession& session) {
  const auto& identities = session.identityAuthority();
  const auto& bound = session.boundModule();
  auto& types = session.semanticTypes();
  const auto context = session.semanticContext();
  const auto& fingerprint = identities.fingerprint();
  auto standardMarkers =
      driver::core_library_test::standardMarkerAuthority(identities, context, fingerprint.clone());
  const auto& markers = ZC_REQUIRE_NONNULL(standardMarkers);

  zc::Vector<ownership::AdmittedBoundModule> modules(identities.modules().size());
  zc::Vector<signature::MarkerShapeModuleInput> shapeInputs(identities.modules().size());
  const auto& graph = identities.graphLease().capability();
  // Materialized module handles use canonical order. Publish in dependency
  // order so a signature can resolve markers from the core interfaces.
  for (const auto& component : graph.witness().scc().components()) {
    ZC_REQUIRE(component.modules().size() == 1 && !component.cyclic());
    const auto entry = identities.module(component.modules()[0]);
    const auto& module =
        ZC_REQUIRE_NONNULL(identities.boundModule(ZC_REQUIRE_NONNULL(entry).handle()));
    auto admission = ownership::SurfaceAdmissionBuilder::admit(module.retain());
    ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
    modules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
    shapeInputs.add(signature::MarkerShapeModuleInput{modules.back()});
  }
  auto shapes = signature::MarkerShapeInventoryBuilder::build(context, fingerprint, bound.module(),
                                                              shapeInputs.asPtr(), identities);
  ZC_REQUIRE(shapes.is<signature::VerifiedMarkerShapeInventory>());
  const auto& shapeInventory = shapes.get<signature::VerifiedMarkerShapeInventory>();
  auto policyConfig = core::buildMarkerPolicyConfiguration(
      ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()), markers);
  const auto send = identities.definition(markers.definition(source::core::CoreSemanticRole::Send));
  const auto markerModule = identities.module(ZC_REQUIRE_NONNULL(send).record().module());
  const identity::ModuleId policyModules[]{ZC_REQUIRE_NONNULL(markerModule).handle()};
  auto policyResult = signature::MarkerPolicyRegistryBuilder::build(
      bound.module(), ZC_REQUIRE_NONNULL(policyConfig), shapeInventory, policyModules, identities);
  ZC_REQUIRE(policyResult.is<signature::VerifiedMarkerPolicyRegistry>());
  const auto& policies = policyResult.get<signature::VerifiedMarkerPolicyRegistry>();

  zc::Vector<interface::VerifiedModuleInterface> interfaces(modules.size());
  zc::Maybe<signature::VerifiedSignatureFacts> localSignatures;
  zc::Maybe<cross_module::ImportedSignatureView> localImports;
  for (const auto& module : modules) {
    const auto moduleId = module.module();
    zc::Vector<interface::VerifiedInterfaceSource> dependencies(interfaces.size());
    for (const auto& dependency : interfaces) {
      dependencies.add(interface::VerifiedInterfaceSource{dependency});
    }
    auto imports = interface::ImportedSignatureViewProjector::build(module, dependencies.asPtr(),
                                                                    types, identities);
    const auto& imported = ZC_REQUIRE_NONNULL(imports);
    auto signatures = signature::SignatureFactsBuilder::build(
        {module, types, shapeInventory, policies, identities, nullptr, &imported});
    ZC_REQUIRE(signatures.is<signature::VerifiedSignatureFacts>());
    auto& signatureFacts = signatures.get<signature::VerifiedSignatureFacts>();
    auto borrow = borrow::BorrowInterfaceBuilder::build({context,
                                                         fingerprint,
                                                         moduleId,
                                                         signatureFacts.revision(),
                                                         imported.revision(),
                                                         signatureFacts.signatures(),
                                                         {},
                                                         identities,
                                                         types,
                                                         &imported});
    ZC_REQUIRE(borrow.is<borrow::VerifiedBorrowInterfaceSurface>());
    auto published = interface::ModuleInterfaceVerifier::build(
        {module, signatureFacts, imported, policies,
         zc::mv(borrow).get<borrow::VerifiedBorrowInterfaceSurface>(), types, identities});
    ZC_REQUIRE(published.is<interface::VerifiedModuleInterface>());
    interfaces.add(zc::mv(published).get<interface::VerifiedModuleInterface>());
    if (moduleId == bound.module()) {
      localSignatures = zc::mv(signatureFacts);
      localImports = zc::mv(imports);
    }
  }

  auto coherence = interface::CoherenceBuilder::build(
      {context, fingerprint, policies, interfaces.asPtr(), identities});
  ZC_REQUIRE(coherence.is<coherence::CoherenceFrozen>());
  const auto& coherenceView = coherence.get<coherence::CoherenceFrozen>().view;
  const auto& signatureFacts = ZC_REQUIRE_NONNULL(localSignatures);
  const auto& imported = ZC_REQUIRE_NONNULL(localImports);
  auto requirementsResult = BodyFactRequirementInventoryBuilder::build(
      {bound, identities, types, &signatureFacts, &imported});
  ZC_REQUIRE(requirementsResult.is<VerifiedBodyFactRequirementInventory>());
  const auto& requirements = requirementsResult.get<VerifiedBodyFactRequirementInventory>();
  const auto crate = identities.crate(bound.crate());
  const auto options = ZC_REQUIRE_NONNULL(crate).key().semanticOptions();
  const BodyCheckingInput bodyInput{bound.retain(), identities, policies,      markers,
                                    signatureFacts, imported,   coherenceView, types,
                                    requirements,   options};
  auto result = BodyChecker().check(bodyInput, session.brands());
  if (result.is<checked::CheckedFactsSourceRejected>()) {
    for (const auto& failure : result.get<checked::CheckedFactsSourceRejected>().failures) {
      ZC_EXPECT(false, "unexpected checker diagnostic",
                static_cast<unsigned>(failure.diagnostic.diagnosticId()));
    }
  }
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  auto candidate = zc::mv(result).get<checked::CheckedFactsCandidate>();
  zc::Vector<identity::DefId> importedDefinitions;
  for (const auto& module : imported.modules()) {
    for (const auto& definition : module.lookupDefinitions()) {
      importedDefinitions.add(definition.definition);
    }
    for (const auto& definition : module.supportDefinitions()) {
      importedDefinitions.add(definition.definition);
    }
  }
  zc::Vector<identity::ImplId> coherentImpls;
  for (const auto& implementation : coherenceView.implHeads()) {
    coherentImpls.add(implementation.impl);
  }
  const auto& parsed = bound.parsedModule();
  const checked::CheckedFactsVerificationInput verificationInput{
      context,
      fingerprint,
      bound.module(),
      parsed.source(),
      parsed.contentDigest(),
      parsed.receipt(),
      signatureFacts.revision(),
      imported.revision(),
      coherenceView.revision(),
      options,
      requirements.nodeRequirements(),
      requirements.definitionRequirements(),
      requirements.captureRequirements(),
      importedDefinitions.asPtr(),
      coherentImpls.asPtr(),
      candidate.sourceFailures.asPtr(),
      bound.definitions().ownerLocalBindings(),
      bound.definitions().anonymousEntities(),
      identities,
      types};
  auto verified = checked::CheckedFactsVerifier::verify(zc::mv(candidate), verificationInput);
  ZC_REQUIRE(verified.is<checked::VerifiedCheckedFacts>());
  return zc::mv(verified).get<checked::VerifiedCheckedFacts>();
}

const type::semantic::TypeData& typeData(const type::SemanticTypeStore& store,
                                         identity::SemanticTypeId id) {
  auto result = store.get(id);
  ZC_REQUIRE(result.is<type::SemanticTypeLookup>());
  return result.get<type::SemanticTypeLookup>().data();
}

const checked::WitnessEntry& expectErasure(const checked::VerifiedCheckedFacts& facts,
                                           const type::SemanticTypeStore& types,
                                           const checked::CoercionAdjustment& adjustment) {
  ZC_REQUIRE(adjustment.steps.size() == 1);
  const auto& step = adjustment.steps[0].variant();
  ZC_REQUIRE(step.is<checked::DynEraseStep>());
  const auto& erase = step.get<checked::DynEraseStep>();
  const auto& destination = typeData(types, adjustment.destination).get<ExistentialTypeData>();
  ZC_EXPECT(erase.interface.interface == destination.principal.definition);
  ZC_EXPECT(erase.interface.arguments.asPtr() == destination.principal.arguments.asPtr());
  const auto witness = facts.witnessStore().lookup(erase.witnesses);
  const auto& entries = ZC_REQUIRE_NONNULL(witness).value.entries;
  zc::Maybe<const checked::WitnessEntry&> selected;
  for (const auto& entry : entries) {
    if (entry.subject == adjustment.source && entry.impl == erase.impl &&
        entry.interface.interface == erase.interface.interface &&
        entry.interface.arguments.asPtr() == erase.interface.arguments.asPtr()) {
      ZC_REQUIRE(selected == zc::none);
      selected = entry;
    }
  }
  const auto& entry = ZC_REQUIRE_NONNULL(selected);
  ZC_REQUIRE(entry.associatedBindings.size() == destination.associatedBindings.size());
  for (size_t index = 0; index < entry.associatedBindings.size(); ++index) {
    ZC_EXPECT(entry.associatedBindings[index].associated ==
              destination.associatedBindings[index].associated);
    ZC_EXPECT(entry.associatedBindings[index].type == destination.associatedBindings[index].type);
  }
  return entry;
}

class ErasureSession final {
public:
  explicit ErasureSession(zc::StringPtr program, zc::StringPtr child = {}) {
    auto registry = fixture::targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        fixture::compilationRequest(registry), fixture::verifiedTargetSelection(registry),
        fixture::verifiedTargetSelection(registry),
        fixture::resolution(session.getPackageResolutionMemoryResource(), program),
        fixture::resolvedSnapshots(program, child));
    ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
  }

  void expectRejected(DiagID code, size_t count = 1, zc::StringPtr constraint = {}) {
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
    ZC_EXPECT(session.getIncidents().empty());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
    ZC_REQUIRE(session.finalizeDiagnostics());
    const auto diagnostics =
        ZC_REQUIRE_NONNULL(session.getDiagnostics()).authoritative().diagnostics();
    for (const auto& diagnostic : diagnostics) {
      ZC_EXPECT(diagnostic.code() == code, static_cast<unsigned>(diagnostic.code()),
                diagnostic.arguments());
    }
    ZC_REQUIRE(diagnostics.size() == count);
    for (const auto& diagnostic : diagnostics) {
      if (constraint.size() == 0) continue;
      const auto arguments = diagnostic.arguments();
      ZC_REQUIRE(arguments.size() == 2);
      ZC_EXPECT(arguments[0] == "app::Sprite"_zc);
      ZC_EXPECT(arguments[1] == constraint);
    }
  }

  void expectAccepted() {
    ZC_REQUIRE(session.checkSources());
    ZC_EXPECT(!session.hasDiagnosticErrors());
    ZC_EXPECT(session.getIncidents().empty());
    ZC_EXPECT(session.getVerifiedExecutableMirModules().size() == 1);
  }

  void expectNativeErasure() {
    expectAccepted();
    const auto modules = session.getVerifiedHirModules();
    ZC_REQUIRE(modules.size() == 1);
    ZC_EXPECT(modules[0].receiverCalls().size() == 1);
    const auto leases = session.getCheckedEvidenceLeases();
    ZC_REQUIRE(leases.size() == 1);
    const auto repository = session.getCheckedFactsRepository();
    const auto facts = ZC_REQUIRE_NONNULL(repository).lookup(leases[0]);
    const auto& checked = ZC_REQUIRE_NONNULL(facts);
    ZC_REQUIRE(checked.coercions().size() == 1);
    const auto& adjustment = checked.coercions().entries()[0].value;
    ZC_EXPECT(adjustment.site == CoercionSite::AnnotatedInitializer);
    auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
    ZC_EXPECT(expectErasure(checked, types, adjustment).interface.arguments.empty());
  }

private:
  identity::SemanticContextFactory factory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session{factory, languageOptions, compilerOptions};
};

constexpr auto kExtendedErasure = R"zom(class RecoveryOwner {}
interface Convert<T> { fn convert(this, input: T) -> T; }
interface Map<T> { type Out; fn visit(this, input: T) -> i32; }
struct Sprite { value: i32, }
impl Convert<i32> for Sprite {}
impl Convert<bool> for Sprite {}
impl Map<i32> for Sprite { type Out = bool; }
alias BoundMap = dyn Map<i32><Out = bool>;
struct Holder { item: dyn Convert<i32> + Send, }
fn initialize(sprite: Sprite) -> i32 {
    let converted: dyn Convert<i32> = sprite;
    return 1;
}
fn mark(sprite: Sprite) -> i32 {
    let converted: dyn Convert<i32> + Send + Sync = sprite;
    return 1;
}
fn bind_associated(sprite: Sprite) -> i32 {
    let mapped: BoundMap = sprite;
    return 1;
}
fn take(value: dyn Convert<i32> + Send) -> i32 { return 1; }
fn argument(sprite: Sprite) -> i32 { return take(sprite); }
fn returned(sprite: Sprite) -> dyn Convert<i32> + Send { return sprite; }
fn aggregate(sprite: Sprite) -> Holder { return Holder { item: sprite }; }
fn replace(first: Sprite, sprite: Sprite) -> i32 {
    mut converted: dyn Convert<i32> + Send = first;
    converted = sprite;
    return 1;
}
)zom"_zc;

ZC_TEST("Dyn erasure verifies generic arguments, association bindings and all five sites") {
  fixture::CheckerAuthoritySession session(kExtendedErasure);
  const auto facts = verifyLocalErasureFacts(session);
  const auto& types = session.semanticTypes();
  size_t initializers = 0;
  size_t returns = 0;
  size_t assignments = 0;
  size_t associated = 0;
  size_t multipleMarkers = 0;
  for (const auto& entry : facts.coercions().entries()) {
    const auto& adjustment = entry.value;
    switch (adjustment.site) {
      case CoercionSite::AnnotatedInitializer:
        ++initializers;
        break;
      case CoercionSite::Return:
        ++returns;
        break;
      case CoercionSite::AssignmentRhs:
        ++assignments;
        break;
      default:
        ZC_FAIL_REQUIRE("unexpected dyn erasure site");
    }
    const auto& witness = expectErasure(facts, types, adjustment);
    ZC_REQUIRE(witness.interface.arguments.size() == 1);
    const auto& argument = typeData(types, witness.interface.arguments[0]);
    ZC_EXPECT(argument.get<PrimitiveTypeData>().kind == PrimitiveKind::I32);
    if (witness.associatedBindings.size() == 1) {
      ++associated;
      const auto& binding = typeData(types, witness.associatedBindings[0].type);
      ZC_EXPECT(binding.get<PrimitiveTypeData>().kind == PrimitiveKind::Bool);
    }
    const auto& target = typeData(types, adjustment.destination).get<ExistentialTypeData>();
    if (target.markers.size() == 2) ++multipleMarkers;
  }
  ZC_EXPECT(initializers == 4);
  ZC_EXPECT(returns == 1);
  ZC_EXPECT(assignments == 1);
  ZC_EXPECT(associated == 1);
  ZC_EXPECT(multipleMarkers == 1);

  const auto calls = facts.calls().entries();
  ZC_REQUIRE(calls.size() == 1);
  const auto& arguments = calls[0].value.invocation.arguments;
  ZC_REQUIRE(arguments.size() == 1);
  const auto& adjustment = ZC_REQUIRE_NONNULL(arguments[0].adjustment);
  ZC_EXPECT(adjustment.site == CoercionSite::Argument);
  ZC_EXPECT(adjustment.source == arguments[0].sourceType);
  ZC_EXPECT(adjustment.destination == arguments[0].parameterType);
  const auto& witness = expectErasure(facts, types, adjustment);
  ZC_REQUIRE(witness.interface.arguments.size() == 1);
  ZC_EXPECT(typeData(types, witness.interface.arguments[0]).get<PrimitiveTypeData>().kind ==
            PrimitiveKind::I32);

  const auto aggregates = facts.aggregates().entries();
  ZC_REQUIRE(aggregates.size() == 1);
  const auto& elements = aggregates[0].value.elements;
  ZC_REQUIRE(elements.size() == 1);
  const auto& fieldAdjustment = ZC_REQUIRE_NONNULL(elements[0].adjustment);
  ZC_EXPECT(fieldAdjustment.site == CoercionSite::AggregateField);
  ZC_EXPECT(fieldAdjustment.source == elements[0].sourceType);
  ZC_EXPECT(fieldAdjustment.destination == elements[0].destinationType);
  const auto& fieldWitness = expectErasure(facts, types, fieldAdjustment);
  ZC_EXPECT(fieldWitness.interface.arguments.asPtr() == witness.interface.arguments.asPtr());
}

ZC_TEST("Dyn erasure verifies annotated literal and direct-call initializers") {
  constexpr auto program = R"zom(class RecoveryOwner {}
interface Convert<T> { fn convert(this, input: T) -> T; }
struct Sprite { value: i32, }
impl Convert<i32> for i32 {}
impl Convert<i32> for Sprite {}
fn make_sprite() -> Sprite { return Sprite { value: 1 }; }
fn erase_initializers() -> i32 {
    let number: dyn Convert<i32> = 42;
    let sprite: dyn Convert<i32> = make_sprite();
    return 1;
}
)zom"_zc;
  fixture::CheckerAuthoritySession session(program);
  const auto facts = verifyLocalErasureFacts(session);
  const auto calls = facts.calls().entries();
  ZC_REQUIRE(calls.size() == 1);
  const auto& invocation = calls[0].value.invocation;
  ZC_EXPECT(invocation.selected.variant().is<checked::DirectCallable>());

  const auto coercions = facts.coercions().entries();
  ZC_REQUIRE(coercions.size() == 2);
  const auto& types = session.semanticTypes();
  const auto callAdjustment = facts.coercions().entryFor(calls[0].key);
  ZC_REQUIRE(callAdjustment != zc::none);
  for (const auto& entry : coercions) {
    const auto& adjustment = entry.value;
    ZC_EXPECT(adjustment.site == CoercionSite::AnnotatedInitializer);
    const auto& witness = expectErasure(facts, types, adjustment);
    ZC_REQUIRE(witness.interface.arguments.size() == 1);
    const auto argument = witness.interface.arguments[0];
    ZC_EXPECT(typeData(types, argument).get<PrimitiveTypeData>().kind == PrimitiveKind::I32);
    const auto& concrete = typeData(types, adjustment.source);
    if (entry.key == calls[0].key) {
      ZC_EXPECT(adjustment.source == invocation.resultType);
      ZC_EXPECT(concrete.is<type::semantic::NominalTypeData>());
    } else {
      ZC_EXPECT(facts.literals().entryFor(entry.key) != zc::none);
      ZC_EXPECT(concrete.get<PrimitiveTypeData>().kind == PrimitiveKind::I32);
    }
  }
  ErasureSession(program).expectRejected(DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("A reassigned existential receiver keeps dynamic method selection") {
  fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
interface Drawable { fn draw(this) -> i32; }
struct First { value: i32, }
struct Second { value: i32, }
impl Drawable for First { fn draw(this) -> i32 { return 1; } }
impl Drawable for Second { fn draw(this) -> i32 { return 2; } }
fn redraw(first: First, second: Second) -> i32 {
    mut drawn: dyn Drawable = first;
    drawn = second;
    return drawn.draw();
}
)zom"_zc);
  const auto facts = verifyLocalErasureFacts(session);
  const auto coercions = facts.coercions().entries();
  ZC_REQUIRE(coercions.size() == 2);
  const auto& initial = coercions[0].value;
  const auto& assignment = coercions[1].value;
  ZC_EXPECT(initial.site == CoercionSite::AnnotatedInitializer);
  ZC_EXPECT(assignment.site == CoercionSite::AssignmentRhs);
  ZC_EXPECT(initial.source != assignment.source);
  const auto& types = session.semanticTypes();
  const auto& first = expectErasure(facts, types, initial);
  const auto& second = expectErasure(facts, types, assignment);
  ZC_EXPECT(first.impl != second.impl);
  ZC_EXPECT(first.interface.interface == second.interface.interface);

  const auto calls = facts.calls().entries();
  ZC_REQUIRE(calls.size() == 1);
  const auto& invocation = calls[0].value.invocation;
  const auto& selected = invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::DynMethodCallable>());
  ZC_EXPECT(selected.get<checked::DynMethodCallable>().interface == first.interface.interface);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(invocation.receiver).sourceType == assignment.destination);
}

ZC_TEST("Dyn erasure accepts a local closed generic principal at supported coercion sites") {
  constexpr auto declarations = R"zom(interface Convert<T> { fn convert(this, input: T) -> T; }
struct Sprite { value: i32, }
impl Convert<i32> for Sprite {}
)zom"_zc;
  constexpr zc::StringPtr bodies[]{
      R"zom(fn erase(sprite: Sprite) -> i32 {
    let converted: dyn Convert<i32> = sprite;
    return 1;
}
)zom"_zc,
      R"zom(fn erase(sprite: Sprite) -> i32 {
    let converted: dyn Convert<i32> + Send = sprite;
    return 1;
}
)zom"_zc,
      R"zom(fn take(value: dyn Convert<i32> + Send) -> i32 { return 1; }
fn erase(sprite: Sprite) -> i32 { return take(sprite); }
)zom"_zc,
      R"zom(fn erase(sprite: Sprite) -> dyn Convert<i32> + Send { return sprite; }
)zom"_zc,
      R"zom(fn erase(first: Sprite, sprite: Sprite) -> i32 {
    mut drawn: dyn Convert<i32> + Send = first;
    drawn = sprite;
    return 1;
}
)zom"_zc,
  };
  for (const auto body : bodies) { ErasureSession(zc::str(declarations, body)).expectAccepted(); }
}

ZC_TEST("Dyn erasure rejects local shapes without a supported native source carrier") {
  constexpr auto declarations = R"zom(interface Convert<T> { fn convert(this, input: T) -> T; }
struct Sprite { value: i32, }
impl Convert<i32> for Sprite {}
)zom"_zc;
  constexpr zc::StringPtr bodies[]{
      R"zom(struct Holder { item: dyn Convert<i32> + Send, }
fn erase(sprite: Sprite) -> Holder { return Holder { item: sprite }; }
)zom"_zc,
      R"zom(struct Holder { item: dyn Convert<i32> + Send, }
fn erase(value: i32) -> Holder { return Holder { item: Sprite { value: value } }; }
)zom"_zc,
      R"zom(fn erase(value: i32) -> i32 {
    let source = Sprite { value: value };
    let erased: dyn Convert<i32> + Send = source;
    return 1;
}
)zom"_zc,
  };
  for (const auto body : bodies) {
    ErasureSession(zc::str(declarations, body))
        .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
  }
}

ZC_TEST("Dyn erasure requires an exact local impl for an instantiated behavior ancestor") {
  ErasureSession(R"zom(interface Base<T> { fn read(this) -> i32; }
interface Child : Base<i32> { fn child(this) -> i32; }
struct Sprite { tag: i32, }
impl Base<i64> for Sprite {}
impl Child for Sprite {}
fn erase(sprite: Sprite) -> i32 {
    let erased: dyn Child = sprite;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Dyn erasure admits a local principal with an inherited marker") {
  ErasureSession(R"zom(interface Flag {}
interface Value : Flag { fn read(this) -> i32; }
struct Sprite { tag: i32, }
unsafe impl Flag for Sprite;
impl Value for Sprite { fn read(this) -> i32 { return 41; } }
fn dispatch(value: dyn Value) -> i32 { return value.read(); }
fn entry() -> i32 {
    let erased: dyn Value = Sprite { tag: 0 };
    return dispatch(erased);
}
)zom"_zc)
      .expectNativeErasure();
}

ZC_TEST("Dyn erasure rejects a second behavior as a source marker bound without incidents") {
  ErasureSession(R"zom(interface First { fn first(this) -> i32; }
interface Second { fn second(this) -> i32; }
fn erase(value: dyn First + Second) -> i32 { return 0; }
)zom"_zc)
      .expectRejected(DiagID::DynMarkerNotMarkerInterface);
}

ZC_TEST("Dyn erasure of a computed initializer stays on the capability diagnostic") {
  ErasureSession(R"zom(interface I { fn read(this) -> i32; }
struct S { tag: i32, }
impl I for S { fn read(this) -> i32 { return 42; } }
fn dispatch(value: dyn I + Send) -> i32 { return value.read(); }
fn make() -> S { return S { tag: 0 }; }
fn entry() -> i32 { let value: dyn I + Send = make(); return dispatch(value); }
)zom"_zc)
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Struct literal reassignment requires a plain mutable existential local") {
  constexpr auto declarations = R"zom(interface Drawable { fn draw(this); }
struct Circle { tag: i32, }
impl Drawable for Circle {}
)zom"_zc;
  ErasureSession(zc::str(declarations, R"zom(
struct Holder { mut item: dyn Drawable, }
fn update(holder: Holder) -> i32 {
  mut value = holder;
  value.item = Circle { tag: 4 };
  return 0;
}
)zom"_zc))
      .expectRejected(DiagID::ExpressionStatementSemanticsUnavailable);
  ErasureSession(zc::str(declarations, R"zom(
fn update(first: Circle) -> i32 {
  mut value: dyn Drawable = first;
  value += Circle { tag: 4 };
  return 0;
}
)zom"_zc))
      .expectRejected(DiagID::ExpressionStatementSemanticsUnavailable);
  ErasureSession(zc::str(declarations, R"zom(
fn update(first: Circle) -> i32 {
  mut value = first;
  value = Circle { tag: 4 };
  return 0;
}
)zom"_zc))
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Dead extended dyn erasure diagnoses division and scoped initialization") {
  constexpr auto declarations = R"zom(interface I { fn read(this) -> i32; }
impl I for i32 { fn read(this) -> i32 { return 42; } }
)zom"_zc;
  constexpr zc::StringPtr bodies[]{
      R"zom(fn entry(divisor: i32) -> i32 {
    let source = 42 / divisor;
    let erased: dyn I + Send = source;
    return 1;
}
)zom"_zc,
      R"zom(fn entry() -> i32 {
    let source = scope { let x = 42; x };
    let erased: dyn I + Send = source;
    return 1;
}
)zom"_zc,
  };
  for (const auto body : bodies) {
    ErasureSession(zc::str(declarations, body))
        .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
  }
}

ZC_TEST("Dyn erasure proves an inherited marker and reports an unsatisfied inherited marker") {
  fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
interface Drawable : Send { fn draw(this) -> i32; }
struct Sprite { value: i32, }
impl Drawable for Sprite {}
fn erase(sprite: Sprite) -> i32 {
    let drawn: dyn Drawable = sprite;
    return 1;
}
)zom"_zc);
  const auto facts = verifyLocalErasureFacts(session);
  ZC_REQUIRE(facts.coercions().size() == 1);
  const auto& adjustment = facts.coercions().entries()[0].value;
  ZC_EXPECT(expectErasure(facts, session.semanticTypes(), adjustment).interface.arguments.empty());

  ErasureSession(R"zom(interface Drawable : Send { fn draw(this) -> i32; }
struct Sprite { pointer: *mut i32, }
impl Drawable for Sprite {}
fn erase(sprite: Sprite) -> i32 {
    let drawn: dyn Drawable = sprite;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::CheckerTraitNotImplemented, 1, "core::marker::Send"_zc);
}

ZC_TEST("Dyn erasure diagnoses missing and explicitly negative marker proofs") {
  ErasureSession(R"zom(interface Drawable { fn draw(this) -> i32; }
struct Sprite { pointer: *mut i32, }
impl Drawable for Sprite {}
fn erase(sprite: Sprite) -> i32 {
    let drawn: dyn Drawable + Send = sprite;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::CheckerTraitNotImplemented, 1, "core::marker::Send"_zc);
  ErasureSession(R"zom(import core::marker::{Send};
interface Drawable { fn draw(this) -> i32; }
struct Sprite { value: i32, }
impl Drawable for Sprite {}
impl !Send for Sprite;
fn erase(sprite: Sprite) -> i32 {
    let drawn: dyn Drawable + Send = sprite;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::CheckerTraitNotImplemented, 1, "core::marker::Send"_zc);
}

ZC_TEST("Dyn erasure verifies local and imported impls of an authorized imported interface") {
  constexpr auto child = R"zom(module child;
export interface Drawable { fn draw(this) -> i32; }
export struct Sprite { value: i32, }
impl Drawable for Sprite {}
)zom"_zc;
  ErasureSession(R"zom(import app::child as lib;
struct Local { value: i32, }
impl lib::Drawable for Local {}
fn erase(sprite: Local) -> i32 {
    let drawn: dyn lib::Drawable = sprite;
    return 1;
}
)zom"_zc,
                 child)
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
  ErasureSession(R"zom(import app::child as lib;
fn erase(sprite: lib::Sprite) -> i32 {
    let drawn: dyn lib::Drawable = sprite;
    return 1;
}
)zom"_zc,
                 child)
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
  ErasureSession(R"zom(import app::child as lib;
struct Local { value: i32, }
impl lib::Drawable for Local {}
fn erase(sprite: Local) -> dyn lib::Drawable { return sprite; }
)zom"_zc,
                 child)
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
  ErasureSession(R"zom(import app::child as lib;
fn erase(current: dyn lib::Drawable, next: lib::Sprite) -> i32 {
    mut drawn: dyn lib::Drawable = current;
    drawn = next;
    return 1;
}
)zom"_zc,
                 child)
      .expectRejected(DiagID::FunctionBodySemanticsUnavailable);
}

ZC_TEST("Dyn erasure does not select an impl from an unimported module") {
  ErasureSession(R"zom(export interface Drawable { fn draw(this) -> i32; }
export struct Sprite { value: i32, }
fn erase(sprite: Sprite) -> i32 {
    let drawn: dyn Drawable = sprite;
    return 1;
}
)zom"_zc,
                 R"zom(module child;
import app::{Drawable, Sprite};
impl Drawable for Sprite {}
)zom"_zc)
      .expectRejected(DiagID::CheckerTraitNotImplemented, 1, "app::Drawable"_zc);
}

ZC_TEST("Dyn erasure requires the exact principal arguments and associated bindings") {
  ErasureSession(R"zom(interface Map<T> { type Out; fn visit(this, input: T) -> i32; }
struct Sprite { value: i32, }
impl Map<i32> for Sprite { type Out = bool; }
impl Map<bool> for Sprite { type Out = i32; }
alias WrongMap = dyn Map<i32><Out = i32>;
fn erase(sprite: Sprite) -> i32 {
    let mapped: WrongMap = sprite;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::CheckerTraitNotImplemented, 1, "app::Map"_zc);
}

ZC_TEST("Dyn erasure preserves the generic concrete and generic impl diagnostic") {
  ErasureSession(R"zom(interface Convert<T> { fn convert(this, input: T) -> T; }
struct Box<T> { value: T, }
impl<T> Convert<i32> for Box<T> {}
fn erase(box: Box<i32>) -> i32 {
    let drawn: dyn Convert<i32> = box;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::GenericConcreteDynErasureUnsupported);
  ErasureSession(R"zom(interface Convert<T> { fn convert(this, input: T) -> T; }
struct Sprite { value: i32, }
impl<T> Convert<T> for Sprite {}
fn erase(sprite: Sprite) -> i32 {
    let drawn: dyn Convert<i32> = sprite;
    return 1;
}
)zom"_zc)
      .expectRejected(DiagID::GenericConcreteDynErasureUnsupported);
}

ZC_TEST("Dyn erasure keeps the bare local path through executable MIR") {
  ErasureSession(R"zom(interface Animal { fn speak(this) -> i32; }
struct Dog { tag: i32, }
impl Animal for Dog { fn speak(this) -> i32 { return 41; } }
fn call_speak(animal: dyn Animal) -> i32 { return animal.speak(); }
fn entry() -> i32 {
    let animal: dyn Animal = Dog { tag: 0 };
    return call_speak(animal);
}
)zom"_zc)
      .expectNativeErasure();
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
