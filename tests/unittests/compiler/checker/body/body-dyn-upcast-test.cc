// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker.h"
#include "compiler/interface/coherence-builder.h"
#include "compiler/interface/imported-signature-view-projector.h"
#include "compiler/interface/module-interface.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

namespace fixture = tests::checker_fixture;
using diagnostics::DiagID;
using type::semantic::ExistentialTypeData;
using type::semantic::PrimitiveKind;
using type::semantic::PrimitiveTypeData;

enum class UpcastCheck { CheckedFacts, ForgedPath };

// Drive the production checker and its verifier before the session's HIR gate.
class LocalUpcasts final {
public:
  explicit LocalUpcasts(zc::StringPtr program, UpcastCheck check = UpcastCheck::CheckedFacts)
      : source(program), session(program) {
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
    auto policyResult = signature::MarkerPolicyRegistryBuilder::build(
        bound.module(), signature::MarkerPolicyConfiguration::explicitOnly(),
        shapes.get<signature::VerifiedMarkerShapeInventory>(), {}, identities);
    ZC_REQUIRE(policyResult.is<signature::VerifiedMarkerPolicyRegistry>());
    const auto& policies = policyResult.get<signature::VerifiedMarkerPolicyRegistry>();

    zc::Vector<interface::VerifiedModuleInterface> interfaces(modules.size());
    zc::Maybe<signature::VerifiedSignatureFacts> localSignatures;
    zc::Maybe<cross_module::ImportedSignatureView> localImports;
    for (size_t index = 0; index < modules.size(); ++index) {
      const auto& module = modules[index];
      const auto moduleId = identities.modules()[index].module();
      auto signatures = signature::SignatureFactsBuilder::build(
          {module, types, shapes.get<signature::VerifiedMarkerShapeInventory>(), policies,
           identities});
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
    auto requirementResult = BodyFactRequirementInventoryBuilder::build(
        {bound, identities, types, &signatureFacts, &imported});
    ZC_REQUIRE(requirementResult.is<VerifiedBodyFactRequirementInventory>());
    const auto& requirements = requirementResult.get<VerifiedBodyFactRequirementInventory>();
    const auto crate = identities.crate(bound.crate());
    const auto options = ZC_REQUIRE_NONNULL(crate).key().semanticOptions();
    const BodyCheckingInput bodyInput{
        bound.retain(), identities, policies,      ZC_REQUIRE_NONNULL(standardMarkers),
        signatureFacts, imported,   coherenceView, types,
        requirements,   options};
    BodyChecker checker;
    auto result = checker.check(bodyInput, session.brands());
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
    if (check == UpcastCheck::ForgedPath) {
      replaceWithRepeatedDefinition(candidate);
      ZC_REQUIRE(
          checked::CheckedFactsCanonicalCodec::writeCanonicalRecords(candidate, verificationInput));
    }
    auto verified = checked::CheckedFactsVerifier::verify(zc::mv(candidate), verificationInput);
    if (check == UpcastCheck::ForgedPath) {
      ZC_EXPECT(verified.is<checked::CheckedFactsInvariantRejected>());
      return;
    }
    ZC_REQUIRE(verified.is<checked::VerifiedCheckedFacts>());
    facts = zc::mv(verified).get<checked::VerifiedCheckedFacts>();
  }

  void expectCount(size_t count) const {
    ZC_EXPECT(verifiedFacts().casts().size() == count);
    ZC_EXPECT(verifiedFacts().coercions().size() == 0);
  }

  const checked::CheckedCastFact& expectCast(zc::StringPtr expression,
                                             zc::ArrayPtr<const zc::StringPtr> path) const {
    const auto& facts = verifiedFacts();
    for (const auto& entry : facts.casts().entries()) {
      const auto& cast = entry.value;
      if (source.slice(cast.sourceSpan.byteStart(), cast.sourceSpan.byteEnd()) !=
          expression.asArray()) {
        continue;
      }
      ZC_EXPECT(cast.mode == checked::CastMode::Guaranteed);
      ZC_EXPECT(cast.kind == checked::CastKind::DynUpcast);
      ZC_EXPECT(cast.node == entry.key);
      ZC_EXPECT(cast.result == cast.target);
      ZC_EXPECT(cast.impl == zc::none);
      ZC_EXPECT(cast.witnesses == zc::none);
      ZC_EXPECT(cast.unsafeRequirement == checked::UnsafeRequirement::None);
      const auto& syntax = session.boundModule().tree().node(cast.node);
      const ast::NodeId operand(syntax.payload.words[ast::kCastExpressionExprWord]);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(facts.nodeTypes().entryFor(operand)).value == cast.source);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(facts.nodeTypes().entryFor(cast.node)).value == cast.target);
      const auto& from = existential(cast.source);
      const auto& to = existential(cast.target);
      ZC_REQUIRE(cast.dynPath.size() == path.size());
      ZC_REQUIRE(cast.dynPath.size() != 0);
      ZC_EXPECT(cast.dynPath[0] == from.principal.definition);
      ZC_EXPECT(cast.dynPath.back() == to.principal.definition);
      for (size_t index = 0; index < path.size(); ++index) {
        ZC_EXPECT(definitionName(cast.dynPath[index]) == path[index]);
      }
      return cast;
    }
    ZC_FAIL_REQUIRE("missing verified dyn upcast", expression);
  }

  const type::semantic::TypeData& typeData(identity::SemanticTypeId id) const {
    const auto result = session.semanticTypes().get(id);
    ZC_REQUIRE(result.is<type::SemanticTypeLookup>());
    return result.get<type::SemanticTypeLookup>().data();
  }

  void expectUnadjustedArgument(const checked::CheckedCastFact& cast) const {
    for (const auto& entry : verifiedFacts().calls().entries()) {
      for (const auto& argument : entry.value.invocation.arguments) {
        if (argument.sourceNode != cast.node) continue;
        ZC_EXPECT(argument.sourceType == cast.target);
        ZC_EXPECT(argument.parameterType == cast.target);
        ZC_EXPECT(argument.adjustment == zc::none);
        return;
      }
    }
    ZC_FAIL_REQUIRE("missing call argument for dyn upcast");
  }

  const ExistentialTypeData& existential(identity::SemanticTypeId id) const {
    const auto& type = typeData(id);
    ZC_REQUIRE(type.is<ExistentialTypeData>());
    return type.get<ExistentialTypeData>();
  }

  zc::StringPtr definitionName(identity::DefId id) const {
    const auto definition = session.identityAuthority().definition(id);
    return ZC_REQUIRE_NONNULL(definition).record().name();
  }

private:
  static void replaceWithRepeatedDefinition(checked::CheckedFactsCandidate& candidate) {
    const auto casts = candidate.casts.entries();
    ZC_REQUIRE(casts.size() == 1);
    const auto& existing = casts[0].value;
    ZC_REQUIRE(existing.kind == checked::CastKind::DynUpcast);
    ZC_REQUIRE(existing.dynPath.size() == 2);
    zc::Vector<identity::DefId> path;
    path.add(existing.dynPath[0]);
    path.add(existing.dynPath[0]);
    path.add(existing.dynPath[1]);
    zc::Vector<checked::CastFactMap::Entry> entries;
    entries.add(checked::CastFactMap::Entry{
        casts[0].key,
        checked::CheckedCastFact{existing.node, existing.mode, existing.kind, existing.source,
                                 existing.target, existing.result, existing.impl,
                                 existing.witnesses, zc::mv(path), existing.unsafeRequirement,
                                 existing.sourceSpan.clone()},
        {}});
    candidate.casts = checked::CastFactMap::fromEntries(zc::mv(entries));
  }

  const checked::VerifiedCheckedFacts& verifiedFacts() const { return ZC_REQUIRE_NONNULL(facts); }

  zc::StringPtr source;
  fixture::CheckerAuthoritySession session;
  zc::Maybe<checked::VerifiedCheckedFacts> facts;
};

class UpcastSession final {
public:
  explicit UpcastSession(zc::StringPtr program, zc::StringPtr dependency = {}) : source(program) {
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

  void expectAccepted() {
    ZC_REQUIRE(session.checkSources());
    ZC_EXPECT(!session.hasDiagnosticErrors());
    ZC_EXPECT(session.getIncidents().empty());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 1);
    ZC_EXPECT(session.getOwnershipCheckedMirModules().size() == 1);
  }

  const diagnostics::ResolvedDiagnostic& expectRejected(DiagID code, zc::StringPtr expression) {
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getCheckerInvariantFailures().size() == 0);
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
    ZC_EXPECT(source.slice(range.byteStart, range.byteEnd) == expression.asArray(), expression);
    return diagnostic;
  }

private:
  zc::StringPtr source;
  identity::SemanticContextFactory factory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session{factory, languageOptions, compilerOptions};
};

ZC_TEST("DynUpcast verifies direct, transitive, aliased and nested paths in body contexts") {
  LocalUpcasts casts(R"zom(class RecoveryOwner {}
interface Super { fn read(this); }
interface Mid : Super {}
interface Sub : Mid {}
alias SuperAlias = Super;
fn keep(d: dyn Sub) -> dyn Sub { return d; }
fn take(s: dyn Super) -> i32 { return 1; }
fn direct(d: dyn Mid) -> dyn Super { return d as dyn Super; }
fn transitive(d: dyn Sub) -> dyn Super { return d as dyn SuperAlias; }
fn contexts(d: dyn Sub) -> i32 {
    let annotated: dyn Super = keep(d) as dyn Super;
    let inferred = d as dyn Mid;
    let copied: dyn Mid = inferred;
    return take(copied as dyn Super);
}
fn chain(d: dyn Sub) -> dyn Super { return (keep(d) as dyn Mid) as dyn Super; }
fn inferred_return(input: dyn Sub) -> dyn Super {
    let result = input as dyn SuperAlias;
    return result;
}
)zom"_zc);
  casts.expectCount(8);
  casts.expectCast("d as dyn Super"_zc, {"Mid"_zc, "Super"_zc});
  casts.expectCast("d as dyn SuperAlias"_zc, {"Sub"_zc, "Mid"_zc, "Super"_zc});
  casts.expectCast("keep(d) as dyn Super"_zc, {"Sub"_zc, "Mid"_zc, "Super"_zc});
  casts.expectCast("d as dyn Mid"_zc, {"Sub"_zc, "Mid"_zc});
  const auto& argument = casts.expectCast("copied as dyn Super"_zc, {"Mid"_zc, "Super"_zc});
  casts.expectUnadjustedArgument(argument);
  const auto& inner = casts.expectCast("keep(d) as dyn Mid"_zc, {"Sub"_zc, "Mid"_zc});
  const auto& outer =
      casts.expectCast("(keep(d) as dyn Mid) as dyn Super"_zc, {"Mid"_zc, "Super"_zc});
  ZC_EXPECT(outer.source == inner.result);
  casts.expectCast("input as dyn SuperAlias"_zc, {"Sub"_zc, "Mid"_zc, "Super"_zc});
}

ZC_TEST("DynUpcast substitutes generic arguments and retains associated bindings") {
  LocalUpcasts casts(R"zom(class RecoveryOwner {}
interface Super<T> { fn read(this); }
interface Mid<T> : Super<T> {}
interface Sub : Mid<i32> {}
interface Iterator { type Item; }
interface Mark {}
fn generic(d: dyn Sub) -> dyn Super<i32> { return d as dyn Super<i32>; }
fn bound(iter: dyn Iterator<Item = i32> + Mark) -> dyn Iterator<Item = i32> {
    return iter as dyn Iterator<Item = i32>;
}
)zom"_zc);
  casts.expectCount(2);
  const auto& cast = casts.expectCast("d as dyn Super<i32>"_zc, {"Sub"_zc, "Mid"_zc, "Super"_zc});
  const auto& target = casts.existential(cast.target);
  ZC_REQUIRE(target.principal.arguments.size() == 1);
  const auto& argument = casts.typeData(target.principal.arguments[0]);
  ZC_REQUIRE(argument.is<PrimitiveTypeData>());
  ZC_EXPECT(argument.get<PrimitiveTypeData>().kind == PrimitiveKind::I32);

  const auto& bound = casts.expectCast("iter as dyn Iterator<Item = i32>"_zc, {"Iterator"_zc});
  const auto& from = casts.existential(bound.source);
  const auto& to = casts.existential(bound.target);
  ZC_REQUIRE(from.associatedBindings.size() == 1);
  ZC_REQUIRE(to.associatedBindings.size() == 1);
  ZC_EXPECT(to.associatedBindings[0].associated == from.associatedBindings[0].associated);
  ZC_EXPECT(to.associatedBindings[0].type == target.principal.arguments[0]);
}

ZC_TEST("DynUpcast drops markers and proves super-markers from each source carrier") {
  LocalUpcasts casts(R"zom(class RecoveryOwner {}
interface SuperMark {}
interface SubMark : SuperMark {}
interface ExtraMark {}
interface Draw : SubMark { fn draw(this); }
interface Read { fn read(this); }
fn drop_one(v: dyn Read + SuperMark + ExtraMark) -> dyn Read + SuperMark {
    return v as dyn Read + SuperMark;
}
fn drop_all(v: dyn Read + SuperMark) -> dyn Read { return v as dyn Read; }
fn from_marker(m: dyn Read + SubMark) -> dyn Read + SuperMark {
    return m as dyn Read + SuperMark;
}
fn from_principal(p: dyn Draw) -> dyn Draw + SuperMark { return p as dyn Draw + SuperMark; }
)zom"_zc);
  casts.expectCount(4);
  const auto& dropOne = casts.expectCast("v as dyn Read + SuperMark"_zc, {"Read"_zc});
  ZC_EXPECT(casts.existential(dropOne.source).markers.size() == 2);
  const auto& dropAll = casts.expectCast("v as dyn Read"_zc, {"Read"_zc});
  ZC_EXPECT(casts.existential(dropAll.target).markers.size() == 0);
  const auto& fromMarker = casts.expectCast("m as dyn Read + SuperMark"_zc, {"Read"_zc});
  const auto& fromPrincipal = casts.expectCast("p as dyn Draw + SuperMark"_zc, {"Draw"_zc});
  for (const auto target : {dropOne.target, fromMarker.target, fromPrincipal.target}) {
    const auto& markers = casts.existential(target).markers;
    ZC_REQUIRE(markers.size() == 1);
    ZC_EXPECT(casts.definitionName(markers[0]) == "SuperMark"_zc);
  }
}

ZC_TEST("DynUpcast verifier rejects a repeated definition in a re-encoded path") {
  LocalUpcasts casts(R"zom(class RecoveryOwner {}
interface Super { fn read(this); }
interface Sub : Super {}
fn cast(d: dyn Sub) -> dyn Super { return d as dyn Super; }
)zom"_zc,
                     UpcastCheck::ForgedPath);
}

ZC_TEST("DynUpcast diagnoses invalid paths, type arguments, bindings and markers") {
  const auto expectInvalid = [](zc::StringPtr source, zc::StringPtr expression) {
    UpcastSession session(source);
    const auto& diagnostic = session.expectRejected(DiagID::InvalidDynUpcast, expression);
    ZC_EXPECT(diagnostic.arguments().size() == 2, expression);
  };
  expectInvalid(R"zom(interface First { fn read(this); }
interface Second { fn read(this); }
fn reject(d: dyn First) -> dyn Second { return d as dyn Second; }
)zom"_zc,
                "d as dyn Second"_zc);
  expectInvalid(R"zom(interface Super { fn read(this); }
interface Sub : Super {}
fn reject(d: dyn Super) -> dyn Sub { return d as dyn Sub; }
)zom"_zc,
                "d as dyn Sub"_zc);
  expectInvalid(R"zom(interface Root { fn read(this); }
interface Left : Root {}
interface Right : Root {}
interface Diamond : Left + Right {}
fn reject(d: dyn Diamond) -> dyn Root { return d as dyn Root; }
)zom"_zc,
                "d as dyn Root"_zc);
  expectInvalid(R"zom(interface Super<T> { fn read(this); }
interface Sub : Super<i32> {}
fn reject(d: dyn Sub) -> dyn Super<i64> { return d as dyn Super<i64>; }
)zom"_zc,
                "d as dyn Super<i64>"_zc);
  expectInvalid(R"zom(interface Iterator { type Item; }
fn reject(d: dyn Iterator<Item = i32>) -> dyn Iterator<Item = i64> {
    return d as dyn Iterator<Item = i64>;
}
)zom"_zc,
                "d as dyn Iterator<Item = i64>"_zc);
  expectInvalid(R"zom(interface Read { fn read(this); }
interface Mark {}
fn reject(d: dyn Read) -> dyn Read + Mark { return d as dyn Read + Mark; }
)zom"_zc,
                "d as dyn Read + Mark"_zc);
}

constexpr auto library = R"zom(module child;
export interface Super { fn read(this); }
interface Hidden : Super {}
export interface Sub : Hidden {}
export interface Other { fn test(this); }
export interface Mark {}
export interface Extra {}
)zom"_zc;

ZC_TEST("DynUpcast between closed local behavior interfaces publishes HIR and MIR") {
  UpcastSession session(R"zom(interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
fn upcast(value: dyn Child) -> dyn Base { return value as dyn Base; }
)zom"_zc);
  session.expectAccepted();
}

ZC_TEST("An inherent method can return a local upcast or call its helper") {
  UpcastSession session(R"zom(interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
fn convert(value: dyn Child) -> dyn Base { return value as dyn Base; }
struct Wrapper {
    tag: i32,
    fn project(this, value: dyn Child) -> dyn Base { return value as dyn Base; }
    fn call_helper(this, value: dyn Child) -> dyn Base { return convert(value); }
}
)zom"_zc);
  session.expectAccepted();
}

ZC_TEST("A checked local upcast in a body with other unsupported expressions fails closed") {
  constexpr auto interfaces = R"zom(interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
)zom"_zc;
  const auto expectUnsupported = [&](zc::StringPtr body, zc::StringPtr declarations = {}) {
    const auto source = zc::str(interfaces, declarations, body);
    UpcastSession session(source);
    session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, body);
  };

  expectUnsupported(R"zom(fn reject(value: dyn Child, number: i64) -> i32 {
    let base = value as dyn Base;
    return number as i32;
})zom"_zc);
  expectUnsupported(R"zom(fn reject<T>(value: dyn Child, item: T) -> T {
    let base = value as dyn Base;
    return item;
})zom"_zc);
  expectUnsupported(R"zom(fn reject(value: dyn Child) -> i32 {
    let base = value as dyn Base;
    return keep<i32>(5);
})zom"_zc,
                    "fn keep<T>(value: T) -> T { return value; }\n"_zc);
  expectUnsupported(R"zom(fn reject(value: dyn Child) -> i32 {
    let base = value as dyn Base;
    let sprite = Sprite { tag: 7 };
    return sprite.read();
})zom"_zc,
                    "struct Sprite { tag: i32, fn read(this) -> i32 { return this.tag; } }\n"_zc);
}

ZC_TEST("The local upcast body rejects other implicit erasure sites without an incident") {
  constexpr auto declarations = R"zom(interface Base { fn read(this) -> i32; }
interface Child : Base { fn child(this) -> i32; }
struct Sprite { tag: i32, }
impl Base for Sprite { fn read(this) -> i32 { return 2; } }
)zom"_zc;
  constexpr auto returnBody = R"zom(fn reject(value: dyn Child) -> dyn Base {
    let base = value as dyn Base;
    return Sprite { tag: 7 };
})zom"_zc;
  const auto returnSource = zc::str(declarations, returnBody);
  UpcastSession returnSession(returnSource);
  returnSession.expectRejected(DiagID::FunctionBodySemanticsUnavailable, returnBody);

  constexpr auto argumentBody = R"zom(fn reject(value: dyn Child) -> i32 {
    let base = value as dyn Base;
    let sprite = Sprite { tag: 7 };
    return consume(sprite);
})zom"_zc;
  const auto argumentSource =
      zc::str(declarations, "fn consume(value: dyn Base) -> i32 { return 1; }\n"_zc, argumentBody);
  UpcastSession argumentSession(argumentSource);
  argumentSession.expectRejected(DiagID::FunctionBodySemanticsUnavailable, argumentBody);
}

ZC_TEST("A mutating call on an upcast receiver fails closed") {
  constexpr auto interfaces = R"zom(interface Base { mutating fn read(this) -> i32; }
interface Child : Base {}
)zom"_zc;
  constexpr auto inlineBody = R"zom(fn project(value: dyn Child) -> i32 {
    return (value as dyn Base).read();
})zom"_zc;
  constexpr auto localBody = R"zom(fn project(value: dyn Child) -> i32 {
    mut target = value as dyn Base;
    return target.read();
})zom"_zc;
  for (const auto body : {inlineBody, localBody}) {
    const auto source = zc::str(interfaces, body);
    UpcastSession session(source);
    session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, body);
  }
}

ZC_TEST("DynUpcast with open principal arguments fails closed") {
  UpcastSession session(R"zom(interface Base<T> { fn read(this) -> i32; }
interface Child<T> : Base<T> {}
fn upcast<T>(value: dyn Child<T>) -> dyn Base<T> { return value as dyn Base<T>; }
)zom"_zc);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "value as dyn Base<T>"_zc);
}

ZC_TEST("DynUpcast through an imported support signature reaches the HIR capability gate") {
  UpcastSession session(R"zom(import app::child as lib;
fn upcast(d: dyn lib::Sub) -> dyn lib::Super { return d as dyn lib::Super; }
)zom"_zc,
                        library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "d as dyn lib::Super"_zc);
}

ZC_TEST("A local dyn upcast requires its entire principal hierarchy to be local") {
  UpcastSession session(R"zom(import app::child as lib;
interface Base { fn read(this); }
interface Child : Base + lib::Other {}
fn upcast(value: dyn Child) -> dyn Base { return value as dyn Base; }
)zom"_zc,
                        library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable, "value as dyn Base"_zc);
}

ZC_TEST("DynUpcast drops an imported marker and reaches the HIR capability gate") {
  UpcastSession session(R"zom(import app::child as lib;
fn drop(d: dyn lib::Super + lib::Mark + lib::Extra) -> dyn lib::Super + lib::Mark {
    return d as dyn lib::Super + lib::Mark;
}
)zom"_zc,
                        library);
  session.expectRejected(DiagID::FunctionBodySemanticsUnavailable,
                         "d as dyn lib::Super + lib::Mark"_zc);
}

ZC_TEST("DynUpcast projects the invalid cross-module cast at the source checker boundary") {
  UpcastSession session(R"zom(import app::child as lib;
fn reject(d: dyn lib::Sub) -> dyn lib::Other { return d as dyn lib::Other; }
)zom"_zc,
                        library);
  const auto& diagnostic =
      session.expectRejected(DiagID::InvalidDynUpcast, "d as dyn lib::Other"_zc);
  const auto arguments = diagnostic.arguments();
  ZC_REQUIRE(arguments.size() == 2);
  ZC_EXPECT(arguments[0] == "dyn app::child::Sub"_zc);
  ZC_EXPECT(arguments[1] == "dyn app::child::Other"_zc);
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
