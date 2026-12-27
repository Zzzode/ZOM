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
  if (tree.contains(initializer)) {
    auto key = checkedNodeKey(input.boundModule, initializer);
    if (key == zc::none) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, initializer.value));
    }
    ZC_IF_SOME(checkedNode, key) {
      // Classify a module-scope initializer the signature stage cannot
      // evaluate. It obeys the same expression contract as a function
      // body, so a binary of two scalar literals follows the body's type
      // rule first:
      //   - an operator with no admitted semantic contract (the logical
      //     `&&` / `||`, strict identity, `??`) reports ZOM4103;
      //   - operands the operator is not defined for (different types, or
      //     a type the operator rejects, such as `bool + bool` or
      //     `bool < bool`) report ZOM4028/ZOM4029;
      //   - a well-typed form with no constant-folding producer, or any
      //     other expression shape the checker has no contract for, falls
      //     through to ZOM4104.
      const auto& initializerSyntax = tree.node(initializer);
      zc::Maybe<SignatureSourceDiagnostic> initializerDiagnostic;
      zc::Vector<SignatureSourceArgument> initializerArguments;
      auto diagnosticNode = initializer;
      if (initializerSyntax.kind == ast::SyntaxKind::BinaryExpr) {
        const ast::NodeId binLeft(initializerSyntax.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId binRight(initializerSyntax.payload.words[ast::kBinaryExprRhsWord]);
        auto leftKind = tree.contains(binLeft)
                            ? scalar_literal::scalarLiteralPrimitiveKind(tree.node(binLeft).kind)
                            : zc::none;
        auto rightKind = tree.contains(binRight)
                             ? scalar_literal::scalarLiteralPrimitiveKind(tree.node(binRight).kind)
                             : zc::none;
        if (leftKind != zc::none && rightKind != zc::none) {
          const auto binaryOperator = static_cast<ast::BinaryOperatorKind>(
              initializerSyntax.payload.words[ast::kBinaryExprOpWord]);
          ZC_IF_SOME(operatorKind, checker::OperatorKind::fromBinary(binaryOperator)) {
            if (operatorKind.variant().is<checker::PrimitiveOperation>()) {
              const auto operation = operatorKind.variant().get<checker::PrimitiveOperation>();
              const bool isComparison =
                  operation == PrimitiveOperation::Eq || operation == PrimitiveOperation::Ne ||
                  operation == PrimitiveOperation::Lt || operation == PrimitiveOperation::Le ||
                  operation == PrimitiveOperation::Gt || operation == PrimitiveOperation::Ge;
              // Every comparison and arithmetic/bitwise/shift operator is
              // admitted for integers, while the logical, strict-identity,
              // and null-coalescing operators admit no primitive type, so
              // this is the precise "has a scalar type rule" test.
              const bool hasScalarTypeRule =
                  primitiveBinaryOperationAdmits(operation, PrimitiveKind::I32);
              const PrimitiveKind leftValue = ZC_ASSERT_NONNULL(leftKind);
              const PrimitiveKind rightValue = ZC_ASSERT_NONNULL(rightKind);
              if (!isComparison && !hasScalarTypeRule) {
                // `&&`, `||`, `===`, `!==`, `??` are specified syntax the
                // checker has no semantic contract for yet.
                initializerDiagnostic =
                    SignatureSourceDiagnostic::BinaryOperatorSemanticsUnavailable;
                initializerArguments.add(
                    SignatureSourceArgument(SignatureOperatorDisplayArg{operation}));
              } else {
                const bool illTyped = leftValue != rightValue ||
                                      !primitiveBinaryOperationAdmits(operation, leftValue);
                if (illTyped) {
                  initializerDiagnostic = isComparison
                                              ? SignatureSourceDiagnostic::InvalidComparisonOperands
                                              : SignatureSourceDiagnostic::InvalidBinaryOperands;
                  initializerArguments.add(
                      SignatureSourceArgument(SignatureOperatorDisplayArg{operation}));
                  initializerArguments.add(
                      SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{leftValue}));
                  initializerArguments.add(
                      SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{rightValue}));
                }
              }
            }
          }
        }
      } else if (initializerSyntax.kind == ast::SyntaxKind::ArrayLiteral) {
        zc::Maybe<identity::SemanticTypeId> elementType;
        bool checkElements = true;
        if (valueType != zc::none) {
          checkElements = false;
          auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(valueType));
          if (lookup.is<type::SemanticTypeLookup>()) {
            const auto& data = lookup.get<type::SemanticTypeLookup>().data();
            if (data.is<type::semantic::FixedArrayTypeData>()) {
              elementType = data.get<type::semantic::FixedArrayTypeData>().element;
              checkElements = true;
            }
          }
        }
        const ast::NodeList elements{
            initializerSyntax.payload.words[ast::kArrayLiteralElemsFirstWord],
            initializerSyntax.payload.words[ast::kArrayLiteralElemsSizeWord]};
        if (checkElements && tree.contains(elements)) {
          // A fixed-array annotation supplies the element hint. An unannotated
          // array infers from the first emitted element and compares every
          // later element's actual type against that type.
          zc::Maybe<identity::SemanticTypeId> firstType;
          for (const auto element : tree.list(elements)) {
            if (!tree.contains(element)) break;
            const auto kind = tree.node(element).kind;
            if (!scalar_literal::isEmittableScalarLiteral(kind) ||
                kind == ast::SyntaxKind::NullLiteral) {
              break;
            }
            auto elementKey = checkedNodeKey(input.boundModule, element);
            if (elementKey == zc::none) break;
            auto emitted = scalar_literal::FactEmitter::emit(scalar_literal::FactEmissionInput{
                context, module, tree, element, ZC_ASSERT_NONNULL(elementKey),
                input.boundModule.parsedModule().source(), input.identities, input.semanticTypes,
                elementType});
            if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
              auto rejected = zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>();
              return SignatureFactsInvariantRejected{zc::mv(rejected.failures)};
            }
            if (emitted.is<checked::CheckedFactsSourceRejected>()) {
              const auto& rejected = emitted.get<checked::CheckedFactsSourceRejected>();
              auto failure = signatureLiteralOutOfRangeFailure(rejected, element);
              if (failure == zc::none) {
                return buildReject(
                    checkerInvariant(CheckerInvariantKind::InvalidFact, module, element.value));
              }
              ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
              return zc::none;
            }
            const auto actualType = emitted.get<scalar_literal::EmittedFacts>().nodeType.value;
            const auto expectedType = elementType != zc::none ? elementType : firstType;
            if (expectedType != zc::none && ZC_ASSERT_NONNULL(expectedType) != actualType) {
              initializerDiagnostic = SignatureSourceDiagnostic::ArrayElementTypeMismatch;
              initializerArguments.add(SignatureSourceArgument(
                  SignatureTypeDisplayArg{ZC_ASSERT_NONNULL(expectedType)}));
              initializerArguments.add(
                  SignatureSourceArgument(SignatureTypeDisplayArg{actualType}));
              diagnosticNode = element;
              break;
            }
            if (firstType == zc::none) firstType = actualType;
          }
        }
      }
      if (initializerDiagnostic == zc::none &&
          !scalar_literal::isEmittableScalarLiteral(initializerSyntax.kind)) {
        initializerDiagnostic = SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable;
      }
      ZC_IF_SOME(diagnostic, initializerDiagnostic) {
        auto failure =
            signatureSourceFailure(diagnostic, input.boundModule, definition.node, diagnosticNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                              initializer.value));
        }
        ZC_IF_SOME(value, failure) {
          for (auto& argument : initializerArguments) { value.arguments.add(zc::mv(argument)); }
          sourceFailures.add(zc::mv(value));
        }
        return zc::none;
      }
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
      } else {
        auto literal = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
        if (valueType == zc::none) valueType = literal.nodeType.value;
        if (definitionKind == identity::DefinitionKind::Constant) {
          constantValue = literal.literal.value.literal.clone();
        }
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
