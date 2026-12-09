// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/facts/dispatch-facts.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

namespace fixture = tests::checker_fixture;
using diagnostics::DiagID;
using type::semantic::ExistentialTypeData;
using type::semantic::FunctionTypeData;
using type::semantic::PrimitiveKind;
using type::semantic::PrimitiveTypeData;
using type::semantic::ReferenceTypeData;

enum class DynFactMutation { None, DeclaringInterface, ReceiverBorrow };

// Verify the checked and dispatch facts before lowering the module to HIR.
class LocalDynDispatch final {
public:
  explicit LocalDynDispatch(zc::StringPtr program, DynFactMutation mutation = DynFactMutation::None)
      : source(program), session(program), repository(session.semanticContext()) {
    const auto& identities = session.identityAuthority();
    const auto& bound = session.boundModule();
    auto& types = session.semanticTypes();
    const auto context = session.semanticContext();
    const auto& fingerprint = identities.fingerprint();

    zc::Vector<ownership::AdmittedBoundModule> modules(identities.modules().size());
    zc::Vector<signature::MarkerShapeModuleInput> shapeInputs(identities.modules().size());
    for (const auto& module : identities.modules()) {
      auto admission = ownership::SurfaceAdmissionBuilder::admit(module.retain());
      ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
      modules.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
      shapeInputs.add(signature::MarkerShapeModuleInput{modules.back()});
    }
    auto shapes = signature::MarkerShapeInventoryBuilder::build(
        context, fingerprint, bound.module(), shapeInputs.asPtr(), identities);
    ZC_REQUIRE(shapes.is<signature::VerifiedMarkerShapeInventory>());
    const auto& shapeInventory = shapes.get<signature::VerifiedMarkerShapeInventory>();
    auto policyResult = signature::MarkerPolicyRegistryBuilder::build(
        bound.module(), signature::MarkerPolicyConfiguration::explicitOnly(), shapeInventory, {},
        identities);
    ZC_REQUIRE(policyResult.is<signature::VerifiedMarkerPolicyRegistry>());
    const auto& policies = policyResult.get<signature::VerifiedMarkerPolicyRegistry>();

    zc::Vector<interface::VerifiedModuleInterface> interfaces(modules.size());
    zc::Maybe<signature::VerifiedSignatureFacts> localSignatures;
    zc::Maybe<cross_module::ImportedSignatureView> localImports;
    for (size_t index = 0; index < modules.size(); ++index) {
      const auto& module = modules[index];
      const auto moduleId = identities.modules()[index].module();
      auto signatures = signature::SignatureFactsBuilder::build(
          {module, types, shapeInventory, policies, identities});
      ZC_REQUIRE(signatures.is<signature::VerifiedSignatureFacts>());
      auto& signatureFacts = signatures.get<signature::VerifiedSignatureFacts>();
      zc::Vector<interface::VerifiedInterfaceSource> dependencies(interfaces.size());
      for (const auto& dependency : interfaces) {
        dependencies.add(interface::VerifiedInterfaceSource{dependency});
      }
      auto imports = interface::ImportedSignatureViewProjector::build(module, dependencies.asPtr(),
                                                                      types, identities);
      const auto& imported = ZC_REQUIRE_NONNULL(imports);
      auto borrow = borrow::BorrowInterfaceBuilder::build({context,
                                                           fingerprint,
                                                           moduleId,
                                                           signatureFacts.revision(),
                                                           imported.revision(),
                                                           signatureFacts.signatures(),
                                                           {},
                                                           identities,
                                                           types});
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
    auto standardMarkers = driver::core_library_test::standardMarkerAuthority(identities, context,
                                                                              fingerprint.clone());
    const auto& signatureFacts = ZC_REQUIRE_NONNULL(localSignatures);
    const auto& imported = ZC_REQUIRE_NONNULL(localImports);
    auto requirementsResult = BodyFactRequirementInventoryBuilder::build(
        {bound, identities, types, &signatureFacts, &imported});
    ZC_REQUIRE(requirementsResult.is<VerifiedBodyFactRequirementInventory>());
    const auto& requirements = requirementsResult.get<VerifiedBodyFactRequirementInventory>();
    const auto crate = identities.crate(bound.crate());
    const auto options = ZC_REQUIRE_NONNULL(crate).key().semanticOptions();
    const BodyCheckingInput bodyInput{
        bound.retain(), identities, policies,      ZC_REQUIRE_NONNULL(standardMarkers),
        signatureFacts, imported,   coherenceView, types,
        requirements,   options};
    auto result = BodyChecker().check(bodyInput, session.brands());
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
        {},
        candidate.sourceFailures.asPtr(),
        bound.definitions().ownerLocalBindings(),
        bound.definitions().anonymousEntities(),
        identities,
        types};
    if (mutation != DynFactMutation::None) {
      replaceCall(candidate, mutation);
      ZC_REQUIRE(
          checked::CheckedFactsCanonicalCodec::writeCanonicalRecords(candidate, verificationInput));
    }
    auto verified = checked::CheckedFactsVerifier::verify(zc::mv(candidate), verificationInput);
    if (mutation != DynFactMutation::None) {
      ZC_EXPECT(verified.is<checked::CheckedFactsInvariantRejected>());
      return;
    }
    ZC_REQUIRE(verified.is<checked::VerifiedCheckedFacts>());
    auto adopted = repository.adopt(zc::mv(verified).get<checked::VerifiedCheckedFacts>());
    ZC_REQUIRE(adopted.is<checked::CheckedEvidenceLease>());
    lease = zc::mv(adopted).get<checked::CheckedEvidenceLease>();
    const auto& checkedFacts = facts();

    auto inventoryResult = dispatch::DispatchSiteInventoryBuilder::build(bound, requirements);
    ZC_REQUIRE(inventoryResult.is<dispatch::VerifiedDispatchSiteInventory>());
    const auto& inventory = inventoryResult.get<dispatch::VerifiedDispatchSiteInventory>();
    const auto& checkedLease = ZC_REQUIRE_NONNULL(lease);
    auto dispatchResult = dispatch::DispatchFactsBuilder::build(
        inventory, fingerprint, checkedLease, checkedFacts, identities, types);
    ZC_REQUIRE(dispatchResult.is<dispatch::DispatchFactsCandidate>());
    auto dispatchVerification = dispatch::DispatchFactsVerifier::verify(
        zc::mv(dispatchResult).get<dispatch::DispatchFactsCandidate>(),
        {fingerprint, bound.module(), parsed.source(), inventory.requirements(),
         inventory.nodeProjections(), checkedLease, checkedFacts, identities, types});
    ZC_REQUIRE(dispatchVerification.is<dispatch::VerifiedDispatchFacts>());
    dispatchFacts = zc::mv(dispatchVerification).get<dispatch::VerifiedDispatchFacts>();
  }

  void expectCount(size_t count) const {
    ZC_EXPECT(facts().calls().size() == count);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(dispatchFacts).facts().size() == count);
  }

  const ExistentialTypeData& expectCall(
      zc::StringPtr expression, zc::StringPtr principal, zc::StringPtr declaringInterface,
      zc::StringPtr method, size_t arity = 0, PrimitiveKind valueKind = PrimitiveKind::I32,
      checked::ReceiverMode mode = checked::ReceiverMode::Shared) const {
    const auto& checkedFacts = facts();
    for (const auto& entry : checkedFacts.calls().entries()) {
      const auto& call = entry.value;
      if (source.slice(call.sourceSpan.byteStart(), call.sourceSpan.byteEnd()) !=
          expression.asArray()) {
        continue;
      }
      const auto& invocation = call.invocation;
      const auto& selection = invocation.selected.variant();
      ZC_REQUIRE(selection.is<checked::DynMethodCallable>(), expression);
      const auto& selected = selection.get<checked::DynMethodCallable>();
      ZC_EXPECT(definitionName(selected.interface) == declaringInterface, expression);
      ZC_EXPECT(definitionName(selected.method) == method, expression);
      ZC_EXPECT(call.node == entry.key);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(checkedFacts.nodeTypes().entryFor(call.node)).value ==
                invocation.resultType);
      ZC_EXPECT(invocation.resultType == invocation.successType);
      expectPrimitive(invocation.resultType, valueKind);

      const auto& callee = typeData(invocation.calleeType).get<FunctionTypeData>();
      ZC_EXPECT(callee.success == invocation.successType);
      ZC_REQUIRE(invocation.arguments.size() == arity);
      ZC_REQUIRE(callee.parameters.size() == arity);
      for (size_t index = 0; index < arity; ++index) {
        const auto& argument = invocation.arguments[index];
        expectPrimitive(argument.parameterType, valueKind);
        ZC_EXPECT(argument.sourceType == argument.parameterType);
        ZC_EXPECT(callee.parameters[index] == argument.parameterType);
      }

      ZC_EXPECT(invocation.receiverMode == mode);
      const auto& receiver = ZC_REQUIRE_NONNULL(invocation.receiver);
      const auto& adjustment = ZC_REQUIRE_NONNULL(invocation.receiverAdjustment);
      ZC_EXPECT(adjustment.source == receiver.sourceType);
      ZC_EXPECT(adjustment.destination == receiver.parameterType);
      ZC_REQUIRE(adjustment.steps.size() == 1);
      const bool mutableReceiver = mode == checked::ReceiverMode::Mutable;
      const auto borrowStep = mutableReceiver ? checked::ReceiverAdjustmentStep::BorrowMutable
                                              : checked::ReceiverAdjustmentStep::BorrowShared;
      ZC_EXPECT(adjustment.steps[0] == borrowStep);
      const auto& reference = typeData(receiver.parameterType).get<ReferenceTypeData>();
      ZC_EXPECT(reference.referent == receiver.sourceType);
      ZC_EXPECT(reference.mutability == (mutableReceiver ? type::semantic::Mutability::Mutable
                                                         : type::semantic::Mutability::Const));
      const auto& existential = typeData(receiver.sourceType).get<ExistentialTypeData>();
      ZC_EXPECT(definitionName(existential.principal.definition) == principal);

      const auto& dispatch = expectDispatch(call.sourceSpan, selected);
      ZC_EXPECT(dispatch.resultType == invocation.resultType);
      ZC_EXPECT(dispatch.arguments.size() == arity);
      const auto& dispatchReceiver = ZC_REQUIRE_NONNULL(dispatch.receiver);
      ZC_EXPECT(dispatchReceiver.value.sourceType == receiver.sourceType);
      ZC_EXPECT(dispatchReceiver.passing == mode);
      return existential;
    }
    ZC_FAIL_REQUIRE("missing verified dyn method call", expression);
  }

  void expectPrimitive(identity::SemanticTypeId id, PrimitiveKind expected) const {
    const auto& data = typeData(id);
    ZC_REQUIRE(data.is<PrimitiveTypeData>());
    ZC_EXPECT(data.get<PrimitiveTypeData>().kind == expected);
  }

  zc::StringPtr definitionName(identity::DefId id) const {
    const auto definition = session.identityAuthority().definition(id);
    return ZC_REQUIRE_NONNULL(definition).record().name();
  }

private:
  void replaceCall(checked::CheckedFactsCandidate& candidate, DynFactMutation mutation) const {
    const auto entries = candidate.calls.entries();
    ZC_REQUIRE(entries.size() == 1);
    const auto& call = entries[0].value;
    const auto& invocation = call.invocation;
    auto target = invocation.selected.variant().get<checked::DynMethodCallable>();
    const auto& receiver = ZC_REQUIRE_NONNULL(invocation.receiver);
    const auto& adjustment = ZC_REQUIRE_NONNULL(invocation.receiverAdjustment);
    ZC_REQUIRE(invocation.arguments.size() == 0);
    ZC_REQUIRE(invocation.receiverMode == checked::ReceiverMode::Shared);
    ZC_REQUIRE(adjustment.steps.size() == 1);
    ZC_REQUIRE(adjustment.steps[0] == checked::ReceiverAdjustmentStep::BorrowShared);
    auto step = adjustment.steps[0];
    if (mutation == DynFactMutation::DeclaringInterface) {
      const auto& existential = typeData(receiver.sourceType).get<ExistentialTypeData>();
      ZC_REQUIRE(target.interface != existential.principal.definition);
      target.interface = existential.principal.definition;
    } else {
      step = checked::ReceiverAdjustmentStep::BorrowMutable;
    }
    zc::Vector<checked::ReceiverAdjustmentStep> steps;
    steps.add(step);
    checked::CheckedCallEnvelope changed{
        checked::SelectedCallable(target),
        invocation.calleeType,
        checked::CheckedArgumentFact{receiver.sourceNode, receiver.sourceType,
                                     receiver.parameterType, zc::none},
        invocation.receiverMode,
        checked::ReceiverAdjustment{adjustment.source, adjustment.destination, zc::mv(steps),
                                    adjustment.sourceSpan.clone()},
        {},
        invocation.successType,
        invocation.resultType,
        invocation.substitutions,
        invocation.witnesses,
        invocation.raises};
    zc::Vector<checked::CallFactMap::Entry> changedEntries;
    changedEntries.add(checked::CallFactMap::Entry{
        entries[0].key,
        checked::TypedCallFact{call.node, zc::mv(changed), call.sourceSpan.clone()},
        {}});
    candidate.calls = checked::CallFactMap::fromEntries(zc::mv(changedEntries));
  }

  const checked::VerifiedCheckedFacts& facts() const {
    return ZC_REQUIRE_NONNULL(repository.lookup(ZC_REQUIRE_NONNULL(lease)));
  }

  const type::semantic::TypeData& typeData(identity::SemanticTypeId id) const {
    const auto result = session.semanticTypes().get(id);
    ZC_REQUIRE(result.is<type::SemanticTypeLookup>());
    return result.get<type::SemanticTypeLookup>().data();
  }

  const dispatch::DispatchFact& expectDispatch(const identity::SourceSpan& span,
                                               checked::DynMethodCallable selected) const {
    for (const auto& entry : ZC_REQUIRE_NONNULL(dispatchFacts).facts()) {
      const auto& fact = entry.fact;
      if (fact.sourceSpan.byteStart() != span.byteStart() ||
          fact.sourceSpan.byteEnd() != span.byteEnd()) {
        continue;
      }
      const auto& target = fact.target.variant();
      ZC_REQUIRE(target.is<dispatch::DynMethodTarget>());
      ZC_EXPECT(target.get<dispatch::DynMethodTarget>().interface == selected.interface);
      ZC_EXPECT(target.get<dispatch::DynMethodTarget>().method == selected.method);
      return fact;
    }
    ZC_FAIL_REQUIRE("missing verified dyn dispatch fact", definitionName(selected.method));
  }

  zc::StringPtr source;
  fixture::CheckerAuthoritySession session;
  checked::CheckedFactsRepository repository;
  zc::Maybe<checked::CheckedEvidenceLease> lease;
  zc::Maybe<dispatch::VerifiedDispatchFacts> dispatchFacts;
};

class DynDispatchSession final {
public:
  explicit DynDispatchSession(zc::StringPtr program, zc::StringPtr dependency = {})
      : source(program) {
    auto registry = fixture::targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        fixture::compilationRequest(registry), fixture::verifiedTargetSelection(registry),
        fixture::verifiedTargetSelection(registry),
        fixture::resolution(session.getPackageResolutionMemoryResource(), source),
        fixture::resolvedSnapshots(source, dependency));
    ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
  }

  void expectRejected(DiagID code, zc::StringPtr expression,
                      zc::ArrayPtr<const zc::StringPtr> arguments = {}) {
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session.getIrIdentityInvariantFailures().size() == 0);
    ZC_EXPECT(session.getIncidents().empty());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
    ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 0);
    ZC_REQUIRE(session.finalizeDiagnostics());
    const auto diagnostics =
        ZC_REQUIRE_NONNULL(session.getDiagnostics()).authoritative().diagnostics();
    ZC_REQUIRE(diagnostics.size() == 1, expression);
    const auto& diagnostic = diagnostics[0];
    ZC_EXPECT(diagnostic.code() == code, expression);
    const auto& range = diagnostic.primary().range();
    ZC_REQUIRE(range.byteStart < range.byteEnd && range.byteEnd <= source.size());
    const auto spelling = source.slice(range.byteStart, range.byteEnd);
    if (code == DiagID::CallArgumentCountMismatch ||
        code == DiagID::CannotMutateImmutableVariable ||
        code == DiagID::MethodCallSemanticsUnavailable) {
      // Either the member reference or the complete call can own the source rejection.
      ZC_EXPECT(expression.asArray().startsWith(spelling), expression);
    } else {
      ZC_EXPECT(spelling == expression.asArray(), expression);
    }
    if (arguments.size() != 0) {
      const auto actual = diagnostic.arguments();
      ZC_REQUIRE(actual.size() == arguments.size(), expression);
      for (size_t index = 0; index < arguments.size(); ++index) {
        ZC_EXPECT(actual[index] == arguments[index], expression);
      }
    }
  }

  void expectNativeDispatch() {
    ZC_REQUIRE(session.checkSources());
    ZC_EXPECT(!session.hasDiagnosticErrors());
    ZC_EXPECT(session.getIncidents().empty());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 1);
    ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session.getVerifiedExecutableMirModules().size() == 1);
    const auto dispatch = session.getVerifiedDispatchFacts();
    ZC_REQUIRE(dispatch.size() == 1);
    ZC_REQUIRE(dispatch[0].facts().size() == 1);
    ZC_EXPECT(dispatch[0].facts()[0].fact.target.variant().is<dispatch::DynMethodTarget>());
  }

private:
  zc::StringPtr source;
  identity::SemanticContextFactory factory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session{factory, languageOptions, compilerOptions};
};

ZC_TEST("Dyn method dispatch verifies inherited, shared-root diamond and principal selections") {
  LocalDynDispatch calls(R"zom(class RecoveryOwner {}
interface Base { fn base_val(this) -> i32; }
interface Mid : Base {}
interface Sub : Mid {}
interface Root<T> { fn root_val(this) -> T; }
interface L : Root<i32> {}
interface R : Root<i32> {}
interface D : L + R {}
interface First { fn ping(this) -> i32; }
interface Second { fn ping(this) -> i32; }
interface Override<T> : First + Second { fn ping(this) -> T; }
fn inherited(d: dyn Sub) -> i32 { return d.base_val(); }
fn diamond(d: dyn D) -> i32 { return d.root_val(); }
fn principal(d: dyn Override<i32>) -> i32 { return d.ping(); }
)zom"_zc);
  calls.expectCount(3);
  calls.expectCall("d.base_val()"_zc, "Sub"_zc, "Base"_zc, "base_val"_zc);
  calls.expectCall("d.root_val()"_zc, "D"_zc, "Root"_zc, "root_val"_zc);
  calls.expectCall("d.ping()"_zc, "Override"_zc, "Override"_zc, "ping"_zc);
}

ZC_TEST("Dyn method dispatch substitutes generic principals and super-interfaces") {
  LocalDynDispatch calls(R"zom(class RecoveryOwner {}
interface Box<T> {
    fn get(this) -> T;
    fn map(this, input: T) -> T;
}
interface Super<T> { fn read(this) -> T; }
interface Mid<T> : Super<T> {}
interface IntSub : Mid<i32> {}
fn from_box(d: dyn Box<i32>) -> i32 { return d.get(); }
fn with_argument(d: dyn Box<i32>) -> i32 {
    let local: dyn Box<i32> = d;
    return local.map(1);
}
fn from_parent(d: dyn IntSub) -> i32 { return d.read(); }
fn wider(wide: dyn Box<i64>) -> i64 { return wide.map(1); }
)zom"_zc);
  calls.expectCount(4);
  const auto& box = calls.expectCall("d.get()"_zc, "Box"_zc, "Box"_zc, "get"_zc);
  ZC_REQUIRE(box.principal.arguments.size() == 1);
  calls.expectPrimitive(box.principal.arguments[0], PrimitiveKind::I32);
  calls.expectCall("local.map(1)"_zc, "Box"_zc, "Box"_zc, "map"_zc, 1);
  calls.expectCall("d.read()"_zc, "IntSub"_zc, "Super"_zc, "read"_zc);
  calls.expectCall("wide.map(1)"_zc, "Box"_zc, "Box"_zc, "map"_zc, 1, PrimitiveKind::I64);
}

ZC_TEST("Dyn method dispatch verifies aliases and receiver qualifications") {
  LocalDynDispatch calls(R"zom(class RecoveryOwner {}
interface Read { fn read(this) -> i32; }
alias Alias = Read;
interface Mark {}
interface Iterator { type Item; fn size(this) -> i32; }
interface Counter<T> { mutating fn bump(this) -> T; }
fn marked(d: dyn Alias + Mark) -> i32 { return d.read(); }
fn bound(d: dyn Iterator<Item = i32>) -> i32 { return d.size(); }
fn mutable_local(d: dyn Counter<i32>) -> i32 {
    mut local: dyn Counter<i32> = d;
    return local.bump();
}
)zom"_zc);
  calls.expectCount(3);
  const auto& marked = calls.expectCall("d.read()"_zc, "Read"_zc, "Read"_zc, "read"_zc);
  ZC_REQUIRE(marked.markers.size() == 1);
  ZC_EXPECT(calls.definitionName(marked.markers[0]) == "Mark"_zc);
  const auto& bound = calls.expectCall("d.size()"_zc, "Iterator"_zc, "Iterator"_zc, "size"_zc);
  ZC_REQUIRE(bound.associatedBindings.size() == 1);
  ZC_EXPECT(calls.definitionName(bound.associatedBindings[0].associated) == "Item"_zc);
  calls.expectPrimitive(bound.associatedBindings[0].type, PrimitiveKind::I32);
  calls.expectCall("local.bump()"_zc, "Counter"_zc, "Counter"_zc, "bump"_zc, 0, PrimitiveKind::I32,
                   checked::ReceiverMode::Mutable);
}

ZC_TEST("Dyn method dispatch rejects a mutable borrow of an immutable owner local") {
  DynDispatchSession session(R"zom(interface Counter<T> { mutating fn bump(this) -> T; }
fn immutable_local(d: dyn Counter<i32>) -> i32 {
    let local: dyn Counter<i32> = d;
    return local.bump();
}
)zom"_zc);
  session.expectRejected(DiagID::CannotMutateImmutableVariable, "local.bump()"_zc, {"`local`"_zc});
}

ZC_TEST("Dyn method dispatch rejects distinct methods and conflicting diamond instantiations") {
  DynDispatchSession distinct(R"zom(interface L { fn ping(this) -> i32; }
interface R { fn ping(this) -> i32; }
interface D : L + R {}
fn ambiguous(d: dyn D) -> i32 { return d.ping(); }
)zom"_zc);
  distinct.expectRejected(DiagID::MethodCallSemanticsUnavailable, "d.ping()"_zc, {"ping"_zc});

  DynDispatchSession instantiations(R"zom(interface Root<T> { fn read(this) -> T; }
interface L : Root<i32> {}
interface R : Root<i64> {}
interface D : L + R {}
fn ambiguous(d: dyn D) -> i32 { return d.read(); }
)zom"_zc);
  instantiations.expectRejected(DiagID::MethodCallSemanticsUnavailable, "d.read()"_zc, {"read"_zc});
}

ZC_TEST("Dyn method dispatch verifier rejects unrelated owners and inconsistent receiver borrows") {
  constexpr auto program = R"zom(class RecoveryOwner {}
interface Base { fn read(this) -> i32; }
interface Sub : Base {}
fn inherited(d: dyn Sub) -> i32 { return d.read(); }
)zom"_zc;
  LocalDynDispatch wrongOwner(program, DynFactMutation::DeclaringInterface);
  LocalDynDispatch wrongBorrow(program, DynFactMutation::ReceiverBorrow);
}

ZC_TEST("Dyn method dispatch projects local arity and substituted type errors") {
  DynDispatchSession arity(R"zom(interface Box<T> { fn map(this, input: T) -> T; }
fn wrong_arity(d: dyn Box<i32>) -> i32 { return d.map(); }
)zom"_zc);
  arity.expectRejected(DiagID::CallArgumentCountMismatch, "d.map()"_zc, {"1"_zc, "0"_zc});

  DynDispatchSession type(R"zom(interface Box<T> { fn map(this, input: T) -> T; }
fn wrong_type(d: dyn Box<i32>) -> i32 { return d.map(true); }
)zom"_zc);
  type.expectRejected(DiagID::TypeCheckerTypeMismatch, "d.map(true)"_zc, {"i32"_zc, "bool"_zc});
}

ZC_TEST("Dyn method dispatch keeps bare local dispatch native through HIR and MIR") {
  DynDispatchSession session(R"zom(interface Drawable { fn draw(this) -> i32; }
fn draw(d: dyn Drawable) -> i32 { return d.draw(); }
)zom"_zc);
  session.expectNativeDispatch();
}

ZC_TEST("Dyn method dispatch on an associated binding reaches executable MIR") {
  DynDispatchSession session(R"zom(interface Iterator { type Item; fn size(this) -> i32; }
fn dispatch(d: dyn Iterator<Item = i32>) -> i32 { return d.size(); }
)zom"_zc);
  session.expectNativeDispatch();
}

ZC_TEST("Dyn method dispatch diagnoses unsupported computed arguments on each receiver carrier") {
  constexpr auto declarations = R"zom(interface Map<T> { fn map(this, arg: T) -> T; }
struct Value { tag: i32, }
impl Map<i32> for Value { fn map(this, arg: i32) -> i32 { return arg; } }
alias BoundMap = dyn Map<i32>;
)zom"_zc;
  constexpr zc::StringPtr bodies[]{
      R"zom(fn dispatch(x: BoundMap, arg: i32) -> i32 { return x.map(1 + arg); }
)zom"_zc,
      R"zom(fn dispatch(arg: i32) -> i32 {
  let x: BoundMap = Value { tag: 0 };
  return x.map(1 + arg);
}
)zom"_zc,
      R"zom(struct Holder { item: BoundMap, }
fn dispatch(arg: i32) -> i32 {
  let holder = Holder { item: Value { tag: 0 } };
  let x: BoundMap = holder.item;
  return x.map(1 + arg);
}
)zom"_zc,
  };
  for (const auto body : bodies) {
    DynDispatchSession(zc::str(declarations, body))
        .expectRejected(DiagID::FunctionBodySemanticsUnavailable, "1 + arg"_zc);
  }
}

ZC_TEST("Dyn method dispatch on an open principal reaches the HIR capability gate") {
  DynDispatchSession session(R"zom(interface Reader<T> { fn read(this) -> i32; }
fn apply<T>(value: dyn Reader<T>) -> i32 { return value.read(); }
)zom"_zc);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "value.read()"_zc);
}

constexpr auto library = R"zom(module child;
export interface Drawable { fn draw(this) -> i32; }
interface Super { fn read(this) -> i32; }
interface Hidden : Super {}
export interface Sub : Hidden {}
export interface Box<T> { fn map(this, input: T) -> T; }
export interface Mark {}
)zom"_zc;

ZC_TEST("Dyn method dispatch through an authorized import reaches the HIR capability gate") {
  DynDispatchSession session(R"zom(import app::child as lib;
fn dispatch(d: dyn lib::Drawable) -> i32 { return d.draw(); }
)zom"_zc,
                             library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "d.draw()"_zc);
}

ZC_TEST("Dyn method dispatch through imported support interfaces reaches the HIR capability gate") {
  DynDispatchSession session(R"zom(import app::child as lib;
fn dispatch(d: dyn lib::Sub) -> i32 { return d.read(); }
)zom"_zc,
                             library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "d.read()"_zc);
}

ZC_TEST("Dyn method dispatch requires the whole local principal hierarchy to be local") {
  DynDispatchSession session(R"zom(import app::child as lib;
interface Bridge : lib::Drawable {}
interface Local : Bridge { fn own(this) -> i32; }
fn dispatch(d: dyn Local) -> i32 { return d.own(); }
)zom"_zc,
                             library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "d.own()"_zc);
}

ZC_TEST("Dyn method dispatch on a qualified generic import reaches the HIR capability gate") {
  DynDispatchSession session(R"zom(import app::child as lib;
fn dispatch(d: dyn lib::Box<i32> + lib::Mark) -> i32 { return d.map(1); }
)zom"_zc,
                             library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "d.map(1)"_zc);
}

ZC_TEST("Dyn method dispatch projects cross-module arity and substituted type errors") {
  DynDispatchSession arity(R"zom(import app::child as lib;
fn wrong_arity(d: dyn lib::Box<i32>) -> i32 { return d.map(); }
)zom"_zc,
                           library);
  arity.expectRejected(DiagID::CallArgumentCountMismatch, "d.map()"_zc, {"1"_zc, "0"_zc});

  DynDispatchSession type(R"zom(import app::child as lib;
fn wrong_type(d: dyn lib::Box<i32>) -> i32 { return d.map(true); }
)zom"_zc,
                          library);
  type.expectRejected(DiagID::TypeCheckerTypeMismatch, "d.map(true)"_zc, {"i32"_zc, "bool"_zc});
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
