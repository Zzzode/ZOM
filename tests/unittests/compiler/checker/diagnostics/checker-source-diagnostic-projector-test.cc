// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/diagnostics/checker-source-diagnostic-projector.h"

#include "compiler/ast/generated/node-traverse.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "zc/core/function.h"
#include "zc/core/memory.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker {
namespace {

class RendererFixture final {
public:
  explicit RendererFixture(zc::StringPtr source = "class RecoveryOwner<T> {}\n"_zc)
      : renderSession(source) {
    auto issuedContext = factory.issue();
    ZC_REQUIRE(issuedContext != zc::none);
    ZC_IF_SOME(value, issuedContext) { context = value; }
    auto createdInterner = identity::IdentityInternerSet::create(factory, context);
    ZC_REQUIRE(createdInterner != zc::none);
    ZC_IF_SOME(value, createdInterner) {
      identities = zc::heap<identity::IdentityInternerSet>(zc::mv(value));
    }
    auto token = factory.issueSemanticTypeStoreConstructionToken(context);
    ZC_REQUIRE(token != zc::none);
    ZC_IF_SOME(value, token) {
      semanticTypes = zc::heap<type::SemanticTypeStore>(zc::mv(value), *identities);
    }
    i32 = intern(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
    str = intern(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Str}));
  }

  identity::SemanticTypeId intern(type::semantic::TypeData&& data) {
    auto canonical = semanticTypes->canonicalizeClosed(zc::mv(data));
    ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
    auto result = semanticTypes->intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    ZC_REQUIRE(result.is<type::SemanticTypeInterned>());
    return result.get<type::SemanticTypeInterned>().id;
  }

  zc::String render(const checked::CheckerDisplayArgument& argument) const {
    return renderCheckerDisplayArgument(argument, renderSession.identityAuthority(),
                                        renderSession.semanticTypes());
  }

  identity::SemanticTypeId renderIntern(type::semantic::TypeData&& data) const {
    auto canonical = renderSession.semanticTypes().canonicalizeClosed(zc::mv(data));
    ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
    auto result = renderSession.semanticTypes().intern(
        zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    ZC_REQUIRE(result.is<type::SemanticTypeInterned>());
    return result.get<type::SemanticTypeInterned>().id;
  }

  identity::DefId renderDefinition() const noexcept { return renderSession.owner(); }

  const identity::GenericParameterKey& renderGenericParameter() const {
    for (const auto& module : renderSession.identityAuthority().modules()) {
      for (const auto& parameter : module.definitions().identities().genericParameters()) {
        return parameter.key();
      }
    }
    ZC_UNREACHABLE
  }

  identity::SemanticContextFactory factory;
  identity::SemanticContextBrand context;
  zc::Own<identity::IdentityInternerSet> identities;
  zc::Own<type::SemanticTypeStore> semanticTypes;
  identity::SemanticTypeId i32;
  identity::SemanticTypeId str;
  tests::checker_fixture::CheckerAuthoritySession renderSession;
};

identity::SemanticIdentifier identifier(zc::StringPtr text) {
  auto result = identity::SemanticIdentifier::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid diagnostic identifier fixture");
}

checked::CheckerDisplayArgument integerArgument(
    uint8_t high, uint8_t low, signature::IntegerSign sign = signature::IntegerSign::NonNegative) {
  uint8_t bytes[] = {high, low};
  return checked::CheckerDisplayArgument(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::integer(
          signature::CanonicalInteger{sign, zc::heapArray<uint8_t>(zc::arrayPtr(bytes))})});
}

bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  if (left.size() != right.size()) return false;
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index] != right[index]) return false;
  }
  return true;
}

}  // namespace

ZC_TEST("CheckerSourceDiagnosticProjector.ProjectsBothInvalidDynUpcastTypes") {
  RendererFixture fixture("interface RecoveryOwner {}\ninterface Target {}\n"_zc);
  const auto& bound = fixture.renderSession.boundModule();
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  const auto addType = [&](identity::DefId definition) {
    const auto type = fixture.renderIntern(type::semantic::TypeData(
        type::semantic::ExistentialTypeData{{definition, {}}, {}, {}, {}}));
    arguments.add(checked::CheckerDisplayArgument(checked::TypeDisplayArg{type, zc::none}));
  };
  addType(fixture.renderDefinition());
  for (const auto& definition : bound.definitions().definitions()) {
    if (definition.record.name() == "Target"_zc) addType(definition.definition);
  }
  ZC_REQUIRE(arguments.size() == 2);
  const checked::CheckerFailureRef failure{
      checked::CheckerErrorId::InvalidDynUpcast(),
      checked::CheckerDiagnosticStage::Body,
      bound.tree().root(),
      fixture.renderSession.span(0, 3),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Cast,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      {static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body), 0, 0, 0},
      zc::none};
  auto result =
      projectCheckedFactsSourceFailures(bound, fixture.renderSession.identityAuthority(),
                                        fixture.renderSession.semanticTypes(), {&failure, 1});
  ZC_REQUIRE(result.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& facts = result.get<diagnostics::SemanticDiagnosticFactBatch>().facts;
  ZC_REQUIRE(facts.size() == 1);
  ZC_EXPECT(facts[0].code() == diagnostics::DiagID::InvalidDynUpcast);
  ZC_REQUIRE(facts[0].arguments().size() == 2);
  ZC_EXPECT(facts[0].arguments()[0] == "dyn app::RecoveryOwner"_zc);
  ZC_EXPECT(facts[0].arguments()[1] == "dyn app::Target"_zc);
}

ZC_TEST("CheckerSourceDiagnosticProjector.ProjectsTypedAssociatedTypeProjectionFailures") {
  RendererFixture fixture(
      "interface RecoveryOwner { type Item; }\n"
      "interface Stream { type Item; }\n"_zc);
  const auto& bound = fixture.renderSession.boundModule();
  auto owner = fixture.renderSession.identityAuthority().definition(fixture.renderDefinition());
  ZC_REQUIRE(owner != zc::none);
  zc::Vector<identity::DefId> candidates;
  zc::Maybe<identity::DefId> declaredItem;
  for (const auto& definition : bound.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::AssociatedType) continue;
    candidates.add(definition.definition);
    for (const auto& enclosing : definition.record.owners()) {
      ZC_IF_SOME(key, enclosing.definitionKey()) {
        if (key == ZC_ASSERT_NONNULL(owner).key()) declaredItem = definition.definition;
      }
    }
  }
  ZC_REQUIRE(candidates.size() == 2);
  ZC_REQUIRE(declaredItem != zc::none);
  const auto subject = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));

  zc::Vector<signature::SignatureSourceArgument> missingArguments;
  missingArguments.add(signature::SignatureSourceArgument(
      signature::SignatureDefinitionDisplayArg{ZC_ASSERT_NONNULL(declaredItem)}));
  missingArguments.add(
      signature::SignatureSourceArgument(signature::SignatureTypeDisplayArg{subject}));
  zc::Vector<signature::SignatureSourceArgument> ambiguousArguments;
  ambiguousArguments.add(signature::SignatureSourceArgument(
      signature::SignatureIdentifierDisplayArg{identifier("Item"_zc)}));
  ambiguousArguments.add(
      signature::SignatureSourceArgument(signature::SignatureTypeDisplayArg{subject}));

  signature::SignatureFactsSourceRejected rejected;
  rejected.failures.add(signature::SignatureSourceFailureRef{
      signature::SignatureSourceDiagnostic::NoAssociatedTypeProjection,
      bound.tree().root(),
      fixture.renderSession.span(0, 3),
      zc::mv(missingArguments),
      {0, 0, 0}});
  rejected.failures.add(signature::SignatureSourceFailureRef{
      signature::SignatureSourceDiagnostic::AmbiguousAssociatedTypeProjection,
      bound.tree().root(),
      fixture.renderSession.span(0, 3),
      zc::mv(ambiguousArguments),
      {0, 0, 0},
      zc::mv(candidates)});

  auto result = projectSignatureSourceDiagnostics(bound, fixture.renderSession.identityAuthority(),
                                                  fixture.renderSession.semanticTypes(), rejected);
  ZC_REQUIRE(result.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& facts = result.get<diagnostics::SemanticDiagnosticFactBatch>().facts;
  ZC_REQUIRE(facts.size() == 2);
  ZC_EXPECT(facts[0].code() == diagnostics::DiagID::NoAssociatedTypeProjection);
  ZC_REQUIRE(facts[0].arguments().size() == 2);
  ZC_EXPECT(facts[0].arguments()[0] == "app::RecoveryOwner::Item"_zc);
  ZC_EXPECT(facts[0].arguments()[1] == "i32"_zc);
  ZC_EXPECT(facts[0].secondary().size() == 0);

  ZC_EXPECT(facts[1].code() == diagnostics::DiagID::AmbiguousAssociatedTypeProjection);
  ZC_REQUIRE(facts[1].arguments().size() == 2);
  ZC_EXPECT(facts[1].arguments()[0] == "`Item`"_zc);
  ZC_EXPECT(facts[1].arguments()[1] == "i32"_zc);
  ZC_REQUIRE(facts[1].secondary().size() == 2);
  for (const auto& note : facts[1].secondary()) {
    ZC_EXPECT(note.role() == diagnostics::DiagnosticSecondaryRole::Note);
    ZC_EXPECT(note.code() == diagnostics::DiagID::AssociatedTypeCandidateHere);
    ZC_EXPECT(note.arguments().size() == 0);
  }
}

ZC_TEST("CheckerSourceDiagnosticProjector.AttachesPreviousImplHereNote") {
  RendererFixture fixture;
  const auto& bound = fixture.renderSession.boundModule();
  const auto subject = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  zc::Vector<signature::SignatureSourceArgument> arguments;
  arguments.add(signature::SignatureSourceArgument(
      signature::SignatureDefinitionDisplayArg{fixture.renderDefinition()}));
  arguments.add(signature::SignatureSourceArgument(signature::SignatureTypeDisplayArg{subject}));
  signature::SignatureFactsSourceRejected rejected;
  rejected.failures.add(
      signature::SignatureSourceFailureRef{signature::SignatureSourceDiagnostic::ConflictingImpl,
                                           bound.tree().root(),
                                           fixture.renderSession.span(3, 6),
                                           zc::mv(arguments),
                                           {0, 0, 0},
                                           {},
                                           zc::none,
                                           fixture.renderSession.span(0, 3)});

  auto result = projectSignatureSourceDiagnostics(bound, fixture.renderSession.identityAuthority(),
                                                  fixture.renderSession.semanticTypes(), rejected);
  ZC_REQUIRE(result.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& facts = result.get<diagnostics::SemanticDiagnosticFactBatch>().facts;
  ZC_REQUIRE(facts.size() == 1);
  ZC_EXPECT(facts[0].code() == diagnostics::DiagID::ConflictingImpl);
  ZC_REQUIRE(facts[0].secondary().size() == 1);
  const auto& note = facts[0].secondary()[0];
  ZC_EXPECT(note.role() == diagnostics::DiagnosticSecondaryRole::Note);
  ZC_EXPECT(note.code() == diagnostics::DiagID::PreviousImplHere);
  ZC_EXPECT(note.arguments().size() == 0);
}

ZC_TEST("CheckerSourceDiagnosticProjector.RejectsIdentifierInPlaceOfProjectionDefinition") {
  RendererFixture fixture;
  const auto& bound = fixture.renderSession.boundModule();
  const auto subject = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  zc::Vector<signature::SignatureSourceArgument> arguments;
  arguments.add(signature::SignatureSourceArgument(
      signature::SignatureIdentifierDisplayArg{identifier("Item"_zc)}));
  arguments.add(signature::SignatureSourceArgument(signature::SignatureTypeDisplayArg{subject}));
  signature::SignatureFactsSourceRejected rejected;
  rejected.failures.add(signature::SignatureSourceFailureRef{
      signature::SignatureSourceDiagnostic::NoAssociatedTypeProjection,
      bound.tree().root(),
      fixture.renderSession.span(0, 3),
      zc::mv(arguments),
      {0, 0, 0}});

  auto result = projectSignatureSourceDiagnostics(bound, fixture.renderSession.identityAuthority(),
                                                  fixture.renderSession.semanticTypes(), rejected);
  ZC_REQUIRE(result.is<diagnostics::SemanticDiagnosticBatchProjectionFailure>());
  ZC_EXPECT(result.get<diagnostics::SemanticDiagnosticBatchProjectionFailure>() ==
            diagnostics::SemanticDiagnosticBatchProjectionFailure::InvalidFactProjection);
}

ZC_TEST("CheckerSourceDiagnosticProjector.PublishesVerifiedProjectionWithMixedAnnotations") {
  using namespace checked;
  RendererFixture fixture(
      "interface Iterator { type Item; }\n"
      "interface Stream { type Item; }\n"
      "struct Box {}\n"
      "struct Empty {}\n"
      "fn RecoveryOwner() -> i32 {\n"
      "    let value: Box::Item = 1;\n"
      "    let missing: <Empty as Iterator>::Item = 1;\n"
      "    return value;\n"
      "}\n"_zc);
  const auto& session = fixture.renderSession;
  const auto& bound = session.boundModule();
  const auto& identities = session.identityAuthority();
  const auto& parsed = bound.parsedModule();
  const auto& tree = bound.tree();
  ast::NodeId projectionNode;
  ast::NodeId missingProjectionNode;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::AssociatedTypeProjectionExpr) {
      missingProjectionNode = node;
    } else if (syntax.kind == ast::SyntaxKind::NamedTypeExpr) {
      const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
      if (tree.contains(path) && tree.node(path).kind == ast::SyntaxKind::ModulePath &&
          tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord] > 1) {
        projectionNode = node;
      }
    }
  });
  ZC_REQUIRE(static_cast<bool>(projectionNode));
  ZC_REQUIRE(static_cast<bool>(missingProjectionNode));
  auto span = parsed.spanFor(tree.node(projectionNode).range);
  ZC_REQUIRE(span != zc::none);
  zc::Vector<identity::DefId> candidates;
  zc::Maybe<identity::DefId> iteratorItem;
  for (const auto& declaration : bound.definitions().definitions()) {
    if (declaration.record.kind() != identity::DefinitionKind::AssociatedType) continue;
    candidates.add(declaration.definition);
    for (const auto& enclosing : declaration.record.owners()) {
      ZC_IF_SOME(key, enclosing.definitionKey()) {
        ZC_IF_SOME(owner, identities.definition(key)) {
          if (owner.record().name() == "Iterator"_zc) iteratorItem = declaration.definition;
        }
      }
    }
  }
  ZC_REQUIRE(candidates.size() == 2);
  ZC_REQUIRE(iteratorItem != zc::none);
  const auto module = identities.module(bound.module());
  ZC_REQUIRE(module != zc::none);
  const auto& moduleKey = ZC_ASSERT_NONNULL(module).key();
  const auto moduleBytes = moduleKey.encode();
  const auto& fingerprint = bound.semanticFingerprint();
  const auto signatureRevision = signature::SignatureFactsRevision::computeFramed(
      fingerprint.digest(), moduleBytes.asPtr(), parsed.contentDigest(), parsed.contentDigest(),
      parsed.contentDigest(), {}, {}, {});
  const auto importRevision = cross_module::ImportedSignatureViewRevision::computeFramed(
      fingerprint.digest(), moduleBytes.asPtr(), {});
  const auto coherenceRevision = cross_module::CoherenceViewRevision::computeFramed(
      fingerprint.digest(), parsed.contentDigest(), {}, {}, {});
  ZC_REQUIRE(signatureRevision != zc::none);
  ZC_REQUIRE(importRevision != zc::none);
  ZC_REQUIRE(coherenceRevision != zc::none);
  const auto subject = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  constexpr auto stage = CheckerDiagnosticStage::Body;
  const auto ownerDeclaration = identities.definitionDeclaration(session.owner());
  ZC_REQUIRE(ownerDeclaration != zc::none);
  const auto ownerOrdinal = tree.lastSchemaPreorder(ZC_ASSERT_NONNULL(ownerDeclaration).node);
  ZC_REQUIRE(ownerOrdinal != zc::none);

  const auto missing = CheckerErrorId::NoAssociatedTypeProjection();
  const auto ambiguous = CheckerErrorId::AmbiguousAssociatedTypeProjection();
  const auto verify = [&](CheckerErrorId diagnostic,
                          zc::FunctionParam<void(CheckedFactsSourceRejected&)> mutate) {
    const auto primaryNode = diagnostic == missing ? missingProjectionNode : projectionNode;
    const auto primarySpan = parsed.spanFor(tree.node(primaryNode).range);
    const auto siteOrdinal = tree.lastSchemaPreorder(primaryNode);
    ZC_REQUIRE(primarySpan != zc::none);
    ZC_REQUIRE(siteOrdinal != zc::none);
    const CheckerEmitterOrdinal ordinal{static_cast<uint8_t>(stage),
                                        ZC_ASSERT_NONNULL(ownerOrdinal),
                                        ZC_ASSERT_NONNULL(siteOrdinal), 0};
    auto context = inference::InferenceRecoveryContext::create(
        identities, session.brands(), parsed.source(),
        inference::InferenceOwner::callableBody(session.owner()));
    ZC_REQUIRE(context.is<zc::Own<inference::InferenceRecoveryContext>>());
    auto recovery = zc::mv(context).get<zc::Own<inference::InferenceRecoveryContext>>();
    auto issued = recovery->issueRoot(ordinal, primaryNode, ZC_ASSERT_NONNULL(primarySpan),
                                      inference::RecoveryClass::FailedProjection);
    auto finished = recovery->finish();
    ZC_REQUIRE(issued.is<TypeErrorId>());
    ZC_REQUIRE(finished.is<inference::InferenceRecoveryRecovered>());

    CheckedFactsSourceRejected rejection;
    rejection.recoveryLedgers.add(
        zc::mv(finished).get<inference::InferenceRecoveryRecovered>().ledger);
    zc::Vector<CheckerDisplayArgument> arguments;
    zc::Vector<CheckerNoteRef> notes;
    if (diagnostic == missing) {
      arguments.add(CheckerDisplayArgument(DefinitionDisplayArg{ZC_ASSERT_NONNULL(iteratorItem)}));
    } else {
      arguments.add(CheckerDisplayArgument(IdentifierDisplayArg{identifier("Item"_zc)}));
      for (const auto candidate : candidates) {
        const auto declaration = identities.definitionDeclaration(candidate);
        ZC_REQUIRE(declaration != zc::none);
        notes.add(CheckerNoteRef{CheckerNoteId::AssociatedTypeCandidateHere(),
                                 ZC_ASSERT_NONNULL(declaration).source.clone(),
                                 {},
                                 candidate});
      }
    }
    arguments.add(CheckerDisplayArgument(TypeDisplayArg{subject, zc::none}));
    rejection.failures.add(
        CheckerFailureRef{diagnostic, stage, primaryNode, ZC_ASSERT_NONNULL(primarySpan).clone(),
                          zc::mv(arguments), zc::mv(notes), CheckerDiagnosticProducer::Projection,
                          CheckerRecoveryPolicy(CreateRootRecoveryPolicy{
                              CheckerRecoveryClass::FailedProjection, true}),
                          ordinal, issued.get<TypeErrorId>()});
    mutate(rejection);
    const CheckedFactsVerificationInput input{bound.semanticContext(),
                                              fingerprint,
                                              bound.module(),
                                              parsed.source(),
                                              parsed.contentDigest(),
                                              parsed.receipt(),
                                              ZC_ASSERT_NONNULL(signatureRevision),
                                              ZC_ASSERT_NONNULL(importRevision),
                                              ZC_ASSERT_NONNULL(coherenceRevision),
                                              moduleKey.crate().semanticOptions(),
                                              {},
                                              {},
                                              {},
                                              {},
                                              {},
                                              rejection.failures.asPtr(),
                                              {},
                                              {},
                                              identities,
                                              session.semanticTypes()};
    return VerifiedBodyProjectionFailure::verify(zc::mv(rejection), input);
  };
  const auto verifyFailure = [&](CheckerErrorId diagnostic,
                                 zc::FunctionParam<void(CheckerFailureRef&)> mutate) {
    return verify(diagnostic, [&](CheckedFactsSourceRejected& rejection) {
      mutate(rejection.failures.front());
    });
  };
  auto unchanged = [](CheckedFactsSourceRejected&) {};
  auto proof = verify(missing, unchanged);
  ZC_REQUIRE(proof != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(proof).failure().recovery != zc::none);
  auto ambiguousProof = verify(ambiguous, unchanged);
  ZC_REQUIRE(ambiguousProof != zc::none);
  ZC_ASSERT_NONNULL(proof) = zc::mv(ZC_ASSERT_NONNULL(ambiguousProof));
  ZC_EXPECT(ZC_ASSERT_NONNULL(proof).failure().recovery != zc::none);

  const CheckerErrorId errors[] = {missing, ambiguous};
  for (const auto diagnostic : errors) {
    ZC_EXPECT(verifyFailure(diagnostic, [](CheckerFailureRef& failure) {
                failure.stage = CheckerDiagnosticStage::Signature;
                failure.emitterOrdinal.stageTag = static_cast<uint8_t>(failure.stage);
              }) == zc::none);
    ZC_EXPECT(verifyFailure(diagnostic, [](CheckerFailureRef& failure) {
                failure.producer = CheckerDiagnosticProducer::Obligation;
              }) == zc::none);
    ZC_EXPECT(verifyFailure(diagnostic, [](CheckerFailureRef& failure) {
                failure.recoveryPolicy = CheckerRecoveryPolicy(
                    CreateRootRecoveryPolicy{CheckerRecoveryClass::FailedObligation, true});
              }) == zc::none);
    ZC_EXPECT(verifyFailure(diagnostic, [](CheckerFailureRef& failure) {
                failure.recoveryPolicy = CheckerRecoveryPolicy(
                    CreateRootRecoveryPolicy{CheckerRecoveryClass::FailedProjection, false});
              }) == zc::none);
    ZC_EXPECT(verifyFailure(diagnostic, [&](CheckerFailureRef& failure) {
                failure.arguments[0] =
                    failure.diagnostic == missing
                        ? CheckerDisplayArgument(IdentifierDisplayArg{identifier("Item"_zc)})
                        : CheckerDisplayArgument(
                              DefinitionDisplayArg{ZC_ASSERT_NONNULL(iteratorItem)});
              }) == zc::none);
    ZC_EXPECT(verifyFailure(diagnostic, [](CheckerFailureRef& failure) {
                failure.arguments[1] = CheckerDisplayArgument(
                    PrimitiveTypeDisplayArg{type::semantic::PrimitiveKind::I32});
              }) == zc::none);
  }
  ZC_EXPECT(verifyFailure(ambiguous, [](CheckerFailureRef& failure) {
              failure.notes[0].arguments.add(CheckerDisplayArgument(CountDisplayArg{0}));
            }) == zc::none);
  ZC_EXPECT(verifyFailure(ambiguous, [](CheckerFailureRef& failure) {
              failure.notes[0].causeDefinition = zc::none;
            }) == zc::none);
  ZC_EXPECT(verifyFailure(ambiguous, [&](CheckerFailureRef& failure) {
              failure.notes[0].causeDefinition = session.owner();
            }) == zc::none);
  ZC_EXPECT(verifyFailure(ambiguous, [](CheckerFailureRef& failure) {
              failure.notes[0].span = failure.primarySpan.clone();
            }) == zc::none);
  ZC_EXPECT(verifyFailure(ambiguous, [&](CheckerFailureRef& failure) {
              failure.diagnostic = missing;
              failure.arguments[0] =
                  CheckerDisplayArgument(DefinitionDisplayArg{ZC_ASSERT_NONNULL(iteratorItem)});
            }) == zc::none);
  ZC_EXPECT(verify(ambiguous, [](CheckedFactsSourceRejected& rejection) {
              rejection.recoveryLedgers.clear();
            }) == zc::none);
  ZC_EXPECT(verifyFailure(ambiguous, [](CheckerFailureRef& failure) {
              failure.diagnostic = CheckerErrorId::MemberNotFound();
            }) == zc::none);

  zc::Vector<signature::SignatureSourceArgument> arguments;
  arguments.add(signature::SignatureSourceArgument(
      signature::SignatureIdentifierDisplayArg{identifier("Item"_zc)}));
  arguments.add(signature::SignatureSourceArgument(signature::SignatureTypeDisplayArg{subject}));
  signature::SignatureFactsSourceRejected rejected;
  rejected.failures.add(signature::SignatureSourceFailureRef{
      signature::SignatureSourceDiagnostic::AmbiguousAssociatedTypeProjection,
      projectionNode,
      ZC_ASSERT_NONNULL(span).clone(),
      zc::mv(arguments),
      {0, 0, 0},
      {},
      zc::mv(proof)});
  rejected.failures.add(signature::SignatureSourceFailureRef{
      signature::SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
      projectionNode,
      ZC_ASSERT_NONNULL(span).clone(),
      {},
      {0, 0, 0}});
  auto projected =
      projectSignatureSourceDiagnostics(bound, identities, session.semanticTypes(), rejected);
  ZC_REQUIRE(projected.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& batch = projected.get<diagnostics::SemanticDiagnosticFactBatch>();
  const auto& facts = batch.facts;
  ZC_REQUIRE(facts.size() == 2);
  ZC_EXPECT(facts[0].occurrence().semanticDomain() ==
            diagnostics::SemanticDiagnosticDomain::Checker);
  const auto path = facts[0].occurrence().semanticEventPath();
  ZC_REQUIRE(path.size() >= 2);
  ZC_EXPECT(path[0] == static_cast<uint8_t>(stage));
  ZC_EXPECT(path[1] == static_cast<uint8_t>(CheckerDiagnosticProducer::Projection));
  ZC_REQUIRE(facts[0].secondary().size() == 2);
  ZC_REQUIRE(batch.provenance.size() == 4);
  for (size_t i = 0; i < candidates.size(); ++i) {
    const auto& note = facts[0].secondary()[i];
    const auto& provenance = batch.provenance[i + 1];
    const auto declaration = identities.definitionDeclaration(candidates[i]);
    ZC_REQUIRE(declaration != zc::none);
    ZC_EXPECT(note.code() == diagnostics::DiagID::AssociatedTypeCandidateHere);
    ZC_EXPECT(provenance.key == note.provenance());
    ZC_EXPECT(provenance.range.byteStart == ZC_ASSERT_NONNULL(declaration).source.byteStart());
  }
  ZC_EXPECT(facts[1].occurrence().semanticDomain() ==
            diagnostics::SemanticDiagnosticDomain::Signature);
}

ZC_TEST("CheckerSourceDiagnosticProjector.RendersEveryStructuredDisplayVariant") {
  RendererFixture fixture;
  zc::Vector<identity::SemanticTypeId> elements;
  const auto i32 = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  const auto str = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Str}));
  elements.add(i32);
  elements.add(str);
  const auto tuple = fixture.renderIntern(
      type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(elements)}));
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  checked::CheckerDisplayArgument typeArgument(checked::TypeDisplayArg{tuple, zc::mv(noAlias)});
  ZC_EXPECT(fixture.render(typeArgument) == "(i32, str)"_zc);

  const auto genericType = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::TypeParameterTypeData{fixture.renderGenericParameter().clone()}));
  zc::Maybe<identity::SemanticIdentifier> noGenericAlias;
  checked::CheckerDisplayArgument genericArgument(
      checked::TypeDisplayArg{genericType, zc::mv(noGenericAlias)});
  ZC_EXPECT(fixture.render(genericArgument) == "<type-parameter#0>"_zc);

  checked::CheckerDisplayArgument primitiveTypeArgument(
      checked::PrimitiveTypeDisplayArg{type::semantic::PrimitiveKind::U64});
  ZC_EXPECT(fixture.render(primitiveTypeArgument) == "u64"_zc);

  checked::CheckerDisplayArgument definitionArgument(
      checked::DefinitionDisplayArg{fixture.renderDefinition()});
  ZC_EXPECT(fixture.render(definitionArgument) == "app::RecoveryOwner"_zc);

  checked::CheckerDisplayArgument identifierArgument(
      checked::IdentifierDisplayArg{identifier("value"_zc)});
  ZC_EXPECT(fixture.render(identifierArgument) == "`value`"_zc);

  checked::CheckerDisplayArgument countArgument(checked::CountDisplayArg{7});
  ZC_EXPECT(fixture.render(countArgument) == "7"_zc);

  checked::CheckerDisplayArgument constraintArgument(
      checked::ConstraintContextDisplayArg{checked::ConstraintReasonKind::ConditionalJoin});
  ZC_EXPECT(fixture.render(constraintArgument) == "conditional-join"_zc);

  checked::CheckerDisplayArgument operatorArgument(
      checked::OperatorDisplayArg{OperatorKind(PrimitiveOperation::Add)});
  ZC_EXPECT(fixture.render(operatorArgument) == "+"_zc);

  auto literalArgument = integerArgument(0x01, 0x00);
  ZC_EXPECT(fixture.render(literalArgument) == "256"_zc);

  zc::Vector<checked::PatternConstructor> patterns;
  patterns.add(checked::PatternConstructor(checked::WildcardPattern{}));
  patterns.add(checked::PatternConstructor(
      checked::LiteralPattern{checked::CanonicalLiteral::integer(signature::CanonicalInteger{
          signature::IntegerSign::NonNegative, zc::heapArray<uint8_t>(1, uint8_t{7})})}));
  patterns.add(checked::PatternConstructor(checked::TuplePattern{2}));
  zc::Vector<identity::SemanticIdentifier> fields;
  fields.add(identifier("left"_zc));
  fields.add(identifier("right"_zc));
  patterns.add(checked::PatternConstructor(checked::ObjectPattern{zc::mv(fields)}));
  patterns.add(checked::PatternConstructor(checked::UnionAlternativePattern{1, i32}));
  patterns.add(
      checked::PatternConstructor(checked::EnumVariantPattern{fixture.renderDefinition()}));
  patterns.add(checked::PatternConstructor(checked::NominalPattern{fixture.renderDefinition()}));
  checked::CheckerDisplayArgument patternsArgument(checked::PatternsDisplayArg{zc::mv(patterns)});
  ZC_EXPECT(fixture.render(patternsArgument) ==
            "_, 7, (..arity=2), {left,right}, union[1]: i32, "
            "app::RecoveryOwner, app::RecoveryOwner"_zc);
}

ZC_TEST("CheckerDisplayArgumentCodec.DiscriminatesAndValidatesPrimitiveTypePayload") {
  RendererFixture fixture;
  checked::CheckerDisplayArgument u64(
      checked::PrimitiveTypeDisplayArg{type::semantic::PrimitiveKind::U64});
  checked::CheckerDisplayArgument f64(
      checked::PrimitiveTypeDisplayArg{type::semantic::PrimitiveKind::F64});
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  checked::CheckerDisplayArgument internedU64(checked::TypeDisplayArg{
      fixture.renderIntern(type::semantic::TypeData(
          type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::U64})),
      zc::mv(noAlias)});
  auto u64Record = checked::CheckedFactsCanonicalCodec::encodeDisplayArgument(
      u64, fixture.renderSession.module(), fixture.renderSession.identityAuthority(),
      fixture.renderSession.semanticTypes());
  auto f64Record = checked::CheckedFactsCanonicalCodec::encodeDisplayArgument(
      f64, fixture.renderSession.module(), fixture.renderSession.identityAuthority(),
      fixture.renderSession.semanticTypes());
  auto internedRecord = checked::CheckedFactsCanonicalCodec::encodeDisplayArgument(
      internedU64, fixture.renderSession.module(), fixture.renderSession.identityAuthority(),
      fixture.renderSession.semanticTypes());
  ZC_REQUIRE(u64Record != zc::none);
  ZC_REQUIRE(f64Record != zc::none);
  ZC_REQUIRE(internedRecord != zc::none);
  ZC_IF_SOME(left, u64Record) {
    ZC_IF_SOME(right, f64Record) { ZC_EXPECT(!sameBytes(left.asPtr(), right.asPtr())); }
    ZC_IF_SOME(otherVariant, internedRecord) {
      ZC_EXPECT(!sameBytes(left.asPtr(), otherVariant.asPtr()));
    }
  }

  checked::CheckerDisplayArgument invalid(
      checked::PrimitiveTypeDisplayArg{static_cast<type::semantic::PrimitiveKind>(0xff)});
  ZC_EXPECT(checked::CheckedFactsCanonicalCodec::encodeDisplayArgument(
                invalid, fixture.renderSession.module(), fixture.renderSession.identityAuthority(),
                fixture.renderSession.semanticTypes()) == zc::none);
}

ZC_TEST("CheckerSourceDiagnosticProjector.RendersCanonicalScalarValues") {
  RendererFixture fixture;
  auto negative = integerArgument(0x01, 0x00, signature::IntegerSign::Negative);
  ZC_EXPECT(fixture.render(negative) == "-256"_zc);

  checked::CheckerDisplayArgument floating(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::float32(0x3fc00000)});
  ZC_EXPECT(fixture.render(floating) == "1.5"_zc);

  checked::CheckerDisplayArgument boolean(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::boolean(true)});
  ZC_EXPECT(fixture.render(boolean) == "true"_zc);

  checked::CheckerDisplayArgument character(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::character(0x202e)});
  ZC_EXPECT(fixture.render(character) == "'\\u{202E}'"_zc);

  uint8_t bytes[] = {'a', '"', '\n'};
  checked::CheckerDisplayArgument string(checked::LiteralDisplayArg{
      checked::CanonicalLiteral::string(zc::heapArray<uint8_t>(zc::arrayPtr(bytes)))});
  ZC_EXPECT(fixture.render(string) == "\"a\\\"\\u{A}\""_zc);

  checked::CheckerDisplayArgument null(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::null()});
  ZC_EXPECT(fixture.render(null) == "null"_zc);
  checked::CheckerDisplayArgument unit(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::unit()});
  ZC_EXPECT(fixture.render(unit) == "unit"_zc);

  checked::CheckerDisplayArgument zero(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::integer(signature::CanonicalInteger{
          signature::IntegerSign::NonNegative, zc::heapArray<uint8_t>(0)})});
  ZC_EXPECT(fixture.render(zero) == "0"_zc);
  checked::CheckerDisplayArgument floating64(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::float64(0x4004000000000000)});
  ZC_EXPECT(fixture.render(floating64) == "2.5"_zc);
  checked::CheckerDisplayArgument falseValue(
      checked::LiteralDisplayArg{checked::CanonicalLiteral::boolean(false)});
  ZC_EXPECT(fixture.render(falseValue) == "false"_zc);
}

ZC_TEST("CheckerSourceDiagnosticProjector.RendersAggregateCanonicalValues") {
  RendererFixture fixture;
  const auto literal = [&](signature::CanonicalConstValue&& value) {
    return fixture.render(
        checked::CheckerDisplayArgument(checked::LiteralDisplayArg{zc::mv(value)}));
  };
  const auto integer = [](uint8_t value) {
    return signature::CanonicalConstValue::integer(signature::CanonicalInteger{
        signature::IntegerSign::NonNegative, zc::heapArray<uint8_t>(1, value)});
  };

  zc::Vector<signature::CanonicalConstValue> tupleValues;
  tupleValues.add(integer(1));
  tupleValues.add(integer(2));
  ZC_EXPECT(literal(signature::CanonicalConstValue::tuple(zc::mv(tupleValues))) == "(1, 2)"_zc);

  zc::Vector<signature::CanonicalConstValue> arrayValues;
  arrayValues.add(signature::CanonicalConstValue::boolean(true));
  arrayValues.add(signature::CanonicalConstValue::boolean(false));
  ZC_EXPECT(literal(signature::CanonicalConstValue::array(zc::mv(arrayValues))) ==
            "[true, false]"_zc);

  zc::Vector<signature::ConstObjectField> fields;
  fields.add(signature::ConstObjectField{identifier("field"_zc), integer(3)});
  ZC_EXPECT(literal(signature::CanonicalConstValue::object(zc::mv(fields))) == "{field: 3}"_zc);

  zc::Vector<signature::CanonicalConstValue> payload;
  payload.add(integer(4));
  ZC_EXPECT(literal(signature::CanonicalConstValue::enumeration(
                fixture.renderDefinition(), zc::mv(payload))) == "app::RecoveryOwner(4)"_zc);
}

ZC_TEST("CheckerSourceDiagnosticProjector.RendersEveryPrimitiveSpelling") {
  RendererFixture fixture;
  struct PrimitiveExpectation final {
    type::semantic::PrimitiveKind kind;
    zc::StringPtr text;
  };
  const PrimitiveExpectation expectations[] = {
      {type::semantic::PrimitiveKind::I8, "i8"_zc},
      {type::semantic::PrimitiveKind::I16, "i16"_zc},
      {type::semantic::PrimitiveKind::I32, "i32"_zc},
      {type::semantic::PrimitiveKind::I64, "i64"_zc},
      {type::semantic::PrimitiveKind::U8, "u8"_zc},
      {type::semantic::PrimitiveKind::U16, "u16"_zc},
      {type::semantic::PrimitiveKind::U32, "u32"_zc},
      {type::semantic::PrimitiveKind::U64, "u64"_zc},
      {type::semantic::PrimitiveKind::Isize, "isize"_zc},
      {type::semantic::PrimitiveKind::Usize, "usize"_zc},
      {type::semantic::PrimitiveKind::F32, "f32"_zc},
      {type::semantic::PrimitiveKind::F64, "f64"_zc},
      {type::semantic::PrimitiveKind::Bool, "bool"_zc},
      {type::semantic::PrimitiveKind::Char, "char"_zc},
      {type::semantic::PrimitiveKind::Str, "str"_zc},
      {type::semantic::PrimitiveKind::Unit, "unit"_zc},
      {type::semantic::PrimitiveKind::Never, "never"_zc},
      {type::semantic::PrimitiveKind::Any, "any"_zc},
      {type::semantic::PrimitiveKind::Null, "null"_zc},
  };
  for (const auto expectation : expectations) {
    ZC_EXPECT(fixture.render(checked::CheckerDisplayArgument(
                  checked::PrimitiveTypeDisplayArg{expectation.kind})) == expectation.text);
  }
}

ZC_TEST("CheckerSourceDiagnosticProjector.RendersEveryConstraintReason") {
  RendererFixture fixture;
  struct ReasonExpectation final {
    checked::ConstraintReasonKind reason;
    zc::StringPtr text;
  };
  const ReasonExpectation expectations[] = {
      {checked::ConstraintReasonKind::Annotation, "annotation"_zc},
      {checked::ConstraintReasonKind::Initializer, "initializer"_zc},
      {checked::ConstraintReasonKind::Argument, "argument"_zc},
      {checked::ConstraintReasonKind::Return, "return"_zc},
      {checked::ConstraintReasonKind::Assignment, "assignment"_zc},
      {checked::ConstraintReasonKind::ConditionalJoin, "conditional-join"_zc},
      {checked::ConstraintReasonKind::Operator, "operator"_zc},
      {checked::ConstraintReasonKind::Projection, "projection"_zc},
      {checked::ConstraintReasonKind::Bound, "bound"_zc},
      {checked::ConstraintReasonKind::Raises, "raises"_zc},
      {checked::ConstraintReasonKind::Pattern, "pattern"_zc},
      {checked::ConstraintReasonKind::Cast, "cast"_zc},
  };
  for (const auto expectation : expectations) {
    ZC_EXPECT(fixture.render(checked::CheckerDisplayArgument(
                  checked::ConstraintContextDisplayArg{expectation.reason})) == expectation.text);
  }
}

ZC_TEST("CheckerSourceDiagnosticProjector.RendersEveryStructuredSemanticType") {
  RendererFixture fixture;
  const auto i32 = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  const auto str = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Str}));
  const auto renderType = [&](type::semantic::TypeData&& data) {
    zc::Maybe<identity::SemanticIdentifier> noAlias;
    return fixture.render(checked::CheckerDisplayArgument(
        checked::TypeDisplayArg{fixture.renderIntern(zc::mv(data)), zc::mv(noAlias)}));
  };

  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::DynamicArrayTypeData{i32})) ==
            "[i32]"_zc);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::SliceTypeData{i32})) ==
            "slice<i32>"_zc);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::FixedArrayTypeData{i32, 4})) ==
            "[i32; 4]"_zc);

  zc::Vector<identity::SemanticTypeId> parameters;
  parameters.add(i32);
  zc::Maybe<identity::SemanticTypeId> raises(i32);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::FunctionTypeData{
                zc::mv(parameters), str, zc::mv(raises)})) == "(i32) -> str raises i32"_zc);

  zc::Vector<identity::SemanticTypeId> nominalArguments;
  nominalArguments.add(i32);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::NominalTypeData{
                fixture.renderDefinition(), zc::mv(nominalArguments)})) ==
            "app::RecoveryOwner<i32>"_zc);

  zc::Vector<identity::SemanticTypeId> unionAlternatives;
  unionAlternatives.add(i32);
  unionAlternatives.add(str);
  ZC_EXPECT(renderType(type::semantic::TypeData(
                type::semantic::UnionTypeData{zc::mv(unionAlternatives)})) == "i32 | str"_zc);

  zc::Vector<identity::SemanticTypeId> intersectionConjuncts;
  intersectionConjuncts.add(i32);
  intersectionConjuncts.add(str);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::IntersectionTypeData{
                zc::mv(intersectionConjuncts)})) == "i32 & str"_zc);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::ReferenceTypeData{
                type::semantic::Mutability::Mutable, i32})) == "&mut i32"_zc);
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::RawPointerTypeData{
                type::semantic::Mutability::Const, i32})) == "*const i32"_zc);

  zc::Vector<type::semantic::ObjectFieldData> fields;
  fields.add(type::semantic::ObjectFieldData{identifier("field"_zc), i32,
                                             type::semantic::Mutability::Mutable,
                                             type::semantic::FieldPresence::Optional});
  ZC_EXPECT(renderType(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(fields)})) ==
            "{mut field?: i32}"_zc);

  auto nested = i32;
  for (uint32_t depth = 0; depth < 12; ++depth) {
    nested = fixture.renderIntern(
        type::semantic::TypeData(type::semantic::DynamicArrayTypeData{nested}));
  }
  zc::Maybe<identity::SemanticIdentifier> noNestedAlias;
  ZC_EXPECT(fixture.render(checked::CheckerDisplayArgument(checked::TypeDisplayArg{
                nested, zc::mv(noNestedAlias)})) == "[[[[[[[[[[[[...]]]]]]]]]]]]"_zc);
}

ZC_TEST("CheckerSourceDiagnosticProjector.EscapesAndTruncatesSourceHints") {
  RendererFixture fixture;
  const char unicodeIdentifierBytes[] = {
      'c', 'a', 'f', static_cast<char>(0xc3), static_cast<char>(0xa9), '\0'};
  checked::CheckerDisplayArgument quoted(
      checked::IdentifierDisplayArg{identifier(zc::StringPtr(unicodeIdentifierBytes, 5))});
  ZC_EXPECT(fixture.render(quoted) == "`caf\\u{E9}`"_zc);

  auto longAlias =
      identifier("abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrst"_zc);
  zc::Maybe<identity::SemanticIdentifier> alias(zc::mv(longAlias));
  const auto i32 = fixture.renderIntern(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::I32}));
  checked::CheckerDisplayArgument typeArgument(checked::TypeDisplayArg{i32, zc::mv(alias)});
  ZC_EXPECT(fixture.render(typeArgument) ==
            "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl..."_zc);
}

ZC_TEST("CheckerSourceDiagnosticProjector.ProjectsInitializationCycleAndCrossCrateFailures") {
  tests::checker_fixture::CheckerAuthoritySession cycleFixture(R"zom(class RecoveryOwner {}
let first: i32 = second;
let second: i32 = first;
)zom"_zc);
  auto cycleAnalysis =
      analyzeModuleInitialization(cycleFixture.boundModule(), cycleFixture.identityAuthority());
  ZC_REQUIRE(cycleAnalysis != zc::none);
  const auto& cycleValue = ZC_REQUIRE_NONNULL(cycleAnalysis);
  ZC_REQUIRE(!cycleValue.cycles.empty());
  auto projectedCycles = projectInitializationDependencyCycleFailures(
      cycleFixture.boundModule(), cycleFixture.identityAuthority(), cycleValue);
  ZC_REQUIRE(projectedCycles.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& cycleBatch = projectedCycles.get<diagnostics::SemanticDiagnosticFactBatch>();
  ZC_REQUIRE(cycleBatch.facts.size() == cycleValue.cycles.size());
  ZC_EXPECT(cycleBatch.facts[0].code() == diagnostics::DiagID::InitializationDependencyCycle);
  ZC_EXPECT(cycleBatch.provenance.size() >= 2);

  tests::checker_fixture::CheckerAuthoritySession dynamicFixture(R"zom(class RecoveryOwner {}
mut seed: i32 = 1;
mut counter: i32 = seed + 1;
)zom"_zc);
  auto dynamicAnalysis =
      analyzeModuleInitialization(dynamicFixture.boundModule(), dynamicFixture.identityAuthority());
  ZC_REQUIRE(dynamicAnalysis != zc::none);
  const auto& dynamicValue = ZC_REQUIRE_NONNULL(dynamicAnalysis);
  workspace::CrossCrateInitializationCapability capability;
  capability.unsupported = true;
  capability.offendingModule = dynamicValue.module.clone();
  capability.offendingCrate = dynamicValue.module.crate().clone();
  auto projectedCross = projectCrossCrateInitializationFailure(
      dynamicFixture.boundModule(), dynamicFixture.identityAuthority(), dynamicValue, capability);
  ZC_REQUIRE(projectedCross.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& crossBatch = projectedCross.get<diagnostics::SemanticDiagnosticFactBatch>();
  ZC_REQUIRE(crossBatch.facts.size() == 1);
  ZC_EXPECT(crossBatch.facts[0].code() == diagnostics::DiagID::CrossCrateInitializationUnsupported);
  capability.unsupported = false;
  auto invalidCross = projectCrossCrateInitializationFailure(
      dynamicFixture.boundModule(), dynamicFixture.identityAuthority(), dynamicValue, capability);
  ZC_EXPECT(invalidCross.is<diagnostics::SemanticDiagnosticBatchProjectionFailure>());
  ZC_EXPECT(invalidCross.get<diagnostics::SemanticDiagnosticBatchProjectionFailure>() ==
            diagnostics::SemanticDiagnosticBatchProjectionFailure::InvalidFactProjection);
}

ZC_TEST("CheckerSourceDiagnosticProjector.ProjectsMutableGlobalTaskFailures") {
  tests::checker_fixture::CheckerAuthoritySession mutableFixture(R"zom(class RecoveryOwner {}
mut seed: i32 = 1;
)zom"_zc);
  auto mutableAnalysis =
      analyzeModuleInitialization(mutableFixture.boundModule(), mutableFixture.identityAuthority());
  ZC_REQUIRE(mutableAnalysis != zc::none);
  const auto& mutableValue = ZC_REQUIRE_NONNULL(mutableAnalysis);
  ZC_REQUIRE(mutableValue.bindings.size() == 1);
  workspace::MutableGlobalCapability capability;
  capability.unsupported = true;
  capability.offendingModule = mutableValue.module.clone();
  capability.offendingDefinition = mutableValue.bindings[0].definition;
  auto projected = projectMutableGlobalAcrossTasksFailure(
      mutableFixture.boundModule(), mutableFixture.identityAuthority(), mutableValue, capability);
  ZC_REQUIRE(projected.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& batch = projected.get<diagnostics::SemanticDiagnosticFactBatch>();
  ZC_REQUIRE(batch.facts.size() == 1);
  ZC_EXPECT(batch.facts[0].code() == diagnostics::DiagID::MutableGlobalAcrossTasks);
  ZC_EXPECT(batch.provenance.size() >= 1);

  capability.offendingTaskConstruct = true;
  capability.offendingDefinition = zc::none;
  capability.offendingSpan = mutableFixture.span(0, 1);
  auto projectedTask = projectMutableGlobalAcrossTasksFailure(
      mutableFixture.boundModule(), mutableFixture.identityAuthority(), mutableValue, capability);
  ZC_REQUIRE(projectedTask.is<diagnostics::SemanticDiagnosticFactBatch>());
  const auto& taskBatch = projectedTask.get<diagnostics::SemanticDiagnosticFactBatch>();
  ZC_REQUIRE(taskBatch.facts.size() == 1);
  ZC_EXPECT(taskBatch.facts[0].code() == diagnostics::DiagID::MutableGlobalAcrossTasks);
  ZC_EXPECT(taskBatch.provenance.size() >= 1);

  capability.offendingTaskConstruct = false;
  capability.offendingSpan = zc::none;
  capability.offendingDefinition = zc::none;
  auto missingAnchor = projectMutableGlobalAcrossTasksFailure(
      mutableFixture.boundModule(), mutableFixture.identityAuthority(), mutableValue, capability);
  ZC_EXPECT(missingAnchor.is<diagnostics::SemanticDiagnosticBatchProjectionFailure>());

  capability.unsupported = false;
  auto invalidCapability = projectMutableGlobalAcrossTasksFailure(
      mutableFixture.boundModule(), mutableFixture.identityAuthority(), mutableValue, capability);
  ZC_EXPECT(invalidCapability.is<diagnostics::SemanticDiagnosticBatchProjectionFailure>());

  tests::checker_fixture::CheckerAuthoritySession immutableFixture(R"zom(class RecoveryOwner {}
let value: i32 = 1;
)zom"_zc);
  auto immutableAnalysis = analyzeModuleInitialization(immutableFixture.boundModule(),
                                                       immutableFixture.identityAuthority());
  ZC_REQUIRE(immutableAnalysis != zc::none);
  const auto& immutableValue = ZC_REQUIRE_NONNULL(immutableAnalysis);
  workspace::MutableGlobalCapability immutableCapability;
  immutableCapability.unsupported = true;
  immutableCapability.offendingModule = immutableValue.module.clone();
  immutableCapability.offendingDefinition = immutableValue.bindings[0].definition;
  auto invalid = projectMutableGlobalAcrossTasksFailure(immutableFixture.boundModule(),
                                                        immutableFixture.identityAuthority(),
                                                        immutableValue, immutableCapability);
  ZC_EXPECT(invalid.is<diagnostics::SemanticDiagnosticBatchProjectionFailure>());
  ZC_EXPECT(invalid.get<diagnostics::SemanticDiagnosticBatchProjectionFailure>() ==
            diagnostics::SemanticDiagnosticBatchProjectionFailure::InvalidFactProjection);
}

}  // namespace zomlang::compiler::checker
