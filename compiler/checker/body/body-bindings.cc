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
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

// Shape probes use the type when it is available. Local annotations are
// checked with their diagnostics before any body facts are produced.
zc::Maybe<identity::SemanticTypeId> probeSourceType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId syntax,
    const cross_module::ImportedSignatureView* importedSignatures,
    const signature::VerifiedSignatureFacts* localSignatures) {
  return signature::resolveSourceType(boundModule, identities, semanticTypes, syntax,
                                      importedSignatures, localSignatures)
      .type;
}

checked::CheckedNodeKey cloneNodeKey(const checked::CheckedNodeKey& key) {
  return checked::CheckedNodeKey{key.syntaxKind, key.schemaPreorder, key.sourceSpan.clone()};
}

checked::CheckedFactsInvariantRejected rejectInvariant(signature::CheckerInvariantKind kind,
                                                       identity::ModuleId module, uint32_t ordinal,
                                                       zc::Maybe<identity::DefId>&& owner,
                                                       zc::Maybe<ast::NodeId>&& node,
                                                       zc::Maybe<identity::SourceSpan>&& span,
                                                       zc::Vector<uint32_t>&& structuralFieldPath) {
  zc::Maybe<identity::Sha256Digest> noExpected;
  zc::Maybe<identity::Sha256Digest> noActual;
  zc::Vector<signature::CheckerVerificationFailure> failures;
  failures.add(signature::CheckerVerificationFailure(signature::CheckerInvariantFact{
      kind, signature::CheckerInvariantStage::Body, module, zc::mv(owner), zc::mv(node),
      zc::mv(span), zc::mv(structuralFieldPath), zc::mv(noExpected), zc::mv(noActual), ordinal}));
  return checked::CheckedFactsInvariantRejected{zc::mv(failures)};
}

checked::CheckedFactsInvariantRejected rejectRecoveryInvariant(
    inference::InferenceRecoveryRejected&& rejection) {
  zc::Vector<signature::CheckerVerificationFailure> failures;
  failures.add(zc::mv(rejection.failure));
  return checked::CheckedFactsInvariantRejected{zc::mv(failures)};
}

zc::Maybe<const binder::PatternBindingSite&> patternBindingSite(
    const binder::DefinitionInventory& inventory,
    const binder::MaterializedDefinitionInventoryEntry& definition) {
  const auto& materialized = definition.site.value();
  if (materialized.is<binder::PatternBindingSite>()) {
    return materialized.get<binder::PatternBindingSite>();
  }
  zc::Maybe<const binder::PatternBindingSite&> result;
  for (const auto& candidate : inventory.definitions()) {
    if (candidate.node != definition.node || candidate.kind != definition.record.kind()) {
      continue;
    }
    const auto& site = candidate.site.value();
    if (!site.is<binder::PatternBindingSite>() || result != zc::none) { return zc::none; }
    result = site.get<binder::PatternBindingSite>();
  }
  return result;
}

zc::Maybe<identity::DefId> initializerOwner(const CheckerBoundModuleView& boundModule,
                                            ast::NodeId initializer) {
  const auto& tree = boundModule.tree();
  const auto inventory = binder::DefinitionInventory::collect(tree);
  for (const auto& definition : boundModule.definitions().definitions()) {
    ZC_IF_SOME(binding, patternBindingSite(inventory, definition)) {
      if (!tree.contains(binding.introducer) ||
          tree.node(binding.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        continue;
      }
      const auto& declarator = tree.node(binding.introducer);
      if (ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]) == initializer) {
        return definition.definition;
      }
    }
  }
  return zc::none;
}

bool subtreeContains(const ast::Tree& tree, ast::NodeId root, ast::NodeId target) {
  bool contains = false;
  ast::visitTreePreOrder(tree, root, [&](ast::NodeId node, const ast::Node&) {
    if (node == target) contains = true;
  });
  return contains;
}

// RFC 0060 R2: the admitted keyword spawn is a zero-modifier, no-priority
// `spawn f(a)` whose body is an ExpressionStatement wrapping a single
// CallExpression. Returns that inner call node, or none for block/modifier
// spawns and any non-call body. Mirrors the surface-admission structural gate
// so the checker and ownership layer admit exactly the same shape.
zc::Maybe<ast::NodeId> callFormSpawnInnerCall(const ast::Tree& tree, ast::NodeId spawnNode) {
  if (!tree.contains(spawnNode) || tree.node(spawnNode).kind != ast::SyntaxKind::SpawnExpression) {
    return zc::none;
  }
  const auto& spawn = tree.node(spawnNode);
  if (spawn.payload.words[ast::kSpawnExpressionModFlagsWord] != 0 ||
      spawn.payload.words[ast::kSpawnExpressionPriorityWord] != 0) {
    return zc::none;
  }
  const ast::NodeId body(spawn.payload.words[ast::kSpawnExpressionBodyWord]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::ExpressionStatement) {
    return zc::none;
  }
  const ast::NodeId inner(tree.node(body).payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(inner) || tree.node(inner).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  // The admitted spawn form passes exactly one i64 argument. A zero- or
  // multi-argument call is not the admitted form; treating it as one would let
  // fact production reject a source the surface already admitted, so the
  // structural gate declines it here and the surface rejection stays in charge.
  const ast::NodeList innerArgs{tree.node(inner).payload.words[ast::kCallExpressionArgsFirstWord],
                                tree.node(inner).payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(innerArgs) || tree.list(innerArgs).size() != 1) { return zc::none; }
  return inner;
}

// True when `callNode` is the ordinary entry call nested inside an admitted
// zero-modifier keyword spawn (`spawn f(a)`). The task whitelist pre-pass and
// the TaskSpawnFact own entry/argument validation; this recognizes only the
// structural containment so the generic direct-call rail can widen exactly the
// spawn entry's i64 argument carrier without touching unrelated callers.
bool isCallFormSpawnInnerCall(const ast::Tree& tree, ast::NodeId callNode) {
  const auto statement = tree.parentOf(callNode);
  const auto spawn = tree.parentOf(statement);
  return callFormSpawnInnerCall(tree, spawn) == callNode;
}

bool isOwnerLocalPattern(const CheckerBoundModuleView& boundModule, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) continue;
    const auto& binding = site.get<binder::PatternBindingSite>();
    if (!tree.contains(binding.introducer)) { continue; }
    // A for-in pattern binding (`x` in `for (let x in [..])`) has the
    // ForInStatement as its introducer, not a VariableDeclarator. The pattern
    // is the ForInStatement's binding child.
    if (tree.node(binding.introducer).kind == ast::SyntaxKind::ForInStatement) {
      const auto& forIn = tree.node(binding.introducer);
      const ast::NodeId forInPattern(forIn.payload.words[ast::kForInStatementBindingWord]);
      if (forInPattern != node) continue;
    } else if (tree.node(binding.introducer).kind == ast::SyntaxKind::VariableDeclarator) {
      const auto& declarator = tree.node(binding.introducer);
      const ast::NodeId pattern(declarator.payload.words[ast::kVariableDeclaratorPatternWord]);
      if (pattern == node) {
        // Direct pattern match -- fall through to the body check.
      } else if (tree.contains(pattern) &&
                 tree.node(pattern).kind == ast::SyntaxKind::TuplePattern) {
        // A tuple-destructure sub-pattern (IdentifierPattern inside the
        // TuplePattern) is also an owner-local pattern.
        const auto& tuplePattern = tree.node(pattern);
        const ast::NodeList subPatterns{tuplePattern.payload.words[ast::kTuplePatternPatsFirstWord],
                                        tuplePattern.payload.words[ast::kTuplePatternPatsSizeWord]};
        if (!tree.contains(subPatterns)) continue;
        bool found = false;
        for (const auto sub : tree.list(subPatterns)) {
          if (sub == node) {
            found = true;
            break;
          }
        }
        if (!found) continue;
      } else {
        continue;
      }
    } else {
      continue;
    }
    for (const auto& definition : boundModule.definitions().definitions()) {
      // An owner local may be declared inside a function, method, constructor,
      // or destructor body. The later HIR gate drains every non-admitted body
      // per definition (ZOM4099), so accepting the pattern here only removes a
      // spurious fact requirement; it does not admit the body to lowering.
      const bool isFunction = definition.record.kind() == identity::DefinitionKind::Function &&
                              tree.contains(definition.node) &&
                              tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl;
      const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method &&
                            tree.contains(definition.node) &&
                            tree.node(definition.node).kind == ast::SyntaxKind::MethodDecl;
      const bool isConstructor =
          definition.record.kind() == identity::DefinitionKind::Constructor &&
          tree.contains(definition.node) &&
          tree.node(definition.node).kind == ast::SyntaxKind::ConstructorDecl;
      const bool isDestructor = definition.record.kind() == identity::DefinitionKind::Destructor &&
                                tree.contains(definition.node) &&
                                tree.node(definition.node).kind == ast::SyntaxKind::DestructorDecl;
      if (!isFunction && !isMethod && !isConstructor && !isDestructor) continue;
      const auto bodyWord = isFunction      ? ast::kFunctionDeclBodyWord
                            : isMethod      ? ast::kMethodDeclBodyWord
                            : isConstructor ? ast::kConstructorDeclBodyWord
                                            : ast::kDestructorDeclBodyWord;
      const ast::NodeId body(tree.node(definition.node).payload.words[bodyWord]);
      if (tree.contains(body) && subtreeContains(tree, body, node)) { return true; }
    }
  }
  return false;
}

/// \brief True for a definition kind that owns an executable body.
bool ownsExecutableBody(identity::DefinitionKind kind) noexcept {
  switch (kind) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
    case identity::DefinitionKind::Closure:
      return true;
    default:
      return false;
  }
}

/// \brief Returns the innermost body-owning definition whose subtree contains
/// `node`.
///
/// Depth is the definition's owner-chain length, so the deepest match wins. Two
/// distinct definitions at the same depth would make the owner ambiguous, which
/// fails closed with none rather than guessing.
///
/// This admits every kind that owns a body, not just `Function`. A source
/// diagnostic needs an owner to build its recovery root, so restricting this to
/// `Function` silently disabled every owner-scoped diagnostic inside a method,
/// constructor, or destructor -- the refusal fell through to the invariant rail
/// with a fully diagnosed user error already in hand.
zc::Maybe<identity::DefId> enclosingBodyOwner(const CheckerBoundModuleView& boundModule,
                                              ast::NodeId node) {
  const auto& tree = boundModule.tree();
  zc::Maybe<identity::DefId> result;
  size_t bestDepth = 0;
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (!ownsExecutableBody(definition.record.kind()) ||
        !subtreeContains(tree, definition.node, node)) {
      continue;
    }
    const size_t depth = definition.record.owners().size();
    if (result == zc::none || depth > bestDepth) {
      result = definition.definition;
      bestDepth = depth;
    } else if (depth == bestDepth) {
      return zc::none;
    }
  }
  return result;
}

/// \brief True when the binder attached an executable owner body to the
/// definition. A bodyless interface requirement method has none.
///
/// Mirrors hir::detail::hasExecutableBody; the checker cannot depend on the HIR
/// internal header, so the owner-body walk is duplicated here.
bool hasExecutableOwnerBody(const CheckerBoundModuleView& boundModule,
                            const binder::MaterializedDefinitionInventoryEntry& definition) {
  for (const auto& body : boundModule.definitions().ownerBodies()) {
    const auto& owner = body.owner().owner();
    if (owner.kind() == binder::StableBodyOwnerKind::Definition) {
      ZC_IF_SOME(key, owner.definitionKey()) {
        if (key == definition.key) { return true; }
      }
      continue;
    }
    if (definition.record.owners().size() == 0) { return true; }
  }
  return false;
}

/// \brief True when a method definition is a concrete method with a body
/// supplied by a standalone `impl Interface for Type` block (an Implementation
/// stable owner). Interface requirement declarations are not impl-owned;
/// inherent struct/class methods are owned by their nominal, not by an impl.
bool providedByImplWithBody(const CheckerBoundModuleView& boundModule,
                            const binder::MaterializedDefinitionInventoryEntry& definition) {
  if (definition.record.kind() != identity::DefinitionKind::Method ||
      !hasExecutableOwnerBody(boundModule, definition)) {
    return false;
  }
  for (const auto& owner : definition.record.owners()) {
    if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) { return true; }
  }
  return false;
}

/// \brief True when an impl method's signature declares a shared or mutable
/// borrowed receiver with no raises or ABI suffix. Mirrors the HIR builder's
/// `methodReceiverIsBorrowed` admission predicate so the two gates agree.
bool implMethodReceiverIsBorrowed(const BodyCheckingInput& input, identity::DefId method) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != method) { continue; }
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) { return false; }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.receiver == zc::none || callable.raises != zc::none || callable.abi != zc::none) {
      return false;
    }
    const auto mode = ZC_ASSERT_NONNULL(callable.receiver).mode;
    return mode == signature::ReceiverMode::Shared || mode == signature::ReceiverMode::Mutable;
  }
  return false;
}

zc::Maybe<identity::SemanticTypeId> callableSuccess(const signature::VerifiedSignatureFacts& facts,
                                                    identity::DefId callable) {
  zc::Maybe<identity::SemanticTypeId> result;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != callable) continue;
    if (result != zc::none ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    result = semanticSignature.payload.variant().get<signature::CallableSignature>().success;
  }
  return result;
}

zc::Maybe<identity::SemanticTypeId> callableRaises(const signature::VerifiedSignatureFacts& facts,
                                                   identity::DefId callable) {
  zc::Maybe<identity::SemanticTypeId> result;
  bool found = false;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != callable) continue;
    if (found || !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    found = true;
    result = semanticSignature.payload.variant().get<signature::CallableSignature>().raises;
  }
  return result;
}

bool isExternCdecl(const signature::VerifiedSignatureFacts& facts, identity::DefId callable) {
  for (const auto& signature : facts.signatures()) {
    if (signature.definition != callable) continue;
    const auto& payload = signature.payload.variant();
    return payload.is<signature::CallableSignature>() &&
           payload.get<signature::CallableSignature>().abi == signature::ExternAbi::Cdecl;
  }
  return false;
}

/// \brief Returns the intrinsic role declared on a callable definition, or
/// none when the definition is not an intrinsic or its signature is not
/// uniquely resolvable. Role identity, not spelling, selects task facts.
zc::Maybe<ast::CoreIntrinsicRole> callableIntrinsicRole(
    const signature::VerifiedSignatureFacts& facts, identity::DefId callable) {
  zc::Maybe<ast::CoreIntrinsicRole> result;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != callable) continue;
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) return zc::none;
    const auto& intrinsic =
        semanticSignature.payload.variant().get<signature::CallableSignature>().intrinsic;
    if (intrinsic == zc::none) return zc::none;
    if (result != zc::none) return zc::none;
    result = ZC_ASSERT_NONNULL(intrinsic).role;
  }
  return result;
}

/// \brief Resolves the canonical handle type returned by the session-registered
/// task_spawn intrinsic, or none when the role is unoccupied. An unannotated
/// keyword spawn binding (`let h = spawn f(a);`) has no declared annotation,
/// and the non-exported intrinsic is absent from the importer's signature
/// view, so the ground success type (`Task<i64>` under the current role
/// contract) recorded on the registry at occupation time is the only
/// canonical source for the handle node type.
zc::Maybe<identity::SemanticTypeId> taskSpawnIntrinsicHandleType(const BodyCheckingInput& input) {
  if (input.intrinsicRoleRegistry == nullptr) { return zc::none; }
  return input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
}

/// \brief Constructs the canonical error-union type `success | raises` for a
/// raising call. Flattens nested unions, sorts alternatives by their canonical
/// key encoding, and deduplicates. Returns none when canonicalization fails.
zc::Maybe<identity::SemanticTypeId> canonicalErrorUnionType(const BodyCheckingInput& input,
                                                            identity::SemanticTypeId success,
                                                            identity::SemanticTypeId raises) {
  zc::Vector<identity::SemanticTypeId> flat;
  auto appendFlat = [&](identity::SemanticTypeId id) {
    auto lookup = input.semanticTypes.get(id);
    if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::UnionTypeData>()) {
      for (const auto alternative : data.get<type::semantic::UnionTypeData>().alternatives) {
        flat.add(alternative);
      }
    } else {
      flat.add(id);
    }
    return true;
  };
  if (!appendFlat(success) || !appendFlat(raises)) return zc::none;
  struct Alternative {
    identity::SemanticTypeId id;
    zc::Array<uint8_t> key;
  };
  zc::HashSet<identity::SemanticTypeId> seen;
  zc::Vector<Alternative> alternatives;
  for (const auto id : flat) {
    if (seen.contains(id)) { continue; }
    seen.insert(id);
    auto lookup = input.semanticTypes.get(id);
    if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
    const auto bytes = lookup.get<type::SemanticTypeLookup>().key().bytes();
    alternatives.add(Alternative{id, zc::heapArray(bytes)});
  }
  if (alternatives.size() < 2) { return zc::none; }
  basic::stableSort(alternatives.asPtr(), [](const Alternative& left, const Alternative& right) {
    return left.key.asPtr() < right.key.asPtr();
  });
  zc::Vector<identity::SemanticTypeId> sortedAlternatives(alternatives.size());
  for (const auto& alternative : alternatives) { sortedAlternatives.add(alternative.id); }
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(sortedAlternatives)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief True when the residual type is accepted by the enclosing raises
/// type: either identical, a union alternative of the enclosing raises, or a
/// residual union whose every alternative is accepted by the enclosing raises
/// (subset-to-superset propagation).
///
/// This mirrors `type::semantic::residualAcceptedByRaises` for the checker's
/// canonical type-header boundary. HIR, MIR, and LIR consume the shared
/// helper; both implementations must stay in lockstep.
bool residualAcceptedByRaises(const BodyCheckingInput& input, identity::SemanticTypeId residual,
                              identity::SemanticTypeId enclosingRaises) {
  if (residual == enclosingRaises) return true;
  auto residualLookup = input.semanticTypes.get(residual);
  if (residualLookup.is<type::SemanticTypeLookup>()) {
    const auto& residualData = residualLookup.get<type::SemanticTypeLookup>().data();
    if (residualData.is<type::semantic::UnionTypeData>()) {
      const auto& alternatives = residualData.get<type::semantic::UnionTypeData>().alternatives;
      if (alternatives.empty()) return false;
      for (const auto alternative : alternatives) {
        if (!residualAcceptedByRaises(input, alternative, enclosingRaises)) return false;
      }
      return true;
    }
  }
  auto raisesLookup = input.semanticTypes.get(enclosingRaises);
  if (!raisesLookup.is<type::SemanticTypeLookup>()) return false;
  const auto& raisesData = raisesLookup.get<type::SemanticTypeLookup>().data();
  if (!raisesData.is<type::semantic::UnionTypeData>()) return false;
  for (const auto alternative : raisesData.get<type::semantic::UnionTypeData>().alternatives) {
    if (alternative == residual) return true;
  }
  return false;
}

zc::Maybe<identity::SemanticTypeId> valueType(const signature::VerifiedSignatureFacts& facts,
                                              identity::DefId definition) {
  zc::Maybe<identity::SemanticTypeId> result;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != definition) continue;
    if (result != zc::none ||
        !semanticSignature.payload.variant().is<signature::ValueSignature>()) {
      return zc::none;
    }
    result = semanticSignature.payload.variant().get<signature::ValueSignature>().type;
  }
  return result;
}

zc::Maybe<const signature::ValueSignature&> valueSignatureOf(
    const signature::VerifiedSignatureFacts& facts, identity::DefId definition) {
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != definition ||
        !semanticSignature.payload.variant().is<signature::ValueSignature>()) {
      continue;
    }
    return semanticSignature.payload.variant().get<signature::ValueSignature>();
  }
  return zc::none;
}

zc::Maybe<const signature::ValueSignature&> valueSignatureOf(
    const signature::VerifiedSignatureFacts& facts,
    const cross_module::ImportedSignatureView* importedSignatures, identity::DefId definition) {
  ZC_IF_SOME(local, valueSignatureOf(facts, definition)) { return local; }
  if (importedSignatures == nullptr) return zc::none;
  const auto lookup = [&](const signature::SemanticSignature& semanticSignature)
      -> zc::Maybe<const signature::ValueSignature&> {
    const auto& payload = semanticSignature.payload.variant();
    if (!payload.is<signature::ValueSignature>()) return zc::none;
    return payload.get<signature::ValueSignature>();
  };
  ZC_IF_SOME(imported, importedSignatures->lookupDefinition(definition)) {
    ZC_IF_SOME(value, lookup(imported)) { return value; }
  }
  ZC_IF_SOME(imported, importedSignatures->supportDefinition(definition)) {
    ZC_IF_SOME(value, lookup(imported)) { return value; }
  }
  return zc::none;
}

zc::Maybe<identity::DefId> resolvedDefinition(const binder::ImmutableBindingMetadata& bindings,
                                              ast::NodeId node) {
  zc::Maybe<identity::DefId> result;
  for (const auto& resolution : bindings.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>() || result != zc::none) { return zc::none; }
    result = target.get<binder::DefinitionBindingTarget>().definition;
  }
  return result;
}

zc::Maybe<binder::OwnerLocalBindingId> resolvedOwnerLocal(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node) {
  zc::Maybe<binder::OwnerLocalBindingId> result;
  for (const auto& resolution : bindings.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::OwnerLocalBindingTarget>() || result != zc::none) { return zc::none; }
    result = target.get<binder::OwnerLocalBindingTarget>().binding;
  }
  return result;
}

zc::Maybe<identity::CallableParameterId> resolvedCallableParameter(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node) {
  zc::Maybe<identity::CallableParameterId> result;
  for (const auto& resolution : bindings.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::CallableParameterBindingTarget>() || result != zc::none) {
      return zc::none;
    }
    result = target.get<binder::CallableParameterBindingTarget>().parameter;
  }
  return result;
}

zc::Maybe<ast::NodeId> ownerLocalInitializer(const CheckerBoundModuleView& boundModule,
                                             binder::OwnerLocalBindingId binding) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding) continue;
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) { return zc::none; }
    const auto& pattern = site.get<binder::PatternBindingSite>();
    if (!tree.contains(pattern.introducer) ||
        tree.node(pattern.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return zc::none;
    }
    const ast::NodeId initializer(
        tree.node(pattern.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    return initializer;
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> ownerLocalReferenceType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), node);
  if (binding == zc::none) return zc::none;
  return ownerLocalBindingType(input, ZC_ASSERT_NONNULL(binding), nodeTypes);
}

zc::Maybe<identity::SemanticTypeId> ownerLocalBindingType(
    const BodyCheckingInput& input, binder::OwnerLocalBindingId value,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto initializer = ownerLocalInitializer(input.boundModule, value);
  const auto& tree = input.boundModule.tree();
  ZC_IF_SOME(initializerNode, initializer) {
    // An annotated owner local binds to its declared annotation type. The
    // definition-type production independently verifies the initializer
    // meets that annotation (a concrete-to-dyn erasure coerces at the
    // initializer site), so every later reference must see the bound
    // annotation rather than the initializer's raw type. Reading the
    // initializer node type here would let a reference to an erased
    // `let a: dyn I = c` flow as the concrete type, fabricating a second
    // erasure or accepting an unsound dyn-to-concrete move.
    auto declared =
        ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                          initializerNode, &input.importedSignatures);
    if (declared != zc::none) { return declared; }
    // A tuple-destructure sub-binding (`let (a, b) = (e0, e1);`) has the
    // tuple literal as its initializer, but the sub-binding's type is the
    // element type at the corresponding index, not the tuple type. The
    // pattern path `[0, index]` (0 = tuple element domain) carries the
    // element index.
    if (tree.contains(initializerNode) &&
        tree.node(initializerNode).kind == ast::SyntaxKind::TupleLiteral) {
      for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
        if (local.binding != value || !local.site.value().is<binder::PatternBindingSite>()) {
          continue;
        }
        const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
        if (patternSite.patternPath.size() >= 2 && patternSite.patternPath[0] == 0) {
          const uint32_t elementIndex = patternSite.patternPath[1];
          const auto& tupleLiteral = tree.node(initializerNode);
          const ast::NodeList elems{tupleLiteral.payload.words[ast::kTupleLiteralElemsFirstWord],
                                    tupleLiteral.payload.words[ast::kTupleLiteralElemsSizeWord]};
          if (tree.contains(elems) && elementIndex < elems.size) {
            const auto element = tree.list(elems)[elementIndex];
            for (const auto& entry : nodeTypes) {
              if (entry.key == element) return entry.value;
            }
          }
        }
      }
    }
    for (const auto& entry : nodeTypes) {
      if (entry.key == initializerNode) { return entry.value; }
    }
    // Shape probes can query a binding before expression checking reaches
    // its initializer. Resolve the supported structural cases there.
    if (tree.contains(initializerNode) &&
        tree.node(initializerNode).kind == ast::SyntaxKind::BinaryExpr) {
      return unannotatedBinaryInitializerType(input, initializerNode, nodeTypes, 0);
    }
    if (tree.contains(initializerNode) &&
        tree.node(initializerNode).kind == ast::SyntaxKind::ScopeExpression) {
      return scopeValueType(input, initializerNode, nodeTypes);
    }
    if (tree.contains(initializerNode) &&
        tree.node(initializerNode).kind == ast::SyntaxKind::CallExpression) {
      return taskJoinInitializerType(input, initializerNode, nodeTypes);
    }
    return zc::none;
  }
  // RFC 0057 slice 1b: a closure parameter has no initializer; the binder
  // materializes it on the owner-local rail with a DeclarationDefinitionSite
  // at the FunctionParameterDecl. Its reference type is the parameter's
  // closed source annotation.
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != value || !local.site.value().is<binder::DeclarationDefinitionSite>()) {
      continue;
    }
    const auto parameterNode = local.site.value().get<binder::DeclarationDefinitionSite>().node;
    if (!tree.contains(parameterNode) ||
        tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
      continue;
    }
    const ast::NodeId annotation(
        tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(input.boundModule, input.identities, input.semanticTypes, annotation,
                           &input.importedSignatures, &input.signatureFacts);
  }
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != value || !local.site.value().is<binder::PatternBindingSite>()) {
      continue;
    }
    const auto& site = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer)) { return zc::none; }
    const auto kind = tree.node(site.introducer).kind;
    if (kind == ast::SyntaxKind::MatchArmStmt || kind == ast::SyntaxKind::MatchArmExpr ||
        kind == ast::SyntaxKind::ForInStatement) {
      ZC_IF_SOME(type, factEntry(nodeTypes, local.node)) { return type.value; }
      return zc::none;
    }
    if (tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) { return zc::none; }
    const ast::NodeId annotation(
        tree.node(site.introducer).payload.words[ast::kVariableDeclaratorTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(input.boundModule, input.identities, input.semanticTypes, annotation,
                           &input.importedSignatures, &input.signatureFacts);
  }
  return zc::none;
}

/// \brief Resolves the type a scope expression produces without reading the
/// scope's own node-type fact: unit when the block has no trailing expression,
/// otherwise the trailing expression's type. The tail's own site may run after
/// the scope, so a missing fact is resolved structurally from the same leaves
/// the reference and binary productions use; those productions independently
/// recompute and verify the same type, so the two agree. Returns none when the
/// trailing expression's type cannot be resolved at all, which leaves the
/// consumer unproduced and drains at the capability boundary rather than
/// silently typing the scope as unit.
zc::Maybe<identity::SemanticTypeId> scopeValueType(
    const BodyCheckingInput& input, ast::NodeId scopeNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(scopeNode) || tree.node(scopeNode).kind != ast::SyntaxKind::ScopeExpression) {
    return zc::none;
  }
  const ast::NodeId body(tree.node(scopeNode).payload.words[ast::kScopeExpressionBodyWord]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  ast::NodeId tailExpression;
  if (tree.contains(statements) && statements.size != 0) {
    ast::NodeId tailItem = tree.list(statements)[statements.size - 1];
    if (tree.contains(tailItem) && tree.node(tailItem).kind == ast::SyntaxKind::StatementListItem) {
      tailItem = ast::NodeId(tree.node(tailItem).payload.words[ast::kStatementListItemItemWord]);
    }
    if (tree.contains(tailItem) &&
        tree.node(tailItem).kind == ast::SyntaxKind::ExpressionStatement) {
      tailExpression =
          ast::NodeId(tree.node(tailItem).payload.words[ast::kExpressionStatementExpressionWord]);
    }
  }
  // A trailing assignment (`scope { acc = 1; }`) is a statement whose value is
  // discarded, so the block produces unit rather than the assignment's type.
  if (tree.contains(tailExpression) &&
      tree.node(tailExpression).kind == ast::SyntaxKind::AssignmentExpr) {
    tailExpression = ast::NodeId();
  }
  if (!tree.contains(tailExpression)) {
    // A block with no trailing expression produces unit.
    auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Unit}));
    if (admitted.is<identity::IdentityInvariant>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(admitted.get<type::semantic::CanonicalTypeData>()));
    if (interned.is<identity::IdentityInvariant>()) { return zc::none; }
    return interned.get<type::SemanticTypeInterned>().id;
  }
  for (const auto& entry : nodeTypes) {
    if (entry.key == tailExpression) return entry.value;
  }
  if (tree.node(tailExpression).kind == ast::SyntaxKind::IdentExpr) {
    return ownerLocalReferenceType(input, tailExpression, nodeTypes);
  }
  if (tree.node(tailExpression).kind == ast::SyntaxKind::BinaryExpr) {
    return unannotatedBinaryInitializerType(input, tailExpression, nodeTypes, 0);
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> ownerLocalInitializerDeclaredType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, ast::NodeId initializer,
    const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (!local.site.value().is<binder::PatternBindingSite>()) continue;
    const auto& site = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer) ||
        tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const auto& declarator = tree.node(site.introducer);
    if (ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]) != initializer) {
      continue;
    }
    const ast::NodeId annotation(declarator.payload.words[ast::kVariableDeclaratorTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
  }
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (!definition.site.value().is<binder::PatternBindingSite>()) continue;
    const auto& site = definition.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer) ||
        tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const auto& declarator = tree.node(site.introducer);
    if (ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]) != initializer) {
      continue;
    }
    const ast::NodeId annotation(declarator.payload.words[ast::kVariableDeclaratorTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
  }
  return zc::none;
}

bool isUpdateOperand(const ast::Tree& tree, ast::NodeId node) {
  const auto parent = tree.parentOf(node);
  if (!tree.contains(parent)) return false;
  const auto& syntax = tree.node(parent);
  if (syntax.kind == ast::SyntaxKind::UnaryExpression) {
    const auto op =
        static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
    return (op == ast::UnaryOperatorKind::PreIncrement ||
            op == ast::UnaryOperatorKind::PreDecrement) &&
           ast::NodeId(syntax.payload.words[ast::kUnaryExpressionOperandWord]) == node;
  }
  if (syntax.kind == ast::SyntaxKind::PostfixExpression) {
    const auto op =
        static_cast<ast::PostfixOperatorKind>(syntax.payload.words[ast::kPostfixExpressionOpWord]);
    return (op == ast::PostfixOperatorKind::Increment ||
            op == ast::PostfixOperatorKind::Decrement) &&
           ast::NodeId(syntax.payload.words[ast::kPostfixExpressionOperandWord]) == node;
  }
  return false;
}

bool isMutableOwnerLocal(const CheckerBoundModuleView& boundModule, ast::NodeId reference) {
  ZC_IF_SOME(binding, resolvedOwnerLocal(boundModule.bindings(), reference)) {
    return isMutableOwnerLocalBinding(boundModule, binding);
  }
  return false;
}

bool isMutableOwnerLocalBinding(const CheckerBoundModuleView& boundModule,
                                binder::OwnerLocalBindingId binding) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding || !local.site.value().is<binder::PatternBindingSite>()) {
      continue;
    }
    const auto& site = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer)) return false;
    const auto introducer = tree.node(site.introducer).kind;
    if (introducer == ast::SyntaxKind::ForInStatement) {
      return boundModule.parsedModule().forInBindingIsMutable(site.introducer);
    }
    if (introducer != ast::SyntaxKind::VariableDeclarator) return false;
    for (auto parent = tree.parentOf(site.introducer); tree.contains(parent);
         parent = tree.parentOf(parent)) {
      const auto& declaration = tree.node(parent);
      if (declaration.kind != ast::SyntaxKind::LetStmt) continue;
      const auto enclosing = tree.parentOf(parent);
      if (tree.contains(enclosing) && tree.node(enclosing).kind == ast::SyntaxKind::ForStmt &&
          ast::NodeId(tree.node(enclosing).payload.words[ast::kForStmtInitWord]) == parent) {
        // A for-loop init local is writable from its update clause.
        return true;
      }
      return static_cast<ast::BindingDeclarationKind>(
                 declaration.payload.words[ast::kLetStmtKindWord]) ==
             ast::BindingDeclarationKind::Mut;
    }
    return false;
  }
  return false;
}

namespace {

ast::NodeId supportedWriteTarget(const ast::Tree& tree, ast::NodeId assignment) {
  if (!tree.contains(assignment)) return {};
  const auto& syntax = tree.node(assignment);
  if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return {};
  const auto operation =
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]);
  if (operation != ast::AssignmentOperatorKind::Assign &&
      primitiveCompoundOperation(operation) == zc::none) {
    return {};
  }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  return tree.contains(target) && tree.contains(value) ? target : ast::NodeId();
}

bool isSimpleLocalWriteShape(const CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  const auto target = supportedWriteTarget(tree, assignment);
  return tree.contains(target) && tree.node(target).kind == ast::SyntaxKind::IdentExpr;
}

ast::NodeId dotWriteObject(const ast::Tree& tree, ast::NodeId assignment) {
  const auto target = supportedWriteTarget(tree, assignment);
  if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::MemberExpression) {
    return {};
  }
  const auto& member = tree.node(target);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return {};
  }
  return ast::NodeId(member.payload.words[ast::kMemberExpressionObjectWord]);
}

}  // namespace

// A plain local write to a mutable owner local: the structural shape plus the
// existing mutability requirement. All current scalar-write call sites keep
// this behavior; an initializer-less let write is recognized separately by the
// LocalWriteRegistry.
bool isSimpleLocalWrite(const CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  if (!isSimpleLocalWriteShape(boundModule, assignment)) return false;
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(assignment);
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  return isMutableOwnerLocal(boundModule, target);
}

// True when a first write value is a Copy scalar literal (integer or bool) or
// a reference to a callable parameter. A self reference resolves to an owner
// local, never a parameter, so `v = v` is excluded; a binary or compound RHS
// is not a literal/parameter, so `v = v + 1` and `v += 1` are excluded.
bool eligibleLateInitValue(const CheckerBoundModuleView& boundModule, const ast::Node& assignment) {
  const auto& tree = boundModule.tree();
  const auto writeOp = static_cast<ast::AssignmentOperatorKind>(
      assignment.payload.words[ast::kAssignmentExprOpWord]);
  if (writeOp != ast::AssignmentOperatorKind::Assign) return false;
  const ast::NodeId value(assignment.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(value)) return false;
  const auto valueKind = tree.node(value).kind;
  if (valueKind == ast::SyntaxKind::IntLiteral || valueKind == ast::SyntaxKind::BoolLiteral) {
    return true;
  }
  if (valueKind == ast::SyntaxKind::IdentExpr) {
    // A parameter copy is a sound first initialization. A self reference
    // (`v = v`) resolves to an owner local rather than a parameter, so it is
    // excluded here and drains as an unsupported uninitialized read.
    return resolvedCallableParameter(boundModule.bindings(), value) != zc::none;
  }
  return false;
}

LocalWriteRegistry buildLocalWriteRegistry(const CheckerBoundModuleView& boundModule) {
  LocalWriteRegistry registry;
  const auto& tree = boundModule.tree();
  // Unwraps a direct StatementListItem to its item node.
  auto statementItemFor = [&](ast::NodeId itemNode) -> zc::Maybe<ast::NodeId> {
    if (!tree.contains(itemNode) ||
        tree.node(itemNode).kind != ast::SyntaxKind::StatementListItem) {
      return zc::none;
    }
    return ast::NodeId(tree.node(itemNode).payload.words[ast::kStatementListItemItemWord]);
  };
  for (const auto& definition : boundModule.definitions().definitions()) {
    const bool isFunction = definition.record.kind() == identity::DefinitionKind::Function &&
                            tree.contains(definition.node) &&
                            tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl;
    const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method &&
                          tree.contains(definition.node) &&
                          tree.node(definition.node).kind == ast::SyntaxKind::MethodDecl;
    const bool isDestructor = definition.record.kind() == identity::DefinitionKind::Destructor &&
                              tree.contains(definition.node) &&
                              tree.node(definition.node).kind == ast::SyntaxKind::DestructorDecl;
    if (!isFunction && !isMethod && !isDestructor) continue;
    const auto bodyWord = isFunction ? ast::kFunctionDeclBodyWord
                          : isMethod ? ast::kMethodDeclBodyWord
                                     : ast::kDestructorDeclBodyWord;
    const ast::NodeId bodyNode(tree.node(definition.node).payload.words[bodyWord]);
    if (!tree.contains(bodyNode) || tree.node(bodyNode).kind != ast::SyntaxKind::BlockStmt) {
      continue;
    }
    const ast::NodeList statements{tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsFirstWord],
                                   tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(statements)) continue;

    // Straight-line seen set of initializer-less immutable bindings already
    // initialized by an earlier direct statement on this path.
    zc::Vector<binder::OwnerLocalBindingId> initializedLets;
    for (ast::NodeId itemNode : tree.list(statements)) {
      if (!tree.contains(itemNode) ||
          tree.node(itemNode).kind != ast::SyntaxKind::StatementListItem) {
        continue;
      }
      const ast::NodeId statement(
          tree.node(itemNode).payload.words[ast::kStatementListItemItemWord]);
      if (!tree.contains(statement) ||
          tree.node(statement).kind != ast::SyntaxKind::ExpressionStatement) {
        continue;
      }
      const ast::NodeId writeNode(
          tree.node(statement).payload.words[ast::kExpressionStatementExpressionWord]);
      if (!tree.contains(writeNode) ||
          tree.node(writeNode).kind != ast::SyntaxKind::AssignmentExpr) {
        continue;
      }
      const auto& write = tree.node(writeNode);
      const ast::NodeId target(write.payload.words[ast::kAssignmentExprLhsWord]);
      if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IdentExpr) continue;
      const auto binding = resolvedOwnerLocal(boundModule.bindings(), target);
      if (binding == zc::none) continue;
      // Mutable locals are owned by the existing isSimpleLocalWrite path.
      if (isMutableOwnerLocal(boundModule, target)) continue;

      const bool alreadyInitialized = [&] {
        for (const auto& seen : initializedLets) {
          if (seen == ZC_ASSERT_NONNULL(binding)) return true;
        }
        return false;
      }();
      const bool declaredWithInitializer =
          ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(binding)) != zc::none;

      if (alreadyInitialized || declaredWithInitializer) {
        if (isSimpleLocalWriteShape(boundModule, writeNode)) {
          registry.entries.add(LocalWriteEntry{writeNode, LocalWriteClass::ImmutableReinit});
        }
      } else if (eligibleLateInitValue(boundModule, write)) {
        registry.entries.add(LocalWriteEntry{writeNode, LocalWriteClass::FirstInitialization});
        initializedLets.add(ZC_ASSERT_NONNULL(binding));
      }
      // Otherwise NotClassified: the write stays Unsupported and drains ZOM4099.
    }

    // Bounded conditional-local-write diamond: an initializer-less immutable
    // binding followed by a statement-level if/else whose two arms each hold
    // exactly one plain assignment to that binding. Each arm write is that
    // path's first (and only admitted) initialization. A body that is not the
    // bounded shape contributes nothing and its nested writes stay
    // fail-closed; that is slice 3's one-write-per-arm bound.
    if (statements.size == 3) {
      auto letItem = statementItemFor(tree.list(statements)[0]);
      auto ifItem = statementItemFor(tree.list(statements)[1]);
      ast::NodeId letStmt;
      ast::NodeId ifStmt;
      ZC_IF_SOME(node, letItem) { letStmt = node; }
      ZC_IF_SOME(node, ifItem) { ifStmt = node; }
      if (letItem != zc::none && ifItem != zc::none &&
          tree.node(letStmt).kind == ast::SyntaxKind::LetStmt &&
          tree.node(ifStmt).kind == ast::SyntaxKind::IfStmt) {
        const auto& let = tree.node(letStmt);
        const ast::NodeId declarations(let.payload.words[ast::kLetStmtDeclarationsWord]);
        const ast::NodeId cond(tree.node(ifStmt).payload.words[ast::kIfStmtCondWord]);
        const ast::NodeId thenBlockId(tree.node(ifStmt).payload.words[ast::kIfStmtThenStmtWord]);
        const ast::NodeId elseBlockId(tree.node(ifStmt).payload.words[ast::kIfStmtElseStmtWord]);
        bool bounded = tree.contains(declarations) &&
                       tree.node(declarations).kind == ast::SyntaxKind::VariableDeclaratorList &&
                       tree.contains(cond) && tree.contains(thenBlockId) &&
                       tree.contains(elseBlockId) &&
                       tree.node(thenBlockId).kind == ast::SyntaxKind::BlockStmt &&
                       tree.node(elseBlockId).kind == ast::SyntaxKind::BlockStmt;
        ast::NodeId pattern;
        if (bounded) {
          const ast::NodeList declarators{
              tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
              tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
          bounded = tree.contains(declarators) && declarators.size == 1;
          if (bounded) {
            const auto declarator = tree.list(declarators)[0];
            const ast::NodeId init(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
            const ast::NodeId ty(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorTyWord]);
            pattern = ast::NodeId(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
            bounded = tree.contains(ty) && !tree.contains(init) && tree.contains(pattern) &&
                      tree.node(pattern).kind == ast::SyntaxKind::IdentifierPattern;
          }
        }
        // A body that does not match the bounded shape leaves `pattern` empty;
        // the nested writes stay fail-closed on the lowering drain, so there is
        // nothing to classify here.
        if (!bounded) continue;
        const auto targetName = tree.node(pattern).payload.words[ast::kIdentifierPatternNameWord];
        // Scan every statement of each arm in source order. The first plain
        // assignment to the target on a path is that path's Initialize; any
        // later plain assignment to the same immutable target is an immutable
        // re-write (ZOM4024). An arm with no target assignment is the
        // missing-branch case left to the ownership rail (ZOM4093). Statements
        // that are not target assignments leave the body on the fail-closed
        // lowering drain, but recorded writes are still classified.
        auto classifyArm = [&](ast::NodeId blockId) {
          const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                  tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
          if (!tree.contains(arm)) return;
          bool armSeen = false;
          for (ast::NodeId itemNode : tree.list(arm)) {
            auto item = statementItemFor(itemNode);
            ast::NodeId exprStmt;
            ZC_IF_SOME(node, item) { exprStmt = node; }
            if (item == zc::none ||
                tree.node(exprStmt).kind != ast::SyntaxKind::ExpressionStatement) {
              continue;
            }
            const ast::NodeId candidate(
                tree.node(exprStmt).payload.words[ast::kExpressionStatementExpressionWord]);
            if (!tree.contains(candidate) ||
                tree.node(candidate).kind != ast::SyntaxKind::AssignmentExpr) {
              continue;
            }
            const auto& assignmentNode = tree.node(candidate);
            const ast::NodeId lhs(assignmentNode.payload.words[ast::kAssignmentExprLhsWord]);
            const ast::NodeId rhs(assignmentNode.payload.words[ast::kAssignmentExprRhsWord]);
            const bool plainAssign =
                static_cast<ast::AssignmentOperatorKind>(
                    assignmentNode.payload.words[ast::kAssignmentExprOpWord]) ==
                ast::AssignmentOperatorKind::Assign;
            const auto binding = resolvedOwnerLocal(boundModule.bindings(), lhs);
            if (!plainAssign || !tree.contains(lhs) ||
                tree.node(lhs).kind != ast::SyntaxKind::IdentExpr ||
                tree.node(lhs).payload.words[ast::kIdentExprNameWord] != targetName ||
                binding == zc::none || isMutableOwnerLocal(boundModule, lhs)) {
              continue;
            }
            if (!armSeen && tree.contains(rhs) &&
                (eligibleLateInitValue(boundModule, assignmentNode) ||
                 (tree.node(rhs).kind == ast::SyntaxKind::IdentExpr &&
                  tree.node(rhs).payload.words[ast::kIdentExprNameWord] != targetName))) {
              registry.entries.add(
                  LocalWriteEntry{candidate, LocalWriteClass::FirstInitialization});
              armSeen = true;
            } else if (armSeen) {
              // A later plain write to the same immutable target on this path
              // is an immutable re-write regardless of its value.
              registry.entries.add(LocalWriteEntry{candidate, LocalWriteClass::ImmutableReinit});
              registry.diamondExtraWrites.add(DiamondExtraWrite{definition.definition, candidate});
            }
          }
        };
        if (bounded) {
          classifyArm(thenBlockId);
          classifyArm(elseBlockId);
          // A join read one empty arm leaves uninitialized. The checker reports
          // this itself (ZOM4093 + ZOM4094) so it lands in the same rejection
          // batch as a ZOM4024 an arm write produces; the structural predicate
          // mirrors the HIR bounded-diamond recognizer (bare parameter or
          // comparison condition, an initializing sibling arm, trailing read
          // of the target).
          const auto conditionKind =
              tree.contains(cond) ? tree.node(cond).kind : ast::SyntaxKind::Unknown;
          const bool diamondCondition = conditionKind == ast::SyntaxKind::IdentExpr ||
                                        conditionKind == ast::SyntaxKind::BinaryExpr;
          auto armStatementCount = [&](ast::NodeId blockId) -> size_t {
            const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                    tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
            return tree.contains(arm) ? arm.size : 0;
          };
          auto armInitializes = [&](ast::NodeId blockId) -> bool {
            const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                    tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (!tree.contains(arm) || arm.size == 0) return false;
            const auto first = statementItemFor(tree.list(arm)[0]);
            ast::NodeId firstStmt;
            ZC_IF_SOME(node, first) { firstStmt = node; }
            if (first == zc::none ||
                tree.node(firstStmt).kind != ast::SyntaxKind::ExpressionStatement) {
              return false;
            }
            const ast::NodeId firstWrite(
                tree.node(firstStmt).payload.words[ast::kExpressionStatementExpressionWord]);
            if (!tree.contains(firstWrite) ||
                tree.node(firstWrite).kind != ast::SyntaxKind::AssignmentExpr ||
                static_cast<ast::AssignmentOperatorKind>(
                    tree.node(firstWrite).payload.words[ast::kAssignmentExprOpWord]) !=
                    ast::AssignmentOperatorKind::Assign) {
              return false;
            }
            const ast::NodeId lhs(tree.node(firstWrite).payload.words[ast::kAssignmentExprLhsWord]);
            return tree.contains(lhs) && tree.node(lhs).kind == ast::SyntaxKind::IdentExpr &&
                   tree.node(lhs).payload.words[ast::kIdentExprNameWord] == targetName;
          };
          const bool thenEmpty = armStatementCount(thenBlockId) == 0;
          const bool elseEmpty = armStatementCount(elseBlockId) == 0;
          // The non-empty arm must be fully classified by this pass: every
          // statement a plain assignment to the target (the first is the
          // initialization, later ones are the ZOM4024 re-writes). An arm that
          // contains any other statement keeps its ordinary unsupported-
          // construct drain, so this pass reports only shapes the checker
          // wholly owns.
          auto armIsAllTargetWrites = [&](ast::NodeId blockId) -> bool {
            const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                    tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (!tree.contains(arm) || arm.size == 0) return false;
            for (ast::NodeId armItemNode : tree.list(arm)) {
              const auto armItem = statementItemFor(armItemNode);
              ast::NodeId armStmt;
              ZC_IF_SOME(node, armItem) { armStmt = node; }
              if (armItem == zc::none ||
                  tree.node(armStmt).kind != ast::SyntaxKind::ExpressionStatement) {
                return false;
              }
              const ast::NodeId write(
                  tree.node(armStmt).payload.words[ast::kExpressionStatementExpressionWord]);
              if (!tree.contains(write) ||
                  tree.node(write).kind != ast::SyntaxKind::AssignmentExpr ||
                  static_cast<ast::AssignmentOperatorKind>(
                      tree.node(write).payload.words[ast::kAssignmentExprOpWord]) !=
                      ast::AssignmentOperatorKind::Assign) {
                return false;
              }
              const ast::NodeId lhs(tree.node(write).payload.words[ast::kAssignmentExprLhsWord]);
              if (!tree.contains(lhs) || tree.node(lhs).kind != ast::SyntaxKind::IdentExpr ||
                  tree.node(lhs).payload.words[ast::kIdentExprNameWord] != targetName) {
                return false;
              }
            }
            return true;
          };
          const bool thenClassified = thenEmpty || armIsAllTargetWrites(thenBlockId);
          const bool elseClassified = elseEmpty || armIsAllTargetWrites(elseBlockId);
          if (diamondCondition && (thenEmpty || elseEmpty) && thenClassified && elseClassified &&
              (armInitializes(thenBlockId) || armInitializes(elseBlockId))) {
            const auto trailing = statementItemFor(tree.list(statements)[2]);
            ast::NodeId trailingStmt;
            ZC_IF_SOME(node, trailing) { trailingStmt = node; }
            if (trailing != zc::none &&
                tree.node(trailingStmt).kind == ast::SyntaxKind::ReturnStmt) {
              const ast::NodeId retValue(
                  tree.node(trailingStmt).payload.words[ast::kReturnStmtValueWord]);
              if (tree.contains(retValue) &&
                  tree.node(retValue).kind == ast::SyntaxKind::IdentExpr &&
                  tree.node(retValue).payload.words[ast::kIdentExprNameWord] == targetName) {
                registry.diamondUninitReads.add(
                    DiamondUninitRead{definition.definition, trailingStmt, pattern});
              }
            }
          }
        }
      }
    }
  }
  return registry;
}

namespace {

bool isMutableProjectedOwnerLocal(const CheckerBoundModuleView& boundModule, ast::NodeId base) {
  const auto& tree = boundModule.tree();
  while (tree.contains(base)) {
    const auto& syntax = tree.node(base);
    if (syntax.kind == ast::SyntaxKind::MemberExpression &&
        static_cast<ast::MemberAccessKind>(
            syntax.payload.words[ast::kMemberExpressionAccessWord]) == ast::MemberAccessKind::Dot) {
      base = ast::NodeId(syntax.payload.words[ast::kMemberExpressionObjectWord]);
    } else if (syntax.kind == ast::SyntaxKind::IndexExpression) {
      base = ast::NodeId(syntax.payload.words[ast::kIndexExpressionObjectWord]);
    } else {
      return syntax.kind == ast::SyntaxKind::IdentExpr && isMutableOwnerLocal(boundModule, base);
    }
  }
  return false;
}

}  // namespace

bool isSimpleOwnerLocalFieldWrite(const CheckerBoundModuleView& boundModule,
                                  ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  const auto base = dotWriteObject(tree, assignment);
  return isMutableProjectedOwnerLocal(boundModule, base);
}

bool isSimpleArrayElementWrite(const CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  const auto target = supportedWriteTarget(tree, assignment);
  if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IndexExpression) {
    return false;
  }
  const auto& indexSyntax = tree.node(target);
  const ast::NodeId base(indexSyntax.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId index(indexSyntax.payload.words[ast::kIndexExpressionIndexWord]);
  return tree.contains(index) && isMutableProjectedOwnerLocal(boundModule, base);
}

bool isSimpleReceiverFieldWrite(const CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  const auto receiver = dotWriteObject(tree, assignment);
  return tree.contains(receiver) && tree.node(receiver).kind == ast::SyntaxKind::ThisExpr;
}

}  // namespace zomlang::compiler::checker::body::detail
