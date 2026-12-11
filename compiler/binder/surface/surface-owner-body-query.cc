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
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include "compiler/binder/surface/surface-owner-body-query.h"

#include "compiler/binder/stable/stable-binding-facts.h"
#include "compiler/binder/surface/surface-owner-body-query-internal.h"
#include "zc/core/debug.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::binder {

namespace owner_body_query_detail {

struct OwnerBodySyntaxTraversalData final {
  zc::Vector<OwnerBodySyntaxPathEntry> entries;
};

struct OwnerBodyScopeProjectionData final {
  CanonicalSequence<StableBodyScopeFact> scopes;
  CanonicalSequence<StableBodyNodeScopeFact> nodeScopes;
};

struct OwnerBodyBindingProjectionData final {
  CanonicalSequence<StableOwnerLocalBindingFact> bindings;
};

struct OwnerBodyShadowProjectionData final {
  CanonicalSequence<StableShadowTargetFact> shadows;
};

}  // namespace owner_body_query_detail

using owner_body_query_detail::BindingIntroducer;
using owner_body_query_detail::kNoParent;
using owner_body_query_detail::providerChildPath;
using owner_body_query_detail::providerNodeScope;
using owner_body_query_detail::sameModule;
using owner_body_query_detail::sortCanonical;
using owner_body_query_detail::verifierChildPath;
using owner_body_query_detail::verifierNodeScope;
using owner_body_query_detail::verifierRootPath;

namespace {

struct PendingChildren final {
  uint32_t nodeIndex;
  uint32_t nextChild;
  uint32_t childCount;
  uint32_t rootIndex;
};

struct VerifierPendingNode final {
  LocalSyntaxPath path;
  StableScopeOwnerKey scope;
  uint32_t childCount;
  uint32_t nextChild;
};

struct VerifierBindingPendingNode final {
  LocalSyntaxPath path;
  ast::SyntaxKind syntaxKind;
  BindingIntroducer introducer;
  uint32_t childCount;
  uint32_t nextChild;
};

bool completeTop(zc::Vector<PendingChildren>& pending) {
  while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
    pending.removeLast();
  }
  return pending.empty() || pending.back().nextChild < pending.back().childCount;
}

zc::Maybe<LocalSyntaxPath> providerRootPath(uint32_t rootIndex) {
  zc::Vector<uint32_t> components;
  components.add(rootIndex);
  return LocalSyntaxPath::from(zc::mv(components));
}

zc::Maybe<ScopeKind> providerScopeKind(ast::SyntaxKind kind) {
  switch (kind) {
    case ast::SyntaxKind::FunctionDecl:
    case ast::SyntaxKind::ExternDecl:
    case ast::SyntaxKind::MethodDecl:
    case ast::SyntaxKind::ConstructorDecl:
    case ast::SyntaxKind::DestructorDecl:
      return ScopeKind::Function;
    case ast::SyntaxKind::FunctionExpression:
    case ast::SyntaxKind::LambdaExpression:
      return ScopeKind::Closure;
    case ast::SyntaxKind::ClassDecl:
    case ast::SyntaxKind::StructDecl:
    case ast::SyntaxKind::InterfaceDecl:
    case ast::SyntaxKind::EnumDeclaration:
    case ast::SyntaxKind::ErrorDecl:
      return ScopeKind::TypeBody;
    case ast::SyntaxKind::StandaloneImplDecl:
    case ast::SyntaxKind::MarkerImpl:
      return ScopeKind::ImplBody;
    case ast::SyntaxKind::BlockStmt:
      return ScopeKind::Block;
    case ast::SyntaxKind::WhileStmt:
    case ast::SyntaxKind::ForStmt:
    case ast::SyntaxKind::ForInStatement:
    case ast::SyntaxKind::DoWhileStatement:
      return ScopeKind::Loop;
    case ast::SyntaxKind::MatchStmt:
      return ScopeKind::Match;
    case ast::SyntaxKind::MatchArmStmt:
      return ScopeKind::MatchArm;
    case ast::SyntaxKind::MatchExpr:
      return ScopeKind::Match;
    case ast::SyntaxKind::MatchArmExpr:
      return ScopeKind::MatchArm;
    case ast::SyntaxKind::UnsafeBlockExpr:
      return ScopeKind::UnsafeBlock;
    default:
      return zc::none;
  }
}

zc::Maybe<ScopeKind> verifierScopeKind(ast::SyntaxKind kind) {
  switch (kind) {
    case ast::SyntaxKind::FunctionDecl:
    case ast::SyntaxKind::ExternDecl:
    case ast::SyntaxKind::MethodDecl:
    case ast::SyntaxKind::ConstructorDecl:
    case ast::SyntaxKind::DestructorDecl:
      return ScopeKind::Function;
    case ast::SyntaxKind::FunctionExpression:
    case ast::SyntaxKind::LambdaExpression:
      return ScopeKind::Closure;
    case ast::SyntaxKind::ClassDecl:
    case ast::SyntaxKind::StructDecl:
    case ast::SyntaxKind::InterfaceDecl:
    case ast::SyntaxKind::EnumDeclaration:
    case ast::SyntaxKind::ErrorDecl:
      return ScopeKind::TypeBody;
    case ast::SyntaxKind::StandaloneImplDecl:
    case ast::SyntaxKind::MarkerImpl:
      return ScopeKind::ImplBody;
    case ast::SyntaxKind::BlockStmt:
      return ScopeKind::Block;
    case ast::SyntaxKind::WhileStmt:
    case ast::SyntaxKind::ForStmt:
    case ast::SyntaxKind::ForInStatement:
    case ast::SyntaxKind::DoWhileStatement:
      return ScopeKind::Loop;
    case ast::SyntaxKind::MatchStmt:
      return ScopeKind::Match;
    case ast::SyntaxKind::MatchArmStmt:
      return ScopeKind::MatchArm;
    case ast::SyntaxKind::MatchExpr:
      return ScopeKind::Match;
    case ast::SyntaxKind::MatchArmExpr:
      return ScopeKind::MatchArm;
    case ast::SyntaxKind::UnsafeBlockExpr:
      return ScopeKind::UnsafeBlock;
    default:
      return zc::none;
  }
}

bool providerOwnsRootScope(const StableOwnerBodyQueryKey& owner,
                           const StableScopeOwnerKey& rootScope) {
  const auto& scope = rootScope.value();
  if (owner.owner().kind() == StableBodyOwnerKind::Module) {
    return scope.is<StableModuleScope>() &&
           sameModule(scope.get<StableModuleScope>().module, owner.module());
  }
  if (!scope.is<StableDefinitionScope>()) { return false; }
  auto definition = owner.owner().definitionKey();
  return definition != zc::none &&
         sameModule(scope.get<StableDefinitionScope>().definition.module(), owner.module()) &&
         scope.get<StableDefinitionScope>().definition.definition() ==
             ZC_ASSERT_NONNULL(definition);
}

bool verifierOwnsRootScope(const StableOwnerBodyQueryKey& owner,
                           const StableScopeOwnerKey& rootScope) {
  const auto& scopeValue = rootScope.value();
  switch (owner.owner().kind()) {
    case StableBodyOwnerKind::Module:
      return scopeValue.is<StableModuleScope>() &&
             sameModule(scopeValue.get<StableModuleScope>().module, owner.module());
    case StableBodyOwnerKind::Definition: {
      if (!scopeValue.is<StableDefinitionScope>()) { return false; }
      auto definition = owner.owner().definitionKey();
      if (definition == zc::none) { return false; }
      const auto& definitionScope = scopeValue.get<StableDefinitionScope>().definition;
      return sameModule(definitionScope.module(), owner.module()) &&
             definitionScope.definition() == ZC_ASSERT_NONNULL(definition);
    }
  }
  ZC_UNREACHABLE;
}

bool hasExactOwner(const StableOwnerBodyQueryKey& owner, const BoundModuleSkeleton& skeleton) {
  size_t matches = 0;
  for (const auto& candidate : skeleton.bodyOwners().values()) {
    if (candidate == owner) { ++matches; }
  }
  return matches == 1;
}

bool isBindingPatternSyntax(ast::SyntaxKind kind, uint32_t childCount) noexcept {
  return kind == ast::SyntaxKind::BindingPattern || kind == ast::SyntaxKind::IdentifierPattern ||
         kind == ast::SyntaxKind::FunctionParameterDecl ||
         (kind == ast::SyntaxKind::PatternProperty && childCount == 0);
}

BindingIntroducer bindingIntroducerAncestor(const OwnerBodySyntaxPathEntry& entry,
                                            zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries) {
  if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
      !isBindingPatternSyntax(entry.syntaxKind, entry.childCount)) {
    return BindingIntroducer::None;
  }
  uint32_t ancestorIndex = entry.parentIndex;
  while (ancestorIndex != kNoParent) {
    if (ancestorIndex >= entries.size()) { return BindingIntroducer::None; }
    const auto& ancestor = entries[ancestorIndex];
    if (ancestor.kind == DetachedModuleBodyNodeKind::Syntax) {
      if (ancestor.syntaxKind == ast::SyntaxKind::VariableDeclarator) {
        return BindingIntroducer::VariableDeclarator;
      }
      if (ancestor.syntaxKind == ast::SyntaxKind::MatchArmStmt ||
          ancestor.syntaxKind == ast::SyntaxKind::MatchArmExpr) {
        return BindingIntroducer::MatchArm;
      }
      if (ancestor.syntaxKind == ast::SyntaxKind::ForInStatement) {
        return BindingIntroducer::ForIn;
      }
      if (ancestor.syntaxKind == ast::SyntaxKind::FunctionParameterList) {
        // A parameter list is reached only under a closure: a `FunctionDecl`'s
        // parameters are stable callable parameters published from the module
        // skeleton, and those nodes are not body-syntax entries of this owner.
        return BindingIntroducer::ClosureParameter;
      }
    }
    ancestorIndex = ancestor.parentIndex;
  }
  return BindingIntroducer::None;
}

OwnerLocalBindingKind bindingKindForIntroducer(BindingIntroducer introducer) noexcept {
  if (introducer == BindingIntroducer::MatchArm || introducer == BindingIntroducer::ForIn) {
    return OwnerLocalBindingKind::PatternBinding;
  }
  // A closure parameter is a value-scope parameter of its anonymous closure
  // owner, not a variable-declarator local: it has no initializer and its type
  // comes from the parameter annotation. The CallableParameter kind carries the
  // DeclarationDefinitionSite whose node is the FunctionParameterDecl.
  if (introducer == BindingIntroducer::ClosureParameter) {
    return OwnerLocalBindingKind::CallableParameter;
  }
  return OwnerLocalBindingKind::Local;
}

DefinitionActivation activationForIntroducer(BindingIntroducer introducer) noexcept {
  if (introducer == BindingIntroducer::MatchArm) { return DefinitionActivation::MatchPattern; }
  if (introducer == BindingIntroducer::ForIn) { return DefinitionActivation::LoopPattern; }
  if (introducer == BindingIntroducer::ClosureParameter) {
    return DefinitionActivation::ParameterList;
  }
  return DefinitionActivation::ExpressionIntroduction;
}

bool isVerifierBindingPattern(const DetachedModuleBodyNode& node, BindingIntroducer introducer) {
  if (introducer == BindingIntroducer::None) { return false; }
  const auto kind = node.syntaxKind();
  return kind != zc::none && isBindingPatternSyntax(ZC_ASSERT_NONNULL(kind), node.childCount());
}

/// \brief Path of the innermost enclosing closure that owns `entry`'s parameter
/// list, or none when `entry` is not a closure parameter.
///
/// A closure parameter lives in the closure body's scope, not in the scope its
/// own declaration node sits in: the declaration is inside the parameter list,
/// which the closure scope encloses. Binding it to its own node scope would put
/// the name where no body expression can see it.
zc::Maybe<LocalSyntaxPath> closurePathForParameter(
    const OwnerBodySyntaxPathEntry& entry, zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries) {
  if (entry.syntaxKind != ast::SyntaxKind::FunctionParameterDecl) { return zc::none; }
  uint32_t ancestorIndex = entry.parentIndex;
  while (ancestorIndex != kNoParent) {
    if (ancestorIndex >= entries.size()) { return zc::none; }
    const auto& ancestor = entries[ancestorIndex];
    if (ancestor.syntaxKind == ast::SyntaxKind::FunctionExpression ||
        ancestor.syntaxKind == ast::SyntaxKind::LambdaExpression) {
      return ancestor.path.clone();
    }
    ancestorIndex = ancestor.parentIndex;
  }
  return zc::none;
}

zc::Maybe<StableScopeOwnerKey> providerRootScope(const StableOwnerBodyQueryKey& owner,
                                                 const BoundModuleSkeleton& skeleton) {
  if (!sameModule(owner.module(), skeleton.module()) || !hasExactOwner(owner, skeleton)) {
    return zc::none;
  }
  if (owner.owner().kind() == StableBodyOwnerKind::Module) {
    const auto expected = StableScopeOwnerKey::module(skeleton.module().clone());
    zc::Maybe<StableScopeOwnerKey> root;
    for (const auto& scope : skeleton.scopes().values()) {
      if (scope.owner() != expected) { continue; }
      if (root != zc::none || scope.parent() != zc::none || scope.kind() != ScopeKind::Module) {
        return zc::none;
      }
      root = scope.owner().clone();
    }
    return root;
  }

  const auto& definition = ZC_ASSERT_NONNULL(owner.owner().definitionKey());
  zc::Maybe<const StableDeclarationFact&> declaration;
  for (const auto& candidate : skeleton.declarations().values()) {
    if (candidate.queryKey().definition() != definition) { continue; }
    if (declaration != zc::none) { return zc::none; }
    declaration = candidate;
  }
  if (declaration == zc::none) { return zc::none; }

  ScopeRole role = ScopeRole::Declaration;
  ScopeKind expectedKind = ScopeKind::TypeBody;
  switch (ZC_ASSERT_NONNULL(declaration).kind()) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
      role = ScopeRole::Parameters;
      expectedKind = ScopeKind::Function;
      break;
    case identity::DefinitionKind::Field:
    case identity::DefinitionKind::Constant:
      break;
    default:
      return zc::none;
  }
  auto expected =
      StableScopeOwnerKey::definition(ZC_ASSERT_NONNULL(declaration).queryKey().clone(), role);
  if (expected == zc::none) { return zc::none; }
  zc::Maybe<StableScopeOwnerKey> root;
  for (const auto& scope : skeleton.scopes().values()) {
    if (scope.owner() != ZC_ASSERT_NONNULL(expected)) { continue; }
    if (root != zc::none || scope.kind() != expectedKind) { return zc::none; }
    root = scope.owner().clone();
  }
  return root;
}

zc::Maybe<StableScopeOwnerKey> verifierRootScope(const StableOwnerBodyQueryKey& owner,
                                                 const BoundModuleSkeleton& skeleton) {
  if (owner.module().encode().asPtr() != skeleton.module().encode().asPtr()) { return zc::none; }
  size_t ownerCount = 0;
  for (const auto& candidate : skeleton.bodyOwners().values()) {
    ownerCount += candidate == owner ? 1 : 0;
  }
  if (ownerCount != 1) { return zc::none; }
  if (owner.owner().kind() == StableBodyOwnerKind::Module) {
    zc::Maybe<StableScopeOwnerKey> root;
    for (const auto& scope : skeleton.scopes().values()) {
      if (!scope.owner().value().is<StableModuleScope>()) { continue; }
      const auto& moduleScope = scope.owner().value().get<StableModuleScope>();
      if (moduleScope.module.encode().asPtr() != owner.module().encode().asPtr()) { continue; }
      if (root != zc::none || scope.parent() != zc::none || scope.kind() != ScopeKind::Module) {
        return zc::none;
      }
      root = scope.owner().clone();
    }
    return root;
  }

  const auto& definition = ZC_ASSERT_NONNULL(owner.owner().definitionKey());
  zc::Maybe<identity::DefinitionKind> definitionKind;
  for (const auto& candidate : skeleton.declarations().values()) {
    if (candidate.queryKey().definition() != definition) { continue; }
    if (definitionKind != zc::none) { return zc::none; }
    definitionKind = candidate.kind();
  }
  if (definitionKind == zc::none) { return zc::none; }

  ScopeRole role = ScopeRole::Declaration;
  ScopeKind expectedKind = ScopeKind::TypeBody;
  switch (ZC_ASSERT_NONNULL(definitionKind)) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
      role = ScopeRole::Parameters;
      expectedKind = ScopeKind::Function;
      break;
    case identity::DefinitionKind::Field:
    case identity::DefinitionKind::Constant:
      break;
    default:
      return zc::none;
  }
  zc::Maybe<StableScopeOwnerKey> root;
  for (const auto& scope : skeleton.scopes().values()) {
    if (!scope.owner().value().is<StableDefinitionScope>()) { continue; }
    const auto& definitionScope = scope.owner().value().get<StableDefinitionScope>();
    if (definitionScope.definition.definition() != definition || definitionScope.role != role) {
      continue;
    }
    if (root != zc::none || scope.kind() != expectedKind) { return zc::none; }
    root = scope.owner().clone();
  }
  return root;
}

int compareLocalPaths(const LocalSyntaxPath& left, const LocalSyntaxPath& right) {
  const auto leftComponents = left.components();
  const auto rightComponents = right.components();
  const size_t shared = leftComponents.size() < rightComponents.size() ? leftComponents.size()
                                                                       : rightComponents.size();
  for (size_t index = 0; index < shared; ++index) {
    if (leftComponents[index] < rightComponents[index]) { return -1; }
    if (leftComponents[index] > rightComponents[index]) { return 1; }
  }
  if (leftComponents.size() < rightComponents.size()) { return -1; }
  if (leftComponents.size() > rightComponents.size()) { return 1; }
  return 0;
}

zc::Maybe<CanonicalSequence<StableShadowTargetFact>> projectOwnerBodyShadows(
    const StableOwnerBodyQueryKey& owner, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings) {
  zc::Vector<StableShadowTargetFact> facts;
  for (const auto& binding : bindings.values()) {
    if (binding.owner() != owner ||
        (binding.nameSpace() != Namespace::Value && binding.nameSpace() != Namespace::Type)) {
      return zc::none;
    }
    auto scope = binding.declaringScope().clone();
    for (size_t depth = 0; depth <= scopes.values().size(); ++depth) {
      zc::Maybe<const StableBodyScopeFact&> current;
      for (const auto& candidate : scopes.values()) {
        if (candidate.owner() != owner || candidate.scope() != scope) { continue; }
        if (current != zc::none) { return zc::none; }
        current = candidate;
      }
      if (current == zc::none) { break; }
      scope = ZC_ASSERT_NONNULL(current).parent().clone();
      zc::Maybe<const StableOwnerLocalBindingFact&> shadowed;
      for (const auto& candidate : bindings.values()) {
        if (candidate.owner() != owner || candidate.declaringScope() != scope ||
            candidate.nameSpace() != binding.nameSpace() || candidate.name() != binding.name() ||
            compareLocalPaths(candidate.key().path(), binding.key().path()) >= 0) {
          continue;
        }
        if (shadowed != zc::none) { return zc::none; }
        shadowed = candidate;
      }
      if (shadowed == zc::none) { continue; }
      auto target = StableBindingTargetKey::ownerLocal(owner.clone(), binding.key().clone());
      auto shadowTarget = StableBindingTargetKey::ownerLocal(
          owner.clone(), ZC_ASSERT_NONNULL(shadowed).key().clone());
      if (target == zc::none || shadowTarget == zc::none) { return zc::none; }
      auto fact = StableShadowTargetFact::from(owner.clone(), zc::mv(ZC_ASSERT_NONNULL(target)),
                                               zc::mv(ZC_ASSERT_NONNULL(shadowTarget)));
      if (fact == zc::none) { return zc::none; }
      facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
      break;
    }
  }
  return StableBindingSequenceBuilder<StableShadowTargetFact>::from(zc::mv(facts));
}

bool verifyOwnerBodyShadows(const StableOwnerBodyQueryKey& owner,
                            const CanonicalSequence<StableBodyScopeFact>& scopes,
                            const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
                            const CanonicalSequence<StableShadowTargetFact>& shadows) {
  zc::Vector<StableShadowTargetFact> expectedFacts;
  for (const auto& binding : bindings.values()) {
    if (binding.owner() != owner ||
        (binding.nameSpace() != Namespace::Value && binding.nameSpace() != Namespace::Type)) {
      return false;
    }
    auto scope = binding.declaringScope().clone();
    for (size_t depth = 0; depth <= scopes.values().size(); ++depth) {
      zc::Maybe<const StableBodyScopeFact&> current;
      for (const auto& candidate : scopes.values()) {
        if (candidate.owner() != owner || candidate.scope() != scope) { continue; }
        if (current != zc::none) { return false; }
        current = candidate;
      }
      if (current == zc::none) { break; }
      scope = ZC_ASSERT_NONNULL(current).parent().clone();
      zc::Maybe<const StableOwnerLocalBindingFact&> shadowed;
      for (const auto& candidate : bindings.values()) {
        if (candidate.owner() != owner || candidate.declaringScope() != scope ||
            candidate.nameSpace() != binding.nameSpace() || candidate.name() != binding.name() ||
            compareLocalPaths(candidate.key().path(), binding.key().path()) >= 0) {
          continue;
        }
        if (shadowed != zc::none) { return false; }
        shadowed = candidate;
      }
      if (shadowed == zc::none) { continue; }
      auto target = StableBindingTargetKey::ownerLocal(owner.clone(), binding.key().clone());
      auto shadowTarget = StableBindingTargetKey::ownerLocal(
          owner.clone(), ZC_ASSERT_NONNULL(shadowed).key().clone());
      if (target == zc::none || shadowTarget == zc::none) { return false; }
      auto fact = StableShadowTargetFact::from(owner.clone(), zc::mv(ZC_ASSERT_NONNULL(target)),
                                               zc::mv(ZC_ASSERT_NONNULL(shadowTarget)));
      if (fact == zc::none) { return false; }
      expectedFacts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
      break;
    }
  }
  auto expected = StableBindingSequenceBuilder<StableShadowTargetFact>::from(zc::mv(expectedFacts));
  return expected != zc::none && ZC_ASSERT_NONNULL(expected) == shadows;
}

}  // namespace

namespace owner_body_query_detail {

zc::Maybe<LocalSyntaxPath> providerChildPath(const LocalSyntaxPath& parent, uint32_t childIndex) {
  zc::Vector<uint32_t> components(parent.components().size() + 1);
  components.addAll(parent.components());
  components.add(childIndex);
  return LocalSyntaxPath::from(zc::mv(components));
}

zc::Maybe<LocalSyntaxPath> verifierRootPath(uint32_t rootIndex) {
  zc::Vector<uint32_t> components(1);
  components.add(rootIndex);
  return LocalSyntaxPath::from(zc::mv(components));
}

zc::Maybe<LocalSyntaxPath> verifierChildPath(const LocalSyntaxPath& parent, uint32_t childIndex) {
  zc::Vector<uint32_t> components;
  for (const auto component : parent.components()) { components.add(component); }
  components.add(childIndex);
  return LocalSyntaxPath::from(zc::mv(components));
}

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

zc::Maybe<StableScopeOwnerKey> providerNodeScope(
    const LocalSyntaxPath& path, const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  zc::Maybe<StableScopeOwnerKey> result;
  for (const auto& fact : nodeScopes.values()) {
    if (fact.nodePath() != path) { continue; }
    if (result != zc::none) { return zc::none; }
    result = fact.scope().clone();
  }
  return result;
}

zc::Maybe<StableScopeOwnerKey> verifierNodeScope(
    const LocalSyntaxPath& path, const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  for (size_t index = nodeScopes.values().size(); index != 0; --index) {
    const auto& fact = nodeScopes.values()[index - 1];
    if (fact.nodePath() == path) { return fact.scope().clone(); }
  }
  return zc::none;
}

zc::Maybe<size_t> entryAtPath(zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
                              const LocalSyntaxPath& path) {
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].path == path) { return index; }
  }
  return zc::none;
}

zc::Maybe<StableScopeOwnerKey> scopeParent(
    const StableScopeOwnerKey& scope, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableBodyScopeFact>& bodyScopes) {
  zc::Maybe<StableScopeOwnerKey> parent;
  for (const auto& bodyScope : bodyScopes.values()) {
    if (bodyScope.scope() != scope) { continue; }
    if (parent != zc::none) { return zc::none; }
    parent = bodyScope.parent().clone();
  }
  for (const auto& skeletonScope : skeleton.scopes().values()) {
    if (skeletonScope.owner() != scope) { continue; }
    if (parent != zc::none || skeletonScope.parent() == zc::none) { return zc::none; }
    parent = ZC_ASSERT_NONNULL(skeletonScope.parent()).clone();
  }
  return parent;
}

zc::Maybe<StableScopeOwnerKey> verifierScopeParent(
    const StableScopeOwnerKey& scope, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableBodyScopeFact>& bodyScopes) {
  zc::Maybe<StableScopeOwnerKey> parent;
  for (size_t index = skeleton.scopes().values().size(); index != 0; --index) {
    const auto& skeletonScope = skeleton.scopes().values()[index - 1];
    if (skeletonScope.owner() != scope) { continue; }
    if (parent != zc::none || skeletonScope.parent() == zc::none) { return zc::none; }
    parent = ZC_ASSERT_NONNULL(skeletonScope.parent()).clone();
  }
  for (size_t index = bodyScopes.values().size(); index != 0; --index) {
    const auto& bodyScope = bodyScopes.values()[index - 1];
    if (bodyScope.scope() != scope) { continue; }
    if (parent != zc::none) { return zc::none; }
    parent = bodyScope.parent().clone();
  }
  return parent;
}

zc::Maybe<const OwnerBodySyntaxPathEntry&> providerEntryAtPath(
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, const LocalSyntaxPath& path) {
  for (const auto& entry : entries) {
    if (entry.path == path) { return entry; }
  }
  return zc::none;
}

}  // namespace owner_body_query_detail

OwnerBodySyntaxTraversal::OwnerBodySyntaxTraversal(
    zc::Own<owner_body_query_detail::OwnerBodySyntaxTraversalData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodySyntaxTraversal::~OwnerBodySyntaxTraversal() noexcept(false) = default;
OwnerBodySyntaxTraversal::OwnerBodySyntaxTraversal(OwnerBodySyntaxTraversal&&) noexcept = default;
OwnerBodySyntaxTraversal& OwnerBodySyntaxTraversal::operator=(OwnerBodySyntaxTraversal&&) noexcept =
    default;

zc::Maybe<OwnerBodySyntaxTraversal> OwnerBodySyntaxTraversal::from(const ModuleBodySyntax& syntax) {
  zc::Vector<OwnerBodySyntaxPathEntry> entries(syntax.nodes().size());
  zc::Vector<PendingChildren> pending;
  uint32_t rootIndex = 0;
  for (size_t index = 0; index < syntax.nodes().size(); ++index) {
    if (!completeTop(pending)) { return zc::none; }
    const auto& node = syntax.nodes()[index];
    if (node.kind() != DetachedModuleBodyNodeKind::Syntax && node.childCount() != 0) {
      return zc::none;
    }
    const auto syntaxKind = node.syntaxKind();
    if ((node.kind() == DetachedModuleBodyNodeKind::Syntax) != (syntaxKind != zc::none)) {
      return zc::none;
    }

    uint32_t parentIndex = kNoParent;
    uint32_t entryRootIndex = 0;
    zc::Maybe<LocalSyntaxPath> path;
    if (pending.empty()) {
      if (rootIndex == syntax.rootCount()) { return zc::none; }
      entryRootIndex = rootIndex;
      path = providerRootPath(rootIndex++);
    } else {
      auto& parent = pending.back();
      parentIndex = parent.nodeIndex;
      entryRootIndex = parent.rootIndex;
      path = providerChildPath(entries[parentIndex].path, parent.nextChild++);
    }
    if (path == zc::none) { return zc::none; }
    entries.add(OwnerBodySyntaxPathEntry{
        zc::mv(ZC_ASSERT_NONNULL(path)), static_cast<uint32_t>(index), parentIndex, entryRootIndex,
        node.childCount(), node.kind(),
        syntaxKind == zc::none ? ast::SyntaxKind::Unknown : ZC_ASSERT_NONNULL(syntaxKind),
        syntaxKind == zc::none ? zc::Maybe<ScopeKind>()
                               : providerScopeKind(ZC_ASSERT_NONNULL(syntaxKind))});
    if (node.childCount() != 0) {
      pending.add(
          PendingChildren{static_cast<uint32_t>(index), 0, node.childCount(), entryRootIndex});
    }
  }
  if (!completeTop(pending) || !pending.empty() || rootIndex != syntax.rootCount()) {
    return zc::none;
  }
  return OwnerBodySyntaxTraversal(zc::heap<owner_body_query_detail::OwnerBodySyntaxTraversalData>(
      owner_body_query_detail::OwnerBodySyntaxTraversalData{zc::mv(entries)}));
}

zc::ArrayPtr<const OwnerBodySyntaxPathEntry> OwnerBodySyntaxTraversal::entries() const noexcept {
  return impl->entries.asPtr();
}

OwnerBodyScopeProjection::OwnerBodyScopeProjection(
    zc::Own<owner_body_query_detail::OwnerBodyScopeProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyScopeProjection::~OwnerBodyScopeProjection() noexcept(false) = default;
OwnerBodyScopeProjection::OwnerBodyScopeProjection(OwnerBodyScopeProjection&&) noexcept = default;
OwnerBodyScopeProjection& OwnerBodyScopeProjection::operator=(OwnerBodyScopeProjection&&) noexcept =
    default;

zc::Maybe<OwnerBodyScopeProjection> OwnerBodyScopeProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const StableScopeOwnerKey& rootScope) {
  if (!providerOwnsRootScope(owner, rootScope)) { return zc::none; }
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }

  zc::Vector<StableBodyScopeFact> scopeFacts;
  zc::Vector<StableBodyNodeScopeFact> nodeScopeFacts;
  zc::Vector<zc::Maybe<StableScopeOwnerKey>> scopeAtNode;
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  scopeAtNode.reserve(entries.size());
  for (const auto& entry : entries) {
    if (entry.nodeIndex != scopeAtNode.size()) { return zc::none; }
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax) {
      scopeAtNode.add(zc::Maybe<StableScopeOwnerKey>());
      continue;
    }
    zc::Maybe<StableScopeOwnerKey> currentScope;
    if (entry.parentIndex == kNoParent) {
      currentScope = rootScope.clone();
    } else if (entry.parentIndex < scopeAtNode.size() &&
               scopeAtNode[entry.parentIndex] != zc::none) {
      currentScope = ZC_ASSERT_NONNULL(scopeAtNode[entry.parentIndex]).clone();
    } else {
      return zc::none;
    }
    ZC_IF_SOME(scopeKind, entry.scopeKind) {
      auto bodyScope = StableScopeOwnerKey::body(owner.clone(), entry.path.clone());
      auto fact = StableBodyScopeFact::from(owner.clone(), bodyScope.clone(),
                                            zc::mv(ZC_ASSERT_NONNULL(currentScope)), scopeKind);
      if (fact == zc::none) { return zc::none; }
      scopeFacts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
      currentScope = zc::mv(bodyScope);
    }
    auto fact = StableBodyNodeScopeFact::from(owner.clone(), entry.path.clone(),
                                              ZC_ASSERT_NONNULL(currentScope).clone());
    if (fact == zc::none) { return zc::none; }
    nodeScopeFacts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
    scopeAtNode.add(zc::mv(currentScope));
  }
  sortCanonical(scopeFacts);
  sortCanonical(nodeScopeFacts);
  auto scopes = StableBindingSequenceBuilder<StableBodyScopeFact>::from(zc::mv(scopeFacts));
  auto nodeScopes =
      StableBindingSequenceBuilder<StableBodyNodeScopeFact>::from(zc::mv(nodeScopeFacts));
  if (scopes == zc::none || nodeScopes == zc::none) { return zc::none; }
  return OwnerBodyScopeProjection(zc::heap<owner_body_query_detail::OwnerBodyScopeProjectionData>(
      owner_body_query_detail::OwnerBodyScopeProjectionData{
          zc::mv(ZC_ASSERT_NONNULL(scopes)), zc::mv(ZC_ASSERT_NONNULL(nodeScopes))}));
}

zc::Maybe<OwnerBodyScopeProjection> OwnerBodyScopeProjection::fromSkeleton(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton) {
  auto rootScope = providerRootScope(owner, skeleton);
  if (rootScope == zc::none) { return zc::none; }
  return from(owner, syntax, ZC_ASSERT_NONNULL(rootScope));
}

bool OwnerBodyScopeProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const StableScopeOwnerKey& rootScope, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  if (!verifierOwnsRootScope(owner, rootScope)) { return false; }
  zc::Vector<StableBodyScopeFact> expectedScopes;
  zc::Vector<StableBodyNodeScopeFact> expectedNodeScopes;
  zc::Vector<VerifierPendingNode> pending;
  uint32_t rootIndex = 0;
  for (const auto& node : syntax.nodes()) {
    while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
      pending.removeLast();
    }
    zc::Maybe<LocalSyntaxPath> path;
    zc::Maybe<StableScopeOwnerKey> currentScope;
    if (pending.empty()) {
      if (rootIndex == syntax.rootCount()) { return false; }
      path = verifierRootPath(rootIndex++);
      currentScope = rootScope.clone();
    } else {
      auto& parent = pending.back();
      path = verifierChildPath(parent.path, parent.nextChild++);
      currentScope = parent.scope.clone();
    }
    if (path == zc::none || currentScope == zc::none ||
        (node.kind() != DetachedModuleBodyNodeKind::Syntax && node.childCount() != 0)) {
      return false;
    }
    const auto syntaxKind = node.syntaxKind();
    if ((node.kind() == DetachedModuleBodyNodeKind::Syntax) != (syntaxKind != zc::none)) {
      return false;
    }
    if (node.kind() != DetachedModuleBodyNodeKind::Syntax) { continue; }
    ZC_IF_SOME(scopeKind, verifierScopeKind(ZC_ASSERT_NONNULL(syntaxKind))) {
      auto bodyScope = StableScopeOwnerKey::body(owner.clone(), ZC_ASSERT_NONNULL(path).clone());
      auto fact = StableBodyScopeFact::from(owner.clone(), bodyScope.clone(),
                                            zc::mv(ZC_ASSERT_NONNULL(currentScope)), scopeKind);
      if (fact == zc::none) { return false; }
      expectedScopes.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
      currentScope = zc::mv(bodyScope);
    }
    auto fact = StableBodyNodeScopeFact::from(owner.clone(), ZC_ASSERT_NONNULL(path).clone(),
                                              ZC_ASSERT_NONNULL(currentScope).clone());
    if (fact == zc::none) { return false; }
    expectedNodeScopes.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
    if (node.childCount() != 0) {
      pending.add(VerifierPendingNode{zc::mv(ZC_ASSERT_NONNULL(path)),
                                      zc::mv(ZC_ASSERT_NONNULL(currentScope)), node.childCount(),
                                      0});
    }
  }
  while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
    pending.removeLast();
  }
  if (!pending.empty() || rootIndex != syntax.rootCount()) { return false; }
  sortCanonical(expectedScopes);
  sortCanonical(expectedNodeScopes);
  auto admittedScopes =
      StableBindingSequenceBuilder<StableBodyScopeFact>::from(zc::mv(expectedScopes));
  auto admittedNodeScopes =
      StableBindingSequenceBuilder<StableBodyNodeScopeFact>::from(zc::mv(expectedNodeScopes));
  return admittedScopes != zc::none && admittedNodeScopes != zc::none &&
         ZC_ASSERT_NONNULL(admittedScopes) == scopes &&
         ZC_ASSERT_NONNULL(admittedNodeScopes) == nodeScopes;
}

bool OwnerBodyScopeProjection::verifyFromSkeleton(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  auto rootScope = verifierRootScope(owner, skeleton);
  return rootScope != zc::none &&
         verify(owner, syntax, ZC_ASSERT_NONNULL(rootScope), scopes, nodeScopes);
}

const CanonicalSequence<StableBodyScopeFact>& OwnerBodyScopeProjection::scopes() const noexcept {
  return impl->scopes;
}

const CanonicalSequence<StableBodyNodeScopeFact>& OwnerBodyScopeProjection::nodeScopes()
    const noexcept {
  return impl->nodeScopes;
}

OwnerBodyBindingProjection::OwnerBodyBindingProjection(
    zc::Own<owner_body_query_detail::OwnerBodyBindingProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyBindingProjection::~OwnerBodyBindingProjection() noexcept(false) = default;
OwnerBodyBindingProjection::OwnerBodyBindingProjection(OwnerBodyBindingProjection&&) noexcept =
    default;
OwnerBodyBindingProjection& OwnerBodyBindingProjection::operator=(
    OwnerBodyBindingProjection&&) noexcept = default;

zc::Maybe<OwnerBodyBindingProjection> OwnerBodyBindingProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }
  zc::Vector<StableOwnerLocalBindingFact> facts;
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  for (const auto& entry : entries) {
    const auto introducer = bindingIntroducerAncestor(entry, entries);
    if (introducer == BindingIntroducer::None) { continue; }
    auto name = syntax.nodes()[entry.nodeIndex].identifierField(0);
    auto scope = providerNodeScope(entry.path, nodeScopes);
    if (introducer == BindingIntroducer::ClosureParameter) {
      // The parameter declaration sits inside the parameter list; the name is
      // visible in the closure body, so bind it to the closure's own scope.
      auto closurePath = closurePathForParameter(entry, entries);
      if (closurePath == zc::none) { return zc::none; }
      scope = providerNodeScope(ZC_ASSERT_NONNULL(closurePath), nodeScopes);
    }
    if (name == zc::none || scope == zc::none) { return zc::none; }
    const auto bindingKind = bindingKindForIntroducer(introducer);
    const auto activation = activationForIntroducer(introducer);
    auto key = OwnerLocalBindingKey::from(owner.owner().clone(), entry.path.clone(),
                                          OwnerLocalBindingNamespace::Value, bindingKind,
                                          ZC_ASSERT_NONNULL(name).clone());
    if (key == zc::none) { return zc::none; }
    auto fact = StableOwnerLocalBindingFact::from(
        owner.clone(), zc::mv(ZC_ASSERT_NONNULL(key)), bindingKind, zc::mv(ZC_ASSERT_NONNULL(name)),
        Namespace::Value, zc::mv(ZC_ASSERT_NONNULL(scope)), activation);
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(facts);
  auto bindings = StableBindingSequenceBuilder<StableOwnerLocalBindingFact>::from(zc::mv(facts));
  if (bindings == zc::none) { return zc::none; }
  return OwnerBodyBindingProjection(
      zc::heap<owner_body_query_detail::OwnerBodyBindingProjectionData>(
          owner_body_query_detail::OwnerBodyBindingProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(bindings))}));
}

bool OwnerBodyBindingProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings) {
  zc::Vector<StableOwnerLocalBindingFact> expected;
  zc::Vector<VerifierBindingPendingNode> pending;
  uint32_t rootIndex = 0;
  for (const auto& node : syntax.nodes()) {
    while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
      pending.removeLast();
    }
    zc::Maybe<LocalSyntaxPath> path;
    BindingIntroducer introducer = BindingIntroducer::None;
    if (pending.empty()) {
      if (rootIndex == syntax.rootCount()) { return false; }
      path = verifierRootPath(rootIndex++);
    } else {
      auto& parent = pending.back();
      path = verifierChildPath(parent.path, parent.nextChild++);
      introducer = parent.introducer;
      if (parent.syntaxKind == ast::SyntaxKind::VariableDeclarator) {
        introducer = BindingIntroducer::VariableDeclarator;
      } else if (parent.syntaxKind == ast::SyntaxKind::MatchArmStmt ||
                 parent.syntaxKind == ast::SyntaxKind::MatchArmExpr) {
        introducer = BindingIntroducer::MatchArm;
      } else if (parent.syntaxKind == ast::SyntaxKind::ForInStatement) {
        introducer = BindingIntroducer::ForIn;
      } else if (parent.syntaxKind == ast::SyntaxKind::FunctionParameterList) {
        introducer = BindingIntroducer::ClosureParameter;
      }
    }
    if (path == zc::none ||
        (node.kind() != DetachedModuleBodyNodeKind::Syntax && node.childCount())) {
      return false;
    }
    const auto syntaxKind = node.syntaxKind();
    if ((node.kind() == DetachedModuleBodyNodeKind::Syntax) != (syntaxKind != zc::none)) {
      return false;
    }
    if (node.kind() == DetachedModuleBodyNodeKind::Syntax &&
        isVerifierBindingPattern(node, introducer)) {
      auto name = node.identifierField(0);
      auto scope = verifierNodeScope(ZC_ASSERT_NONNULL(path), nodeScopes);
      if (introducer == BindingIntroducer::ClosureParameter) {
        // Mirror the producer: the name lives in the closure body's scope, not
        // in the parameter declaration's own scope.
        zc::Maybe<LocalSyntaxPath> closurePath;
        for (size_t frame = pending.size(); frame != 0; --frame) {
          const auto& enclosing = pending[frame - 1];
          if (enclosing.syntaxKind == ast::SyntaxKind::FunctionExpression ||
              enclosing.syntaxKind == ast::SyntaxKind::LambdaExpression) {
            closurePath = enclosing.path.clone();
            break;
          }
        }
        if (closurePath == zc::none) { return false; }
        scope = verifierNodeScope(ZC_ASSERT_NONNULL(closurePath), nodeScopes);
      }
      if (name == zc::none || scope == zc::none) { return false; }
      const auto bindingKind = bindingKindForIntroducer(introducer);
      const auto activation = activationForIntroducer(introducer);
      auto key = OwnerLocalBindingKey::from(owner.owner().clone(), ZC_ASSERT_NONNULL(path).clone(),
                                            OwnerLocalBindingNamespace::Value, bindingKind,
                                            ZC_ASSERT_NONNULL(name).clone());
      if (key == zc::none) { return false; }
      auto fact = StableOwnerLocalBindingFact::from(owner.clone(), zc::mv(ZC_ASSERT_NONNULL(key)),
                                                    bindingKind, zc::mv(ZC_ASSERT_NONNULL(name)),
                                                    Namespace::Value,
                                                    zc::mv(ZC_ASSERT_NONNULL(scope)), activation);
      if (fact == zc::none) { return false; }
      expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
    }
    if (node.kind() == DetachedModuleBodyNodeKind::Syntax && node.childCount() != 0) {
      pending.add(VerifierBindingPendingNode{zc::mv(ZC_ASSERT_NONNULL(path)),
                                             ZC_ASSERT_NONNULL(syntaxKind), introducer,
                                             node.childCount(), 0});
    }
  }
  sortCanonical(expected);
  auto admitted = StableBindingSequenceBuilder<StableOwnerLocalBindingFact>::from(zc::mv(expected));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == bindings;
}

const CanonicalSequence<StableOwnerLocalBindingFact>& OwnerBodyBindingProjection::bindings()
    const noexcept {
  return impl->bindings;
}

OwnerBodyShadowProjection::OwnerBodyShadowProjection(
    zc::Own<owner_body_query_detail::OwnerBodyShadowProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyShadowProjection::~OwnerBodyShadowProjection() noexcept(false) = default;
OwnerBodyShadowProjection::OwnerBodyShadowProjection(OwnerBodyShadowProjection&&) noexcept =
    default;
OwnerBodyShadowProjection& OwnerBodyShadowProjection::operator=(
    OwnerBodyShadowProjection&&) noexcept = default;

zc::Maybe<OwnerBodyShadowProjection> OwnerBodyShadowProjection::from(
    const StableOwnerBodyQueryKey& owner, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings) {
  auto shadows = projectOwnerBodyShadows(owner, scopes, bindings);
  if (shadows == zc::none) { return zc::none; }
  return OwnerBodyShadowProjection(zc::heap<owner_body_query_detail::OwnerBodyShadowProjectionData>(
      owner_body_query_detail::OwnerBodyShadowProjectionData{zc::mv(ZC_ASSERT_NONNULL(shadows))}));
}

bool OwnerBodyShadowProjection::verify(
    const StableOwnerBodyQueryKey& owner, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const CanonicalSequence<StableShadowTargetFact>& shadows) {
  return verifyOwnerBodyShadows(owner, scopes, bindings, shadows);
}

const CanonicalSequence<StableShadowTargetFact>& OwnerBodyShadowProjection::shadows()
    const noexcept {
  return impl->shadows;
}

}  // namespace zomlang::compiler::binder
