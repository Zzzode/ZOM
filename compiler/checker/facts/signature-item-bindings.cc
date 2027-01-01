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

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/binder/metadata/binding-metadata.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/constant-evaluation.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

zc::Maybe<ast::BindingDeclarationKind> declarationKindForDeclarator(const ast::Tree& tree,
                                                                    ast::NodeId declarator) {
  zc::Maybe<ast::BindingDeclarationKind> result;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::LetStmt) return;
    const ast::NodeId declarations(syntax.payload.words[ast::kLetStmtDeclarationsWord]);
    if (!tree.contains(declarations) ||
        tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
      return;
    }
    const auto& list = tree.node(declarations);
    const ast::NodeList values{list.payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
                               list.payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
    if (!tree.contains(values)) return;
    for (const auto value : tree.list(values)) {
      if (value != declarator) continue;
      if (result != zc::none) {
        result = zc::none;
        return;
      }
      result =
          static_cast<ast::BindingDeclarationKind>(syntax.payload.words[ast::kLetStmtKindWord]);
    }
  });
  return result;
}

class SignatureEvaluationProvider final : public constant_evaluation::EvaluationProvider {
public:
  SignatureEvaluationProvider(const SignatureFactsBuildInput& input,
                              zc::Vector<SignatureSourceFailureRef>& sourceFailures,
                              DefinitionSignatureBuilder& owner)
      : input(input), owner(owner), sourceFailures(sourceFailures) {}

  zc::Maybe<identity::SemanticTypeId> resolveSourceType(ast::NodeId typeSyntax) override {
    zc::Vector<identity::GenericParameterId> noGenerics;
    SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                  noGenerics.asPtr(), sourceFailures, zc::none, zc::none,
                                  input.importedSignatures, false, &input.markerShapes);
    auto builtType = typeBuilder.build(typeSyntax);
    if (builtType == zc::none) return zc::none;
    ZC_IF_SOME(value, builtType) { return value.type; }
    return zc::none;
  }

  zc::Maybe<const signature::SemanticSignature&> lookupSignature(
      identity::DefId definition) override {
    ZC_IF_SOME(local, owner.ensureSignatureBuilt(definition)) { return local; }
    if (owner.hasFailedSignature(definition)) failedDependency = true;
    if (input.importedSignatures != nullptr) {
      ZC_IF_SOME(found, input.importedSignatures->lookupDefinition(definition)) { return found; }
      return input.importedSignatures->supportDefinition(definition);
    }
    return zc::none;
  }

  ZC_NODISCARD bool sawFailedDependency() const noexcept { return failedDependency; }

private:
  const SignatureFactsBuildInput& input;
  DefinitionSignatureBuilder& owner;
  zc::Vector<SignatureSourceFailureRef>& sourceFailures;
  bool failedDependency = false;
};

zc::Maybe<SignatureSourceDiagnostic> signatureDiagnostic(constant_evaluation::FailureKind kind) {
  using Kind = constant_evaluation::FailureKind;
  switch (kind) {
    case Kind::LimitExceeded:
      return SignatureSourceDiagnostic::ConstantEvaluationLimitExceeded;
    case Kind::ArrayLengthMismatch:
      return SignatureSourceDiagnostic::ConstantArrayLengthMismatch;
    case Kind::IndexOutOfBounds:
      return SignatureSourceDiagnostic::ConstantIndexOutOfBounds;
    case Kind::LiteralOutOfRange:
      return SignatureSourceDiagnostic::BodyLiteralOutOfRange;
    case Kind::ArithmeticFailure:
      return SignatureSourceDiagnostic::ConstantArithmeticFailure;
    case Kind::InvalidBinaryOperands:
      return SignatureSourceDiagnostic::InvalidBinaryOperands;
    case Kind::InvalidComparisonOperands:
      return SignatureSourceDiagnostic::InvalidComparisonOperands;
    case Kind::InvalidUnaryOperands:
      return SignatureSourceDiagnostic::InvalidUnaryOperands;
    case Kind::ArrayElementTypeMismatch:
      return SignatureSourceDiagnostic::ArrayElementTypeMismatch;
    case Kind::TypeMismatch:
      return SignatureSourceDiagnostic::TypeCheckerTypeMismatch;
    case Kind::UnknownStructField:
      return SignatureSourceDiagnostic::UnknownStructField;
    case Kind::MissingStructField:
      return SignatureSourceDiagnostic::MissingStructField;
    case Kind::DuplicateStructField:
      return SignatureSourceDiagnostic::DuplicateStructField;
    case Kind::MemberNotFound:
      return SignatureSourceDiagnostic::MemberNotFound;
    case Kind::CallArgumentCountMismatch:
      return SignatureSourceDiagnostic::CallArgumentCountMismatch;
    case Kind::UnsupportedExpression:
      return SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable;
    case Kind::BinarySemanticsUnavailable:
      return SignatureSourceDiagnostic::BinaryOperatorSemanticsUnavailable;
    case Kind::TypeResolutionFailed:
      return zc::none;
  }
  return zc::none;
}

bool convertSignatureArguments(zc::Vector<checked::CheckerDisplayArgument>&& source,
                               zc::Vector<SignatureSourceArgument>& destination) {
  for (auto& argument : source) {
    const auto& variant = argument.variant();
    if (variant.is<checked::TypeDisplayArg>()) {
      destination.add(SignatureSourceArgument(
          SignatureTypeDisplayArg{variant.get<checked::TypeDisplayArg>().type}));
    } else if (variant.is<checked::PrimitiveTypeDisplayArg>()) {
      destination.add(SignatureSourceArgument(
          SignaturePrimitiveTypeDisplayArg{variant.get<checked::PrimitiveTypeDisplayArg>().kind}));
    } else if (variant.is<checked::DefinitionDisplayArg>()) {
      destination.add(SignatureSourceArgument(
          SignatureDefinitionDisplayArg{variant.get<checked::DefinitionDisplayArg>().definition}));
    } else if (variant.is<checked::IdentifierDisplayArg>()) {
      destination.add(SignatureSourceArgument(SignatureIdentifierDisplayArg{
          variant.get<checked::IdentifierDisplayArg>().identifier.clone()}));
    } else if (variant.is<checked::CountDisplayArg>()) {
      destination.add(SignatureSourceArgument(
          SignatureCountDisplayArg{variant.get<checked::CountDisplayArg>().count}));
    } else if (variant.is<checked::OperatorDisplayArg>()) {
      const auto& operation = variant.get<checked::OperatorDisplayArg>().operation.variant();
      if (!operation.is<PrimitiveOperation>()) return false;
      destination.add(SignatureSourceArgument(
          SignatureOperatorDisplayArg{operation.get<PrimitiveOperation>()}));
    } else if (variant.is<checked::LiteralDisplayArg>()) {
      destination.add(SignatureSourceArgument(
          SignatureLiteralDisplayArg{variant.get<checked::LiteralDisplayArg>().literal.clone()}));
    } else {
      return false;
    }
  }
  return true;
}

// Convert a scalar-literal range rejection from the checked-facts emitter into
// the signature rail's direct failure form. Both the top-level initializer and
// array elements share this conversion so an out-of-range literal keeps
// ZOM4077 at its own node instead of falling through to
// ModuleInitializerSemanticsUnavailable.
// Module storage admits only Copy values with no drop or deinit obligation.
// The closed 3b slice recognizes primitive scalars, fixed arrays of supported
// elements, and local nominal structs/enums whose stored components are
// supported, proven Copy, proven non-Linear, and declaring no destructor.
struct StorageMarkerFact final {
  identity::DefId marker;
  identity::SemanticTypeId subject;
  bool positive;
};

// Admits only values with a positive Copy proof, a non-Linear proof, and no
// deinit or Destructor obligation. Every admitted nominal closure is local to
// the module, so the module's own explicit marker impls are the complete
// explicit-fact set for the gate; imported nominal storage fails closed.
class ModuleStorageGate final {
public:
  ModuleStorageGate(const SignatureFactsBuildInput& input, DefinitionSignatureBuilder& owner)
      : input(input), owner(owner) {}

  ZC_NODISCARD bool supported(identity::SemanticTypeId type) {
    if (!input.copyMarker.isValid() || !input.linearMarker.isValid()) return false;
    if (!collectMarkerImpls()) return false;
    if (!copyProven(type)) return false;
    if (linearProven(type)) return false;
    return !hasDeinit(type);
  }

private:
  bool collectMarkerImpls() {
    if (collected) return collectedOk;
    collected = true;
    collectedOk = false;
    const auto& tree = input.boundModule.tree();
    for (const auto& occurrence : input.boundModule.definitions().impls()) {
      if (!tree.contains(occurrence.node)) return false;
      const auto& syntax = tree.node(occurrence.node);
      if (syntax.kind != ast::SyntaxKind::MarkerImpl) continue;
      zc::Vector<SignatureSourceFailureRef> scratch;
      zc::Vector<identity::GenericParameterId> noGenerics;
      SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                    noGenerics.asPtr(), scratch, zc::none, zc::none,
                                    input.importedSignatures, false, &input.markerShapes);
      auto marker = typeBuilder.buildMarkerImplInterface(
          ast::NodeId(syntax.payload.words[ast::kMarkerImplMarkerPathWord]));
      if (marker == zc::none) return false;
      identity::DefId markerId;
      ZC_IF_SOME(value, marker) { markerId = value; }
      if (markerId != input.copyMarker && markerId != input.linearMarker) continue;
      auto subject =
          typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kMarkerImplForTyWord]));
      if (subject == zc::none) return false;
      identity::SemanticTypeId subjectType;
      ZC_IF_SOME(value, subject) { subjectType = value.type; }
      const bool negated = syntax.payload.words[ast::kMarkerImplIsNegatedWord] != 0;
      facts.add(StorageMarkerFact{markerId, subjectType, !negated});
    }
    collectedOk = true;
    return true;
  }

  ZC_NODISCARD bool hasExplicit(identity::DefId marker, identity::SemanticTypeId type,
                                bool positive) const {
    for (const auto& fact : facts) {
      if (fact.marker == marker && fact.subject == type && fact.positive == positive) return true;
    }
    return false;
  }

  ZC_NODISCARD bool policyAllowsPrimitive(identity::DefId marker, PrimitiveKind kind) const {
    auto policy = input.markerPolicies.policy(marker);
    if (policy == zc::none) return false;
    return ZC_ASSERT_NONNULL(policy).builtinPrimitives.contains(kind);
  }

  ZC_NODISCARD bool policyAllowsStructural(identity::DefId marker,
                                           MarkerStructuralSubject subject) const {
    auto policy = input.markerPolicies.policy(marker);
    if (policy == zc::none) return false;
    return ZC_ASSERT_NONNULL(policy).structuralSubjects.contains(subject);
  }

  zc::Maybe<const SemanticSignature&> signatureFor(identity::DefId definition) {
    if (input.importedSignatures != nullptr) {
      auto lookup = input.importedSignatures->lookupDefinition(definition);
      if (lookup != zc::none) return lookup;
      auto support = input.importedSignatures->supportDefinition(definition);
      if (support != zc::none) return support;
    }
    return owner.ensureSignatureBuilt(definition);
  }

  ZC_NODISCARD bool copyProven(identity::SemanticTypeId type) {
    if (!type.isValid()) return false;
    for (const auto active : activeCopy) {
      if (active == type) return false;
    }
    activeCopy.add(type);
    const bool result = copyProvenInner(type);
    activeCopy.removeLast();
    return result;
  }

  ZC_NODISCARD bool copyProvenInner(identity::SemanticTypeId type) {
    if (hasExplicit(input.copyMarker, type, false)) return false;
    if (hasExplicit(input.copyMarker, type, true)) return true;
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) return false;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::PrimitiveTypeData>()) {
      const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
      return kind != type::semantic::PrimitiveKind::Null &&
             policyAllowsPrimitive(input.copyMarker, kind);
    }
    if (data.is<type::semantic::FixedArrayTypeData>()) {
      return policyAllowsStructural(input.copyMarker, MarkerStructuralSubject::FixedArray) &&
             copyProven(data.get<type::semantic::FixedArrayTypeData>().element);
    }
    if (!data.is<type::semantic::NominalTypeData>()) return false;
    const auto& nominal = data.get<type::semantic::NominalTypeData>();
    if (!nominal.arguments.empty()) return false;
    if (input.boundModule.definitions().indexOf(nominal.definition) == zc::none) return false;
    auto signature = owner.ensureSignatureBuilt(nominal.definition);
    if (signature == zc::none) return false;
    const auto& value = ZC_ASSERT_NONNULL(signature);
    if (value.definitionKind != identity::DefinitionKind::Struct &&
        value.definitionKind != identity::DefinitionKind::Enum) {
      return false;
    }
    const auto& payload = value.payload.variant();
    if (!payload.is<NominalSignature>()) return false;
    const auto& nominalSignature = payload.get<NominalSignature>();
    if (!nominalSignature.genericParameters.empty()) return false;
    if (value.definitionKind == identity::DefinitionKind::Struct) {
      if (!policyAllowsStructural(input.copyMarker, MarkerStructuralSubject::NominalStruct)) {
        return false;
      }
      for (const auto field : nominalSignature.fields) {
        auto fieldSignature = signatureFor(field);
        if (fieldSignature == zc::none) return false;
        const auto& fieldValue = ZC_ASSERT_NONNULL(fieldSignature);
        if (fieldValue.definitionKind != identity::DefinitionKind::Field) return false;
        if (!fieldValue.payload.variant().is<ValueSignature>()) return false;
        if (!copyProven(fieldValue.payload.variant().get<ValueSignature>().type)) return false;
      }
      return true;
    }
    if (!policyAllowsStructural(input.copyMarker, MarkerStructuralSubject::NominalEnum)) {
      return false;
    }
    for (const auto variant : nominalSignature.variants) {
      auto variantSignature = signatureFor(variant);
      if (variantSignature == zc::none) return false;
      const auto& variantValue = ZC_ASSERT_NONNULL(variantSignature);
      if (variantValue.definitionKind != identity::DefinitionKind::EnumVariant) return false;
      if (!variantValue.payload.variant().is<EnumVariantSignature>()) return false;
      for (const auto component :
           variantValue.payload.variant().get<EnumVariantSignature>().payload) {
        if (!copyProven(component)) return false;
      }
    }
    return true;
  }

  ZC_NODISCARD bool linearProven(identity::SemanticTypeId type) {
    if (!type.isValid()) return true;
    if (hasExplicit(input.linearMarker, type, true)) return true;
    for (const auto active : activeLinear) {
      if (active == type) return false;
    }
    activeLinear.add(type);
    const bool result = linearProvenInner(type);
    activeLinear.removeLast();
    return result;
  }

  ZC_NODISCARD bool linearProvenInner(identity::SemanticTypeId type) {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) return true;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::FixedArrayTypeData>()) {
      return linearProven(data.get<type::semantic::FixedArrayTypeData>().element);
    }
    if (!data.is<type::semantic::NominalTypeData>()) return false;
    const auto& nominal = data.get<type::semantic::NominalTypeData>();
    if (!nominal.arguments.empty()) return true;
    if (input.boundModule.definitions().indexOf(nominal.definition) == zc::none) return true;
    auto signature = owner.ensureSignatureBuilt(nominal.definition);
    if (signature == zc::none) return true;
    const auto& value = ZC_ASSERT_NONNULL(signature);
    if (value.definitionKind != identity::DefinitionKind::Struct &&
        value.definitionKind != identity::DefinitionKind::Enum) {
      return true;
    }
    const auto& payload = value.payload.variant();
    if (!payload.is<NominalSignature>()) return true;
    const auto& nominalSignature = payload.get<NominalSignature>();
    if (value.definitionKind == identity::DefinitionKind::Struct) {
      for (const auto field : nominalSignature.fields) {
        auto fieldSignature = signatureFor(field);
        if (fieldSignature == zc::none) return true;
        const auto& fieldValue = ZC_ASSERT_NONNULL(fieldSignature);
        if (fieldValue.definitionKind != identity::DefinitionKind::Field) return true;
        if (!fieldValue.payload.variant().is<ValueSignature>()) return true;
        if (linearProven(fieldValue.payload.variant().get<ValueSignature>().type)) return true;
      }
      return false;
    }
    for (const auto variant : nominalSignature.variants) {
      auto variantSignature = signatureFor(variant);
      if (variantSignature == zc::none) return true;
      const auto& variantValue = ZC_ASSERT_NONNULL(variantSignature);
      if (variantValue.definitionKind != identity::DefinitionKind::EnumVariant) return true;
      if (!variantValue.payload.variant().is<EnumVariantSignature>()) return true;
      for (const auto component :
           variantValue.payload.variant().get<EnumVariantSignature>().payload) {
        if (linearProven(component)) return true;
      }
    }
    return false;
  }

  ZC_NODISCARD bool hasDeinit(identity::SemanticTypeId type) {
    if (!type.isValid()) return true;
    for (const auto active : activeDeinit) {
      if (active == type) return false;
    }
    activeDeinit.add(type);
    const bool result = hasDeinitInner(type);
    activeDeinit.removeLast();
    return result;
  }

  ZC_NODISCARD bool hasDeinitInner(identity::SemanticTypeId type) {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) return true;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::PrimitiveTypeData>()) return false;
    if (data.is<type::semantic::FixedArrayTypeData>()) {
      return hasDeinit(data.get<type::semantic::FixedArrayTypeData>().element);
    }
    if (!data.is<type::semantic::NominalTypeData>()) return true;
    const auto& nominal = data.get<type::semantic::NominalTypeData>();
    if (!nominal.arguments.empty()) return true;
    if (input.boundModule.definitions().indexOf(nominal.definition) == zc::none) return true;
    auto signature = owner.ensureSignatureBuilt(nominal.definition);
    if (signature == zc::none) return true;
    const auto& value = ZC_ASSERT_NONNULL(signature);
    if (value.definitionKind != identity::DefinitionKind::Struct &&
        value.definitionKind != identity::DefinitionKind::Enum) {
      return true;
    }
    const auto& payload = value.payload.variant();
    if (!payload.is<NominalSignature>()) return true;
    const auto& nominalSignature = payload.get<NominalSignature>();
    for (const auto member : nominalSignature.members) {
      auto memberSignature = signatureFor(member);
      if (memberSignature != zc::none && ZC_ASSERT_NONNULL(memberSignature).definitionKind ==
                                             identity::DefinitionKind::Destructor) {
        return true;
      }
    }
    if (value.definitionKind == identity::DefinitionKind::Struct) {
      for (const auto field : nominalSignature.fields) {
        auto fieldSignature = signatureFor(field);
        if (fieldSignature == zc::none) return true;
        const auto& fieldValue = ZC_ASSERT_NONNULL(fieldSignature);
        if (fieldValue.definitionKind != identity::DefinitionKind::Field) return true;
        if (!fieldValue.payload.variant().is<ValueSignature>()) return true;
        if (hasDeinit(fieldValue.payload.variant().get<ValueSignature>().type)) return true;
      }
      return false;
    }
    for (const auto variant : nominalSignature.variants) {
      auto variantSignature = signatureFor(variant);
      if (variantSignature == zc::none) return true;
      const auto& variantValue = ZC_ASSERT_NONNULL(variantSignature);
      if (variantValue.definitionKind != identity::DefinitionKind::EnumVariant) return true;
      if (!variantValue.payload.variant().is<EnumVariantSignature>()) return true;
      for (const auto component :
           variantValue.payload.variant().get<EnumVariantSignature>().payload) {
        if (hasDeinit(component)) return true;
      }
    }
    return false;
  }

  const SignatureFactsBuildInput& input;
  DefinitionSignatureBuilder& owner;
  zc::Vector<StorageMarkerFact> facts;
  zc::Vector<identity::SemanticTypeId> activeCopy;
  zc::Vector<identity::SemanticTypeId> activeLinear;
  zc::Vector<identity::SemanticTypeId> activeDeinit;
  bool collected = false;
  bool collectedOk = false;
};

bool definitionExported(const CheckerBoundModuleView& boundModule, identity::DefId definition) {
  for (const auto& entry : boundModule.bindingSurface().exports()) {
    if (!entry.exported) continue;
    const auto targets = [&](const binder::BindingTarget& target) {
      const auto& value = target.value();
      return value.is<binder::DefinitionBindingTarget>() &&
             value.get<binder::DefinitionBindingTarget>().definition == definition;
    };
    if (targets(entry.bindingIdentity) || targets(entry.canonicalTarget)) return true;
  }
  return false;
}

}  // namespace

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildBinding(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::DefinitionFact& bound, SignatureScope&& scope) {
  const auto definitionKind = definition.record.kind();
  const auto context = input.identities.semanticContext();
  // An extern-block variable is grammar the parser and binder accept, but
  // the FFI surface (RFC 0006) is not implemented yet. Drain the foreign
  // declaration itself as ZOM4127 instead of applying the module-binding
  // declarator contract and reaching an invariant.
  if (tree.contains(definition.node) &&
      tree.node(definition.node).kind == ast::SyntaxKind::ExternVarDecl) {
    auto failure =
        signatureSourceFailure(SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable,
                               input.boundModule, definition.node, definition.node);
    if (failure == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          definition.node.value));
    }
    ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
    return zc::none;
  }
  auto definitionSite = definition.site.clone();
  if (!definitionSite.value().is<binder::PatternBindingSite>()) {
    bool found = false;
    for (const auto& candidate : definitionInventory.definitions()) {
      if (candidate.node != definition.node || candidate.kind != definitionKind) { continue; }
      if (found) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
      }
      definitionSite = candidate.site.clone();
      found = true;
    }
  }
  const auto& site = definitionSite.value();
  if (!site.is<binder::PatternBindingSite>()) {
    // A module-scope `let`/`mut`/`const` always publishes a pattern site
    // (binder `visitLet` collects its declarator pattern). A declaration
    // site therefore names a member-scoped `const`, which is grammar the
    // parser and binder accept but which has no compile-time constant
    // producer at the signature stage. Drain the declaration itself as
    // ZOM4134 rather than applying the module-binding declarator contract
    // and reaching an invariant.
    if (tree.contains(definition.node) &&
        tree.node(definition.node).kind == ast::SyntaxKind::ClassConstDecl) {
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::MemberConstantSemanticsUnavailable,
                                 input.boundModule, definition.node, definition.node);
      if (failure == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                            definition.node.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
      return zc::none;
    }
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  const auto& patternSite = site.get<binder::PatternBindingSite>();
  if (!tree.contains(patternSite.introducer) ||
      tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator ||
      !tree.contains(definition.node)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, definition.node.value));
  }
  if (patternSite.patternPath.size() != 0 ||
      tree.node(definition.node).kind != ast::SyntaxKind::IdentifierPattern) {
    // A destructuring binding (`let [a, b] = ...`, `let x @ (a, b) = ...`)
    // carries a non-empty pattern path and a non-identifier leaf. The
    // lowering has no producer for it yet, so drain the declaration as
    // ZOM4135 instead of reporting an invariant violation. Every leaf of
    // one pattern is a separate definition, so report the declaration
    // once and anchor it at the declarator.
    bool alreadyReported = false;
    for (const auto reported : reportedDestructuringIntroducers) {
      if (reported == patternSite.introducer) {
        alreadyReported = true;
        break;
      }
    }
    if (!alreadyReported) {
      reportedDestructuringIntroducers.add(patternSite.introducer);
      auto failure = signatureSourceFailure(
          SignatureSourceDiagnostic::DestructuringBindingSemanticsUnavailable, input.boundModule,
          patternSite.introducer, patternSite.introducer);
      if (failure == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                            patternSite.introducer.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
    }
    return zc::none;
  }
  auto declarationKind = declarationKindForDeclarator(tree, patternSite.introducer);
  if (declarationKind == zc::none) {
    return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                        patternSite.introducer.value));
  }
  ast::BindingDeclarationKind bindingKind = ast::BindingDeclarationKind::Let;
  ZC_IF_SOME(value, declarationKind) { bindingKind = value; }
  if ((definitionKind == identity::DefinitionKind::Constant) !=
      (bindingKind == ast::BindingDeclarationKind::Const)) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, module, patternSite.introducer.value));
  }

  const auto& declarator = tree.node(patternSite.introducer);
  const ast::NodeId annotation(declarator.payload.words[ast::kVariableDeclaratorTyWord]);
  const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
  zc::Maybe<identity::SemanticTypeId> valueType;
  zc::Maybe<CanonicalConstValue> constantValue;
  zc::Maybe<CanonicalConstValue> runtimeConstantMirror;
  if (tree.contains(annotation)) {
    zc::Vector<identity::GenericParameterId> noGenerics;
    SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                  noGenerics.asPtr(), sourceFailures, zc::none, zc::none,
                                  input.importedSignatures, false, &input.markerShapes);
    auto builtType = typeBuilder.build(annotation);
    if (builtType == zc::none) {
      if (!sourceFailures.empty()) { return zc::none; }
      return buildReject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, annotation.value));
    }
    ZC_IF_SOME(value, builtType) { valueType = value.type; }
  }
  // A module-scope `let`/`mut` binding with no initializer is refused on
  // the source rail, after the annotation has been analyzed so an
  // ill-formed annotation type still reports the diagnostic it owns. The
  // binding may legally omit the initializer only under the
  // definite-assignment rule, which is specified but not implemented, so
  // refusing it here keeps an unimplemented HIR shape from surfacing as a
  // compiler invariant. A `const` without an initializer is already
  // rejected by the parser.
  if (!tree.contains(initializer)) {
    if (definitionKind != identity::DefinitionKind::Static) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          patternSite.introducer.value));
    }
    auto failure =
        signatureSourceFailure(SignatureSourceDiagnostic::ModuleBindingInitializerRequired,
                               input.boundModule, definition.node, patternSite.introducer);
    if (failure == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          patternSite.introducer.value));
    }
    ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
    return zc::none;
  }
  const bool immutableValue = definitionKind == identity::DefinitionKind::Constant ||
                              (definitionKind == identity::DefinitionKind::Static &&
                               bindingKind != ast::BindingDeclarationKind::Mut);
  if (tree.contains(initializer)) {
    if (immutableValue) {
      const size_t failuresBefore = sourceFailures.size();
      SignatureEvaluationProvider provider(input, sourceFailures, *this);
      auto evaluated = constant_evaluation::evaluate(constant_evaluation::EvaluationInput{
          context, module, input.boundModule, input.identities, input.semanticTypes, initializer,
          valueType, provider});
      auto pendingInvariant = takePendingInvariant();
      if (pendingInvariant != zc::none) return zc::mv(pendingInvariant);
      if (evaluated.is<constant_evaluation::EvaluationInvariant>()) {
        auto rejected = zc::mv(evaluated).get<constant_evaluation::EvaluationInvariant>();
        return SignatureFactsInvariantRejected{zc::mv(rejected.failures)};
      }
      if (evaluated.is<constant_evaluation::EvaluationFailure>()) {
        auto failed = zc::mv(evaluated).get<constant_evaluation::EvaluationFailure>();
        if (sourceFailures.size() != failuresBefore || provider.sawFailedDependency()) {
          return zc::none;
        }
        if (failed.kind == constant_evaluation::FailureKind::TypeResolutionFailed) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
        }
        auto diagnostic = signatureDiagnostic(failed.kind);
        if (diagnostic == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
        }
        auto failure = signatureSourceFailure(ZC_ASSERT_NONNULL(diagnostic), input.boundModule,
                                              definition.node, failed.primaryNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              initializer.value));
        }
        ZC_IF_SOME(value, failure) {
          if (!convertSignatureArguments(zc::mv(failed.arguments), value.arguments)) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
          }
          sourceFailures.add(zc::mv(value));
        }
        return zc::none;
      }
      auto value = zc::mv(evaluated).get<constant_evaluation::EvaluatedConstant>();
      if (valueType == zc::none) valueType = value.type;
      // Immutable module storage (const and immutable let) shares the
      // Copy/no-drop gate: a static-lifetime value is never dropped, so a
      // Linear type, explicit !Copy, deinit, or structural drop component is
      // rejected instead of silently creating storage with no drop owner.
      ModuleStorageGate gate(input, *this);
      if (valueType == zc::none || !gate.supported(ZC_ASSERT_NONNULL(valueType))) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::ModuleStorageTypeUnsupported,
                                   input.boundModule, definition.node, definition.node);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              definition.node.value));
        }
        ZC_IF_SOME(entry, failure) { sourceFailures.add(zc::mv(entry)); }
        return zc::none;
      }
      constantValue = value.value.clone();
    } else {
      // Mutable module storage: Copy/no-drop gate, export gate, then either a
      // constant-evaluable writable image or a restricted runtime initializer.
      bool storageGateChecked = false;
      bool storageGateInvariant = false;
      const auto enforceStorageGate = [&]() -> bool {
        if (valueType == zc::none || storageGateChecked) return true;
        ModuleStorageGate gate(input, *this);
        if (gate.supported(ZC_ASSERT_NONNULL(valueType))) {
          storageGateChecked = true;
          return true;
        }
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::ModuleStorageTypeUnsupported,
                                   input.boundModule, definition.node, definition.node);
        if (failure == zc::none) {
          storageGateInvariant = true;
          return false;
        }
        ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        return false;
      };
      if (valueType != zc::none && !enforceStorageGate()) {
        if (storageGateInvariant) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              definition.node.value));
        }
        return zc::none;
      }
      const auto inferStorageTypeFromInitializer = [&]() -> zc::Maybe<identity::SemanticTypeId> {
        const auto& initializerSyntax = tree.node(initializer);
        if (initializerSyntax.kind != ast::SyntaxKind::StructLiteralExpr) return zc::none;
        const ast::NodeId typeSyntax(
            initializerSyntax.payload.words[ast::kStructLiteralExprTyWord]);
        if (!tree.contains(typeSyntax)) return zc::none;
        zc::Vector<SignatureSourceFailureRef> scratch;
        zc::Vector<identity::GenericParameterId> noGenerics;
        SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                      noGenerics.asPtr(), scratch, zc::none, zc::none,
                                      input.importedSignatures, false, &input.markerShapes);
        auto builtType = typeBuilder.build(typeSyntax);
        if (builtType == zc::none) return zc::none;
        return ZC_ASSERT_NONNULL(builtType).type;
      };
      if (definitionExported(input.boundModule, definition.definition)) {
        auto failure = signatureSourceFailure(SignatureSourceDiagnostic::MutableGlobalAcrossTasks,
                                              input.boundModule, definition.node, definition.node);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              definition.node.value));
        }
        ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        return zc::none;
      }
      const size_t failuresBefore = sourceFailures.size();
      SignatureEvaluationProvider provider(input, sourceFailures, *this);
      auto evaluated = constant_evaluation::evaluate(constant_evaluation::EvaluationInput{
          context, module, input.boundModule, input.identities, input.semanticTypes, initializer,
          valueType, provider});
      auto pendingInvariant = takePendingInvariant();
      if (pendingInvariant != zc::none) return zc::mv(pendingInvariant);
      if (evaluated.is<constant_evaluation::EvaluationInvariant>()) {
        auto rejected = zc::mv(evaluated).get<constant_evaluation::EvaluationInvariant>();
        return SignatureFactsInvariantRejected{zc::mv(rejected.failures)};
      }
      bool runtimeCandidate = false;
      if (evaluated.is<constant_evaluation::EvaluationFailure>()) {
        auto failed = zc::mv(evaluated).get<constant_evaluation::EvaluationFailure>();
        if (sourceFailures.size() != failuresBefore || provider.sawFailedDependency()) {
          return zc::none;
        }
        if (failed.kind == constant_evaluation::FailureKind::UnsupportedExpression) {
          runtimeCandidate = true;
        } else {
          auto diagnostic = signatureDiagnostic(failed.kind);
          if (diagnostic == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
          }
          auto failure = signatureSourceFailure(ZC_ASSERT_NONNULL(diagnostic), input.boundModule,
                                                definition.node, failed.primaryNode);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                initializer.value));
          }
          ZC_IF_SOME(value, failure) {
            if (!convertSignatureArguments(zc::mv(failed.arguments), value.arguments)) {
              return buildReject(
                  checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
            }
            sourceFailures.add(zc::mv(value));
          }
          return zc::none;
        }
      } else {
        auto value = zc::mv(evaluated).get<constant_evaluation::EvaluatedConstant>();
        if (valueType == zc::none) valueType = value.type;
        constantValue = value.value.clone();
      }
      if (runtimeCandidate) {
        const size_t runtimeFailuresBefore = sourceFailures.size();
        SignatureEvaluationProvider runtimeProvider(input, sourceFailures, *this);
        auto runtime =
            constant_evaluation::evaluateRuntimeInitializer(constant_evaluation::EvaluationInput{
                context, module, input.boundModule, input.identities, input.semanticTypes,
                initializer, valueType, runtimeProvider});
        auto runtimeInvariant = takePendingInvariant();
        if (runtimeInvariant != zc::none) return zc::mv(runtimeInvariant);
        if (runtime.is<constant_evaluation::EvaluationInvariant>()) {
          auto rejected = zc::mv(runtime).get<constant_evaluation::EvaluationInvariant>();
          return SignatureFactsInvariantRejected{zc::mv(rejected.failures)};
        }
        if (runtime.is<constant_evaluation::EvaluationFailure>()) {
          auto failed = zc::mv(runtime).get<constant_evaluation::EvaluationFailure>();
          if (sourceFailures.size() != runtimeFailuresBefore ||
              runtimeProvider.sawFailedDependency()) {
            return zc::none;
          }
          if (failed.kind == constant_evaluation::FailureKind::UnsupportedExpression) {
            if (valueType == zc::none) valueType = inferStorageTypeFromInitializer();
            if (!enforceStorageGate()) {
              if (storageGateInvariant) {
                return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                                    module, definition.node.value));
              }
              return zc::none;
            }
          }
          auto diagnostic = signatureDiagnostic(failed.kind);
          if (failed.kind == constant_evaluation::FailureKind::UnsupportedExpression) {
            diagnostic = SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable;
          }
          if (diagnostic == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
          }
          auto failure = signatureSourceFailure(ZC_ASSERT_NONNULL(diagnostic), input.boundModule,
                                                definition.node, failed.primaryNode);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                initializer.value));
          }
          ZC_IF_SOME(value, failure) {
            if (!convertSignatureArguments(zc::mv(failed.arguments), value.arguments)) {
              return buildReject(
                  checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
            }
            sourceFailures.add(zc::mv(value));
          }
          return zc::none;
        }
        auto runtimeValue = zc::mv(runtime).get<constant_evaluation::EvaluatedRuntimeInitializer>();
        if (valueType == zc::none) valueType = runtimeValue.type;
        ZC_IF_SOME(mirror, runtimeValue.runtimeConstantMirror) {
          runtimeConstantMirror = mirror.clone();
        }
      }
      if (!enforceStorageGate()) {
        if (storageGateInvariant) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              definition.node.value));
        }
        return zc::none;
      }
    }
  }
  if (valueType == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  const auto mutability =
      bindingKind == ast::BindingDeclarationKind::Mut ? Mutability::Mutable : Mutability::Const;
  zc::Maybe<ExternAbi> noAbi;
  ZC_IF_SOME(typeValue, valueType) {
    built.add(BuiltSignature{
        SemanticSignature{definition.definition, definitionKind, zc::mv(scope),
                          zc::Vector<SignatureModifier>(), zc::Vector<NormalizedAttributeFact>(),
                          SemanticSignaturePayload(ValueSignature{
                              typeValue, mutability, tree.contains(initializer),
                              zc::mv(constantValue), zc::mv(noAbi), zc::mv(runtimeConstantMirror)}),
                          bound.source.clone()},
        SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
        definition.key.encode()});
  }
  return zc::none;
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
