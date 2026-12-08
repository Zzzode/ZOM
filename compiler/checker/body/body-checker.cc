// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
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

  // RFC 0058 B1/B2: behind the default-off experimental gate, an ordered set of
  // one or two inferred by-value Copy scalar captures per block-body
  // function-expression closure is admitted and published as one capture fact
  // per captured binding. Every other capture (three or more captures,
  // captured parameters, references, moves, mutation, comparisons, explicit
  // `use []`, escape) keeps the capability drain below. The `captures` vector
  // stays empty unless the flag is on and every requirement is admitted.
  zc::Maybe<binder::AnonymousOwnerLocalKey> firstRejectedCaptureClosure;
  bool capturesAllAdmitted = input.experimentalCaptures;
  if (input.experimentalCaptures) {
    for (const auto& requirement : input.requirements.captureRequirements()) {
      const auto& closureKey = requirement.key.closure;
      // Classify each closure once; its whole admitted set is published
      // together in canonical order.
      bool alreadyClassified = false;
      for (const auto& existing : captures) {
        if (existing.value.closure == closureKey) {
          alreadyClassified = true;
          break;
        }
      }
      if (alreadyClassified) { continue; }
      zc::Maybe<zc::Vector<AdmittedScalarCapture>> admittedSet;
      for (const auto& entity : input.boundModule.definitions().anonymousEntities()) {
        if (entity.key == closureKey) {
          admittedSet = admittedScalarCaptureSet(input, entity.key, entity.node);
          break;
        }
      }
      if (admittedSet == zc::none) {
        capturesAllAdmitted = false;
        if (firstRejectedCaptureClosure == zc::none) {
          firstRejectedCaptureClosure = closureKey.clone();
        }
        continue;
      }
      for (const auto& captured : ZC_ASSERT_NONNULL(admittedSet)) {
        auto capturedSpan =
            parsedModule.spanFor(input.boundModule.tree().node(captured.referenceNode).range);
        if (capturedSpan == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 zc::none, captured.referenceNode, zc::none,
                                 factPath(CheckedFactGroup::Capture));
        }
        auto captureKey = checked::CaptureKey{closureKey.clone(),
                                              binder::BindingTarget::ownerLocal(captured.binding)};
        zc::Vector<checked::PlaceProjection> projections;
        captures.add(checked::CaptureFactMap::Entry{
            captureKey.clone(),
            checked::CheckedCaptureFact{
                closureKey.clone(), captureKey.target.clone(),
                checked::CheckedPlaceFact{
                    captured.referenceNode,
                    checked::PlaceRoot(checked::OwnerLocalPlaceRoot{captured.binding}),
                    zc::mv(projections), captured.type, /*mutablePlace=*/false,
                    /*movable=*/true},
                checked::CaptureMode::Copy, checked::CaptureOrigin::Inferred, captured.type,
                ZC_ASSERT_NONNULL(capturedSpan).clone()},
            zc::Array<uint8_t>()});
      }
    }
  }

  if (input.requirements.captureRequirements().size() != 0 && !capturesAllAdmitted) {
    // An explicit `use [...]` clause or an inferred free-variable capture this
    // slice cannot lower is legal source it drains as a capability rejection
    // (ZOM4125 inside an inherent method, ZOM4099 otherwise) instead of
    // reaching the MissingRequiredFact invariant, which surfaces to the user as
    // an internal compiler error. When the gate admitted some requirements but
    // not all, the span targets the first closure that stayed outside the
    // slice.
    const auto& closure = firstRejectedCaptureClosure != zc::none
                              ? ZC_ASSERT_NONNULL(firstRejectedCaptureClosure)
                              : input.requirements.captureRequirements()[0].key.closure;
    for (const auto& entity : input.boundModule.definitions().anonymousEntities()) {
      if (entity.key != closure) { continue; }
      const auto& tree = input.boundModule.tree();
      if (!tree.contains(entity.node)) { break; }
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, entity.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          BodyProductionSite site{
              entity.node,
              checked::CheckedNodeKey{static_cast<uint32_t>(tree.node(entity.node).kind),
                                      ownerOrdinal, entity.source.clone()},
              CheckedFactGroup::NodeType, BodyProductionKind::Unsupported};
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
        }
      }
      break;
    }
    zc::Maybe<identity::DefId> closureOwner;
    ZC_IF_SOME(ownerKey, closure.owner().definitionKey()) {
      ZC_IF_SOME(owner, input.identities.definition(ownerKey)) { closureOwner = owner.handle(); }
    }
    return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                           zc::mv(closureOwner), zc::none, zc::none,
                           factPath(CheckedFactGroup::Capture));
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
      // For-in pattern binding: the introducer is the ForInStatement, not a
      // VariableDeclarator. The definition type is the array element type,
      // read from the first element's NodeType fact. The pattern fact is
      // produced on the IdentifierPattern node.
      if (site.patternPath.size() == 0 && tree.contains(site.introducer) &&
          tree.node(site.introducer).kind == ast::SyntaxKind::ForInStatement) {
        const auto& forIn = tree.node(site.introducer);
        const ast::NodeId collection(forIn.payload.words[ast::kForInStatementExpressionWord]);
        if (!tree.contains(collection) ||
            tree.node(collection).kind != ast::SyntaxKind::ArrayLiteral) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, definition.node, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        const auto& arrayLit = tree.node(collection);
        const ast::NodeList elems{arrayLit.payload.words[ast::kArrayLiteralElemsFirstWord],
                                  arrayLit.payload.words[ast::kArrayLiteralElemsSizeWord]};
        if (!tree.contains(elems) || elems.size == 0) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, definition.node, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        const auto firstElem = tree.list(elems)[0];
        auto elemType = nodeTypeFact(firstElem);
        if (elemType == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, firstElem, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        auto declaredType = valueType(input.signatureFacts, definition.definition);
        auto ownerPreorder = definitionPreorder(input.boundModule, definition.definition);
        if (declaredType == zc::none || ownerPreorder == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, definition.node, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        ZC_IF_SOME(expectedType, declaredType) {
          ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
            if (ZC_ASSERT_NONNULL(elemType).value != expectedType) {
              const auto productionSiteValue = siteFor(firstElem);
              if (productionSiteValue == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                       0, definition.definition, firstElem,
                                       definition.source.clone(),
                                       factPath(CheckedFactGroup::DefinitionType));
              }
              ZC_IF_SOME(ps, productionSiteValue) {
                return attachRecoveryLedger(rejectTypeMismatch(ps, ownerOrdinal, expectedType,
                                                               ZC_ASSERT_NONNULL(elemType).value),
                                            input, factStoreBrands);
              }
            }
          }
        }
        definitionTypes.add(checked::DefinitionTypeMap::Entry{
            definition.definition, ZC_ASSERT_NONNULL(elemType).value, zc::Array<uint8_t>()});
        // Produce the pattern fact on the IdentifierPattern node.
        const ast::NodeId bindingPattern(forIn.payload.words[ast::kForInStatementBindingWord]);
        if (tree.contains(bindingPattern) &&
            tree.node(bindingPattern).kind == ast::SyntaxKind::IdentifierPattern) {
          auto patternProduction = siteFor(bindingPattern);
          if (patternProduction != zc::none) {
            ZC_IF_SOME(patternSite, patternProduction) {
              auto pattern = identifierPatternFact(patternSite, definition.definition,
                                                   ZC_ASSERT_NONNULL(elemType).value);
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
        continue;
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
      if (initializerType == zc::none ||
          (initializerLiteral == zc::none && initializerAggregate == zc::none &&
           initializerCast == zc::none) ||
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
      if (definition.record.kind() == identity::DefinitionKind::Constant) {
        if (initializerLiteral == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, initializer, definition.source.clone(),
                                 factPath(CheckedFactGroup::Constant));
        }
        ZC_IF_SOME(literalEntry, initializerLiteral) {
          constants.add(constant_evaluation::evaluateScalar(definition.definition, initializer,
                                                            literalEntry.value));
        }
      }
    }
  }

  // Produce exhaustiveness facts for admitted matches. The scrutinee type is
  // already in nodeTypes from the main production loop. A bool scrutinee
  // produces a Closed domain with the two bool literal constructors; an
  // integer scrutinee produces an OpenRequiresCatchAll domain with the
  // integer literal constructors read from each literal arm's pattern.
  for (const auto& site : productionSites) {
    if (site.primaryGroup != CheckedFactGroup::Exhaustiveness) continue;
    const auto& matchNode = input.boundModule.tree().node(site.node);
    const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchStmtScrutineeWord]);
    auto scrutineeType = nodeTypeFact(scrutinee);
    if (scrutineeType == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
    }
    identity::SemanticTypeId scrutineeTypeId;
    ZC_IF_SOME(entry, scrutineeType) { scrutineeTypeId = entry.value; }
    auto scrutineeKind = primitiveKindOf(input.semanticTypes, scrutineeTypeId);
    zc::Maybe<identity::DefId> enumDef;
    if (scrutineeKind == zc::none) {
      // A non-primitive scrutinee is admitted only when it is a closed nominal
      // enum type whose definition is visible in this module.
      auto lookup = input.semanticTypes.get(scrutineeTypeId);
      if (lookup.is<type::SemanticTypeLookup>()) {
        const auto& data = lookup.get<type::SemanticTypeLookup>().data();
        if (data.is<type::semantic::NominalTypeData>()) {
          const auto& nominal = data.get<type::semantic::NominalTypeData>();
          // The enum may be declared in another module, so its kind comes from
          // the session-wide identity authority rather than this module's
          // declaration scan.
          auto record = input.identities.definition(nominal.definition);
          if (record == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::NodeType));
          }
          ZC_IF_SOME(entry, record) {
            if (entry.record().kind() == identity::DefinitionKind::Enum) {
              enumDef = nominal.definition;
            }
          }
        }
      }
      if (enumDef == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
      }
    }
    bool isBool = false;
    if (enumDef == zc::none) {
      ZC_IF_SOME(kind, scrutineeKind) { isBool = kind == type::semantic::PrimitiveKind::Bool; }
    }
    if (enumDef != zc::none) {
      // Enum scrutinee: resolve each EnumPattern arm to its variant definition
      // and discriminant, produce NodeType + Literal facts on the pattern node,
      // and emit a Closed domain with the N EnumVariantPattern constructors.
      const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                               matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
      if (!input.boundModule.tree().contains(arms) || arms.size < 2) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      zc::Vector<checked::PatternConstructor> covered;
      for (size_t index = 0; index < arms.size; ++index) {
        const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
        if (!input.boundModule.tree().contains(armId)) continue;
        const auto& arm = input.boundModule.tree().node(armId);
        if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
        if (!input.boundModule.tree().contains(pattern) ||
            input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::EnumPattern) {
          continue;
        }
        auto resolution = resolveEnumPatternVariant(input, pattern);
        if (resolution.shape == zc::none) {
          // A qualifier or member that names nothing is a source error the user
          // can fix, so it is reported as a name-resolution diagnostic at the
          // stage that performed the lookup instead of reaching the
          // missing-fact invariant.
          if (resolution.miss == EnumPatternMiss::kUnknownQualifier ||
              resolution.miss == EnumPatternMiss::kUnknownMember) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, pattern)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                auto patternSpan = input.boundModule.parsedModule().spanFor(
                    input.boundModule.tree().node(pattern).range);
                if (patternSpan == zc::none) { patternSpan = site.key.sourceSpan.clone(); }
                return attachRecoveryLedger(
                    rejectEnumPatternName(site, ownerOrdinal, resolution, pattern,
                                          zc::mv(ZC_ASSERT_NONNULL(patternSpan))),
                    input, factStoreBrands);
              }
            }
          }
          // A qualified path of three or more segments is legal source the
          // variant resolver cannot name, and a wrong name with no resolvable
          // body owner cannot carry a diagnostic. Drain both as a capability
          // gap: ZOM4125 inside an inherent method, ZOM4099 otherwise. Every
          // other miss is a disagreement between resolved facts and stays on
          // the missing-fact invariant.
          const bool sourceError = resolution.miss != EnumPatternMiss::kContract;
          if (sourceError || enumPatternPathIsOverQualified(input.boundModule.tree(), pattern)) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, pattern,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        ZC_IF_SOME(value, resolution.shape) {
          // Produce the NodeType fact on the EnumPattern node so the HIR
          // builder and verifier can validate the comparison operand types.
          recordNodeType(pattern, value.enumType);
          // Produce the Literal fact carrying the variant discriminant as an
          // integer constant so the HIR builder synthesizes
          // `scrutinee == discriminant` through the equality path.
          auto magnitude = signature::CanonicalInteger::fromScalar(
              signature::IntegerSign::NonNegative, value.discriminant);
          auto patternSpan = input.boundModule.parsedModule().spanFor(
              input.boundModule.tree().node(pattern).range);
          if (patternSpan == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, pattern,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::Exhaustiveness));
          }
          literals.add(checked::LiteralFactMap::Entry{
              pattern,
              checked::CheckedLiteralFact{
                  pattern, signature::CanonicalConstValue::integer(zc::mv(magnitude)),
                  value.enumType, ZC_ASSERT_NONNULL(patternSpan).clone()},
              zc::Array<uint8_t>()});
          covered.add(checked::PatternConstructor(checked::EnumVariantPattern{value.variant}));
        }
      }
      if (covered.size() != arms.size) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      // The canonical codec requires covered constructors in ascending encoded
      // order. EnumVariantPattern records sort by their variant DefinitionKey,
      // which may differ from source arm order. Sort the entries by
      // their variant key.
      const auto enumPatternLess = [&](const auto& left, const auto& right) {
        const auto leftEntry = input.identities.definition(
            left.variant().template get<checked::EnumVariantPattern>().variant);
        const auto rightEntry = input.identities.definition(
            right.variant().template get<checked::EnumVariantPattern>().variant);
        if (leftEntry == zc::none || rightEntry == zc::none) {
          return rightEntry == zc::none && leftEntry != zc::none;
        }
        return ZC_ASSERT_NONNULL(leftEntry).key() < ZC_ASSERT_NONNULL(rightEntry).key();
      };
      basic::stableSort(covered.asPtr(), enumPatternLess);
      // Enumerate every variant of the closed enum domain and diff against the
      // covered set. A match that leaves a variant uncovered is unsound: the
      // scrutinee can reach a variant with no arm.
      zc::Vector<checked::PatternConstructor> missing;
      zc::Maybe<const signature::NominalSignature&> scrutineeSignature;
      for (const auto& signature : input.signatureFacts.signatures()) {
        if (signature.definition != ZC_ASSERT_NONNULL(enumDef) ||
            !signature.payload.variant().is<signature::NominalSignature>()) {
          continue;
        }
        if (scrutineeSignature != zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        scrutineeSignature = signature.payload.variant().get<signature::NominalSignature>();
      }
      if (scrutineeSignature == zc::none) {
        // A foreign enum's variant list is part of its published signature, the
        // same record `resolveEnumPatternVariant` resolved the arm patterns from.
        ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(enumDef))) {
          if (!imported.payload.variant().is<signature::NominalSignature>()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::Exhaustiveness));
          }
          scrutineeSignature = imported.payload.variant().get<signature::NominalSignature>();
        }
      }
      if (scrutineeSignature == zc::none) {
        // Without the variant list the closed domain is unknown, so the match
        // cannot be admitted as exhaustive.
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(),
                               factPath(CheckedFactGroup::Exhaustiveness));
      }
      ZC_IF_SOME(nominal, scrutineeSignature) {
        for (const auto candidate : nominal.variants) {
          bool isCovered = false;
          for (const auto& constructor : covered) {
            if (constructor.variant().get<checked::EnumVariantPattern>().variant == candidate) {
              isCovered = true;
              break;
            }
          }
          if (!isCovered) {
            missing.add(checked::PatternConstructor(checked::EnumVariantPattern{candidate}));
          }
        }
      }
      if (missing.size() > 0) {
        // Sort missing by variant key for deterministic diagnostic output.
        basic::stableSort(missing.asPtr(), enumPatternLess);
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return rejectNonExhaustiveMatch(site, ownerOrdinal, zc::mv(missing));
          }
        }
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(),
                               factPath(CheckedFactGroup::Exhaustiveness));
      }
      exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
          site.node,
          checked::ExhaustivenessFact{
              site.node, scrutineeTypeId, checked::ExhaustivenessDomain::Closed, zc::mv(covered),
              zc::Vector<checked::PatternConstructor>(), zc::Vector<ast::NodeId>()},
          zc::Array<uint8_t>()});
    } else if (isBool) {
      // Bool scrutinee: read each literal arm to determine which of the two
      // closed-domain constructors (false, true) are covered. A default arm
      // covers the remainder. A match that leaves a constructor uncovered is
      // unsound: the scrutinee can reach a value with no arm.
      const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                               matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
      if (!input.boundModule.tree().contains(arms) || arms.size < 1) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      bool sawTrue = false;
      bool sawFalse = false;
      bool sawDefault = false;
      for (size_t index = 0; index < arms.size; ++index) {
        const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
        if (!input.boundModule.tree().contains(armId)) continue;
        const auto& arm = input.boundModule.tree().node(armId);
        if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
        if (!input.boundModule.tree().contains(pattern)) continue;
        if (input.boundModule.tree().node(pattern).kind == ast::SyntaxKind::WildcardPattern) {
          sawDefault = true;
          continue;
        }
        if (input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::LiteralPattern) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        const ast::NodeId literal(
            input.boundModule.tree().node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
        if (!input.boundModule.tree().contains(literal) ||
            input.boundModule.tree().node(literal).kind != ast::SyntaxKind::BoolLiteral) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        if (input.boundModule.tree().node(literal).payload.words[ast::kBoolLiteralValueWord] != 0) {
          sawTrue = true;
        } else {
          sawFalse = true;
        }
      }
      zc::Vector<checked::PatternConstructor> covered;
      covered.add(checked::PatternConstructor(
          checked::LiteralPattern{checked::CanonicalLiteral::boolean(false)}));
      covered.add(checked::PatternConstructor(
          checked::LiteralPattern{checked::CanonicalLiteral::boolean(true)}));
      if (!sawDefault) {
        zc::Vector<checked::PatternConstructor> missing;
        if (!sawFalse) {
          missing.add(checked::PatternConstructor(
              checked::LiteralPattern{checked::CanonicalLiteral::boolean(false)}));
        }
        if (!sawTrue) {
          missing.add(checked::PatternConstructor(
              checked::LiteralPattern{checked::CanonicalLiteral::boolean(true)}));
        }
        if (missing.size() > 0) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return rejectNonExhaustiveMatch(site, ownerOrdinal, zc::mv(missing));
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
      }
      exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
          site.node,
          checked::ExhaustivenessFact{
              site.node, scrutineeTypeId, checked::ExhaustivenessDomain::Closed, zc::mv(covered),
              zc::Vector<checked::PatternConstructor>(), zc::Vector<ast::NodeId>()},
          zc::Array<uint8_t>()});
    } else {
      // Integer scrutinee: find each literal arm's pattern and read its checked
      // literal fact. The open integer domain requires the default arm.
      const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                               matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
      if (!input.boundModule.tree().contains(arms) || arms.size < 2) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      zc::Vector<checked::CanonicalLiteral> integerLiterals;
      for (size_t index = 0; index < arms.size; ++index) {
        const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
        if (!input.boundModule.tree().contains(armId)) continue;
        const auto& arm = input.boundModule.tree().node(armId);
        if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
        if (!input.boundModule.tree().contains(pattern) ||
            input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::LiteralPattern) {
          continue;
        }
        const ast::NodeId literal(
            input.boundModule.tree().node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
        if (!input.boundModule.tree().contains(literal) ||
            input.boundModule.tree().node(literal).kind != ast::SyntaxKind::IntLiteral) {
          continue;
        }
        auto literalFact = factEntry(literals.asPtr(), literal);
        if (literalFact == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, literal,
                                 site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Literal));
        }
        ZC_IF_SOME(fact, literalFact) { integerLiterals.add(fact.value.literal.clone()); }
      }
      if (integerLiterals.size() == 0) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      zc::Vector<checked::PatternConstructor> covered;
      for (size_t literalIndex = 0; literalIndex < integerLiterals.size(); ++literalIndex) {
        covered.add(checked::PatternConstructor(
            checked::LiteralPattern{zc::mv(integerLiterals[literalIndex])}));
      }
      exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
          site.node,
          checked::ExhaustivenessFact{site.node, scrutineeTypeId,
                                      checked::ExhaustivenessDomain::OpenRequiresCatchAll,
                                      zc::mv(covered), zc::Vector<checked::PatternConstructor>(),
                                      zc::Vector<ast::NodeId>()},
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
  // Only annotated-initializer erasures occupy the top-level Coercion fact
  // Top-level coercions (annotated initializer and return site) each occupy a
  // node requirement in the Coercion group; argument-position erasures ride
  // inside their call's argument adjustments and are validated through the
  // call fact instead.
  size_t topLevelEraseCount = 0;
  for (const auto& erase : dynErases) {
    if (erase.site == checked::CoercionSite::AnnotatedInitializer ||
        erase.site == checked::CoercionSite::Return) {
      ++topLevelEraseCount;
    }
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
  ZC_IF_SOME(brand, substitutionBrand) {
    zc::Vector<checked::FrozenSubstitutionStore::Record> records;
    // RFC 0056: one record per distinct generic-call substitution, in site
    // order. Canonical bytes are filled by writeCanonicalRecords below.
    for (const auto& pending : pendingGenericCalls) {
      bool duplicate = false;
      for (const auto& existing : records) {
        if (existing.value.parameters.size() != pending.parameters.size()) continue;
        bool same = true;
        for (size_t index = 0; index < existing.value.parameters.size(); ++index) {
          if (existing.value.parameters[index] != pending.parameters[index] ||
              existing.value.arguments[index] != pending.arguments[index]) {
            same = false;
            break;
          }
        }
        if (same) {
          duplicate = true;
          break;
        }
      }
      if (duplicate) { continue; }
      zc::Vector<identity::GenericParameterKey> parameters;
      zc::Vector<identity::SemanticTypeId> arguments;
      for (const auto& parameter : pending.parameters) { parameters.add(parameter.clone()); }
      for (const auto argument : pending.arguments) { arguments.add(argument); }
      records.add(checked::FrozenSubstitutionStore::Record{
          checked::SubstitutionData{zc::mv(parameters), zc::mv(arguments)},
          zc::heapArray<uint8_t>(1, uint8_t{0xa1})});
    }
    substitutions = checked::FrozenSubstitutionStore::from(context, brand, zc::mv(records));
  }
  ZC_IF_SOME(brand, witnessBrand) {
    zc::Vector<checked::FrozenWitnessStore::Record> records;
    if (dynErases.size() != 0) {
      // One witness argument set per distinct (subject, interface, impl)
      // triple, in site order. Every in-slice erasure shares one witness set;
      // dedupe repeated erasures through the same impl.
      // One witness argument set per distinct (subject, interface, impl)
      // triple, in site order. The interface participates in the key: although
      // one impl currently satisfies exactly one principal, two erasures of
      // the same subject through different interface instantiations must not
      // collapse into one witness set.
      zc::Vector<checked::WitnessEntry> entries;
      for (const auto& erase : dynErases) {
        bool duplicate = false;
        for (const auto& existing : entries) {
          if (existing.subject == erase.concrete &&
              existing.interface.interface == erase.interface && existing.impl == erase.impl) {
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
            erase.concrete,
            signature::InterfaceInstantiation{erase.interface,
                                              zc::Vector<identity::SemanticTypeId>()},
            erase.impl, zc::mv(bindings), zc::Vector<checked::WitnessArgumentsId>()});
      }
      checked::WitnessArgumentsData data;
      for (auto& entry : entries) { data.entries.add(zc::mv(entry)); }
      // The store canonical-order gate requires a non-empty record; with a
      // single record the byte content is not compared here. Field validity is
      // independently checked when a coercion references this witness set.
      records.add(checked::FrozenWitnessStore::Record{zc::mv(data),
                                                      zc::heapArray<uint8_t>(1, uint8_t{0xa1})});
    }
    // RFC 0056: generic calls (slice 1) share one canonical empty witness set,
    // appended after dyn-erase records so it never shifts the erase idAt(0).
    if (pendingGenericCalls.size() != 0) {
      records.add(checked::FrozenWitnessStore::Record{
          checked::WitnessArgumentsData{zc::Vector<checked::WitnessEntry>()},
          zc::heapArray<uint8_t>(1, uint8_t{0xa0})});
    }
    witnesses = checked::FrozenWitnessStore::from(context, brand, zc::mv(records));
  }
  if (substitutions == zc::none || witnesses == zc::none) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle, module, 0);
  }

  // RFC 0056: attach the frozen substitution and empty-witness record ids to
  // each admitted generic call's checked envelope. Dispatch facts copy these
  // fields during dispatch-fact construction.
  zc::Maybe<checked::WitnessArgumentsId> genericWitnessId;
  if (pendingGenericCalls.size() != 0) {
    ZC_IF_SOME(substitutionView, substitutions) {
      ZC_IF_SOME(witnessView, witnesses) {
        // The generic empty witness record is the last witness record.
        if (witnessView.records().size() == 0) {
          return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module,
                                 0);
        }
        genericWitnessId = witnessView.idAt(witnessView.records().size() - 1);
        if (genericWitnessId == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module,
                                 0);
        }
        auto findSubstitutionId = [&](zc::ArrayPtr<const identity::GenericParameterKey> parameters,
                                      zc::ArrayPtr<const identity::SemanticTypeId> arguments)
            -> zc::Maybe<checked::CanonicalSubstitutionId> {
          const auto& storeRecords = substitutionView.records();
          for (uint32_t index = 0; index < storeRecords.size(); ++index) {
            const auto& candidate = storeRecords[index].value;
            if (candidate.parameters.size() != parameters.size()) continue;
            bool same = true;
            for (size_t field = 0; field < parameters.size(); ++field) {
              if (candidate.parameters[field] != parameters[field] ||
                  candidate.arguments[field] != arguments[field]) {
                same = false;
                break;
              }
            }
            if (same) { return substitutionView.idAt(index); }
          }
          return zc::none;
        };
        for (auto& callEntry : calls) {
          for (const auto& pending : pendingGenericCalls) {
            if (callEntry.key != pending.node) continue;
            auto substitutionId =
                findSubstitutionId(pending.parameters.asPtr(), pending.arguments.asPtr());
            if (substitutionId == zc::none || genericWitnessId == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                     module, 0);
            }
            callEntry.value.invocation.substitutions = zc::mv(substitutionId);
            callEntry.value.invocation.witnesses = genericWitnessId;
            break;
          }
        }
      }
    }
  }

  // Build the concrete-to-dyn coercion facts once the witness store is frozen,
  // since each DynErase step references the frozen witness set id.
  zc::Maybe<checked::WitnessArgumentsId> eraseWitnessId;
  if (dynErases.size() != 0) {
    ZC_IF_SOME(witnessView, witnesses) { eraseWitnessId = witnessView.idAt(0); }
    if (eraseWitnessId == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
    }
  }
  zc::Vector<checked::CoercionFactMap::Entry> coercionEntries;
  if (dynErases.size() != 0) {
    ZC_IF_SOME(witnessId, eraseWitnessId) {
      for (const auto& erase : dynErases) {
        // Argument-position erasures ride inside the call's CheckedArgumentFact
        // adjustment rather than the top-level coercion map.
        if (erase.site != checked::CoercionSite::AnnotatedInitializer &&
            erase.site != checked::CoercionSite::Return) {
          continue;
        }
        zc::Vector<checked::CoercionStep> steps;
        steps.add(checked::CoercionStep(
            checked::DynEraseStep{signature::InterfaceInstantiation{
                                      erase.interface, zc::Vector<identity::SemanticTypeId>()},
                                  erase.impl, witnessId}));
        auto eraseSpan = input.boundModule.parsedModule().spanFor(
            input.boundModule.tree().node(erase.node).range);
        coercionEntries.add(checked::CoercionFactMap::Entry{
            erase.node,
            checked::CoercionAdjustment{erase.site, erase.concrete, erase.existential,
                                        zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(eraseSpan))},
            zc::Array<uint8_t>()});
      }
      // Attach the argument-position DynErase adjustments to their enclosing
      // call facts. Each adjustment source/destination must equal the argument
      // fact's source/parameter types, which the verifier re-checks.
      if (eraseWitnessId != zc::none) {
        for (auto& callEntry : calls) {
          zc::Vector<checked::CheckedArgumentFact> adjustedArguments;
          for (auto& argument : callEntry.value.invocation.arguments) {
            zc::Maybe<checked::CoercionAdjustment> adjustment = zc::mv(argument.adjustment);
            if (adjustment == zc::none) {
              for (const auto& erase : dynErases) {
                if (erase.site != checked::CoercionSite::Argument ||
                    erase.node != argument.sourceNode || erase.concrete != argument.sourceType ||
                    erase.existential != argument.parameterType) {
                  continue;
                }
                zc::Vector<checked::CoercionStep> steps;
                steps.add(checked::CoercionStep(checked::DynEraseStep{
                    signature::InterfaceInstantiation{erase.interface,
                                                      zc::Vector<identity::SemanticTypeId>()},
                    erase.impl, ZC_ASSERT_NONNULL(eraseWitnessId)}));
                auto span = input.boundModule.parsedModule().spanFor(
                    input.boundModule.tree().node(erase.node).range);
                adjustment = checked::CoercionAdjustment{
                    checked::CoercionSite::Argument, erase.concrete, erase.existential,
                    zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(span))};
                break;
              }
            }
            adjustedArguments.add(
                checked::CheckedArgumentFact{argument.sourceNode, argument.sourceType,
                                             argument.parameterType, zc::mv(adjustment)});
          }
          callEntry.value.invocation.arguments = zc::mv(adjustedArguments);
        }
        // Attach the aggregate-field DynErase adjustments to their enclosing
        // aggregate element facts. Each adjustment source/destination must
        // equal the element's source/destination types, which the verifier
        // re-checks.
        for (auto& aggEntry : aggregates) {
          for (auto& elem : aggEntry.value.elements) {
            if (elem.adjustment != zc::none) continue;
            for (const auto& erase : dynErases) {
              if (erase.site != checked::CoercionSite::AggregateField ||
                  erase.node != elem.sourceNode || erase.concrete != elem.sourceType ||
                  erase.existential != elem.destinationType) {
                continue;
              }
              zc::Vector<checked::CoercionStep> steps;
              steps.add(checked::CoercionStep(checked::DynEraseStep{
                  signature::InterfaceInstantiation{erase.interface,
                                                    zc::Vector<identity::SemanticTypeId>()},
                  erase.impl, ZC_ASSERT_NONNULL(eraseWitnessId)}));
              auto span = input.boundModule.parsedModule().spanFor(
                  input.boundModule.tree().node(erase.node).range);
              elem.adjustment = checked::CoercionAdjustment{
                  checked::CoercionSite::AggregateField, erase.concrete, erase.existential,
                  zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(span))};
              break;
            }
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

}  // namespace zomlang::compiler::checker::body
