// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/body-requirements-impl.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/constant-evaluation.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

CheckOutcome::CheckOutcome(BodyCheckingResult rejection) : value(Matched{}) {
  if (rejection.is<checked::CheckedFactsInvariantRejected>()) {
    value = zc::mv(rejection).get<checked::CheckedFactsInvariantRejected>();
    return;
  }
  auto diagnostic = zc::mv(rejection).get<checked::CheckedFactsSourceRejected>();
  using Error = checked::CheckerErrorId;
  if (diagnostic.failures.size() == 1) {
    const auto id = diagnostic.failures[0].diagnostic;
    if (id == Error::FunctionBodySemanticsUnavailable() ||
        id == Error::MethodCallSemanticsUnavailable() ||
        id == Error::BinaryOperatorSemanticsUnavailable()) {
      value = UnsupportedFeature{zc::mv(diagnostic)};
      return;
    }
  }
  value = UserSourceError{zc::mv(diagnostic)};
}

BodyCheckingResult CheckOutcome::takeRejection() && {
  if (value.is<UserSourceError>()) { return zc::mv(value).get<UserSourceError>().diagnostic; }
  if (value.is<UnsupportedFeature>()) { return zc::mv(value).get<UnsupportedFeature>().diagnostic; }
  return zc::mv(value).get<checked::CheckedFactsInvariantRejected>();
}

BodyCheckingContext::BodyCheckingContext(const BodyCheckingInput& input,
                                         const identity::RegistryBrandIssuer& factStoreBrands,
                                         zc::ArrayPtr<const BodyProductionSite> productionSites)
    : input(input),
      factStoreBrands(factStoreBrands),
      productionSites(productionSites),
      syntaxTree(input.boundModule.tree()),
      parsedModule(input.boundModule.parsedModule()),
      context(input.boundModule.semanticContext()),
      module(input.boundModule.module()),
      writeRegistry(buildLocalWriteRegistry(input.boundModule)),
      nodeTypeIndex(zc::heapArray<size_t>(syntaxTree.nodeCount())) {
  for (auto& index : nodeTypeIndex) { index = 0; }
  siteIndexes.reserve(productionSites.size());
  for (size_t index = 0; index < productionSites.size(); ++index) {
    siteIndexes.upsert(productionSites[index].node.value, index,
                       [index](size_t& existing, size_t&&) { existing = index; });
  }
}

zc::Maybe<const BodyProductionSite&> BodyCheckingContext::siteFor(ast::NodeId node) const {
  ZC_IF_SOME(index, siteIndexes.find(node.value)) { return productionSites[index]; }
  return zc::none;
}

TypeHint BodyCheckingContext::typeOf(ast::NodeId node) const {
  ZC_IF_SOME(entry, nodeTypeFact(node)) { return entry.value; }
  return zc::none;
}

zc::Maybe<const checked::NodeTypeMap::Entry&> BodyCheckingContext::nodeTypeFact(
    ast::NodeId node) const {
  if (!syntaxTree.contains(node)) return zc::none;
  const auto index = nodeTypeIndex[node.value - 1];
  if (index == 0) return zc::none;
  return nodeTypes[index - 1];
}

void BodyCheckingContext::recordNodeType(ast::NodeId node, identity::SemanticTypeId type) {
  auto& cached = nodeTypeIndex[node.value - 1];
  if (cached == 0) cached = nodeTypes.size() + 1;
  nodeTypes.add(checked::NodeTypeMap::Entry{node, type, zc::Array<uint8_t>()});
}

BodyCheckingResult BodyCheckingContext::check() {
  zc::Vector<signature::SignatureSourceFailureRef> annotationFailures;
  zc::Maybe<ast::NodeId> unresolvedAnnotation;
  zc::Maybe<checked::CheckedFactsInvariantRejected> recoveryInvariant;
  const auto checkAnnotations = [&](auto&& visit, ast::NodeId node, bool inBlock) -> void {
    if (recoveryInvariant != zc::none) return;
    const auto& syntax = syntaxTree.node(node);
    inBlock |= syntax.kind == ast::SyntaxKind::BlockStmt;
    if (inBlock && syntax.kind == ast::SyntaxKind::VariableDeclarator) {
      const ast::NodeId typeSyntax(syntax.payload.words[ast::kVariableDeclaratorTyWord]);
      if (syntaxTree.contains(typeSyntax)) {
        auto resolved = signature::resolveSourceType(
            input.boundModule, input.identities, input.semanticTypes, typeSyntax,
            &input.importedSignatures, &input.signatureFacts);
        if (resolved.type != zc::none) {
          annotations.add(LocalAnnotation{node, ZC_ASSERT_NONNULL(resolved.type)});
        } else if (resolved.failures.empty()) {
          unresolvedAnnotation = typeSyntax;
        }
        for (auto& failure : resolved.failures) {
          recoveryInvariant =
              sealBodyProjectionFailure(failure, typeSyntax, input, factStoreBrands);
          if (recoveryInvariant != zc::none) return;
          annotationFailures.add(zc::mv(failure));
        }
      }
    }
    ast::visitChildNodeIds(syntaxTree, syntax,
                           [&](ast::NodeId child) { visit(visit, child, inBlock); });
  };
  checkAnnotations(checkAnnotations, syntaxTree.root(), false);
  ZC_IF_SOME(rejected, recoveryInvariant) { return zc::mv(rejected); }
  ZC_IF_SOME(node, unresolvedAnnotation) {
    return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, node.value);
  }
  if (!annotationFailures.empty()) {
    return BodyTypeAnnotationsRejected{zc::mv(annotationFailures)};
  }

  const auto spawnHandleType = taskSpawnIntrinsicHandleType(input);
  for (const auto& annotation : annotations) {
    const ast::NodeId initializer(
        syntaxTree.node(annotation.declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (spawnHandleType != annotation.type &&
        callFormSpawnInnerCall(syntaxTree, initializer) != zc::none) {
      return rejectInitializer(initializer, annotation.type, spawnHandleType);
    }
  }

  // RFC 0055: pure straight-line classification of immutable-local writes,
  // rebuilt from the same bound module as the requirements inventory.

  // Bounded conditional-local-write diamonds report all definite-assignment
  // violations (ZOM4024 arm re-writes and the ZOM4093/ZOM4094 missing-arm join
  // read) in one rejection before any production site is analyzed.
  ZC_IF_SOME(diamondResult,
             rejectBoundedDiamondDefiniteAssignment(input, writeRegistry, factStoreBrands)) {
    return zc::mv(diamondResult);
  }

  // RFC 0066 G2b: the join-once obligation is an AST-structural fact over
  // task-handle locals. Every shape the straight-line block walk cannot prove
  // fails closed with ZOM4095 and a condition-specific note before any body
  // fact is produced.
  ZC_IF_SOME(joinOnceResult, rejectJoinOnceViolations(input, factStoreBrands)) {
    return zc::mv(joinOnceResult);
  }

  // RFC 0066 G3c: the temporary task spawn whitelist (same-module,
  // non-capturing, no-unsafe entry) is enforced before any body fact is
  // produced, mirroring the join-once pre-pass and failing closed as ZOM4095
  // with the ZOM4147 note rather than a missing-fact invariant.
  ZC_IF_SOME(taskWhitelistResult, rejectTaskIntrinsicWhitelistViolations(input, factStoreBrands)) {
    return zc::mv(taskWhitelistResult);
  }

  if (auto result = checkClosureUses(); !result.matched()) {
    return zc::mv(result).takeRejection();
  }

  if (auto result = checkCaptureMutations(); !result.matched()) {
    return zc::mv(result).takeRejection();
  }

  // Capability gate for concrete methods supplied by a standalone `impl`
  // block. Their signatures are published upstream so coherence observes the
  // complete impl, but an impl method body lowers only when it declares a
  // shared/mutable borrowed receiver (the same admission predicate as the HIR
  // builder). Every other impl method body -- receiverless, move, by-value,
  // raising, or ABI -- is rejected once as ZOM4099 before any production site
  // is analyzed. Inherent struct/class methods are owned by their nominal and
  // stay unaffected.
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (!providedByImplWithBody(input.boundModule, definition)) { continue; }
    if (implMethodReceiverIsBorrowed(input, definition.definition)) { continue; }
    const auto& tree = input.boundModule.tree();
    auto span = parsedModule.spanFor(tree.node(definition.node).range);
    auto ordinal = definitionPreorder(input.boundModule, definition.definition);
    ZC_IF_SOME(ownerOrdinal, ordinal) {
      ZC_IF_SOME(sourceSpan, span) {
        const auto& syntax = tree.node(definition.node);
        BodyProductionSite site{definition.node,
                                checked::CheckedNodeKey{static_cast<uint32_t>(syntax.kind),
                                                        ownerOrdinal, sourceSpan.clone()},
                                CheckedFactGroup::NodeType, BodyProductionKind::Unsupported};
        return attachRecoveryLedger(rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal),
                                    input, factStoreBrands);
      }
    }
    return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                           zc::Maybe<identity::DefId>(definition.definition));
  }

  if (auto result = checkStmt(syntaxTree.root()); !result.matched()) {
    return zc::mv(result).takeRejection();
  }
  if (auto result = checkReturnPaths(); !result.matched()) {
    return zc::mv(result).takeRejection();
  }
  if (auto result = buildClosureCaptures(); !result.matched()) {
    return zc::mv(result).takeRejection();
  }
  return publish();
}

BodyCheckingResult BodyCheckingContext::rejectInitializer(ast::NodeId initializer,
                                                          identity::SemanticTypeId declared,
                                                          TypeHint actual) {
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, initializer)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      for (const auto& requirement : input.requirements.nodeRequirements()) {
        if (requirement.node != initializer || requirement.group != CheckedFactGroup::NodeType) {
          continue;
        }
        const BodyProductionSite site{initializer, cloneNodeKey(requirement.key), requirement.group,
                                      BodyProductionKind::Unsupported};
        ZC_IF_SOME(type, actual) {
          return attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, declared, type), input,
                                      factStoreBrands);
        }
        ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
          return zc::mv(drained);
        }
      }
    }
  }
  return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                         initializer.value, zc::none, initializer, zc::none,
                         factPath(CheckedFactGroup::NodeType));
}

namespace {

bool bytesLess(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

class BodyEvaluationProvider final : public constant_evaluation::EvaluationProvider {
public:
  explicit BodyEvaluationProvider(const BodyCheckingInput& input) : input(input) {}

  zc::Maybe<identity::SemanticTypeId> resolveSourceType(ast::NodeId typeSyntax) override {
    return probeSourceType(input.boundModule, input.identities, input.semanticTypes, typeSyntax,
                           &input.importedSignatures, &input.signatureFacts);
  }

  zc::Maybe<const signature::SemanticSignature&> lookupSignature(
      identity::DefId definition) override {
    for (const auto& signature : input.signatureFacts.signatures()) {
      if (signature.definition == definition) return signature;
    }
    ZC_IF_SOME(found, input.importedSignatures.lookupDefinition(definition)) { return found; }
    return input.importedSignatures.supportDefinition(definition);
  }

private:
  const BodyCheckingInput& input;
};

struct ModuleConstantOrdinal final {
  identity::DefId definition;
  uint64_t byteStart;
  zc::Array<uint8_t> key;
};

struct EvaluatedModuleConstant final {
  identity::DefId definition;
  ast::NodeId expression;
  identity::SemanticTypeId type;
  signature::CanonicalConstValue value;
  zc::Vector<identity::DefId> directDependencies;
  uint32_t sourceOrdinal;
  zc::Vector<size_t> directIndices;
};

}  // namespace

BodyCheckingResult BodyCheckingContext::publish() {
  // A local initializer must match its resolved annotation or have a selected
  // concrete-to-dyn erasure at the initializer site.
  for (const auto& annotation : annotations) {
    const auto& declarator = syntaxTree.node(annotation.declarator);
    const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
    if (!syntaxTree.contains(initializer)) continue;
    const auto declaredType = annotation.type;
    auto initializerType = nodeTypeFact(initializer);
    if (initializerType == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             initializer.value, zc::none, initializer, zc::none,
                             factPath(CheckedFactGroup::NodeType));
    }
    if (declaredType == ZC_ASSERT_NONNULL(initializerType).value) continue;
    bool erasedHere = false;
    for (const auto& erase : dynErases) {
      if (erase.node == initializer && erase.existential == declaredType &&
          erase.concrete == ZC_ASSERT_NONNULL(initializerType).value) {
        erasedHere = true;
        break;
      }
    }
    if (erasedHere) continue;
    return rejectInitializer(initializer, declaredType, ZC_ASSERT_NONNULL(initializerType).value);
  }

  const auto& tree = input.boundModule.tree();
  const auto definitionInventory = binder::DefinitionInventory::collect(tree);
  zc::Vector<ModuleConstantOrdinal> ordinalEntries;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Constant &&
        definition.record.kind() != identity::DefinitionKind::Static) {
      continue;
    }
    ordinalEntries.add(ModuleConstantOrdinal{definition.definition, definition.source.byteStart(),
                                             definition.key.encode()});
  }
  basic::stableSort(ordinalEntries.asPtr(), [](const auto& left, const auto& right) {
    if (left.byteStart != right.byteStart) return left.byteStart < right.byteStart;
    return bytesLess(left.key.asPtr(), right.key.asPtr());
  });
  const auto sourceOrdinalOf = [&](identity::DefId definition) -> zc::Maybe<uint32_t> {
    for (size_t index = 0; index < ordinalEntries.size(); ++index) {
      if (ordinalEntries[index].definition == definition) { return static_cast<uint32_t>(index); }
    }
    return zc::none;
  };
  zc::Vector<EvaluatedModuleConstant> pendingConstants;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (!hasDefinitionRequirement(input.requirements.definitionRequirements(),
                                  definition.definition)) {
      continue;
    }
    auto bindingSite = patternBindingSite(definitionInventory, definition);
    if (bindingSite == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                             definition.definition, definition.node, definition.source.clone(),
                             factPath(CheckedFactGroup::DefinitionType));
    }
    ZC_IF_SOME(site, bindingSite) {
      if (tree.contains(site.introducer)) {
        const auto introducerKind = tree.node(site.introducer).kind;
        if (introducerKind == ast::SyntaxKind::ForInStatement ||
            introducerKind == ast::SyntaxKind::MatchArmStmt ||
            introducerKind == ast::SyntaxKind::MatchArmExpr) {
          ZC_IF_SOME(type, typeOf(definition.node)) {
            definitionTypes.add(checked::DefinitionTypeMap::Entry{definition.definition, type,
                                                                  zc::Array<uint8_t>()});
            continue;
          }
        }
      }
      if (site.patternPath.size() != 0 || !tree.contains(site.introducer) ||
          tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition.definition, definition.node, definition.source.clone(),
                               factPath(CheckedFactGroup::Pattern));
      }
      const auto& declarator = tree.node(site.introducer);
      const ast::NodeId pattern(declarator.payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer)) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition.definition, site.introducer, definition.source.clone(),
                               factPath(CheckedFactGroup::DefinitionType));
      }
      auto initializerType = nodeTypeFact(initializer);
      auto initializerLiteral = factEntry(literals.asPtr(), initializer);
      auto initializerAggregate = factEntry(aggregates.asPtr(), initializer);
      auto initializerCast = factEntry(casts.asPtr(), initializer);
      auto bindingProduction = siteFor(pattern);
      auto declaredType = valueType(input.signatureFacts, definition.definition);
      auto ownerPreorder = definitionPreorder(input.boundModule, definition.definition);
      const auto valueSignature =
          valueSignatureOf(input.signatureFacts, &input.importedSignatures, definition.definition);
      const bool immutableConstant =
          definition.record.kind() == identity::DefinitionKind::Constant ||
          (definition.record.kind() == identity::DefinitionKind::Static &&
           valueSignature != zc::none &&
           ZC_ASSERT_NONNULL(valueSignature).mutability == signature::Mutability::Const);
      const bool mutableStatic =
          definition.record.kind() == identity::DefinitionKind::Static &&
          valueSignature != zc::none &&
          ZC_ASSERT_NONNULL(valueSignature).mutability == signature::Mutability::Mutable;
      const bool hasInitializerFact = initializerLiteral != zc::none ||
                                      initializerAggregate != zc::none ||
                                      initializerCast != zc::none;
      if (initializerType == zc::none ||
          (!immutableConstant && !mutableStatic && !hasInitializerFact) ||
          bindingProduction == zc::none || declaredType == zc::none || ownerPreorder == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition.definition, initializer, definition.source.clone(),
                               factPath(CheckedFactGroup::DefinitionType));
      }

      ZC_IF_SOME(typeEntry, initializerType) {
        ZC_IF_SOME(expectedType, declaredType) {
          ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
            if (typeEntry.value != expectedType) {
              bool erasedHere = false;
              for (const auto& erase : dynErases) {
                if (erase.node == initializer && erase.existential == expectedType &&
                    erase.concrete == typeEntry.value) {
                  erasedHere = true;
                  break;
                }
              }
              if (!erasedHere) {
                const auto site = siteFor(initializer);
                if (site == zc::none) {
                  return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                                         module, 0, definition.definition, initializer,
                                         definition.source.clone(),
                                         factPath(CheckedFactGroup::DefinitionType));
                }
                ZC_IF_SOME(value, site) {
                  return attachRecoveryLedger(
                      rejectTypeMismatch(value, ownerOrdinal, expectedType, typeEntry.value), input,
                      factStoreBrands);
                }
              }
            }
            definitionTypes.add(checked::DefinitionTypeMap::Entry{
                definition.definition, expectedType, zc::Array<uint8_t>()});
            ZC_IF_SOME(patternSite, bindingProduction) {
              auto pattern =
                  identifierPatternFact(patternSite, definition.definition, expectedType);
              if (pattern == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                       module, 0, definition.definition, definition.node,
                                       definition.source.clone(),
                                       factPath(CheckedFactGroup::Pattern));
              }
              ZC_IF_SOME(value, pattern) { patterns.add(zc::mv(value)); }
            }
          }
        }
      }
      const auto& initializerNode = tree.node(initializer);
      const bool scalarLiteralInitializer =
          scalar_literal::isEmittableScalarLiteral(initializerNode.kind) ||
          scalar_literal::isUnitValueLiteral(initializerNode);
      if (immutableConstant && initializerLiteral != zc::none && scalarLiteralInitializer) {
        ZC_IF_SOME(literalEntry, initializerLiteral) {
          auto scalar = constant_evaluation::evaluateScalar(definition.definition, initializer,
                                                            literalEntry.value);
          auto ordinal = sourceOrdinalOf(definition.definition);
          if (ordinal == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                   definition.definition, initializer, definition.source.clone(),
                                   factPath(CheckedFactGroup::Constant));
          }
          pendingConstants.add(EvaluatedModuleConstant{definition.definition,
                                                       initializer,
                                                       scalar.value.type,
                                                       scalar.value.value.clone(),
                                                       {},
                                                       ZC_ASSERT_NONNULL(ordinal),
                                                       {}});
        }
      } else if (immutableConstant) {
        BodyEvaluationProvider provider(input);
        auto evaluated = constant_evaluation::evaluate(constant_evaluation::EvaluationInput{
            context, module, input.boundModule, input.identities, input.semanticTypes, initializer,
            declaredType, provider, input.constantEvaluationLimits});
        if (evaluated.is<constant_evaluation::EvaluationInvariant>()) {
          auto rejected = zc::mv(evaluated).get<constant_evaluation::EvaluationInvariant>();
          return BodyCheckingResult(
              checked::CheckedFactsInvariantRejected{zc::mv(rejected.failures)});
        }
        if (evaluated.is<constant_evaluation::EvaluationFailure>()) {
          auto failed = zc::mv(evaluated).get<constant_evaluation::EvaluationFailure>();
          if (failed.kind == constant_evaluation::FailureKind::TypeResolutionFailed) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                                   definition.definition, initializer, definition.source.clone(),
                                   factPath(CheckedFactGroup::Constant));
          }
          using Kind = constant_evaluation::FailureKind;
          checked::CheckerErrorId diagnostic =
              checked::CheckerErrorId::FunctionBodySemanticsUnavailable();
          checked::CheckerDiagnosticStage stage = checked::CheckerDiagnosticStage::Body;
          checked::CheckerDiagnosticProducer producer =
              checked::CheckerDiagnosticProducer::Inference;
          checked::CheckerRecoveryClass recoveryClass =
              checked::CheckerRecoveryClass::InvalidOperation;
          bool suppress = true;
          bool hasSchema = true;
          switch (failed.kind) {
            case Kind::LimitExceeded:
              diagnostic = checked::CheckerErrorId::ConstantEvaluationLimitExceeded();
              stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
              producer = checked::CheckerDiagnosticProducer::Constant;
              suppress = false;
              break;
            case Kind::IndexOutOfBounds:
              diagnostic = checked::CheckerErrorId::ConstantIndexOutOfBounds();
              stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
              producer = checked::CheckerDiagnosticProducer::Constant;
              suppress = false;
              break;
            case Kind::ArrayLengthMismatch:
              diagnostic = checked::CheckerErrorId::ConstantArrayLengthMismatch();
              stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
              producer = checked::CheckerDiagnosticProducer::Constant;
              recoveryClass = checked::CheckerRecoveryClass::TypeMismatch;
              suppress = false;
              break;
            case Kind::ArithmeticFailure:
              diagnostic = checked::CheckerErrorId::ConstantArithmeticFailure();
              stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
              producer = checked::CheckerDiagnosticProducer::Constant;
              suppress = false;
              break;
            case Kind::LiteralOutOfRange:
              diagnostic = checked::CheckerErrorId::BodyLiteralOutOfRange();
              producer = checked::CheckerDiagnosticProducer::Constant;
              recoveryClass = checked::CheckerRecoveryClass::FailedInference;
              break;
            case Kind::TypeMismatch:
              diagnostic = checked::CheckerErrorId::TypeCheckerTypeMismatch();
              recoveryClass = checked::CheckerRecoveryClass::TypeMismatch;
              break;
            case Kind::ArrayElementTypeMismatch:
              diagnostic = checked::CheckerErrorId::ArrayElementTypeMismatch();
              producer = checked::CheckerDiagnosticProducer::Aggregate;
              recoveryClass = checked::CheckerRecoveryClass::TypeMismatch;
              break;
            case Kind::UnknownStructField:
              diagnostic = checked::CheckerErrorId::UnknownStructField();
              producer = checked::CheckerDiagnosticProducer::Aggregate;
              break;
            case Kind::MissingStructField:
              diagnostic = checked::CheckerErrorId::MissingStructField();
              producer = checked::CheckerDiagnosticProducer::Aggregate;
              break;
            case Kind::DuplicateStructField:
              diagnostic = checked::CheckerErrorId::DuplicateStructField();
              producer = checked::CheckerDiagnosticProducer::Aggregate;
              break;
            case Kind::InvalidBinaryOperands:
              diagnostic = checked::CheckerErrorId::InvalidBinaryOperands();
              producer = checked::CheckerDiagnosticProducer::Operator;
              break;
            case Kind::InvalidComparisonOperands:
              diagnostic = checked::CheckerErrorId::InvalidComparisonOperands();
              producer = checked::CheckerDiagnosticProducer::Operator;
              break;
            case Kind::InvalidUnaryOperands:
              diagnostic = checked::CheckerErrorId::InvalidUnaryOperands();
              producer = checked::CheckerDiagnosticProducer::Operator;
              break;
            case Kind::MemberNotFound:
              diagnostic = checked::CheckerErrorId::MemberNotFound();
              producer = checked::CheckerDiagnosticProducer::Inference;
              break;
            case Kind::CallArgumentCountMismatch:
              diagnostic = checked::CheckerErrorId::CallArgumentCountMismatch();
              producer = checked::CheckerDiagnosticProducer::Call;
              recoveryClass = checked::CheckerRecoveryClass::TypeMismatch;
              break;
            case Kind::BinarySemanticsUnavailable:
              diagnostic = checked::CheckerErrorId::BinaryOperatorSemanticsUnavailable();
              producer = checked::CheckerDiagnosticProducer::Operator;
              break;
            case Kind::UnsupportedExpression:
              failed.arguments = zc::Vector<checked::CheckerDisplayArgument>();
              break;
            case Kind::TypeResolutionFailed:
              hasSchema = false;
              break;
          }
          if (!hasSchema) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                                   definition.definition, initializer, definition.source.clone(),
                                   factPath(CheckedFactGroup::Constant));
          }
          const auto failureSite = siteFor(failed.primaryNode) != zc::none
                                       ? siteFor(failed.primaryNode)
                                       : siteFor(initializer);
          if (failureSite == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                   definition.definition, failed.primaryNode,
                                   definition.source.clone(), factPath(CheckedFactGroup::Constant));
          }
          const auto& siteValue = ZC_ASSERT_NONNULL(failureSite);
          zc::Vector<checked::CheckerFailureRef> failures;
          failures.add(checked::CheckerFailureRef{
              diagnostic,
              stage,
              failed.primaryNode,
              siteValue.key.sourceSpan.clone(),
              zc::mv(failed.arguments),
              {},
              producer,
              checked::CheckerRecoveryPolicy(
                  checked::CreateRootRecoveryPolicy{recoveryClass, suppress}),
              checked::CheckerEmitterOrdinal{static_cast<uint8_t>(stage),
                                             ZC_ASSERT_NONNULL(ownerPreorder),
                                             siteValue.key.schemaPreorder, 0},
              zc::none});
          auto rejected =
              attachRecoveryLedger(checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}},
                                   input, factStoreBrands);
          if (rejected.is<checked::CheckedFactsInvariantRejected>()) {
            return zc::mv(rejected).get<checked::CheckedFactsInvariantRejected>();
          }
          return zc::mv(rejected).get<checked::CheckedFactsSourceRejected>();
        }
        auto value = zc::mv(evaluated).get<constant_evaluation::EvaluatedConstant>();
        auto ordinal = sourceOrdinalOf(definition.definition);
        if (ordinal == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, initializer, definition.source.clone(),
                                 factPath(CheckedFactGroup::Constant));
        }
        pendingConstants.add(EvaluatedModuleConstant{definition.definition,
                                                     initializer,
                                                     value.type,
                                                     zc::mv(value.value),
                                                     zc::mv(value.directDependencies),
                                                     ZC_ASSERT_NONNULL(ordinal),
                                                     {}});
      }
    }
  }

  if (!pendingConstants.empty()) {
    const auto rejectConstantLimit = [&](identity::DefId definition,
                                         ast::NodeId initializer) -> BodyCheckingResult {
      auto ownerOrdinal = definitionPreorder(input.boundModule, definition);
      if (ownerOrdinal == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition, initializer, zc::none,
                               factPath(CheckedFactGroup::Constant));
      }
      const auto failureSite = siteFor(initializer);
      if (failureSite == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition, initializer, zc::none,
                               factPath(CheckedFactGroup::Constant));
      }
      const auto& siteValue = ZC_ASSERT_NONNULL(failureSite);
      zc::Vector<checked::CheckerFailureRef> failures;
      failures.add(checked::CheckerFailureRef{
          checked::CheckerErrorId::ConstantEvaluationLimitExceeded(),
          checked::CheckerDiagnosticStage::ConstantEvaluation,
          initializer,
          siteValue.key.sourceSpan.clone(),
          {},
          {},
          checked::CheckerDiagnosticProducer::Constant,
          checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
              checked::CheckerRecoveryClass::InvalidOperation, false}),
          checked::CheckerEmitterOrdinal{
              static_cast<uint8_t>(checked::CheckerDiagnosticStage::ConstantEvaluation),
              ZC_ASSERT_NONNULL(ownerOrdinal), siteValue.key.schemaPreorder, 0},
          zc::none});
      auto rejected = attachRecoveryLedger(
          checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}}, input, factStoreBrands);
      if (rejected.is<checked::CheckedFactsInvariantRejected>()) {
        return BodyCheckingResult(zc::mv(rejected).get<checked::CheckedFactsInvariantRejected>());
      }
      return BodyCheckingResult(zc::mv(rejected).get<checked::CheckedFactsSourceRejected>());
    };
    const auto& limits = input.constantEvaluationLimits;
    zc::HashMap<identity::DefId, size_t> pendingIndex;
    pendingIndex.reserve(pendingConstants.size());
    for (size_t index = 0; index < pendingConstants.size(); ++index) {
      if (pendingIndex.find(pendingConstants[index].definition) != zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                               pendingConstants[index].definition,
                               pendingConstants[index].expression, zc::none,
                               factPath(CheckedFactGroup::Constant));
      }
      pendingIndex.insert(pendingConstants[index].definition, index);
    }
    if (limits.maxDependencyGraphNodes < pendingConstants.size()) {
      const auto offending = static_cast<size_t>(limits.maxDependencyGraphNodes);
      return rejectConstantLimit(pendingConstants[offending].definition,
                                 pendingConstants[offending].expression);
    }
    zc::Vector<identity::Sha256Digest> localDigests;
    localDigests.reserve(pendingConstants.size());
    for (const auto& pending : pendingConstants) {
      auto digest = constant_evaluation::valueDigest(pending.value, module, input.identities,
                                                     input.semanticTypes);
      if (digest == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0,
                               pending.definition, pending.expression, zc::none,
                               factPath(CheckedFactGroup::Constant));
      }
      localDigests.add(ZC_ASSERT_NONNULL(digest));
    }
    const auto importedDigestOf =
        [&](identity::DefId definition) -> zc::Maybe<identity::Sha256Digest> {
      zc::Maybe<const signature::SemanticSignature&> signature =
          input.importedSignatures.lookupDefinition(definition);
      if (signature == zc::none) {
        signature = input.importedSignatures.supportDefinition(definition);
      }
      if (signature == zc::none) return zc::none;
      const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
      if (!payload.is<signature::ValueSignature>()) return zc::none;
      const auto& valueSignature = payload.get<signature::ValueSignature>();
      if (valueSignature.mutability != signature::Mutability::Const ||
          valueSignature.constantValue == zc::none) {
        return zc::none;
      }
      return constant_evaluation::valueDigest(ZC_ASSERT_NONNULL(valueSignature.constantValue),
                                              module, input.identities, input.semanticTypes);
    };
    struct DependencyInfo final {
      identity::DefId definition;
      identity::Sha256Digest digest;
      zc::Array<uint8_t> record;
      zc::Maybe<size_t> localIndex;
    };
    zc::HashMap<identity::DefId, size_t> dependencyIndex;
    dependencyIndex.reserve(pendingConstants.size() * 2 + 16);
    zc::Vector<DependencyInfo> dependencyInfos;
    uint64_t graphNodes = pendingConstants.size();
    uint64_t graphEdges = 0;
    for (size_t index = 0; index < pendingConstants.size(); ++index) {
      auto& pending = pendingConstants[index];
      for (const auto dependency : pending.directDependencies) {
        if (graphEdges >= limits.maxDependencyGraphEdges) {
          return rejectConstantLimit(pending.definition, pending.expression);
        }
        ++graphEdges;
        zc::Maybe<size_t> foundIndex;
        ZC_IF_SOME(existing, dependencyIndex.find(dependency)) { foundIndex = existing; }
        if (foundIndex == zc::none) {
          zc::Maybe<size_t> localIndex;
          ZC_IF_SOME(position, pendingIndex.find(dependency)) { localIndex = position; }
          if (localIndex == zc::none) {
            if (graphNodes >= limits.maxDependencyGraphNodes) {
              return rejectConstantLimit(pending.definition, pending.expression);
            }
            ++graphNodes;
          }
          zc::Maybe<identity::Sha256Digest> digest;
          ZC_IF_SOME(position, localIndex) { digest = localDigests[position]; }
          if (digest == zc::none) { digest = importedDigestOf(dependency); }
          if (digest == zc::none || input.identities.definition(dependency) == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                                   pending.definition, pending.expression, zc::none,
                                   factPath(CheckedFactGroup::Constant));
          }
          auto record = checked::CheckedFactsCanonicalCodec::encodeConstantDependencyRecord(
              dependency, ZC_ASSERT_NONNULL(digest), input.identities);
          if (record == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                                   pending.definition, pending.expression, zc::none,
                                   factPath(CheckedFactGroup::Constant));
          }
          const auto newIndex = dependencyInfos.size();
          dependencyIndex.insert(dependency, newIndex);
          dependencyInfos.add(DependencyInfo{dependency, ZC_ASSERT_NONNULL(digest),
                                             zc::mv(ZC_ASSERT_NONNULL(record)), localIndex});
          pending.directIndices.add(newIndex);
        } else {
          pending.directIndices.add(ZC_ASSERT_NONNULL(foundIndex));
        }
      }
    }
    zc::Vector<uint8_t> states;
    states.resize(pendingConstants.size());
    for (auto& state : states) { state = 0; }
    zc::Vector<size_t> postorder;
    postorder.reserve(pendingConstants.size());
    zc::Maybe<size_t> cyclePending;
    const auto visit = [&](auto&& self, size_t index) -> bool {
      states[index] = 1;
      for (const auto direct : pendingConstants[index].directIndices) {
        const auto& info = dependencyInfos[direct];
        if (info.localIndex == zc::none) continue;
        const auto child = ZC_ASSERT_NONNULL(info.localIndex);
        if (states[child] == 1) return false;
        if (states[child] == 0 && !self(self, child)) return false;
      }
      states[index] = 2;
      postorder.add(index);
      return true;
    };
    for (size_t index = 0; index < pendingConstants.size(); ++index) {
      if (states[index] != 0) continue;
      if (!visit(visit, index)) {
        cyclePending = index;
        break;
      }
    }
    if (cyclePending != zc::none) {
      const auto& pending = pendingConstants[ZC_ASSERT_NONNULL(cyclePending)];
      return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                             pending.definition, pending.expression, zc::none,
                             factPath(CheckedFactGroup::Constant));
    }
    const size_t wordCount = (dependencyInfos.size() + 63) / 64;
    zc::Vector<uint64_t> closureBits;
    closureBits.resize(pendingConstants.size() * wordCount);
    for (auto& word : closureBits) { word = 0; }
    uint64_t closureEntries = 0;
    for (const auto index : postorder) {
      for (const auto direct : pendingConstants[index].directIndices) {
        const auto& info = dependencyInfos[direct];
        closureBits[index * wordCount + (direct >> 6)] |= uint64_t{1} << (direct & 63);
        if (info.localIndex == zc::none) continue;
        const auto child = ZC_ASSERT_NONNULL(info.localIndex);
        for (size_t word = 0; word < wordCount; ++word) {
          closureBits[index * wordCount + word] |= closureBits[child * wordCount + word];
        }
      }
      uint64_t count = 0;
      for (size_t word = 0; word < wordCount; ++word) {
        uint64_t bits = closureBits[index * wordCount + word];
        while (bits != 0) {
          bits &= bits - 1;
          ++count;
        }
      }
      if (count > limits.maxDependencyClosureEntries - closureEntries) {
        const auto& pending = pendingConstants[index];
        return rejectConstantLimit(pending.definition, pending.expression);
      }
      closureEntries += count;
    }
    for (size_t index = 0; index < pendingConstants.size(); ++index) {
      const auto& pending = pendingConstants[index];
      zc::Vector<checked::ImmutableFactMap<identity::DefId, identity::Sha256Digest>::Entry>
          dependencyEntries;
      for (size_t dependency = 0; dependency < dependencyInfos.size(); ++dependency) {
        if ((closureBits[index * wordCount + (dependency >> 6)] &
             (uint64_t{1} << (dependency & 63))) == 0) {
          continue;
        }
        const auto& info = dependencyInfos[dependency];
        dependencyEntries.add(
            checked::ImmutableFactMap<identity::DefId, identity::Sha256Digest>::Entry{
                info.definition, info.digest, zc::heapArray(info.record.asPtr())});
      }
      basic::stableSort(dependencyEntries.asPtr(), [](const auto& left, const auto& right) {
        return bytesLess(left.canonicalRecord.asPtr(), right.canonicalRecord.asPtr());
      });
      constants.add(checked::ConstantFactMap::Entry{
          pending.definition,
          checked::ConstantEvaluationFact{
              pending.definition,
              pending.expression,
              pending.value.clone(),
              pending.type,
              checked::ImmutableFactMap<identity::DefId, identity::Sha256Digest>::fromEntries(
                  zc::mv(dependencyEntries)),
              {},
              pending.sourceOrdinal},
          zc::Array<uint8_t>()});
    }
  }

  for (const auto& requirement : input.requirements.nodeRequirements()) {
    if (requirement.group != CheckedFactGroup::NodeType &&
        requirement.group != CheckedFactGroup::Literal &&
        requirement.group != CheckedFactGroup::Aggregate &&
        requirement.group != CheckedFactGroup::Call &&
        requirement.group != CheckedFactGroup::Place &&
        requirement.group != CheckedFactGroup::Coercion &&
        requirement.group != CheckedFactGroup::Cast &&
        requirement.group != CheckedFactGroup::Member &&
        requirement.group != CheckedFactGroup::Index &&
        requirement.group != CheckedFactGroup::MarkerObligation &&
        requirement.group != CheckedFactGroup::Pattern &&
        requirement.group != CheckedFactGroup::Exhaustiveness &&
        requirement.group != CheckedFactGroup::UnsafeOperation &&
        requirement.group != CheckedFactGroup::ErrorUnionShape &&
        requirement.group != CheckedFactGroup::ErrorOperator &&
        requirement.group != CheckedFactGroup::Spawn &&
        requirement.group != CheckedFactGroup::Join) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             requirement.key.schemaPreorder, zc::none, requirement.node,
                             requirement.key.sourceSpan.clone(), factPath(requirement.group));
    }
  }
  const auto isTopLevelErasure = [](const SelectedDynErase& erase) {
    return erase.site == checked::CoercionSite::AnnotatedInitializer ||
           erase.site == checked::CoercionSite::Return ||
           erase.site == checked::CoercionSite::AssignmentRhs;
  };
  size_t topLevelEraseCount = 0;
  for (const auto& erase : dynErases) {
    if (isTopLevelErasure(erase)) ++topLevelEraseCount;
  }
  if (nodeTypes.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::NodeType) ||
      literals.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Literal) ||
      aggregates.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Aggregate) ||
      casts.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Cast) ||
      calls.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Call) ||
      places.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Place) ||
      topLevelEraseCount !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Coercion) ||
      members.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Member) ||
      indexes.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Index) ||
      markerObligations.size() != requirementCount(input.requirements.nodeRequirements(),
                                                   CheckedFactGroup::MarkerObligation) ||
      patterns.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Pattern) ||
      exhaustiveness.size() != requirementCount(input.requirements.nodeRequirements(),
                                                CheckedFactGroup::Exhaustiveness) ||
      errorOperators.size() != requirementCount(input.requirements.nodeRequirements(),
                                                CheckedFactGroup::ErrorOperator) ||
      definitionTypes.size() !=
          definitionRequirementCount(input.requirements.definitionRequirements(),
                                     CheckedFactGroup::DefinitionType) ||
      constants.size() != definitionRequirementCount(input.requirements.definitionRequirements(),
                                                     CheckedFactGroup::Constant)) {
    return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0);
  }
  auto substitutionBrand = factStoreBrands.issue();
  auto witnessBrand = factStoreBrands.issue();
  if (substitutionBrand == zc::none || witnessBrand == zc::none) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle, module, 0);
  }
  zc::Maybe<checked::FrozenSubstitutionStore> substitutions;
  zc::Maybe<checked::FrozenWitnessStore> witnesses;
  zc::Vector<uint32_t> substitutionSlots(pendingGenericCalls.size());
  ZC_IF_SOME(brand, substitutionBrand) {
    // Sort complete records, retaining the index of each original call.
    basic::stableSort(pendingGenericCalls.asPtr(), [](const auto& left, const auto& right) {
      return left.record.canonicalRecord.asPtr() < right.record.canonicalRecord.asPtr();
    });
    zc::Vector<checked::FrozenSubstitutionStore::Record> records;
    for (auto& call : pendingGenericCalls) {
      if (records.size() == 0 ||
          records.back().canonicalRecord.asPtr() != call.record.canonicalRecord.asPtr()) {
        records.add(zc::mv(call.record));
      }
      substitutionSlots.add(static_cast<uint32_t>(records.size() - 1));
    }
    substitutions = checked::FrozenSubstitutionStore::from(context, brand, zc::mv(records));
  }
  const auto erasureInterface = [](const SelectedDynErase& erase) {
    zc::Vector<identity::SemanticTypeId> arguments(erase.interfaceArguments.size());
    arguments.addAll(erase.interfaceArguments.asPtr());
    return signature::InterfaceInstantiation{erase.interface, zc::mv(arguments)};
  };
  zc::Vector<size_t> genericWitnessSlots;
  for (size_t index = 0; index < pendingGenericCalls.size(); ++index) {
    genericWitnessSlots.add(0);
  }
  zc::Maybe<size_t> eraseWitnessSlot;
  ZC_IF_SOME(brand, witnessBrand) {
    struct WitnessCandidate final {
      checked::WitnessArgumentsData data;
      zc::Array<uint8_t> record;
    };
    zc::Vector<WitnessCandidate> candidates;
    const auto internWitness = [&](checked::WitnessArgumentsData&& data) -> zc::Maybe<size_t> {
      auto encoded = checked::CheckedFactsCanonicalCodec::encodeWitness(data, input.identities,
                                                                        input.semanticTypes);
      if (encoded == zc::none) return zc::none;
      auto record = zc::mv(ZC_ASSERT_NONNULL(encoded));
      for (size_t index = 0; index < candidates.size(); ++index) {
        if (candidates[index].record.asPtr() == record.asPtr()) return index;
      }
      candidates.add(WitnessCandidate{zc::mv(data), zc::mv(record)});
      return candidates.size() - 1;
    };
    // Unbounded calls share the canonical empty witness; bounded calls carry
    // one entry per declared interface or explicit marker bound.
    for (size_t index = 0; index < pendingGenericCalls.size(); ++index) {
      auto slot = internWitness(zc::mv(pendingGenericCalls[index].witnesses));
      if (slot == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
      }
      genericWitnessSlots[index] = ZC_ASSERT_NONNULL(slot);
    }
    if (dynErases.size() != 0) {
      // Collect one entry per distinct concrete subject and impl instantiation.
      zc::Vector<checked::WitnessEntry> entries;
      for (const auto& erase : dynErases) {
        bool duplicate = false;
        for (const auto& existing : entries) {
          if (existing.subject == erase.concrete &&
              existing.interface.interface == erase.interface && existing.impl == erase.impl &&
              existing.interface.arguments.asPtr() == erase.interfaceArguments.asPtr()) {
            duplicate = true;
            break;
          }
        }
        if (duplicate) { continue; }
        zc::Vector<checked::AssociatedTypeBindingData> bindings;
        for (const auto& binding : erase.bindings) {
          bindings.add(checked::AssociatedTypeBindingData{binding.associated, binding.type});
        }
        entries.add(checked::WitnessEntry{
            erase.concrete, erasureInterface(erase), erase.impl, zc::mv(bindings), {}});
      }
      checked::WitnessArgumentsData data;
      for (auto& entry : entries) { data.entries.add(zc::mv(entry)); }
      auto slot = internWitness(zc::mv(data));
      if (slot == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
      }
      eraseWitnessSlot = ZC_ASSERT_NONNULL(slot);
    }
    // The store requires strictly ascending canonical record bytes. Records
    // never contain nested handles here, so byte order is position-independent.
    zc::Vector<size_t> slotOrder(candidates.size());
    for (size_t index = 0; index < candidates.size(); ++index) slotOrder.add(index);
    basic::stableSort(slotOrder.asPtr(), [&](size_t left, size_t right) {
      return candidates[left].record.asPtr() < candidates[right].record.asPtr();
    });
    zc::Vector<size_t> sortedSlotOfCandidate;
    for (size_t index = 0; index < candidates.size(); ++index) { sortedSlotOfCandidate.add(0); }
    zc::Vector<checked::FrozenWitnessStore::Record> records;
    for (size_t index = 0; index < slotOrder.size(); ++index) {
      const auto candidate = slotOrder[index];
      if (index > 0 &&
          candidates[slotOrder[index - 1]].record.asPtr() == candidates[candidate].record.asPtr()) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
      }
      sortedSlotOfCandidate[candidate] = index;
      records.add(checked::FrozenWitnessStore::Record{zc::mv(candidates[candidate].data),
                                                      zc::mv(candidates[candidate].record)});
    }
    for (size_t index = 0; index < genericWitnessSlots.size(); ++index) {
      genericWitnessSlots[index] = sortedSlotOfCandidate[genericWitnessSlots[index]];
    }
    ZC_IF_SOME(slot, eraseWitnessSlot) { eraseWitnessSlot = sortedSlotOfCandidate[slot]; }
    witnesses = checked::FrozenWitnessStore::from(context, brand, zc::mv(records));
  }
  if (substitutions == zc::none || witnesses == zc::none) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle, module, 0);
  }

  // RFC 0056: attach the frozen substitution and witness record ids to each
  // admitted generic call's checked envelope. Dispatch facts copy these fields
  // during dispatch-fact construction.
  if (pendingGenericCalls.size() != 0) {
    const auto& substitutionView = ZC_ASSERT_NONNULL(substitutions);
    for (size_t index = 0; index < pendingGenericCalls.size(); ++index) {
      auto id = substitutionView.idAt(substitutionSlots[index]);
      auto witnessId = ZC_ASSERT_NONNULL(witnesses).idAt(genericWitnessSlots[index]);
      if (id == zc::none || witnessId == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
      }
      auto& invocation = calls[pendingGenericCalls[index].callIndex].value.invocation;
      invocation.substitutions = zc::mv(id);
      invocation.witnesses = zc::mv(witnessId);
    }
  }

  // Build the concrete-to-dyn coercion facts once the witness store is frozen,
  // since each DynErase step references the frozen witness set id.
  zc::Maybe<checked::WitnessArgumentsId> eraseWitnessId;
  ZC_IF_SOME(slot, eraseWitnessSlot) {
    eraseWitnessId = ZC_ASSERT_NONNULL(witnesses).idAt(slot);
    if (eraseWitnessId == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
    }
  }
  zc::Vector<checked::CoercionFactMap::Entry> coercionEntries;
  ZC_IF_SOME(witnessId, eraseWitnessId) {
    const auto adjustment = [&](const SelectedDynErase& erase) {
      zc::Vector<checked::CoercionStep> steps;
      steps.add(checked::CoercionStep(
          checked::DynEraseStep{erasureInterface(erase), erase.impl, witnessId}));
      auto span = parsedModule.spanFor(syntaxTree.node(erase.node).range);
      return checked::CoercionAdjustment{erase.site, erase.concrete, erase.existential,
                                         zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(span))};
    };
    for (const auto& erase : dynErases) {
      if (isTopLevelErasure(erase)) {
        coercionEntries.add(checked::CoercionFactMap::Entry{erase.node, adjustment(erase), {}});
      }
    }
    for (auto& call : calls) {
      for (auto& argument : call.value.invocation.arguments) {
        if (argument.adjustment != zc::none) continue;
        for (const auto& erase : dynErases) {
          if (erase.site == checked::CoercionSite::Argument && erase.node == argument.sourceNode &&
              erase.concrete == argument.sourceType &&
              erase.existential == argument.parameterType) {
            argument.adjustment = adjustment(erase);
            break;
          }
        }
      }
    }
    for (auto& aggregate : aggregates) {
      for (auto& element : aggregate.value.elements) {
        if (element.adjustment != zc::none) continue;
        for (const auto& erase : dynErases) {
          if (erase.site == checked::CoercionSite::AggregateField &&
              erase.node == element.sourceNode && erase.concrete == element.sourceType &&
              erase.existential == element.destinationType) {
            element.adjustment = adjustment(erase);
            break;
          }
        }
      }
    }
  }

  ZC_IF_SOME(substitutionStore, substitutions) {
    ZC_IF_SOME(witnessStore, witnesses) {
      // RFC 0066 G3: produce node-keyed Spawn/Join facts for task intrinsic
      // calls, matching the inventory's Spawn/Join requirements.
      zc::Vector<checked::TaskSpawnFactMap::Entry> taskSpawns;
      zc::Vector<checked::TaskJoinFactMap::Entry> taskJoins;
      if (!buildTaskIntrinsicFacts(input, nodeTypes.asPtr(), taskSpawns, taskJoins)) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0);
      }
      checked::CheckedFactsCandidate candidate{
          context,
          input.boundModule.semanticFingerprint().clone(),
          module,
          parsedModule.contentDigest(),
          parsedModule.receipt(),
          input.signatureFacts.revision(),
          input.importedSignatures.revision(),
          input.coherence.revision(),
          input.semanticOptions,
          zc::mv(substitutionStore),
          zc::mv(witnessStore),
          checked::NodeTypeMap::fromEntries(zc::mv(nodeTypes)),
          checked::DefinitionTypeMap::fromEntries(zc::mv(definitionTypes)),
          checked::LiteralFactMap::fromEntries(zc::mv(literals)),
          checked::ConstantFactMap::fromEntries(zc::mv(constants)),
          checked::AggregateFactMap::fromEntries(zc::mv(aggregates)),
          checked::PlaceFactMap::fromEntries(zc::mv(places)),
          checked::CoercionFactMap::fromEntries(zc::mv(coercionEntries)),
          checked::CastFactMap::fromEntries(zc::mv(casts)),
          checked::CallFactMap::fromEntries(zc::mv(calls)),
          checked::MemberFactMap::fromEntries(zc::mv(members)),
          checked::IndexFactMap::fromEntries(zc::mv(indexes)),
          checked::PatternFactMap::fromEntries(zc::mv(patterns)),
          checked::CaptureFactMap::fromEntries(zc::mv(captures)),
          checked::MarkerObligationFactMap::fromEntries(zc::mv(markerObligations)),
          checked::ExhaustivenessFactMap::fromEntries(zc::mv(exhaustiveness)),
          checked::UnsafeOperationFactMap::fromEntries(zc::mv(unsafeOperations)),
          checked::ErrorUnionShapeFactMap::fromEntries(zc::mv(errorUnionShapes)),
          checked::ErrorOperatorFactMap::fromEntries(zc::mv(errorOperators)),
          checked::TaskSpawnFactMap::fromEntries(zc::mv(taskSpawns)),
          checked::TaskJoinFactMap::fromEntries(zc::mv(taskJoins)),
          zc::Vector<checked::FrozenRecoveryLedger>(),
          zc::Vector<checked::CheckerFailureRef>(),
          zc::Vector<checked::CheckerAdvisoryRef>()};

      zc::Vector<identity::DefId> importedDefinitions;
      for (const auto& importedModule : input.importedSignatures.modules()) {
        for (const auto& definition : importedModule.lookupDefinitions()) {
          bool duplicate = false;
          for (const auto existing : importedDefinitions) {
            if (existing == definition.definition) {
              duplicate = true;
              break;
            }
          }
          if (!duplicate) importedDefinitions.add(definition.definition);
        }
      }
      zc::Vector<identity::ImplId> coherentImpls(input.coherence.implHeads().size());
      for (const auto& implementation : input.coherence.implHeads()) {
        coherentImpls.add(implementation.impl);
      }
      const checked::CheckedFactsVerificationInput codecInput{
          context,
          input.boundModule.semanticFingerprint(),
          module,
          parsedModule.source(),
          parsedModule.contentDigest(),
          parsedModule.receipt(),
          input.signatureFacts.revision(),
          input.importedSignatures.revision(),
          input.coherence.revision(),
          input.semanticOptions,
          input.requirements.nodeRequirements(),
          input.requirements.definitionRequirements(),
          input.requirements.captureRequirements(),
          importedDefinitions.asPtr(),
          coherentImpls.asPtr(),
          candidate.sourceFailures.asPtr(),
          input.boundModule.definitions().ownerLocalBindings(),
          input.boundModule.definitions().anonymousEntities(),
          input.identities,
          input.semanticTypes};
      if (!checked::CheckedFactsCanonicalCodec::writeCanonicalRecords(candidate, codecInput)) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
      }
      return zc::mv(candidate);
    }
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::body::detail

namespace zomlang::compiler::checker::body {

using namespace detail;

struct BodyChecker::Impl final {};

BodyChecker::BodyChecker() : impl(zc::heap<Impl>()) {}
BodyChecker::~BodyChecker() noexcept(false) = default;

BodyCheckingResult BodyChecker::check(const BodyCheckingInput& input,
                                      const identity::RegistryBrandIssuer& factStoreBrands) {
  const auto context = input.boundModule.semanticContext();
  const auto module = input.boundModule.module();
  const auto& parsedModule = input.boundModule.parsedModule();
  if (!context.isValid() || input.signatureFacts.semanticContext() != context ||
      input.importedSignatures.semanticContext() != context ||
      input.coherence.semanticContext() != context ||
      input.identities.semanticContext() != context || input.semanticTypes.context() != context ||
      input.requirements.semanticContext() != context || input.signatureFacts.module() != module ||
      input.importedSignatures.requester() != module || input.requirements.module() != module ||
      input.boundModule.bindingSurface().revision().digest() !=
          input.signatureFacts.bindingSurfaceRevision().digest() ||
      input.boundModule.semanticFingerprint().digest() !=
          input.signatureFacts.contextFingerprint().digest() ||
      input.boundModule.semanticFingerprint().digest() !=
          input.importedSignatures.contextFingerprint().digest() ||
      input.boundModule.semanticFingerprint().digest() !=
          input.coherence.contextFingerprint().digest() ||
      parsedModule.contentDigest() != input.signatureFacts.sourceContentDigest() ||
      parsedModule.contentDigest() != input.requirements.sourceContentDigest() ||
      parsedModule.receipt().digest() != input.signatureFacts.parsedModuleReceipt().digest() ||
      parsedModule.receipt().digest() != input.requirements.parsedModuleReceipt().digest() ||
      !hasCompleteFamilyCoverage(input.requirements.familyCoverage())) {
    return rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch, module, 0);
  }
  return detail::BodyCheckingContext(input, factStoreBrands,
                                     input.requirements.impl->productionSiteValues)
      .check();
}

namespace {

bool hasTaskConstructRequirement(const VerifiedBodyFactRequirementInventory& inventory) {
  for (const auto& requirement : inventory.nodeRequirements()) {
    if (requirement.group == checked::CheckedFactGroup::Spawn ||
        requirement.group == checked::CheckedFactGroup::Join) {
      return true;
    }
  }
  return false;
}

bool containsScopeExpression(const ownership::AdmittedBoundModule& boundModule) {
  bool found = false;
  ast::visitTreePreOrder(boundModule.tree(), boundModule.tree().root(),
                         [&](ast::NodeId, const ast::Node& syntax) {
                           if (syntax.kind == ast::SyntaxKind::ScopeExpression) found = true;
                         });
  return found;
}

}  // namespace

zc::Vector<bool> computeCrateTaskCapabilityByModule(
    const CheckerIdentityAuthority& identities,
    zc::ArrayPtr<const ownership::AdmittedBoundModule> modules,
    zc::ArrayPtr<const size_t> factModuleIndices,
    zc::ArrayPtr<const signature::VerifiedSignatureFacts> signatureFacts,
    zc::ArrayPtr<const cross_module::ImportedSignatureView> importedSignatures,
    type::SemanticTypeStore& semanticTypes,
    const signature::IntrinsicRoleRegistry* intrinsicRoleRegistry) {
  zc::Vector<bool> crateTaskCapable;
  crateTaskCapable.resize(modules.size());
  for (auto& value : crateTaskCapable) value = false;
  if (factModuleIndices.size() > modules.size() ||
      signatureFacts.size() < factModuleIndices.size() ||
      importedSignatures.size() < factModuleIndices.size()) {
    for (auto& value : crateTaskCapable) value = true;
    return zc::mv(crateTaskCapable);
  }
  zc::Vector<bool> moduleHasTaskConstructs;
  moduleHasTaskConstructs.resize(modules.size());
  for (auto& value : moduleHasTaskConstructs) value = false;
  for (size_t factIndex = 0; factIndex < factModuleIndices.size(); ++factIndex) {
    const size_t moduleIndex = factModuleIndices[factIndex];
    if (moduleIndex >= modules.size()) continue;
    const auto& boundView = modules[moduleIndex];
    auto inventoryResult = BodyFactRequirementInventoryBuilder::build(
        {boundView.boundModule(), identities, semanticTypes, &signatureFacts[factIndex],
         &importedSignatures[factIndex], intrinsicRoleRegistry});
    if (!inventoryResult.is<VerifiedBodyFactRequirementInventory>()) {
      moduleHasTaskConstructs[moduleIndex] = true;
      continue;
    }
    const auto& inventory = inventoryResult.get<VerifiedBodyFactRequirementInventory>();
    moduleHasTaskConstructs[moduleIndex] =
        hasTaskConstructRequirement(inventory) || containsScopeExpression(boundView);
  }
  for (size_t moduleIndex = 0; moduleIndex < modules.size(); ++moduleIndex) {
    auto crateEntry = identities.crate(modules[moduleIndex].crate());
    if (crateEntry == zc::none) {
      crateTaskCapable[moduleIndex] = true;
      continue;
    }
    const auto crateBytes = ZC_ASSERT_NONNULL(crateEntry).key().encode();
    for (size_t other = 0; other < modules.size(); ++other) {
      if (!moduleHasTaskConstructs[other]) continue;
      auto otherCrate = identities.crate(modules[other].crate());
      if (otherCrate == zc::none ||
          ZC_ASSERT_NONNULL(otherCrate).key().encode().asPtr() == crateBytes.asPtr()) {
        crateTaskCapable[moduleIndex] = true;
        break;
      }
    }
  }
  return zc::mv(crateTaskCapable);
}

}  // namespace zomlang::compiler::checker::body
