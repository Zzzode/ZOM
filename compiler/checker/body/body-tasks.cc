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

struct JoinOnceViolation {
  JoinOnceCondition condition;
  ast::NodeId primaryNode;
  ast::NodeId noteNode;
  identity::DefId owner;
};

struct JoinOnceCallSite {
  ast::NodeId call;
  ast::NodeId receiverIdent;
  binder::OwnerLocalBindingId binding;
  identity::DefId owner;
};

struct JoinOnceHandle {
  binder::OwnerLocalBindingId binding;
  identity::DefId owner;
  ast::NodeId bindingNode;
};

// Resolves the closed declared type of an owner local binding without reading
// any node-type fact: a `let`/`mut` declarator annotation or a callable
// parameter annotation. Unannotated and pattern-leaf bindings have no
// join-once-visible nominal type and contribute nothing.
zc::Maybe<identity::SemanticTypeId> resolveLocalBindingDeclaredType(
    const CheckerBoundModuleView& boundModule, const CheckerIdentityAuthority& identities,
    type::SemanticTypeStore& semanticTypes, binder::OwnerLocalBindingId binding,
    const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding) continue;
    const auto& site = local.site.value();
    if (site.is<binder::PatternBindingSite>()) {
      const auto& patternSite = site.get<binder::PatternBindingSite>();
      if (!tree.contains(patternSite.introducer) ||
          tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        return zc::none;
      }
      const ast::NodeId annotation(
          tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorTyWord]);
      if (!tree.contains(annotation)) return zc::none;
      return probeSourceType(boundModule, identities, semanticTypes, annotation,
                             importedSignatures);
    }
    const auto& declarationSiteValue = site.get<binder::DeclarationDefinitionSite>();
    if (!tree.contains(declarationSiteValue.node) ||
        tree.node(declarationSiteValue.node).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const ast::NodeId annotation(
        tree.node(declarationSiteValue.node).payload.words[ast::kFunctionParameterDeclTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> joinOnceLocalDeclaredType(const BodyCheckingInput& input,
                                                              binder::OwnerLocalBindingId binding) {
  return resolveLocalBindingDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                         binding, &input.importedSignatures);
}

/// \brief Recognizes the method-form task join the inventory must publish a
/// Join requirement for: `handle.join()` where `handle` is an owner local
/// whose declared type is a nominal carrying a Move-self member. The
/// join-once obligation and the move-self lowering shape apply the same
/// contract; this mirrors them without depending on body-stage node-type
/// facts. Returns the receiver's owner-local binding, or none for every other
/// member call.
static bool inventoryNominalDeclaresMoveSelfMember(
    const BodyFactRequirementInventoryBuildInput& buildInput, identity::DefId nominalDefinition,
    zc::StringPtr memberName) {
  zc::Maybe<const signature::NominalSignature&> nominalFacts;
  for (const auto& semanticSignature : buildInput.signatureFacts->signatures()) {
    if (semanticSignature.definition == nominalDefinition &&
        semanticSignature.payload.variant().is<signature::NominalSignature>()) {
      nominalFacts = semanticSignature.payload.variant().get<signature::NominalSignature>();
      break;
    }
  }
  if (nominalFacts == zc::none) {
    auto imported = buildInput.importedSignatures->lookupDefinition(nominalDefinition);
    if (imported != zc::none &&
        ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::NominalSignature>()) {
      nominalFacts =
          ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalFacts == zc::none) { return false; }

  auto isNamedMethod = [&](identity::DefId candidate) -> bool {
    for (const auto& definition : buildInput.boundModule.definitions().definitions()) {
      if (definition.definition == candidate &&
          definition.record.kind() == identity::DefinitionKind::Method &&
          definition.record.name() == memberName) {
        return true;
      }
    }
    auto entry = buildInput.identities.definition(candidate);
    return entry != zc::none &&
           ZC_ASSERT_NONNULL(entry).record().kind() == identity::DefinitionKind::Method &&
           ZC_ASSERT_NONNULL(entry).record().name() == memberName;
  };
  auto moveSelfCallable =
      [&](identity::DefId candidate) -> zc::Maybe<const signature::CallableSignature&> {
    for (const auto& semanticSignature : buildInput.signatureFacts->signatures()) {
      if (semanticSignature.definition == candidate &&
          semanticSignature.scope.variant().is<signature::MemberSignatureScope>() &&
          semanticSignature.payload.variant().is<signature::CallableSignature>()) {
        return semanticSignature.payload.variant().get<signature::CallableSignature>();
      }
    }
    auto imported = buildInput.importedSignatures->lookupDefinition(candidate);
    if (imported != zc::none &&
        ZC_ASSERT_NONNULL(imported).scope.variant().is<signature::MemberSignatureScope>() &&
        ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::CallableSignature>()) {
      return ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::CallableSignature>();
    }
    return zc::none;
  };

  bool found = false;
  for (const auto candidate : ZC_ASSERT_NONNULL(nominalFacts).members) {
    if (!isNamedMethod(candidate)) { continue; }
    const auto callable = moveSelfCallable(candidate);
    if (callable == zc::none || ZC_ASSERT_NONNULL(callable).receiver == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(callable).receiver).mode !=
        signature::ReceiverMode::Move) {
      continue;
    }
    if (found) { return false; }
    found = true;
  }
  return found;
}

zc::Maybe<binder::OwnerLocalBindingId> inventoryTaskJoinReceiver(
    const BodyFactRequirementInventoryBuildInput& buildInput, ast::NodeId callNode) {
  const auto& boundModule = buildInput.boundModule;
  const auto& tree = boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiver(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiver) || tree.node(receiver).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(boundModule.bindings(), receiver);
  if (binding == zc::none) { return zc::none; }
  // The Move-self member walk needs signature facts (local or imported). A
  // focused test that supplies neither still gets every ordinary requirement;
  // only the task join requirement is skipped.
  if (buildInput.signatureFacts == nullptr || buildInput.importedSignatures == nullptr) {
    return zc::none;
  }
  const auto declaredType = resolveLocalBindingDeclaredType(
      buildInput.boundModule, buildInput.identities, buildInput.semanticTypes,
      ZC_ASSERT_NONNULL(binding), buildInput.importedSignatures);
  // An unannotated keyword spawn binding (`let h = spawn f(a);`) has no
  // declared annotation; its handle type is the task_spawn intrinsic's ground
  // success type recorded on the session role registry, mirroring the
  // join-once handle-type fallback used by the body checker.
  zc::Maybe<identity::SemanticTypeId> handleType = declaredType;
  if (handleType == zc::none && buildInput.intrinsicRoleRegistry != nullptr) {
    const auto& tree = buildInput.boundModule.tree();
    for (const auto& local : buildInput.boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != ZC_ASSERT_NONNULL(binding) ||
          !local.site.value().is<binder::PatternBindingSite>()) {
        continue;
      }
      const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
      if (!tree.contains(patternSite.introducer) ||
          tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        break;
      }
      const ast::NodeId initializer(
          tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
      if (tree.contains(initializer) &&
          tree.node(initializer).kind == ast::SyntaxKind::SpawnExpression &&
          callFormSpawnInnerCall(tree, initializer) != zc::none) {
        handleType =
            buildInput.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
      }
      break;
    }
  }
  if (handleType == zc::none) { return zc::none; }
  auto lookup = buildInput.semanticTypes.get(ZC_ASSERT_NONNULL(handleType));
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  const bool moveself = inventoryNominalDeclaresMoveSelfMember(
      buildInput, typeData.get<type::semantic::NominalTypeData>().definition, memberName);
  if (!moveself) { return zc::none; }
  return binding;
}

// True when the nominal defines a member of this name whose only callable
// signature carries a Move receiver. The join-once obligation follows the
// source shape, so it deliberately does not apply the G2 ground-argument
// admission guard; a call the body checker later drains still joins a handle.
// An imported nominal (for example the core Task handle) is reached through
// the imported-signature view via the same lookup helpers as the lowering
// shape.
bool nominalDeclaresMoveSelfMember(const BodyCheckingInput& input,
                                   identity::DefId nominalDefinition, zc::StringPtr memberName) {
  const auto* nominalFacts = lookupNominalSignature(input, nominalDefinition);
  if (nominalFacts == nullptr) { return false; }
  bool found = false;
  for (const auto candidate : nominalFacts->members) {
    if (!memberIsNamedMethod(input, candidate, memberName)) { continue; }
    const auto* callable = lookupMemberCallable(input, candidate, nominalDefinition);
    if (callable == nullptr || callable->receiver == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(callable->receiver).mode != signature::ReceiverMode::Move) { continue; }
    if (found) { return false; }
    found = true;
  }
  return found;
}

// True when the nominal publishes at least one Move-receiver callable member.
// Such a nominal is a join-once handle type: every local of this type is in
// scope of the obligation even when the body never reaches a join call.
bool nominalHasMoveSelfMember(const BodyCheckingInput& input, identity::DefId nominalDefinition) {
  const auto* nominalFacts = lookupNominalSignature(input, nominalDefinition);
  if (nominalFacts == nullptr) { return false; }
  for (const auto candidate : nominalFacts->members) {
    const auto* callable = lookupMemberCallable(input, candidate, nominalDefinition);
    if (callable != nullptr && callable->receiver != zc::none &&
        ZC_ASSERT_NONNULL(callable->receiver).mode == signature::ReceiverMode::Move) {
      return true;
    }
  }
  return false;
}

// Resolves the join-once-visible type of an owner local binding: a declared
// annotation when present, or the task_spawn intrinsic's ground success type
// for an unannotated binding whose initializer is an admitted keyword spawn
// (`let h = spawn f(a);`). Every other unannotated binding contributes
// nothing.
zc::Maybe<identity::SemanticTypeId> joinOnceHandleType(const BodyCheckingInput& input,
                                                       binder::OwnerLocalBindingId binding) {
  auto declaredType = joinOnceLocalDeclaredType(input, binding);
  if (declaredType != zc::none) { return declaredType; }
  const auto& tree = input.boundModule.tree();
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding || !local.site.value().is<binder::PatternBindingSite>()) {
      continue;
    }
    const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(patternSite.introducer) ||
        tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return zc::none;
    }
    const ast::NodeId initializer(
        tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
    if (tree.contains(initializer) &&
        tree.node(initializer).kind == ast::SyntaxKind::SpawnExpression &&
        callFormSpawnInnerCall(tree, initializer) != zc::none) {
      return taskSpawnIntrinsicHandleType(input);
    }
    return zc::none;
  }
  return zc::none;
}

// Resolves the join-once handle nominal behind an owner local binding, or none
// when the binding has no join-once-visible nominal type carrying a Move-self
// member.
zc::Maybe<identity::DefId> joinOnceHandleNominal(const BodyCheckingInput& input,
                                                 binder::OwnerLocalBindingId binding) {
  const auto declaredType = joinOnceHandleType(input, binding);
  if (declaredType == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declaredType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto nominalDefinition = typeData.get<type::semantic::NominalTypeData>().definition;
  if (!nominalHasMoveSelfMember(input, nominalDefinition)) return zc::none;
  return nominalDefinition;
}

// Resolves the handle nominal behind a callable-parameter declaration node,
// or none when its annotation is not a nominal carrying a Move-self member.
zc::Maybe<identity::DefId> joinOnceParameterHandleNominal(const BodyCheckingInput& input,
                                                          ast::NodeId parameterNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(parameterNode) ||
      tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return zc::none;
  }
  const ast::NodeId annotation(
      tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclTyWord]);
  if (!tree.contains(annotation)) return zc::none;
  const auto declaredType =
      probeSourceType(input.boundModule, input.identities, input.semanticTypes, annotation,
                      &input.importedSignatures);
  if (declaredType == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declaredType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto nominalDefinition = typeData.get<type::semantic::NominalTypeData>().definition;
  if (!nominalHasMoveSelfMember(input, nominalDefinition)) return zc::none;
  return nominalDefinition;
}

// The executable body block owned by `owner`, or none when the owner has no
// block body the walk can analyze.
zc::Maybe<ast::NodeId> joinOnceOwnerBodyBlock(const CheckerBoundModuleView& boundModule,
                                              identity::DefId owner) {
  const auto& tree = boundModule.tree();
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (definition.definition != owner) continue;
    const auto kind = definition.record.kind();
    const bool isFunction = kind == identity::DefinitionKind::Function &&
                            tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl;
    const bool isMethod = kind == identity::DefinitionKind::Method &&
                          tree.node(definition.node).kind == ast::SyntaxKind::MethodDecl;
    const bool isDestructor = kind == identity::DefinitionKind::Destructor &&
                              tree.node(definition.node).kind == ast::SyntaxKind::DestructorDecl;
    if (!isFunction && !isMethod && !isDestructor) return zc::none;
    const auto bodyWord = isFunction ? ast::kFunctionDeclBodyWord
                          : isMethod ? ast::kMethodDeclBodyWord
                                     : ast::kDestructorDeclBodyWord;
    const ast::NodeId bodyNode(tree.node(definition.node).payload.words[bodyWord]);
    if (!tree.contains(bodyNode) || tree.node(bodyNode).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    return bodyNode;
  }
  return zc::none;
}

bool isJoinOnceControlNode(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::IfStmt || kind == ast::SyntaxKind::MatchStmt;
}

// Walks parent nodes from `node` up to (excluding) `stop`, returning the first
// conditional node. A join on only one branch is unprovable even when both
// arms join, so it fails closed. A loop nesting never reaches this pass: the
// ownership surface admission rejects a call-bearing loop as ZOM4096 first.
ast::NodeId joinOnceControlAncestor(const ast::Tree& tree, ast::NodeId node, ast::NodeId stop) {
  ast::NodeId current = node;
  while (current && current != stop) {
    const auto parent = tree.lastParentOf(current);
    if (!parent || parent == stop) break;
    if (isJoinOnceControlNode(tree.node(parent).kind)) return parent;
    current = parent;
  }
  return ast::NodeId();
}

// Finds the StatementListItem directly under `bodyBlock` containing `node`.
ast::NodeId joinOnceEnclosingStatementItem(const ast::Tree& tree, ast::NodeId node,
                                           ast::NodeId bodyBlock) {
  ast::NodeId current = node;
  while (current && current != bodyBlock) {
    const auto parent = tree.lastParentOf(current);
    if (!parent) break;
    if (parent == bodyBlock && tree.node(current).kind == ast::SyntaxKind::StatementListItem) {
      return current;
    }
    current = parent;
  }
  return ast::NodeId();
}

checked::CheckerNoteId joinOnceNoteId(JoinOnceCondition condition) {
  switch (condition) {
    case JoinOnceCondition::Conditional:
      return checked::CheckerNoteId::TaskJoinConditionalNote();
    case JoinOnceCondition::Parameter:
      return checked::CheckerNoteId::TaskJoinParameterNote();
    case JoinOnceCondition::Returned:
      return checked::CheckerNoteId::TaskJoinReturnedNote();
    case JoinOnceCondition::StoredInField:
      return checked::CheckerNoteId::TaskJoinStoredInFieldNote();
    case JoinOnceCondition::Repeated:
      return checked::CheckerNoteId::TaskJoinRepeatedNote();
    case JoinOnceCondition::NotDominated:
      return checked::CheckerNoteId::TaskJoinNotDominatedNote();
    case JoinOnceCondition::Unjoined:
      return checked::CheckerNoteId::TaskJoinUnjoinedNote();
    case JoinOnceCondition::ScopeChild:
      // ZOM4157 carries the whole obligation in its own message; the scope
      // rejection is emitted without a note.
      return checked::CheckerNoteId::TaskJoinUnjoinedNote();
    case JoinOnceCondition::AnonymousSpawn:
      return checked::CheckerNoteId::TaskSpawnAnonymousNote();
  }
  ZC_UNREACHABLE
}

// Collects every join-once violation in the module. A module with no Move-self
// method call on an owner local contributes nothing.
// \brief True when `node` sits inside a function-expression or lambda body
// nested between it and `root`.
//
// A closure literal inside the analysed function body is a separate callable
// with its own returns and references. The join-once dominance and escape
// walks must not treat a closure body's `return` (or a handle reference inside
// it) as the enclosing function's exit, or a spawn whose callee is a closure
// literal reports a spurious not-dominated/returned violation and masks the
// whitelist rejection of that entry.
bool insideNestedClosure(const ast::Tree& tree, ast::NodeId node, ast::NodeId root) {
  ast::NodeId current = node;
  while (current && current != root) {
    const auto parent = tree.lastParentOf(current);
    if (!parent) break;
    const auto parentKind = tree.node(parent).kind;
    if (parentKind == ast::SyntaxKind::FunctionExpression ||
        parentKind == ast::SyntaxKind::LambdaExpression) {
      return true;
    }
    current = parent;
  }
  return false;
}

// RFC 0062: the nearest `scope` block between `node` and `boundary`, or an
// invalid NodeId when the node sits outside every scope of that body. A scope
// child carries the scope join obligation instead of the function-level
// join-once obligation.
ast::NodeId enclosingScope(const ast::Tree& tree, ast::NodeId node, ast::NodeId boundary) {
  ast::NodeId current = node;
  while (current && current != boundary) {
    const auto parent = tree.lastParentOf(current);
    if (!parent) break;
    if (tree.node(parent).kind == ast::SyntaxKind::ScopeExpression) return parent;
    current = parent;
  }
  return ast::NodeId();
}

zc::Vector<JoinOnceViolation> collectJoinOnceViolations(const BodyCheckingInput& input,
                                                        zc::ArrayPtr<const uint32_t> preorders) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  zc::Vector<JoinOnceViolation> violations;
  auto addViolation = [&](JoinOnceCondition condition, ast::NodeId primary, ast::NodeId note,
                          identity::DefId owner) {
    for (const auto& existing : violations) {
      if (existing.condition == condition && existing.primaryNode == primary &&
          existing.noteNode == note && existing.owner == owner) {
        return;
      }
    }
    violations.add(JoinOnceViolation{condition, primary, note, owner});
  };

  // Every owner local whose declared nominal type carries a Move-self member
  // is a join-once handle, including locals that never reach a join call. The
  // parameter, return, and field escape shapes fail closed on their own.
  zc::Vector<JoinOnceHandle> handles;
  // Bindings of handles already carrying a non-unjoined violation (parameter
  // crossing, return, or field-storage escape). A never-joined handle with one
  // of these keeps its precise escape note instead of a redundant unjoined one.
  zc::Vector<binder::OwnerLocalBindingId> escapeFlaggedBindings;
  auto markEscape = [&](binder::OwnerLocalBindingId binding) {
    for (const auto& existing : escapeFlaggedBindings) {
      if (existing == binding) { return; }
    }
    escapeFlaggedBindings.add(binding);
  };
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (joinOnceHandleNominal(input, local.binding) == zc::none) continue;
    const auto owner = enclosingBodyOwner(boundModule, local.node);
    if (owner == zc::none) continue;
    bool known = false;
    for (const auto& handle : handles) {
      if (handle.binding == local.binding && handle.owner == ZC_ASSERT_NONNULL(owner)) known = true;
    }
    if (!known) {
      handles.add(JoinOnceHandle{local.binding, ZC_ASSERT_NONNULL(owner), local.node});
    }
  }

  // A handle entering through a callable parameter can never have its join
  // count tracked inside this function; it fails closed on its own, even when
  // the body never reaches a join call.
  for (const auto& parameter : boundModule.definitions().callableParameters()) {
    if (joinOnceParameterHandleNominal(input, parameter.node) == zc::none) continue;
    const auto owner = enclosingBodyOwner(boundModule, parameter.node);
    if (owner == zc::none) continue;
    addViolation(JoinOnceCondition::Parameter, parameter.node, parameter.node,
                 ZC_ASSERT_NONNULL(owner));
  }

  zc::Vector<JoinOnceCallSite> callSites;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::CallExpression || !tree.contains(node)) return;
    const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
    if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
      return;
    }
    const auto& member = tree.node(callee);
    if (static_cast<ast::MemberAccessKind>(
            member.payload.words[ast::kMemberExpressionAccessWord]) != ast::MemberAccessKind::Dot) {
      return;
    }
    const ast::NodeId receiver(member.payload.words[ast::kMemberExpressionObjectWord]);
    if (!tree.contains(receiver) || tree.node(receiver).kind != ast::SyntaxKind::IdentExpr) return;
    const auto binding = resolvedOwnerLocal(boundModule.bindings(), receiver);
    if (binding == zc::none) return;
    const auto declaredType = joinOnceHandleType(input, ZC_ASSERT_NONNULL(binding));
    if (declaredType == zc::none) return;
    auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declaredType));
    if (!lookup.is<type::SemanticTypeLookup>()) return;
    const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
    if (!typeData.is<type::semantic::NominalTypeData>()) return;
    const auto memberName =
        tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
    if (!nominalDeclaresMoveSelfMember(
            input, typeData.get<type::semantic::NominalTypeData>().definition, memberName)) {
      return;
    }
    const auto owner = enclosingBodyOwner(boundModule, node);
    if (owner == zc::none) return;
    callSites.add(
        JoinOnceCallSite{node, receiver, ZC_ASSERT_NONNULL(binding), ZC_ASSERT_NONNULL(owner)});
  });

  // Per (owner, binding) straight-line classification over every handle.
  for (const auto& handle : handles) {
    const auto bodyBlock = joinOnceOwnerBodyBlock(boundModule, handle.owner);
    if (bodyBlock == zc::none) continue;

    // A handle that enters through a callable parameter can never have its
    // join count tracked inside this function.
    for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != handle.binding ||
          !local.site.value().is<binder::DeclarationDefinitionSite>()) {
        continue;
      }
      const auto parameterNode = local.site.value().get<binder::DeclarationDefinitionSite>().node;
      addViolation(JoinOnceCondition::Parameter, handle.bindingNode, parameterNode, handle.owner);
      markEscape(handle.binding);
    }

    // Join calls on this handle, in tree preorder.
    zc::Vector<const JoinOnceCallSite*> handleCalls;
    for (const auto& site : callSites) {
      if (site.binding == handle.binding && site.owner == handle.owner) handleCalls.add(&site);
    }

    // A join nested in a conditional branch is not a straight-line fact.
    for (const auto* site : handleCalls) {
      const auto control = joinOnceControlAncestor(tree, site->call, ZC_ASSERT_NONNULL(bodyBlock));
      if (control) {
        addViolation(JoinOnceCondition::Conditional, site->call, control, handle.owner);
      }
    }

    // A second join on the same handle consumes it twice.
    for (size_t siteIndex = 1; siteIndex < handleCalls.size(); ++siteIndex) {
      addViolation(JoinOnceCondition::Repeated, handleCalls[siteIndex]->call,
                   handleCalls[siteIndex]->call, handle.owner);
    }
  }

  // Escape and domination analysis per (owner, binding).
  for (const auto& handle : handles) {
    const auto binding = handle.binding;
    const auto owner = handle.owner;
    const auto bodyBlock = joinOnceOwnerBodyBlock(boundModule, owner);
    if (bodyBlock == zc::none) continue;
    const ast::NodeId block = ZC_ASSERT_NONNULL(bodyBlock);

    // RFC 0062: a handle bound inside a `scope` block belongs to that scope. The
    // scope accounts for a child only when the child is joined once inside the
    // scope and the handle never leaves it; anything else is ZOM4157. The
    // function-level arms below would accept a join outside the scope or a use
    // that resumes after the scope ends, so scope handles take this dedicated
    // walk and skip every generic arm.
    const ast::NodeId scopeNode = enclosingScope(tree, handle.bindingNode, block);
    if (scopeNode) {
      const auto scope = scopeNode;
      const JoinOnceCallSite* straightJoinInScope = nullptr;
      size_t straightJoinInScopeCount = 0;
      for (const auto& site : callSites) {
        if (site.binding != binding || site.owner != owner) continue;
        if (!subtreeContains(tree, scope, site.call)) continue;
        if (joinOnceControlAncestor(tree, site.call, scope)) continue;
        straightJoinInScope = &site;
        ++straightJoinInScopeCount;
      }

      ast::NodeId escapeNode;
      ast::visitTreePreOrder(tree, block, [&](ast::NodeId node, const ast::Node& syntax) {
        if (escapeNode || syntax.kind != ast::SyntaxKind::IdentExpr) return;
        const auto resolvedBinding = resolvedOwnerLocal(boundModule.bindings(), node);
        if (resolvedBinding == zc::none || ZC_ASSERT_NONNULL(resolvedBinding) != binding) return;
        if (straightJoinInScope != nullptr && straightJoinInScope->receiverIdent == node) return;
        if (!subtreeContains(tree, scope, node)) {
          escapeNode = node;
          return;
        }
        ast::NodeId current = node;
        while (current && current != scope) {
          const auto parent = tree.lastParentOf(current);
          if (!parent || parent == scope) break;
          const auto parentKind = tree.node(parent).kind;
          if (parentKind == ast::SyntaxKind::ReturnStmt ||
              parentKind == ast::SyntaxKind::StructLiteralExpr ||
              parentKind == ast::SyntaxKind::ObjectLiteralExpr ||
              parentKind == ast::SyntaxKind::AssignmentExpr ||
              parentKind == ast::SyntaxKind::CallExpression) {
            escapeNode = node;
            return;
          }
          current = parent;
        }
      });

      if (straightJoinInScopeCount != 1) {
        addViolation(JoinOnceCondition::ScopeChild, handle.bindingNode, scope, owner);
        markEscape(binding);
      } else if (escapeNode) {
        addViolation(JoinOnceCondition::ScopeChild, escapeNode, scope, owner);
        markEscape(binding);
      }
      continue;
    }

    zc::Vector<ast::NodeId> returnStmts;
    ast::visitTreePreOrder(tree, block, [&](ast::NodeId node, const ast::Node& syntax) {
      if (syntax.kind == ast::SyntaxKind::ReturnStmt && !insideNestedClosure(tree, node, block)) {
        returnStmts.add(node);
      }
    });

    // Every non-join reference of the binding is a potential escape: a return,
    // an aggregate field, or a call argument hands the handle to a scope the
    // block walk cannot follow.
    ast::visitTreePreOrder(tree, block, [&](ast::NodeId node, const ast::Node& syntax) {
      if (syntax.kind != ast::SyntaxKind::IdentExpr) return;
      const auto resolvedBinding = resolvedOwnerLocal(boundModule.bindings(), node);
      if (resolvedBinding == zc::none || ZC_ASSERT_NONNULL(resolvedBinding) != binding) { return; }
      bool isJoinReceiver = false;
      for (const auto& site : callSites) {
        if (site.owner == owner && site.binding == binding && site.receiverIdent == node) {
          isJoinReceiver = true;
        }
      }
      if (isJoinReceiver) return;

      for (const auto returnStmt : returnStmts) {
        if (subtreeContains(tree, returnStmt, node)) {
          addViolation(JoinOnceCondition::Returned, returnStmt, returnStmt, owner);
          markEscape(binding);
          return;
        }
      }
      ast::NodeId current = node;
      while (current && current != block) {
        const auto parent = tree.lastParentOf(current);
        if (!parent || parent == block) break;
        const auto parentKind = tree.node(parent).kind;
        if (parentKind == ast::SyntaxKind::StructLiteralExpr ||
            parentKind == ast::SyntaxKind::ObjectLiteralExpr) {
          addViolation(JoinOnceCondition::StoredInField, parent, parent, owner);
          markEscape(binding);
          return;
        }
        if (parentKind == ast::SyntaxKind::AssignmentExpr) {
          const ast::NodeId lhs(tree.node(parent).payload.words[ast::kAssignmentExprLhsWord]);
          if (tree.contains(lhs) && tree.node(lhs).kind == ast::SyntaxKind::MemberExpression) {
            addViolation(JoinOnceCondition::StoredInField, parent, parent, owner);
            return;
          }
        }
        if (parentKind == ast::SyntaxKind::CallExpression) {
          addViolation(JoinOnceCondition::Parameter, parent, parent, owner);
          markEscape(binding);
          return;
        }
        current = parent;
      }
    });

    // Domination: one straight-line join must precede every return. Only a
    // binding with exactly one unencumbered straight-line join reaches here;
    // repeated and conditional joins already carry their own violation.
    zc::Maybe<JoinOnceCallSite> straightJoin;
    unsigned straightJoinCount = 0;
    for (const auto& site : callSites) {
      if (site.owner != owner || site.binding != binding) continue;
      const auto control = joinOnceControlAncestor(tree, site.call, block);
      if (control) continue;
      straightJoin = JoinOnceCallSite{site.call, site.receiverIdent, site.binding, site.owner};
      ++straightJoinCount;
    }
    if (straightJoinCount == 1) {
      const auto joinItem =
          joinOnceEnclosingStatementItem(tree, ZC_ASSERT_NONNULL(straightJoin).call, block);
      if (joinItem) {
        const ast::NodeId joinItemNode = joinItem;
        const ast::NodeList blockStatements{
            tree.node(block).payload.words[ast::kBlockStmtStmtsFirstWord],
            tree.node(block).payload.words[ast::kBlockStmtStmtsSizeWord]};
        if (tree.contains(blockStatements)) {
          uint32_t joinIndex = 0;
          bool foundJoin = false;
          for (ast::NodeId item : tree.list(blockStatements)) {
            if (item == joinItemNode) foundJoin = true;
            if (!foundJoin) ++joinIndex;
          }
          if (foundJoin) {
            uint32_t statementIndex = 0;
            for (ast::NodeId item : tree.list(blockStatements)) {
              if (statementIndex >= joinIndex) break;
              const auto returnNode = [&]() -> ast::NodeId {
                if (!tree.contains(item) ||
                    tree.node(item).kind != ast::SyntaxKind::StatementListItem) {
                  return ast::NodeId();
                }
                const ast::NodeId statement(
                    tree.node(item).payload.words[ast::kStatementListItemItemWord]);
                if (tree.contains(statement) &&
                    tree.node(statement).kind == ast::SyntaxKind::ReturnStmt) {
                  return statement;
                }
                ast::NodeId found;
                ast::visitTreePreOrder(
                    tree, statement, [&](ast::NodeId child, const ast::Node& childSyntax) {
                      if (!found && childSyntax.kind == ast::SyntaxKind::ReturnStmt &&
                          !insideNestedClosure(tree, child, statement)) {
                        found = child;
                      }
                    });
                return found;
              }();
              if (returnNode) {
                addViolation(JoinOnceCondition::NotDominated, ZC_ASSERT_NONNULL(straightJoin).call,
                             returnNode, owner);
              }
              ++statementIndex;
            }
          }
        }
      }
    }
  }

  // A bound handle whose only problem is that it is never joined gets the
  // unjoined note. Handles already carrying a parameter, return, or
  // field-storage escape keep that more precise note; conditional, repeated,
  // and dominated joins cannot occur on a zero-call handle.
  for (const auto& handle : handles) {
    bool hasJoin = false;
    for (const auto& site : callSites) {
      if (site.binding == handle.binding && site.owner == handle.owner) {
        hasJoin = true;
        break;
      }
    }
    if (hasJoin) { continue; }
    bool escapeFlagged = false;
    for (const auto& flagged : escapeFlaggedBindings) {
      if (flagged == handle.binding) {
        escapeFlagged = true;
        break;
      }
    }
    if (!escapeFlagged) {
      addViolation(JoinOnceCondition::Unjoined, handle.bindingNode, handle.bindingNode,
                   handle.owner);
    }
  }

  // A zero-modifier keyword spawn whose result is discarded (an expression
  // statement rather than a let initializer) publishes no handle, so its task
  // can never be joined. Collect the spawn nodes that initialize an owner
  // local; every other call-form spawn in an executable body is anonymous.
  zc::Vector<ast::NodeId> boundSpawns;
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (!local.site.value().is<binder::PatternBindingSite>()) { continue; }
    const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(patternSite.introducer) ||
        tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const ast::NodeId initializer(
        tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
    if (tree.contains(initializer) &&
        tree.node(initializer).kind == ast::SyntaxKind::SpawnExpression) {
      boundSpawns.add(initializer);
    }
  }
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::SpawnExpression ||
        callFormSpawnInnerCall(tree, node) == zc::none) {
      return;
    }
    for (const auto& bound : boundSpawns) {
      if (bound == node) { return; }
    }
    const auto owner = enclosingBodyOwner(boundModule, node);
    if (owner == zc::none) { return; }
    addViolation(JoinOnceCondition::AnonymousSpawn, node, node, ZC_ASSERT_NONNULL(owner));
  });

  // Emitter ordinals must be globally ordered by owner preorder and then by
  // the primary node's tree preorder; the rejection builder assigns item
  // ordinals in this final order.
  basic::stableSortByKey(
      violations,
      [&](const auto& violation) {
        const auto owner = definitionPreorder(boundModule, violation.owner);
        return (static_cast<uint64_t>(ZC_ASSERT_NONNULL(owner)) << 32) |
               preorders[violation.primaryNode.value];
      },
      [](uint64_t left, uint64_t right) { return left < right; });
  return violations;
}

/// \brief Enforces the RFC 0066 G2b join-once obligation before any body fact
/// is produced. Each unprovable shape is one ZOM4095 failure with a
/// condition-specific note; a module without Move-self handle calls is
/// untouched.
zc::Maybe<BodyCheckingResult> rejectJoinOnceViolations(
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  zc::Vector<uint32_t> preorders;
  preorders.resize(tree.nodeCount() + 1);
  for (auto& ordinal : preorders) { ordinal = UINT32_MAX; }
  uint32_t nextPreorder = 0;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    preorders[node.value] = nextPreorder++;
  });

  auto violations = collectJoinOnceViolations(input, preorders.asPtr());
  if (violations.empty()) return zc::none;

  zc::Vector<checked::CheckerFailureRef> failures;
  zc::Vector<checked::FrozenRecoveryLedger> ledgers;
  uint32_t itemOrdinal = 0;
  for (const auto& violation : violations) {
    ZC_IF_SOME(ownerPreorder, definitionPreorder(boundModule, violation.owner)) {
      ZC_IF_SOME(primarySpan, parsedModule.spanFor(tree.node(violation.primaryNode).range)) {
        ZC_IF_SOME(noteSpan, parsedModule.spanFor(tree.node(violation.noteNode).range)) {
          zc::Vector<checked::CheckerNoteRef> notes;
          if (violation.condition != JoinOnceCondition::ScopeChild) {
            zc::Vector<checked::CheckerDisplayArgument> noNoteArguments;
            zc::Maybe<identity::DefId> noCause;
            notes.add(checked::CheckerNoteRef{joinOnceNoteId(violation.condition), zc::mv(noteSpan),
                                              zc::mv(noNoteArguments), zc::mv(noCause)});
          }
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          zc::Maybe<checked::TypeErrorId> noRecovery;
          checked::CheckerFailureRef failure{
              violation.condition == JoinOnceCondition::ScopeChild
                  ? checked::CheckerErrorId::ScopeChildNotJoined()
                  : checked::CheckerErrorId::ConcurrencySemanticsUnavailable(),
              checked::CheckerDiagnosticStage::Body,
              violation.primaryNode,
              zc::mv(primarySpan),
              zc::mv(arguments),
              zc::mv(notes),
              checked::CheckerDiagnosticProducer::Call,
              checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
                  checked::CheckerRecoveryClass::InvalidOperation, true}),
              checked::CheckerEmitterOrdinal{
                  static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body), ownerPreorder,
                  preorders[violation.primaryNode.value], itemOrdinal++},
              zc::mv(noRecovery)};
          zc::Vector<checked::CheckerFailureRef> single;
          single.add(zc::mv(failure));
          auto ledgered = attachRecoveryLedger(
              checked::CheckedFactsSourceRejected{zc::mv(single),
                                                  zc::Vector<checked::CheckerAdvisoryRef>(),
                                                  zc::Vector<checked::FrozenRecoveryLedger>()},
              input, factStoreBrands);
          if (ledgered.is<checked::CheckedFactsInvariantRejected>()) return zc::none;
          auto& rejected = ledgered.get<checked::CheckedFactsSourceRejected>();
          if (rejected.failures.size() != 1 || rejected.recoveryLedgers.size() != 1) {
            return zc::none;
          }
          failures.add(zc::mv(rejected.failures[0]));
          ledgers.add(zc::mv(rejected.recoveryLedgers[0]));
        }
      }
    }
  }
  if (failures.empty()) return zc::none;
  return zc::Maybe<BodyCheckingResult>(checked::CheckedFactsSourceRejected{
      zc::mv(failures), zc::Vector<checked::CheckerAdvisoryRef>(), zc::mv(ledgers)});
}

// True when a semantic type is the i64 primitive, the single RFC 0066 task
// carrier width. Non-i64 intrinsic arguments fail closed in G3c.
bool isI64Type(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto kind = integerPrimitiveKind(semanticTypes, type);
  return kind != zc::none && ZC_ASSERT_NONNULL(kind) == type::semantic::PrimitiveKind::I64;
}

// One resolved spawn entry projected from either the skeleton definition rail
// (a module-level function) or the closure-definition rail (a closure
// expression). Both carry the node, canonical ModuleKey, and definition kind
// the whitelist needs, so callers do not branch on the source rail.
struct TaskEntryView final {
  ast::NodeId node;
  identity::DefinitionKind kind;
  const identity::ModuleKey& moduleKey;
  zc::Maybe<binder::AnonymousOwnerLocalKey> closureKey;
};

// Resolves a spawn entry DefId into a whitelist view across both definition
// rails. Returns none when the DefId is materialized on neither rail, which is
// a structural precondition left to the producer's fail-closed invariant.
zc::Maybe<TaskEntryView> resolveTaskEntryView(const CheckerBoundModuleView& boundModule,
                                              identity::DefId entryDef) {
  for (const auto& entry : boundModule.definitions().definitions()) {
    if (entry.definition == entryDef) {
      return TaskEntryView{entry.node, entry.record.kind(), entry.record.module(), zc::none};
    }
  }
  for (const auto& closure : boundModule.definitions().closureDefinitions()) {
    if (closure.definition == entryDef) {
      return TaskEntryView{closure.node, identity::DefinitionKind::Closure, closure.record.module(),
                           closure.closureKey.clone()};
    }
  }
  return zc::none;
}

// True when two ModuleKey values encode to the same canonical module. ModuleKey
// has no exposed equality operator, so the canonical byte encoding is the
// structural comparison, matching the signature-facts builder.
bool sameModuleKey(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

// True when the spawned entry function's body subtree contains an unsafe block.
// The whitelist admits only safe entry bodies; any UnsafeBlockExpr descendant of
// the entry declaration violates it.
bool entryBodyContainsUnsafe(const ast::Tree& tree, ast::NodeId entryNode) {
  if (!tree.contains(entryNode)) return false;
  bool found = false;
  ast::visitTreePreOrder(tree, entryNode, [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::UnsafeBlockExpr) found = true;
  });
  return found;
}

// True when a closure-typed entry references an enclosing local. A module-level
// function has no closure owner key and can never capture, so only an entry
// carrying a closure owner key is checked against the capture requirements,
// matching the closure shape resolver's present-requirement test.
bool entryCapturesEnclosingLocal(const BodyCheckingInput& input, const TaskEntryView& entry) {
  if (entry.kind != identity::DefinitionKind::Closure || entry.closureKey == zc::none) {
    return false;
  }
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure == ZC_ASSERT_NONNULL(entry.closureKey)) return true;
  }
  return false;
}

// One task intrinsic call whose whitelist validation failed. The primary node
// is the call expression; the owner is the enclosing executable definition so
// the emitter ordinal can name a real body owner, matching the join-once
// rejection lifecycle.
struct TaskWhitelistViolation final {
  ast::NodeId callNode;
  identity::DefId owner;
};

// RFC 0066 G3c pre-pass: validates the temporary task spawn whitelist for every
// Spawn requirement before ordinary body facts are produced. A whitelist
// violation is bad user source, not a broken pipeline, so it returns a ZOM4095
// source rejection carrying the ZOM4147 note through the same Producer::Call +
// InvalidOperation lifecycle as the join-once pre-pass. The admitted entry must
// be same-module, non-capturing, and contain no unsafe block. The i64 carrier is
// enforced by the signature role contract and the ordinary ZOM4009 argument
// conformance, so a wrong-width argument never reaches this note. Structural
// preconditions (a missing tree node or unresolvable definition) are
// intentionally left to buildTaskIntrinsicFacts' fail-closed invariant.
zc::Maybe<BodyCheckingResult> rejectTaskIntrinsicWhitelistViolations(
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  auto currentModule = input.identities.module(boundModule.module());
  if (currentModule == zc::none) return zc::none;
  const auto& currentModuleKey = ZC_ASSERT_NONNULL(currentModule).key();

  zc::Vector<TaskWhitelistViolation> violations;
  for (const auto& requirement : input.requirements.nodeRequirements()) {
    if (requirement.group != checked::CheckedFactGroup::Spawn) continue;
    const ast::NodeId spawnNode = requirement.node;
    if (!tree.contains(spawnNode)) { continue; }
    // The node the violation is attached to: the intrinsic call for the
    // two-argument form, or the SpawnExpression for the keyword form.
    ast::NodeId violationNode = spawnNode;
    ast::NodeId entryArg;
    if (tree.node(spawnNode).kind == ast::SyntaxKind::SpawnExpression) {
      // Keyword form: the entry function is the sole inner call's callee, and
      // exactly one i64 argument follows it.
      const auto innerCallNode = callFormSpawnInnerCall(tree, spawnNode);
      if (innerCallNode == zc::none) { continue; }
      const auto& innerCall = tree.node(ZC_ASSERT_NONNULL(innerCallNode));
      const ast::NodeList innerArgs{innerCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                    innerCall.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!tree.contains(innerArgs) || tree.list(innerArgs).size() != 1) { continue; }
      const ast::NodeId innerCallee(innerCall.payload.words[ast::kCallExpressionCalleeWord]);
      if (!tree.contains(innerCallee)) { continue; }
      entryArg = innerCallee;
    } else if (tree.node(spawnNode).kind == ast::SyntaxKind::CallExpression) {
      const auto& call = tree.node(spawnNode);
      const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
      const auto callee = resolvedDefinition(boundModule.bindings(), calleeNode);
      if (callee == zc::none) continue;
      const auto role = callableIntrinsicRole(input.signatureFacts, ZC_ASSERT_NONNULL(callee));
      if (role == zc::none || ZC_ASSERT_NONNULL(role) != ast::CoreIntrinsicRole::TaskSpawn) {
        continue;
      }
      const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!tree.contains(arguments) || tree.list(arguments).size() != 2) continue;
      entryArg = tree.list(arguments)[0];
    } else {
      continue;
    }
    // A module-level function entry binds as an ordinary definition; a closure
    // expression entry has no skeleton binding and instead resolves through the
    // separate closure-definition rail keyed at its expression node.
    zc::Maybe<identity::DefId> entryDef = resolvedDefinition(boundModule.bindings(), entryArg);
    if (entryDef == zc::none && (tree.node(entryArg).kind == ast::SyntaxKind::FunctionExpression ||
                                 tree.node(entryArg).kind == ast::SyntaxKind::LambdaExpression)) {
      entryDef = boundModule.definitions().closureDefinitionAt(entryArg);
    }
    if (entryDef == zc::none) { continue; }
    auto entryView = resolveTaskEntryView(boundModule, ZC_ASSERT_NONNULL(entryDef));
    if (entryView == zc::none) {
      // The entry resolves to a definition whose body is not published in this
      // module: an imported callee, or a definition without a lowerable local
      // body. The spawn contract requires a same-module entry, so reject it as a
      // whitelist violation instead of silently admitting a shape the lowering
      // cannot consume.
      auto importedOwner = enclosingBodyOwner(boundModule, violationNode);
      if (importedOwner != zc::none) {
        violations.add(TaskWhitelistViolation{violationNode, ZC_ASSERT_NONNULL(importedOwner)});
      }
      continue;
    }
    const auto& entry = ZC_ASSERT_NONNULL(entryView);
    auto owner = enclosingBodyOwner(boundModule, violationNode);
    if (owner == zc::none) continue;

    // The admitted spawn entry is a plain i64-to-i64 callable. A non-i64
    // parameter or result is a spawn-contract violation, not a lowering
    // concern: reject it here as a whitelist failure so fact production never
    // sees a shape it can only decline as an internal invariant. Functional
    // and closure entries both publish a callable signature keyed by the entry
    // definition, so one lookup covers both; a missing signature fails closed.
    bool entrySignatureIsI64 = false;
    for (const auto& semanticSignature : input.signatureFacts.signatures()) {
      if (semanticSignature.definition != ZC_ASSERT_NONNULL(entryDef)) { continue; }
      if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) { continue; }
      const auto& callable =
          semanticSignature.payload.variant().get<signature::CallableSignature>();
      if (callable.receiver == zc::none && callable.genericParameters.size() == 0 &&
          callable.raises == zc::none && callable.abi == zc::none &&
          callable.parameters.size() == 1 &&
          isI64Type(input.semanticTypes, callable.parameters[0].type) &&
          isI64Type(input.semanticTypes, callable.success)) {
        entrySignatureIsI64 = true;
      }
    }

    // Defense in depth: intrinsics cannot be exported, so a cross-module entry
    // by name is already unreachable; reject it anyway. A capturing closure or
    // an entry body containing an unsafe block violates the temporary
    // whitelist RFC 0062's Send/Sync derivation will later replace.
    const bool violates =
        !entrySignatureIsI64 || !sameModuleKey(entry.moduleKey, currentModuleKey) ||
        entryCapturesEnclosingLocal(input, entry) || entryBodyContainsUnsafe(tree, entry.node);
    if (violates) {
      violations.add(TaskWhitelistViolation{violationNode, ZC_ASSERT_NONNULL(owner)});
    }
  }

  if (violations.empty()) return zc::none;

  zc::Vector<uint32_t> preorders;
  preorders.resize(tree.nodeCount() + 1);
  for (auto& ordinal : preorders) { ordinal = UINT32_MAX; }
  uint32_t nextPreorder = 0;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    preorders[node.value] = nextPreorder++;
  });
  // Emitter ordinals must be globally ordered by owner preorder and then by the
  // call node's tree preorder, as for join-once failures.
  bool missingOwner = false;
  basic::stableSortByKey(
      violations,
      [&](const auto& violation) -> uint64_t {
        ZC_IF_SOME(owner, definitionPreorder(boundModule, violation.owner)) {
          return (static_cast<uint64_t>(owner) << 32) | preorders[violation.callNode.value];
        }
        missingOwner = true;
        return 0;
      },
      [](uint64_t left, uint64_t right) { return left < right; });
  if (missingOwner) { return zc::none; }

  zc::Vector<checked::CheckerFailureRef> failures;
  zc::Vector<checked::FrozenRecoveryLedger> ledgers;
  uint32_t itemOrdinal = 0;
  for (const auto& violation : violations) {
    auto ownerPreorder = definitionPreorder(boundModule, violation.owner);
    auto primarySpan = parsedModule.spanFor(tree.node(violation.callNode).range);
    if (ownerPreorder == zc::none || primarySpan == zc::none) return zc::none;
    zc::Vector<checked::CheckerNoteRef> notes;
    zc::Vector<checked::CheckerDisplayArgument> noNoteArguments;
    zc::Maybe<identity::DefId> noCause;
    notes.add(checked::CheckerNoteRef{checked::CheckerNoteId::TaskSpawnWhitelistNote(),
                                      ZC_ASSERT_NONNULL(primarySpan).clone(),
                                      zc::mv(noNoteArguments), zc::mv(noCause)});
    zc::Vector<checked::CheckerDisplayArgument> noArguments;
    zc::Maybe<checked::TypeErrorId> noRecovery;
    checked::CheckerFailureRef failure{
        checked::CheckerErrorId::ConcurrencySemanticsUnavailable(),
        checked::CheckerDiagnosticStage::Body,
        violation.callNode,
        ZC_ASSERT_NONNULL(primarySpan).clone(),
        zc::mv(noArguments),
        zc::mv(notes),
        checked::CheckerDiagnosticProducer::Call,
        checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
            checked::CheckerRecoveryClass::InvalidOperation, true}),
        checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                       ZC_ASSERT_NONNULL(ownerPreorder),
                                       preorders[violation.callNode.value], itemOrdinal++},
        zc::mv(noRecovery)};
    zc::Vector<checked::CheckerFailureRef> single;
    single.add(zc::mv(failure));
    auto ledgered = attachRecoveryLedger(
        checked::CheckedFactsSourceRejected{zc::mv(single),
                                            zc::Vector<checked::CheckerAdvisoryRef>(),
                                            zc::Vector<checked::FrozenRecoveryLedger>()},
        input, factStoreBrands);
    if (ledgered.is<checked::CheckedFactsInvariantRejected>()) return zc::none;
    auto& rejected = ledgered.get<checked::CheckedFactsSourceRejected>();
    if (rejected.failures.size() != 1 || rejected.recoveryLedgers.size() != 1) return zc::none;
    failures.add(zc::mv(rejected.failures[0]));
    ledgers.add(zc::mv(rejected.recoveryLedgers[0]));
  }
  return zc::Maybe<BodyCheckingResult>(checked::CheckedFactsSourceRejected{
      zc::mv(failures), zc::Vector<checked::CheckerAdvisoryRef>(), zc::mv(ledgers)});
}

// Builds the node-keyed Spawn/Join facts for every task intrinsic call whose
// requirement the inventory published. The facts ride the same CallExpression
// nodes as the ordinary Call fact; the entry callee, i64 argument/handle node,
// and result/handle type are derived from the bound tree and NodeType facts.
// Returns false (an invariant) when a required task node cannot be resolved.
bool buildTaskIntrinsicFacts(const BodyCheckingInput& input,
                             zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                             zc::Vector<checked::TaskSpawnFactMap::Entry>& taskSpawns,
                             zc::Vector<checked::TaskJoinFactMap::Entry>& taskJoins) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  auto nodeType = [&](ast::NodeId node) -> zc::Maybe<identity::SemanticTypeId> {
    for (const auto& entry : nodeTypes) {
      if (entry.key == node) return entry.value;
    }
    return zc::none;
  };

  for (const auto& requirement : input.requirements.nodeRequirements()) {
    if (requirement.group != checked::CheckedFactGroup::Spawn &&
        requirement.group != checked::CheckedFactGroup::Join) {
      continue;
    }
    const ast::NodeId node = requirement.node;
    if (!tree.contains(node)) { return false; }

    // RFC 0060 R2: a keyword `spawn f(a)` is keyed on the SpawnExpression node.
    // Its one-argument inner call supplies the entry function and the i64
    // argument; the task_spawn intrinsic DefId comes from the session role
    // registry rather than a user-visible intrinsic call node.
    if (tree.node(node).kind == ast::SyntaxKind::SpawnExpression) {
      if (requirement.group != checked::CheckedFactGroup::Spawn) { return false; }
      if (input.intrinsicRoleRegistry == nullptr) { return false; }
      const auto intrinsicDefId =
          input.intrinsicRoleRegistry->ownerOf(ast::CoreIntrinsicRole::TaskSpawn);
      if (intrinsicDefId == zc::none) { return false; }
      const auto innerCallNode = callFormSpawnInnerCall(tree, node);
      if (innerCallNode == zc::none) { return false; }
      const auto& innerCall = tree.node(ZC_ASSERT_NONNULL(innerCallNode));
      const ast::NodeId innerCallee(innerCall.payload.words[ast::kCallExpressionCalleeWord]);
      const auto entryDef = resolvedDefinition(boundModule.bindings(), innerCallee);
      if (entryDef == zc::none) { return false; }
      const ast::NodeList innerArgs{innerCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                    innerCall.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!tree.contains(innerArgs) || tree.list(innerArgs).size() != 1) { return false; }
      const ast::NodeId valueArg = tree.list(innerArgs)[0];
      const auto handleType = nodeType(node);
      const auto valueType = nodeType(valueArg);
      auto span = parsedModule.spanFor(tree.node(node).range);
      if (handleType == zc::none || valueType == zc::none || span == zc::none ||
          !isI64Type(input.semanticTypes, ZC_ASSERT_NONNULL(valueType))) {
        return false;
      }
      taskSpawns.add(checked::TaskSpawnFactMap::Entry{
          node,
          checked::TaskSpawnFact{node, ZC_ASSERT_NONNULL(entryDef), valueArg,
                                 ZC_ASSERT_NONNULL(handleType), zc::mv(ZC_ASSERT_NONNULL(span))},
          zc::Array<uint8_t>()});
      continue;
    }

    if (tree.node(node).kind != ast::SyntaxKind::CallExpression) { return false; }
    const auto& call = tree.node(node);
    const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
    // RFC 0060 R2 W6: the method-form task join (`let answer = handle.join();`)
    // has no intrinsic role in this module. The inventory publishes its Join
    // requirement from the imported move-self member contract; satisfy it with
    // a TaskJoinFact whose handle is the receiver owner local. The call shape
    // is resolved through the same move-self admission as the production arm,
    // so the fact and the later Call fact describe one lowering.
    if (requirement.group == checked::CheckedFactGroup::Join && tree.contains(calleeNode) &&
        tree.node(calleeNode).kind == ast::SyntaxKind::MemberExpression) {
      auto methodShape = concreteMethodCallShape(input, node, nodeTypes, nullptr);
      if (methodShape == zc::none ||
          ZC_ASSERT_NONNULL(methodShape).receiverMode != signature::ReceiverMode::Move) {
        return false;
      }
      const auto resultType = nodeType(node);
      auto methodSpan = parsedModule.spanFor(call.range);
      if (resultType == zc::none || methodSpan == zc::none) { return false; }
      taskJoins.add(checked::TaskJoinFactMap::Entry{
          node,
          checked::TaskJoinFact{node, ZC_ASSERT_NONNULL(methodShape).receiverNode,
                                ZC_ASSERT_NONNULL(resultType),
                                zc::mv(ZC_ASSERT_NONNULL(methodSpan))},
          zc::Array<uint8_t>()});
      continue;
    }
    const auto callee = resolvedDefinition(boundModule.bindings(), calleeNode);
    if (callee == zc::none) return false;
    const auto role = callableIntrinsicRole(input.signatureFacts, ZC_ASSERT_NONNULL(callee));
    if (role == zc::none) return false;
    const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                  call.payload.words[ast::kCallExpressionArgsSizeWord]};
    auto span = parsedModule.spanFor(call.range);
    if (span == zc::none) return false;
    if (!tree.contains(arguments)) return false;
    const auto argumentNodes = tree.list(arguments);

    if (ZC_ASSERT_NONNULL(role) == ast::CoreIntrinsicRole::TaskSpawn) {
      // spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>
      if (argumentNodes.size() != 2) return false;
      const ast::NodeId entryArg = argumentNodes[0];
      const ast::NodeId valueArg = argumentNodes[1];
      const auto entryDef = resolvedDefinition(boundModule.bindings(), entryArg);
      if (entryDef == zc::none) return false;
      const auto handleType = nodeType(node);
      const auto valueType = nodeType(valueArg);
      if (handleType == zc::none || valueType == zc::none ||
          !isI64Type(input.semanticTypes, ZC_ASSERT_NONNULL(valueType))) {
        return false;
      }
      taskSpawns.add(checked::TaskSpawnFactMap::Entry{
          node,
          checked::TaskSpawnFact{node, ZC_ASSERT_NONNULL(entryDef), valueArg,
                                 ZC_ASSERT_NONNULL(handleType), zc::mv(ZC_ASSERT_NONNULL(span))},
          zc::Array<uint8_t>()});
    } else if (ZC_ASSERT_NONNULL(role) == ast::CoreIntrinsicRole::TaskJoin) {
      // join(handle: i64) -> i64
      if (argumentNodes.size() != 1) return false;
      const ast::NodeId handleArg = argumentNodes[0];
      const auto resultType = nodeType(node);
      if (resultType == zc::none) return false;
      taskJoins.add(checked::TaskJoinFactMap::Entry{
          node,
          checked::TaskJoinFact{node, handleArg, ZC_ASSERT_NONNULL(resultType),
                                zc::mv(ZC_ASSERT_NONNULL(span))},
          zc::Array<uint8_t>()});
    }
  }
  return true;
}

}  // namespace zomlang::compiler::checker::body::detail
