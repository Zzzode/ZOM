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

zc::Maybe<checked::CheckedNodeKey> checkedNodeKey(const CheckerBoundModuleView& boundModule,
                                                  ast::NodeId target) {
  if (!boundModule.tree().contains(target)) return zc::none;
  const auto preorder = boundModule.tree().schemaPreorder(target);
  auto span = boundModule.parsedModule().spanFor(boundModule.tree().node(target).range);
  if (preorder == zc::none || span == zc::none) return zc::none;
  ZC_IF_SOME(ordinal, preorder) {
    ZC_IF_SOME(sourceSpan, span) {
      return checked::CheckedNodeKey{static_cast<uint32_t>(boundModule.tree().node(target).kind),
                                     ordinal, zc::mv(sourceSpan)};
    }
  }
  return zc::none;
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
zc::Maybe<SignatureSourceFailureRef> signatureLiteralOutOfRangeFailure(
    const checked::CheckedFactsSourceRejected& rejected, ast::NodeId primaryNode) {
  if (rejected.failures.size() != 1 ||
      !(rejected.failures[0].diagnostic == checked::CheckerErrorId::BodyLiteralOutOfRange()) ||
      rejected.failures[0].arguments.size() != 2 ||
      !rejected.failures[0].arguments[0].variant().is<checked::LiteralDisplayArg>() ||
      !rejected.failures[0].arguments[1].variant().is<checked::PrimitiveTypeDisplayArg>()) {
    return zc::none;
  }
  zc::Vector<SignatureSourceArgument> arguments;
  arguments.add(
      SignatureSourceArgument(SignatureLiteralDisplayArg{rejected.failures[0]
                                                             .arguments[0]
                                                             .variant()
                                                             .get<checked::LiteralDisplayArg>()
                                                             .literal.clone()}));
  arguments.add(SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{
      rejected.failures[0].arguments[1].variant().get<checked::PrimitiveTypeDisplayArg>().kind}));
  return SignatureSourceFailureRef{
      SignatureSourceDiagnostic::BodyLiteralOutOfRange, primaryNode,
      rejected.failures[0].primarySpan.clone(), zc::mv(arguments),
      SignatureEmitterOrdinal{rejected.failures[0].emitterOrdinal.ownerSchemaPreorder,
                              rejected.failures[0].emitterOrdinal.siteSchemaPreorder,
                              rejected.failures[0].emitterOrdinal.itemOrdinal}};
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
      constantValue = value.value.clone();
    } else {
      // Mutable module storage keeps the scalar-literal admission slice and is
      // never folded into a constant value.
      const auto& initializerSyntax = tree.node(initializer);
      if (initializerSyntax.kind == ast::SyntaxKind::NullLiteral ||
          (!scalar_literal::isEmittableScalarLiteral(initializerSyntax.kind) &&
           !scalar_literal::isUnitValueLiteral(initializerSyntax))) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable,
                                   input.boundModule, definition.node, initializer);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              initializer.value));
        }
        ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        return zc::none;
      }
      auto key = checkedNodeKey(input.boundModule, initializer);
      if (key == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                            initializer.value));
      }
      ZC_IF_SOME(checkedNode, key) {
        auto emitted = scalar_literal::FactEmitter::emit(
            scalar_literal::FactEmissionInput{context, module, tree, initializer, checkedNode,
                                              input.boundModule.parsedModule().source(),
                                              input.identities, input.semanticTypes, valueType});
        if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
          auto rejected = zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>();
          return SignatureFactsInvariantRejected{zc::mv(rejected.failures)};
        }
        if (emitted.is<checked::CheckedFactsSourceRejected>()) {
          const auto& rejected = emitted.get<checked::CheckedFactsSourceRejected>();
          auto failure = signatureLiteralOutOfRangeFailure(rejected, initializer);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, initializer.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
          return zc::none;
        }
        auto literal = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
        if (valueType == zc::none) valueType = literal.nodeType.value;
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
                          SemanticSignaturePayload(
                              ValueSignature{typeValue, mutability, tree.contains(initializer),
                                             zc::mv(constantValue), zc::mv(noAbi)}),
                          bound.source.clone()},
        SignatureDefinitionRequirement{definition.definition, definitionKind, zc::Array<uint8_t>()},
        definition.key.encode()});
  }
  return zc::none;
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
