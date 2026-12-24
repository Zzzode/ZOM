// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface.h"
#include "compiler/mir/built-mir.h"
#include "compiler/ownership/overlay/ownership-checked-mir.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"

namespace zomlang::compiler::checker::marker {
namespace {

namespace fixture = tests::checker_fixture;
using source::core::CoreSemanticRole;

class ExistentialProofSession final {
public:
  explicit ExistentialProofSession(zc::StringPtr source, zc::StringPtr child = {}) {
    ZC_REQUIRE(source::core::initialCoreMarkerPolicyTemplate() != zc::none);
    auto registry = fixture::targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        fixture::compilationRequest(registry), fixture::verifiedTargetSelection(registry),
        fixture::verifiedTargetSelection(registry),
        fixture::resolution(session.getPackageResolutionMemoryResource(), source),
        fixture::resolvedSnapshots(source, child));
    ZC_REQUIRE(input != zc::none);
    ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    ZC_REQUIRE(session.checkSources());
    ZC_REQUIRE(session.getIncidents().empty());
    identities = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(identities != zc::none);
  }

  identity::DefId core(CoreSemanticRole role) const {
    return ZC_REQUIRE_NONNULL(session.getStandardMarkerAuthority()).definition(role);
  }

  identity::DefId definition(zc::StringPtr name) const {
    for (const auto& module : ZC_REQUIRE_NONNULL(identities).modules()) {
      for (const auto& definition : module.definitions().definitions()) {
        if (definition.record.name() == name) return definition.definition;
      }
    }
    ZC_FAIL_REQUIRE("missing existential proof definition");
  }

  MarkerProofResult prove(identity::DefId marker, zc::StringPtr alias) {
    const auto& authority = ZC_REQUIRE_NONNULL(identities);
    const auto& anchor = ZC_REQUIRE_NONNULL(authority.definition(definition("Draw"_zc)));
    const auto requester = ZC_REQUIRE_NONNULL(authority.module(anchor.record().module())).handle();
    auto result = session.proveMarker(requester, marker, aliasType(alias));
    ZC_REQUIRE(result != zc::none);
    return zc::mv(ZC_REQUIRE_NONNULL(result));
  }

  identity::SemanticTypeId aliasType(zc::StringPtr name) const {
    const auto id = definition(name);
    for (const auto& facts : session.getVerifiedSignatureFacts()) {
      for (const auto& selected : facts.signatures()) {
        if (selected.definition != id) continue;
        const auto& payload = selected.payload.variant();
        if (payload.is<signature::TypeAliasSignature>()) {
          return payload.get<signature::TypeAliasSignature>().target;
        }
      }
    }
    ZC_FAIL_REQUIRE("missing existential proof subject");
  }

  const mir::VerifiedBuiltMir& builtMir() const {
    const auto modules = session.getOwnershipCheckedMirModules();
    ZC_REQUIRE(modules.size() == 1);
    return modules[0].builtMir();
  }

private:
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session{contextFactory, languageOptions, compilerOptions};
  zc::Maybe<CheckerIdentityAuthority> identities;
};

const signature::StructuralMarkerEvidence& expectStructural(const MarkerProofResult& result,
                                                            size_t components) {
  ZC_REQUIRE(result.is<MarkerProofPositive>());
  const auto& proof = result.get<MarkerProofPositive>().proof;
  ZC_EXPECT(proof.polarity == signature::Polarity::Positive);
  ZC_EXPECT(proof.declarationSpan == zc::none);
  const auto& evidence = proof.evidence.variant();
  ZC_REQUIRE(evidence.is<signature::StructuralMarkerEvidence>());
  const auto& structural = evidence.get<signature::StructuralMarkerEvidence>();
  ZC_EXPECT(structural.components.size() == components);
  return structural;
}

}  // namespace

ZC_TEST("Existential marker proofs follow direct, marker, and principal bounds") {
  ExistentialProofSession session(R"zom(interface Draw { fn draw(this); }
interface First : Send {}
interface Second : First {}
interface Sub : First { fn draw(this); }
interface Other {}
alias Direct = dyn Draw + Send;
alias MarkerParent = dyn Draw + Second;
alias PrincipalParent = dyn Sub;
alias Missing = dyn Draw;
alias Unconfigured = dyn Draw + Other;
)zom"_zc);
  const auto send = session.core(CoreSemanticRole::Send);
  for (const auto alias : {"Direct"_zc, "MarkerParent"_zc, "PrincipalParent"_zc}) {
    auto result = session.prove(send, alias);
    expectStructural(result, 0);
    const auto& key = result.get<MarkerProofPositive>().proof.key;
    ZC_EXPECT(key.marker == send);
    ZC_EXPECT(key.subject == session.aliasType(alias));
  }
  ZC_EXPECT(session.prove(send, "Missing"_zc).is<MarkerProofUnsatisfied>());
  ZC_EXPECT(session.prove(session.definition("Other"_zc), "Unconfigured"_zc)
                .is<MarkerProofUnsatisfied>());
}

ZC_TEST("An existential Copy proof preserves Built MIR carrier transfer") {
  ExistentialProofSession session(R"zom(interface Draw { fn draw(this); }
alias Marked = dyn Draw + Copy;
fn transfer(value: Marked) -> i32 {
    let local: Marked = value;
    return 1;
}
)zom"_zc);
  expectStructural(session.prove(session.core(CoreSemanticRole::Copy), "Marked"_zc), 0);
  const auto type = session.aliasType("Marked"_zc);
  const auto functions = session.builtMir().functions();
  ZC_REQUIRE(functions.size() == 1);
  size_t transfers = 0;
  for (const auto& block : functions[0].blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.resultType() != type) continue;
      ZC_REQUIRE(assignment.value.kind() == mir::MirRvalueKind::Use);
      const auto& operand = assignment.value.useValue().operand;
      ZC_REQUIRE(operand.kind() == mir::MirOperandKind::Move);
      ZC_EXPECT(operand.place().resultType() == type);
      ++transfers;
    }
  }
  ZC_EXPECT(transfers == 1);
}

ZC_TEST("Existential marker proofs compose with structural markers") {
  ExistentialProofSession session(R"zom(interface Draw { fn draw(this); }
struct Holder { item: dyn Draw + Send; }
struct MissingHolder { item: dyn Draw; }
alias Shared = &(dyn Draw + Sync);
alias Exclusive = &mut (dyn Draw + Send);
alias Pair = ((dyn Draw + Send), i32);
alias Array = [dyn Draw + Send; 2];
alias Record = Holder;
alias MissingShared = &(dyn Draw + Send);
alias MissingPair = ((dyn Draw), i32);
alias MissingArray = [dyn Draw; 2];
alias MissingRecord = MissingHolder;
)zom"_zc);
  const auto send = session.core(CoreSemanticRole::Send);
  const auto sync = session.core(CoreSemanticRole::Sync);
  const auto shared = session.prove(send, "Shared"_zc);
  const auto& components = expectStructural(shared, 1).components;
  ZC_REQUIRE(components.size() == 1);
  ZC_EXPECT(components[0].supportingFact.marker == sync);
  ZC_EXPECT(components[0].path.size() == 1);
  ZC_EXPECT(components[0].path[0].variant().is<signature::ReferenceReferentStep>());

  expectStructural(session.prove(send, "Pair"_zc), 2);
  expectStructural(session.prove(send, "Array"_zc), 1);
  expectStructural(session.prove(send, "Record"_zc), 1);

  for (const auto alias : {"Exclusive"_zc, "MissingShared"_zc, "MissingPair"_zc, "MissingArray"_zc,
                           "MissingRecord"_zc}) {
    ZC_EXPECT(session.prove(send, alias).is<MarkerProofUnsatisfied>());
  }
}

ZC_TEST("Existential marker proofs use authorized imported signature closure") {
  ExistentialProofSession session(R"zom(import app::child::{ImportedMarker, ImportedPrincipal};
interface Draw { fn draw(this); }
alias Marked = dyn Draw + ImportedMarker;
alias Principal = dyn ImportedPrincipal;
)zom"_zc,
                                  R"zom(module child;
interface HiddenMarker : Send {}
export interface ImportedMarker : HiddenMarker {}
export interface ImportedPrincipal : HiddenMarker { fn draw(this); }
interface HiddenPrincipal : Send { fn draw(this); }
alias Hidden = dyn HiddenPrincipal;
)zom"_zc);
  const auto send = session.core(CoreSemanticRole::Send);
  expectStructural(session.prove(send, "Marked"_zc), 0);
  expectStructural(session.prove(send, "Principal"_zc), 0);
  ZC_EXPECT(session.prove(send, "Hidden"_zc).is<MarkerProofUnsatisfied>());
}

ZC_TEST("A configured mutable reference forwards the existential marker proof") {
  fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
interface Sendable {}
interface Draw { fn draw(this); }
interface Disabled { fn draw(this); }
interface Additional : Sendable { fn more(this); }
impl !Sendable for dyn Disabled + Sendable;
alias Exclusive = &mut (dyn Draw + Sendable);
alias Missing = &mut (dyn Draw);
alias Negated = dyn Disabled + Sendable;
)zom"_zc);
  const auto& identities = session.identityAuthority();
  const auto& bound = session.boundModule();
  auto& semanticTypes = session.semanticTypes();
  const auto requester = session.module();
  const auto context = session.semanticContext();
  const auto& fingerprint = identities.fingerprint();
  const auto definitionNamed = [&](zc::StringPtr name) -> identity::DefId {
    for (const auto& definition : bound.definitions().definitions()) {
      if (definition.record.name() == name) return definition.definition;
    }
    ZC_FAIL_REQUIRE("missing custom marker proof definition");
  };
  const auto sendable = definitionNamed("Sendable"_zc);
  const auto& markerKey = ZC_REQUIRE_NONNULL(identities.definition(sendable)).key();
  auto standardMarkers =
      driver::core_library_test::standardMarkerAuthority(identities, context, fingerprint.clone());
  ZC_REQUIRE(standardMarkers != zc::none);

  zc::Vector<ownership::AdmittedBoundModule> admitted(identities.modules().size());
  zc::Vector<signature::MarkerShapeModuleInput> shapeInputs(identities.modules().size());
  for (const auto& module : identities.modules()) {
    auto result = ownership::SurfaceAdmissionBuilder::admit(module.retain());
    ZC_REQUIRE(result.is<ownership::AdmittedBoundModule>());
    admitted.add(zc::mv(result).get<ownership::AdmittedBoundModule>());
    shapeInputs.add(signature::MarkerShapeModuleInput{admitted.back()});
  }
  auto shapeResult = signature::MarkerShapeInventoryBuilder::build(context, fingerprint, requester,
                                                                   shapeInputs.asPtr(), identities);
  ZC_REQUIRE(shapeResult.is<signature::VerifiedMarkerShapeInventory>());
  const auto& shapes = shapeResult.get<signature::VerifiedMarkerShapeInventory>();

  zc::Vector<signature::MarkerPolicyReferenceConfiguration> references;
  references.add(signature::MarkerPolicyReferenceConfiguration{signature::Mutability::Mutable,
                                                               markerKey.clone()});
  zc::Vector<signature::MarkerPolicyConfigurationEntry> entries;
  entries.add(
      signature::MarkerPolicyConfigurationEntry{markerKey.clone(), {}, {}, zc::mv(references), {}});
  auto configuration = signature::MarkerPolicyConfiguration::from(zc::mv(entries));
  const identity::ModuleId authorizedPolicyOwners[] = {requester};
  auto policyResult = signature::MarkerPolicyRegistryBuilder::build(
      requester, ZC_REQUIRE_NONNULL(configuration), shapes, zc::arrayPtr(authorizedPolicyOwners),
      identities);
  ZC_REQUIRE(policyResult.is<signature::VerifiedMarkerPolicyRegistry>());
  const auto& policies = policyResult.get<signature::VerifiedMarkerPolicyRegistry>();

  zc::Vector<interface::VerifiedModuleInterface> interfaces;
  zc::Maybe<signature::VerifiedSignatureFacts> local;
  zc::Maybe<cross_module::ImportedSignatureView> imports;
  for (const auto& module : admitted) {
    auto signatureResult = signature::SignatureFactsBuilder::build(
        signature::SignatureFactsBuildInput{module, semanticTypes, shapes, policies, identities});
    ZC_REQUIRE(signatureResult.is<signature::VerifiedSignatureFacts>());
    auto signatures = zc::mv(signatureResult).get<signature::VerifiedSignatureFacts>();
    zc::Vector<interface::VerifiedInterfaceSource> sources;
    for (const auto& dependency : interfaces) {
      sources.add(interface::VerifiedInterfaceSource{dependency});
    }
    auto imported = interface::ImportedSignatureViewProjector::build(module, sources.asPtr(),
                                                                     semanticTypes, identities);
    ZC_REQUIRE(imported != zc::none);
    const auto& importedView = ZC_REQUIRE_NONNULL(imported);
    auto borrowResult = borrow::BorrowInterfaceBuilder::build(
        borrow::BorrowInterfaceBuildInput{context,
                                          fingerprint,
                                          signatures.module(),
                                          signatures.revision(),
                                          importedView.revision(),
                                          signatures.signatures(),
                                          {},
                                          identities,
                                          semanticTypes});
    ZC_REQUIRE(borrowResult.is<borrow::VerifiedBorrowInterfaceSurface>());
    auto interfaceResult =
        interface::ModuleInterfaceVerifier::build(interface::ModuleInterfaceBuildInput{
            module, signatures, importedView, policies,
            zc::mv(borrowResult).get<borrow::VerifiedBorrowInterfaceSurface>(), semanticTypes,
            identities});
    ZC_REQUIRE(interfaceResult.is<interface::VerifiedModuleInterface>());
    interfaces.add(zc::mv(interfaceResult).get<interface::VerifiedModuleInterface>());
    if (signatures.module() == requester) {
      local = zc::mv(signatures);
      imports = zc::mv(ZC_REQUIRE_NONNULL(imported));
    }
  }
  auto coherenceResult = interface::CoherenceBuilder::build(interface::CoherenceBuildInput{
      context, fingerprint, policies, interfaces.asPtr(), identities});
  ZC_REQUIRE(coherenceResult.is<coherence::CoherenceFrozen>());
  const auto& coherence = coherenceResult.get<coherence::CoherenceFrozen>().view;
  const auto& signatures = ZC_REQUIRE_NONNULL(local);
  const auto& imported = ZC_REQUIRE_NONNULL(imports);
  auto inventory = body::BodyFactRequirementInventoryBuilder::build(
      {bound, identities, semanticTypes, &signatures, &imported});
  ZC_REQUIRE(inventory.is<body::VerifiedBodyFactRequirementInventory>());
  const auto& crate = ZC_REQUIRE_NONNULL(identities.crate(bound.crate()));
  auto input = MarkerProofInput::from(body::BodyCheckingInput{
      bound.retain(), identities, policies, ZC_REQUIRE_NONNULL(standardMarkers), signatures,
      imported, coherence, semanticTypes,
      inventory.get<body::VerifiedBodyFactRequirementInventory>(), crate.key().semanticOptions()});
  MarkerProofEngine engine(zc::mv(ZC_REQUIRE_NONNULL(input)));

  const auto aliasType = [&](zc::StringPtr name) {
    for (const auto& selected : signatures.signatures()) {
      const auto& definition = ZC_REQUIRE_NONNULL(identities.definition(selected.definition));
      if (definition.record().name() != name) continue;
      return selected.payload.variant().get<signature::TypeAliasSignature>().target;
    }
    ZC_FAIL_REQUIRE("missing custom marker proof subject");
  };
  expectStructural(engine.prove(sendable, aliasType("Exclusive"_zc)), 1);
  ZC_EXPECT(engine.prove(sendable, aliasType("Missing"_zc)).is<MarkerProofUnsatisfied>());

  zc::Vector<type::semantic::ExistentialInterfaceData> additional;
  additional.add(type::semantic::ExistentialInterfaceData{definitionNamed("Additional"_zc), {}});
  auto compound =
      semanticTypes.canonicalizeClosed(type::semantic::TypeData(type::semantic::ExistentialTypeData{
          {definitionNamed("Draw"_zc), {}}, zc::mv(additional), {}, {}}));
  ZC_REQUIRE(compound.is<type::semantic::CanonicalTypeData>());
  auto interned = semanticTypes.intern(zc::mv(compound).get<type::semantic::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  expectStructural(engine.prove(sendable, interned.get<type::SemanticTypeInterned>().id), 0);

  auto negative = engine.prove(sendable, aliasType("Negated"_zc));
  ZC_REQUIRE(negative.is<MarkerProofNegative>());
  const auto& fact = negative.get<MarkerProofNegative>().explicitFact;
  ZC_EXPECT(fact.polarity == signature::Polarity::Negative);
  ZC_EXPECT(fact.key.marker == sendable);
  ZC_EXPECT(fact.key.subject == aliasType("Negated"_zc));
  ZC_EXPECT(fact.evidence.variant().is<signature::ExplicitMarkerEvidence>());
}

ZC_TEST("Explicit Linear bounds on an existential prove Copy and Linear positively") {
  ExistentialProofSession session(R"zom(import core::marker::{Copy, Linear};
interface Draw { fn draw(this); }
alias LinearOnlyBound = dyn Draw + Linear;
alias CopyOnlyBound = dyn Draw + Copy;
alias LinearBound = dyn Draw + Copy + Linear;
)zom"_zc);
  auto linearOnly = session.prove(session.core(CoreSemanticRole::Linear), "LinearOnlyBound"_zc);
  auto copyOnly = session.prove(session.core(CoreSemanticRole::Copy), "CopyOnlyBound"_zc);
  auto linearBound = session.prove(session.core(CoreSemanticRole::Linear), "LinearBound"_zc);
  auto copyBound = session.prove(session.core(CoreSemanticRole::Copy), "LinearBound"_zc);
  ZC_EXPECT(linearOnly.is<MarkerProofPositive>());
  ZC_EXPECT(copyOnly.is<MarkerProofPositive>());
  ZC_EXPECT(linearBound.is<MarkerProofPositive>());
  ZC_EXPECT(copyBound.is<MarkerProofPositive>());
}

}  // namespace zomlang::compiler::checker::marker
