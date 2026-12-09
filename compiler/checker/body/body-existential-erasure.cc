// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

using type::semantic::ExistentialTypeData;
using type::semantic::NominalTypeData;
using type::semantic::PrimitiveTypeData;

bool bareExistential(const ExistentialTypeData& existential) {
  return existential.principal.arguments.empty() && existential.additionalInterfaces.empty() &&
         existential.markers.empty();
}

struct MissingImpl final {};
struct GenericErasure final {};
struct MissingMarker final {
  identity::DefId definition;
};
struct InvalidAuthority final {};
using ErasureSelection =
    zc::OneOf<identity::ImplId, MissingImpl, GenericErasure, MissingMarker, InvalidAuthority>;

bool bindingsMatch(const signature::ImplHead& head, const ExistentialTypeData& existential) {
  if (head.associatedBindings.size() != existential.associatedBindings.size()) return false;
  for (const auto& required : existential.associatedBindings) {
    bool found = false;
    for (const auto& provided : head.associatedBindings) {
      if (provided.associated == required.associated && provided.type == required.type) {
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  return true;
}

ErasureSelection selectErasure(const BodyCheckingInput& input, identity::SemanticTypeId concrete,
                               const ExistentialTypeData& existential, bool localOnly) {
  const auto lookup = input.semanticTypes.get(concrete);
  if (!lookup.is<type::SemanticTypeLookup>()) return InvalidAuthority{};
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<NominalTypeData>() && !data.is<PrimitiveTypeData>()) return MissingImpl{};
  const auto principal = existential.principal.definition;
  if (input.identities.definition(principal) == zc::none ||
      (localOnly && input.boundModule.definitions().indexOf(principal) == zc::none)) {
    return MissingImpl{};
  }
  const bool genericSelf =
      data.is<NominalTypeData>() && !data.get<NominalTypeData>().arguments.empty();
  zc::Maybe<identity::ImplId> selected;
  bool ambiguous = false;
  bool genericImpl = false;
  const auto consider = [&](const signature::ImplHead& head) {
    using Codec = signature::SignatureFactsCanonicalCodec;
    if (Codec::implPatternInterface(head.pattern) != principal ||
        input.identities.implementation(head.impl) == zc::none) {
      return;
    }
    if (genericSelf || !head.genericParameters.empty()) {
      if (head.selfType == concrete ||
          (data.is<NominalTypeData>() && head.head.variant().is<signature::NominalTypeHead>() &&
           head.head.variant().get<signature::NominalTypeHead>().definition ==
               data.get<NominalTypeData>().definition)) {
        genericImpl = true;
      }
      return;
    }
    if (head.selfType != concrete || !head.whereConstraints.empty() ||
        !bindingsMatch(head, existential) ||
        !Codec::matchesClosedImplPattern(head.pattern, concrete, principal,
                                         existential.principal.arguments.asPtr(),
                                         input.semanticTypes, input.identities)) {
      return;
    }
    if (selected != zc::none && selected != head.impl) ambiguous = true;
    selected = head.impl;
  };
  for (const auto& head : input.coherence.implHeads()) {
    if (input.boundModule.definitions().implementation(head.impl) != zc::none) consider(head);
  }
  if (!localOnly) {
    for (const auto& module : input.importedSignatures.modules()) {
      for (const auto& head : module.projectionImplHeads()) { consider(head); }
    }
  }
  if (ambiguous) return MissingImpl{};
  if (selected == zc::none) {
    if (genericImpl) return GenericErasure{};
    return MissingImpl{};
  }

  auto proofInput = marker::MarkerProofInput::from(input);
  if (proofInput == zc::none) return InvalidAuthority{};
  marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
  auto requirements = proofs.requiredExistentialMarkers(existential);
  if (requirements == zc::none) return MissingImpl{};
  for (const auto required : ZC_ASSERT_NONNULL(requirements)) {
    auto proof = proofs.prove(required, concrete);
    if (proof.is<marker::MarkerProofInvariantRejected>()) return InvalidAuthority{};
    if (!proof.is<marker::MarkerProofPositive>()) return MissingMarker{required};
  }
  return ZC_ASSERT_NONNULL(selected);
}

}  // namespace

zc::Maybe<const ExistentialTypeData&> singlePrincipalExistentialType(
    type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  ZC_IF_SOME(existential, existentialType(semanticTypes, type)) {
    if (existential.additionalInterfaces.empty()) return existential;
  }
  return zc::none;
}

zc::Maybe<const ExistentialTypeData&> erasableExistentialType(
    type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  ZC_IF_SOME(existential, singlePrincipalExistentialType(semanticTypes, type)) {
    if (bareExistential(existential)) return existential;
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> dynAssignmentTarget(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId assignment,
    const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(assignment);
  if (static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]) !=
      ast::AssignmentOperatorKind::Assign) {
    return zc::none;
  }
  const ast::NodeId lhs(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId rhs(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(lhs) || !tree.contains(rhs) ||
      tree.node(lhs).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const bool structLiteral = tree.node(rhs).kind == ast::SyntaxKind::StructLiteralExpr;
  if (!(structLiteral ? isMutableOwnerLocal(boundModule, lhs)
                      : isSimpleLocalWrite(boundModule, assignment))) {
    return zc::none;
  }
  ZC_IF_SOME(binding, resolvedOwnerLocal(boundModule.bindings(), lhs)) {
    ZC_IF_SOME(initializer, ownerLocalInitializer(boundModule, binding)) {
      ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(boundModule, identities, semanticTypes,
                                                             initializer, importedSignatures)) {
        if (singlePrincipalExistentialType(semanticTypes, declared) != zc::none) return declared;
      }
    }
  }
  return zc::none;
}

zc::Maybe<identity::ImplId> selectDynEraseImpl(const BodyCheckingInput& input,
                                               identity::SemanticTypeId concrete,
                                               const ExistentialTypeData& existential) {
  // The initializer-based dispatch resolver only knows local impl methods.
  if (!bareExistential(existential)) return zc::none;
  const auto selected = selectErasure(input, concrete, existential, /*localOnly=*/true);
  if (selected.is<identity::ImplId>()) return selected.get<identity::ImplId>();
  return zc::none;
}

zc::Maybe<CheckOutcome> BodyCheckingContext::checkDynErase(
    const BodyProductionSite& diagnosticSite, ast::NodeId source, identity::SemanticTypeId concrete,
    identity::SemanticTypeId target, checked::CoercionSite site, bool diagnoseMissingImpl) {
  auto targetType = singlePrincipalExistentialType(input.semanticTypes, target);
  if (targetType == zc::none || concrete == target) return zc::none;
  const auto& existential = ZC_ASSERT_NONNULL(targetType);
  if (!bareExistential(existential) && existentialType(input.semanticTypes, concrete) != zc::none) {
    return zc::none;
  }

  auto selection = selectErasure(input, concrete, existential, /*localOnly=*/false);
  if (selection.is<identity::ImplId>()) {
    zc::Vector<identity::SemanticTypeId> arguments(existential.principal.arguments.size());
    arguments.addAll(existential.principal.arguments.asPtr());
    zc::Vector<checked::AssociatedTypeBindingData> bindings(existential.associatedBindings.size());
    for (const auto& binding : existential.associatedBindings) {
      bindings.add(checked::AssociatedTypeBindingData{binding.associated, binding.type});
    }
    dynErases.add(SelectedDynErase{source, concrete, target, existential.principal.definition,
                                   zc::mv(arguments), selection.get<identity::ImplId>(),
                                   zc::mv(bindings), site});
    return CheckOutcome{};
  }
  if (selection.is<MissingImpl>() && !diagnoseMissingImpl) return zc::none;
  if (!selection.is<InvalidAuthority>()) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, diagnosticSite.node)) {
      ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
        const auto missing = selection.is<MissingMarker>()
                                 ? selection.get<MissingMarker>().definition
                                 : existential.principal.definition;
        auto failure =
            selection.is<GenericErasure>()
                ? rejectGenericErasureUnsupported(diagnosticSite, ordinal, concrete, missing)
                : rejectTraitNotImplemented(diagnosticSite, ordinal, concrete, missing);
        return CheckOutcome(
            BodyCheckingResult(attachRecoveryLedger(zc::mv(failure), input, factStoreBrands)));
      }
    }
  }
  return CheckOutcome(BodyCheckingResult(rejectInvariant(
      signature::CheckerInvariantKind::InvalidFact, module, diagnosticSite.key.schemaPreorder,
      zc::none, diagnosticSite.node, diagnosticSite.key.sourceSpan.clone(),
      factPath(diagnosticSite.primaryGroup))));
}

}  // namespace zomlang::compiler::checker::body::detail
