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

#include "compiler/ast/generated/node-schema.h"
#include "compiler/binder/stable/stable-binding-facts.h"
#include "compiler/binder/surface/surface-owner-body-query-internal.h"
#include "compiler/binder/surface/surface-owner-body-query.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "zc/core/debug.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::binder {

namespace owner_body_query_detail {

struct OwnerBodyClosureProjectionData final {
  CanonicalSequence<StableClosureFact> closures;
};

struct OwnerBodyFreeVariableProjectionData final {
  CanonicalSequence<StableClosureFreeVariableFact> freeVariables;
};

struct OwnerBodyExplicitCaptureProjectionData final {
  CanonicalSequence<StableExplicitClosureCaptureFact> captures;
};

struct OwnerBodyLabelProjectionData final {
  CanonicalSequence<StableLabelFact> labels;
};

struct OwnerBodyControlProjectionData final {
  CanonicalSequence<StableControlTransferFact> transfers;
  CanonicalSequence<StableFailedControlTransferFact> failedTransfers;
};

}  // namespace owner_body_query_detail

using owner_body_query_detail::entryAtPath;
using owner_body_query_detail::explicitCaptureMode;
using owner_body_query_detail::kNoParent;
using owner_body_query_detail::lexicalCandidates;
using owner_body_query_detail::providerChildPath;
using owner_body_query_detail::providerEntryAtPath;
using owner_body_query_detail::providerNodeScope;
using owner_body_query_detail::providerReceiver;
using owner_body_query_detail::scopeParent;
using owner_body_query_detail::sortCanonical;
using owner_body_query_detail::verifierChildPath;
using owner_body_query_detail::verifierLexicalCandidates;
using owner_body_query_detail::verifierNodeScope;
using owner_body_query_detail::verifierReceiver;
using owner_body_query_detail::verifierRootPath;
using owner_body_query_detail::verifierScopeParent;

namespace {

struct VerifierClosurePendingNode final {
  LocalSyntaxPath path;
  uint32_t childCount;
  uint32_t nextChild;
};

struct PendingFreeVariable final {
  StableBindingTargetKey target;
  zc::Vector<LocalSyntaxPath> referencePaths;
};

struct PendingClosureFreeVariables final {
  AnonymousOwnerLocalKey closure;
  zc::Vector<PendingFreeVariable> variables;
};

struct VerifierLabelNode final {
  LocalSyntaxPath path;
  uint32_t nodeIndex;
  ast::SyntaxKind syntaxKind;
};

struct VerifierControlPendingNode final {
  LocalSyntaxPath path;
  uint32_t nodeIndex;
  uint32_t childCount;
  uint32_t nextChild;
};

struct VerifierControlNode final {
  LocalSyntaxPath path;
  uint32_t nodeIndex;
  uint32_t parentIndex;
  ast::SyntaxKind syntaxKind;
};

zc::Maybe<StableScopeOwnerKey> providerCapturableTargetScope(
    const StableOwnerBodyQueryKey& owner, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const StableBindingTargetKey& target, bool& capturable) {
  capturable = false;
  const auto& value = target.value();
  if (value.is<StableOwnerLocalBindingTarget>()) {
    capturable = true;
    const auto& local = value.get<StableOwnerLocalBindingTarget>();
    if (local.owner != owner) { return zc::none; }
    for (const auto& binding : bindings.values()) {
      if (binding.key() == local.binding) { return binding.declaringScope().clone(); }
    }
    return zc::none;
  }
  if (value.is<StableCallableParameterBindingTarget>()) {
    capturable = true;
    const auto& parameter = value.get<StableCallableParameterBindingTarget>().parameter;
    for (const auto& declaration : skeleton.callableParameterDeclarations().values()) {
      if (declaration.queryKey() == parameter) { return declaration.declaringScope().clone(); }
    }
  }
  return zc::none;
}

zc::Maybe<StableScopeOwnerKey> verifierCapturableTargetScope(
    const StableOwnerBodyQueryKey& owner, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const StableBindingTargetKey& target, bool& capturable) {
  capturable = false;
  const auto& value = target.value();
  if (value.is<StableCallableParameterBindingTarget>()) {
    capturable = true;
    const auto& parameter = value.get<StableCallableParameterBindingTarget>().parameter;
    for (size_t index = skeleton.callableParameterDeclarations().values().size(); index != 0;
         --index) {
      const auto& declaration = skeleton.callableParameterDeclarations().values()[index - 1];
      if (declaration.queryKey() == parameter) { return declaration.declaringScope().clone(); }
    }
    return zc::none;
  }
  if (value.is<StableOwnerLocalBindingTarget>()) {
    capturable = true;
    const auto& local = value.get<StableOwnerLocalBindingTarget>();
    if (local.owner != owner) { return zc::none; }
    for (size_t index = bindings.values().size(); index != 0; --index) {
      const auto& binding = bindings.values()[index - 1];
      if (binding.key() == local.binding) { return binding.declaringScope().clone(); }
    }
  }
  return zc::none;
}

bool providerScopeIsWithin(const StableScopeOwnerKey& candidate,
                           const StableScopeOwnerKey& enclosing,
                           const BoundModuleSkeleton& skeleton,
                           const CanonicalSequence<StableBodyScopeFact>& scopes) {
  auto scope = candidate.clone();
  for (size_t depth = 0; depth <= scopes.values().size() + skeleton.scopes().values().size();
       ++depth) {
    if (scope == enclosing) { return true; }
    auto parent = scopeParent(scope, skeleton, scopes);
    if (parent == zc::none) { return false; }
    scope = zc::mv(ZC_ASSERT_NONNULL(parent));
  }
  return false;
}

bool verifierScopeIsWithin(const StableScopeOwnerKey& candidate,
                           const StableScopeOwnerKey& enclosing,
                           const BoundModuleSkeleton& skeleton,
                           const CanonicalSequence<StableBodyScopeFact>& scopes) {
  auto scope = candidate.clone();
  for (size_t depth = 0; depth <= scopes.values().size() + skeleton.scopes().values().size();
       ++depth) {
    if (scope == enclosing) { return true; }
    auto parent = verifierScopeParent(scope, skeleton, scopes);
    if (parent == zc::none) { return false; }
    scope = zc::mv(ZC_ASSERT_NONNULL(parent));
  }
  return false;
}

bool appendProviderFreeVariable(zc::Vector<PendingClosureFreeVariables>& rows,
                                const AnonymousOwnerLocalKey& closure,
                                const StableBindingTargetKey& target,
                                const LocalSyntaxPath& referencePath) {
  for (auto& row : rows) {
    if (row.closure != closure) { continue; }
    for (auto& variable : row.variables) {
      if (variable.target != target) { continue; }
      for (const auto& existing : variable.referencePaths) {
        if (existing == referencePath) { return true; }
      }
      variable.referencePaths.add(referencePath.clone());
      return true;
    }
    zc::Vector<LocalSyntaxPath> references;
    references.add(referencePath.clone());
    row.variables.add(PendingFreeVariable{target.clone(), zc::mv(references)});
    return true;
  }
  return false;
}

bool appendVerifierFreeVariable(zc::Vector<PendingClosureFreeVariables>& rows,
                                const AnonymousOwnerLocalKey& closure,
                                const StableBindingTargetKey& target,
                                const LocalSyntaxPath& referencePath) {
  for (size_t rowIndex = rows.size(); rowIndex != 0; --rowIndex) {
    auto& row = rows[rowIndex - 1];
    if (row.closure != closure) { continue; }
    for (size_t variableIndex = row.variables.size(); variableIndex != 0; --variableIndex) {
      auto& variable = row.variables[variableIndex - 1];
      if (variable.target != target) { continue; }
      for (size_t referenceIndex = variable.referencePaths.size(); referenceIndex != 0;
           --referenceIndex) {
        if (variable.referencePaths[referenceIndex - 1] == referencePath) { return true; }
      }
      variable.referencePaths.add(referencePath.clone());
      return true;
    }
    zc::Vector<LocalSyntaxPath> references;
    references.add(referencePath.clone());
    row.variables.add(PendingFreeVariable{target.clone(), zc::mv(references)});
    return true;
  }
  return false;
}

bool isLoopSyntaxKind(ast::SyntaxKind kind) {
  switch (kind) {
    case ast::SyntaxKind::WhileStmt:
    case ast::SyntaxKind::ForStmt:
    case ast::SyntaxKind::ForInStatement:
    case ast::SyntaxKind::DoWhileStatement:
      return true;
    default:
      return false;
  }
}

zc::Maybe<StableLabelTarget> labelTargetForSyntaxKind(ast::SyntaxKind kind,
                                                      StableScopeOwnerKey&& scope) {
  if (kind == ast::SyntaxKind::BlockStmt) { return StableLabelTarget::block(zc::mv(scope)); }
  if (isLoopSyntaxKind(kind)) { return StableLabelTarget::loop(zc::mv(scope)); }
  return zc::none;
}

zc::Maybe<const VerifierLabelNode&> verifierEntryAtPath(
    zc::ArrayPtr<const VerifierLabelNode> entries, const LocalSyntaxPath& path) {
  for (const auto& entry : entries) {
    if (entry.path == path) { return entry; }
  }
  return zc::none;
}

bool isStrictAncestorPath(const LocalSyntaxPath& ancestor, const LocalSyntaxPath& descendant) {
  if (ancestor.components().size() >= descendant.components().size()) { return false; }
  for (size_t index = 0; index < ancestor.components().size(); ++index) {
    if (ancestor.components()[index] != descendant.components()[index]) { return false; }
  }
  return true;
}

zc::Maybe<StableControlTarget> explicitControlTarget(
    const identity::DeclaredDefinitionName& name, const LocalSyntaxPath& transferPath,
    ControlTransferKind kind, const CanonicalSequence<StableLabelFact>& labels) {
  zc::Maybe<const StableLabelFact&> selected;
  for (const auto& label : labels.values()) {
    if (label.name() != name ||
        !isStrictAncestorPath(label.key().declarationPath(), transferPath)) {
      continue;
    }
    if (selected == zc::none ||
        label.key().declarationPath().components().size() >
            ZC_ASSERT_NONNULL(selected).key().declarationPath().components().size()) {
      selected = label;
    }
  }
  if (selected == zc::none) { return zc::none; }
  if (kind == ControlTransferKind::Continue &&
      !ZC_ASSERT_NONNULL(selected).target().value().is<StableLoopLabelTarget>()) {
    return zc::none;
  }
  return StableControlTarget::explicitLabel(ZC_ASSERT_NONNULL(selected).key().clone());
}

zc::Maybe<StableFailedControlTransferReason> explicitControlTargetFailure(
    const identity::DeclaredDefinitionName& name, const LocalSyntaxPath& transferPath,
    ControlTransferKind kind, const CanonicalSequence<StableLabelFact>& labels) {
  zc::Maybe<const StableLabelFact&> selected;
  for (const auto& label : labels.values()) {
    if (label.name() != name ||
        !isStrictAncestorPath(label.key().declarationPath(), transferPath)) {
      continue;
    }
    if (selected == zc::none ||
        label.key().declarationPath().components().size() >
            ZC_ASSERT_NONNULL(selected).key().declarationPath().components().size()) {
      selected = label;
    }
  }
  if (selected == zc::none) {
    return kind == ControlTransferKind::Break
               ? StableFailedControlTransferReason::BreakTargetNotFound
               : StableFailedControlTransferReason::ContinueTargetNotFound;
  }
  if (kind == ControlTransferKind::Continue &&
      !ZC_ASSERT_NONNULL(selected).target().value().is<StableLoopLabelTarget>()) {
    return StableFailedControlTransferReason::ContinueTargetNotLoop;
  }
  return zc::none;
}

}  // namespace

namespace owner_body_query_detail {

zc::Maybe<StableExplicitCaptureMode> explicitCaptureMode(const DetachedModuleBodyNode& node) {
  if (node.kind() != DetachedModuleBodyNodeKind::Syntax ||
      node.syntaxKind() != ast::SyntaxKind::CaptureItem) {
    return zc::none;
  }
  identity::CanonicalDecoder decoder(node.canonicalPayload());
  auto fields = decoder.decodeSequenceSize(2);
  auto modeStorage = decoder.decodeUint8();
  auto modeOptional = decoder.decodeBool();
  auto mode = decoder.decodeUint32();
  auto nameStorage = decoder.decodeUint8();
  auto nameOptional = decoder.decodeBool();
  auto namePresent = decoder.decodeBool();
  auto name = namePresent == zc::none || !ZC_ASSERT_NONNULL(namePresent)
                  ? zc::Maybe<zc::Array<uint8_t>>()
                  : decoder.decodeByteString(64 * 1024);
  if (fields == zc::none || ZC_ASSERT_NONNULL(fields) != 2 || modeStorage == zc::none ||
      modeOptional == zc::none || mode == zc::none || nameStorage == zc::none ||
      nameOptional == zc::none || namePresent == zc::none || name == zc::none ||
      ZC_ASSERT_NONNULL(modeStorage) !=
          static_cast<uint8_t>(ast::NodeSchemaFieldStorage::Enum) + 1 ||
      ZC_ASSERT_NONNULL(modeOptional) ||
      ZC_ASSERT_NONNULL(nameStorage) !=
          static_cast<uint8_t>(ast::NodeSchemaFieldStorage::IdentId) + 1 ||
      ZC_ASSERT_NONNULL(nameOptional) || !ZC_ASSERT_NONNULL(namePresent) || !decoder.finished()) {
    return zc::none;
  }
  switch (ZC_ASSERT_NONNULL(mode)) {
    case 0:
      return StableExplicitCaptureMode::ByValue;
    case 1:
      return StableExplicitCaptureMode::ByReference;
    case 2:
      return StableExplicitCaptureMode::This;
    default:
      return zc::none;
  }
}

// A closure `use [...]` capture item resolves its name in the enclosing scope,
// so an item that names nothing is a source error on this projection's failure
// rail. Recording it here (rather than failing the owner body) keeps an
// undeclared capture a ZOM3001 instead of an internal incident.
bool appendProviderCaptureItemFailures(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
    zc::Vector<StableFailedLookupFact>& failedLookups) {
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::FunctionExpression) {
      continue;
    }
    auto captureField = syntax.nodes()[entry.nodeIndex].childField(2);
    if (captureField == zc::none || !ZC_ASSERT_NONNULL(captureField).present ||
        ZC_ASSERT_NONNULL(captureField).childCount != 1) {
      continue;
    }
    auto captureListPath =
        providerChildPath(entry.path, ZC_ASSERT_NONNULL(captureField).firstChildOrdinal);
    if (captureListPath == zc::none) { continue; }
    auto captureList = providerEntryAtPath(entries, ZC_ASSERT_NONNULL(captureListPath));
    if (captureList == zc::none) { continue; }
    auto items = syntax.nodes()[ZC_ASSERT_NONNULL(captureList).nodeIndex].childField(1);
    if (items == zc::none) { continue; }
    auto closureScope = providerNodeScope(entry.path, nodeScopes);
    auto enclosingScope = closureScope == zc::none
                              ? zc::Maybe<StableScopeOwnerKey>()
                              : scopeParent(ZC_ASSERT_NONNULL(closureScope), skeleton, scopes);
    for (uint32_t ordinal = 0; ordinal < ZC_ASSERT_NONNULL(items).childCount; ++ordinal) {
      auto itemPath = providerChildPath(ZC_ASSERT_NONNULL(captureListPath),
                                        ZC_ASSERT_NONNULL(items).firstChildOrdinal + ordinal);
      if (itemPath == zc::none) { continue; }
      auto item = providerEntryAtPath(entries, ZC_ASSERT_NONNULL(itemPath));
      if (item == zc::none || ZC_ASSERT_NONNULL(item).syntaxKind != ast::SyntaxKind::CaptureItem) {
        continue;
      }
      const auto& itemNode = syntax.nodes()[ZC_ASSERT_NONNULL(item).nodeIndex];
      auto captureName = itemNode.identifierField(1);
      auto mode = explicitCaptureMode(itemNode);
      if (captureName == zc::none || mode == zc::none) { continue; }
      if (ZC_ASSERT_NONNULL(mode) == StableExplicitCaptureMode::This) {
        if (providerReceiver(owner, skeleton) != zc::none) { continue; }
      } else {
        if (enclosingScope == zc::none) { continue; }
        auto candidates =
            lexicalCandidates(owner, ZC_ASSERT_NONNULL(enclosingScope),
                              ZC_ASSERT_NONNULL(captureName), Namespace::Value, entries,
                              ZC_ASSERT_NONNULL(item).nodeIndex, skeleton, scopes, bindings);
        if (candidates == zc::none) { return false; }
        if (!ZC_ASSERT_NONNULL(candidates).values.empty()) { continue; }
      }
      auto fact = StableFailedLookupFact::from(
          BinderQueryOwner::body(owner.clone()), ZC_ASSERT_NONNULL(itemPath).clone(),
          Namespace::Value, ZC_ASSERT_NONNULL(captureName).clone(),
          StableFailedLookupOutcome::missing());
      if (fact == zc::none) { return false; }
      failedLookups.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
    }
  }
  return true;
}

}  // namespace owner_body_query_detail

OwnerBodyClosureProjection::OwnerBodyClosureProjection(
    zc::Own<owner_body_query_detail::OwnerBodyClosureProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyClosureProjection::~OwnerBodyClosureProjection() noexcept(false) = default;
OwnerBodyClosureProjection::OwnerBodyClosureProjection(OwnerBodyClosureProjection&&) noexcept =
    default;
OwnerBodyClosureProjection& OwnerBodyClosureProjection::operator=(
    OwnerBodyClosureProjection&&) noexcept = default;

zc::Maybe<OwnerBodyClosureProjection> OwnerBodyClosureProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }
  zc::Vector<StableClosureFact> closureFacts;
  for (const auto& entry : ZC_ASSERT_NONNULL(traversal).entries()) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        (entry.syntaxKind != ast::SyntaxKind::FunctionExpression &&
         entry.syntaxKind != ast::SyntaxKind::LambdaExpression)) {
      continue;
    }
    auto scope = providerNodeScope(entry.path, nodeScopes);
    auto closure = AnonymousOwnerLocalKey::from(owner.owner().clone(), entry.path.clone(),
                                                AnonymousOwnerLocalRole::Closure);
    if (scope == zc::none || closure == zc::none) { return zc::none; }
    auto closureFact = StableClosureFact::from(owner.clone(), ZC_ASSERT_NONNULL(closure).clone(),
                                               zc::mv(ZC_ASSERT_NONNULL(scope)));
    if (closureFact == zc::none) { return zc::none; }
    closureFacts.add(zc::mv(ZC_ASSERT_NONNULL(closureFact)));
  }
  sortCanonical(closureFacts);
  auto closures = StableBindingSequenceBuilder<StableClosureFact>::from(zc::mv(closureFacts));
  if (closures == zc::none) { return zc::none; }
  return OwnerBodyClosureProjection(
      zc::heap<owner_body_query_detail::OwnerBodyClosureProjectionData>(
          owner_body_query_detail::OwnerBodyClosureProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(closures))}));
}

bool OwnerBodyClosureProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableClosureFact>& closures) {
  zc::Vector<StableClosureFact> expectedClosures;
  zc::Vector<VerifierClosurePendingNode> pending;
  uint32_t rootIndex = 0;
  for (const auto& node : syntax.nodes()) {
    while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
      pending.removeLast();
    }
    zc::Maybe<LocalSyntaxPath> path;
    if (pending.empty()) {
      if (rootIndex == syntax.rootCount()) { return false; }
      path = verifierRootPath(rootIndex++);
    } else {
      auto& parent = pending.back();
      path = verifierChildPath(parent.path, parent.nextChild++);
    }
    const auto syntaxKind = node.syntaxKind();
    if (path == zc::none ||
        (node.kind() != DetachedModuleBodyNodeKind::Syntax && node.childCount()) ||
        (node.kind() == DetachedModuleBodyNodeKind::Syntax) != (syntaxKind != zc::none)) {
      return false;
    }
    if (syntaxKind == ast::SyntaxKind::FunctionExpression ||
        syntaxKind == ast::SyntaxKind::LambdaExpression) {
      auto scope = verifierNodeScope(ZC_ASSERT_NONNULL(path), nodeScopes);
      auto closure = AnonymousOwnerLocalKey::from(
          owner.owner().clone(), ZC_ASSERT_NONNULL(path).clone(), AnonymousOwnerLocalRole::Closure);
      if (scope == zc::none || closure == zc::none) { return false; }
      auto closureFact = StableClosureFact::from(owner.clone(), ZC_ASSERT_NONNULL(closure).clone(),
                                                 zc::mv(ZC_ASSERT_NONNULL(scope)));
      if (closureFact == zc::none) { return false; }
      expectedClosures.add(zc::mv(ZC_ASSERT_NONNULL(closureFact)));
    }
    if (node.kind() == DetachedModuleBodyNodeKind::Syntax && node.childCount() != 0) {
      pending.add(
          VerifierClosurePendingNode{zc::mv(ZC_ASSERT_NONNULL(path)), node.childCount(), 0});
    }
  }
  while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
    pending.removeLast();
  }
  if (!pending.empty() || rootIndex != syntax.rootCount()) { return false; }
  sortCanonical(expectedClosures);
  auto admittedClosures =
      StableBindingSequenceBuilder<StableClosureFact>::from(zc::mv(expectedClosures));
  return admittedClosures != zc::none && ZC_ASSERT_NONNULL(admittedClosures) == closures;
}

const CanonicalSequence<StableClosureFact>& OwnerBodyClosureProjection::closures() const noexcept {
  return impl->closures;
}

OwnerBodyFreeVariableProjection::OwnerBodyFreeVariableProjection(
    zc::Own<owner_body_query_detail::OwnerBodyFreeVariableProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyFreeVariableProjection::~OwnerBodyFreeVariableProjection() noexcept(false) = default;
OwnerBodyFreeVariableProjection::OwnerBodyFreeVariableProjection(
    OwnerBodyFreeVariableProjection&&) noexcept = default;
OwnerBodyFreeVariableProjection& OwnerBodyFreeVariableProjection::operator=(
    OwnerBodyFreeVariableProjection&&) noexcept = default;

zc::Maybe<OwnerBodyFreeVariableProjection> OwnerBodyFreeVariableProjection::from(
    const StableOwnerBodyQueryKey& owner, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const CanonicalSequence<StableClosureFact>& closures,
    const CanonicalSequence<StableResolutionFact>& resolutions) {
  zc::Vector<PendingClosureFreeVariables> pending(closures.values().size());
  for (const auto& closure : closures.values()) {
    if (closure.owner() != owner) { return zc::none; }
    pending.add(
        PendingClosureFreeVariables{closure.closure().clone(), zc::Vector<PendingFreeVariable>()});
  }
  for (const auto& resolution : resolutions.values()) {
    if (resolution.owner() != owner || resolution.nameSpace() != Namespace::Value ||
        resolution.origin() != BindingOrigin::LocalDeclaration ||
        resolution.binding() != resolution.canonicalTarget()) {
      continue;
    }
    bool capturable = false;
    auto targetScope =
        providerCapturableTargetScope(owner, skeleton, bindings, resolution.binding(), capturable);
    if (!capturable) { continue; }
    if (targetScope == zc::none) { return zc::none; }
    for (const auto& closure : closures.values()) {
      if (!isStrictAncestorPath(closure.closure().path(), resolution.usePath()) ||
          providerScopeIsWithin(ZC_ASSERT_NONNULL(targetScope), closure.scope(), skeleton,
                                scopes)) {
        continue;
      }
      if (!appendProviderFreeVariable(pending, closure.closure(), resolution.binding(),
                                      resolution.usePath())) {
        return zc::none;
      }
    }
  }
  zc::Vector<StableClosureFreeVariableFact> facts(pending.size());
  for (auto& closure : pending) {
    zc::Vector<StableClosureFreeVariable> variables(closure.variables.size());
    for (auto& variable : closure.variables) {
      sortCanonical(variable.referencePaths);
      auto references = StableBindingSequenceBuilder<LocalSyntaxPath>::fromNonEmpty(
          zc::mv(variable.referencePaths));
      if (references == zc::none) { return zc::none; }
      variables.add(StableClosureFreeVariable::from(zc::mv(variable.target),
                                                    zc::mv(ZC_ASSERT_NONNULL(references))));
    }
    sortCanonical(variables);
    auto admittedVariables =
        StableBindingSequenceBuilder<StableClosureFreeVariable>::from(zc::mv(variables));
    if (admittedVariables == zc::none) { return zc::none; }
    auto fact = StableClosureFreeVariableFact::from(owner.clone(), zc::mv(closure.closure),
                                                    zc::mv(ZC_ASSERT_NONNULL(admittedVariables)));
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(facts);
  auto admitted = StableBindingSequenceBuilder<StableClosureFreeVariableFact>::from(zc::mv(facts));
  if (admitted == zc::none) { return zc::none; }
  return OwnerBodyFreeVariableProjection(
      zc::heap<owner_body_query_detail::OwnerBodyFreeVariableProjectionData>(
          owner_body_query_detail::OwnerBodyFreeVariableProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(admitted))}));
}

bool OwnerBodyFreeVariableProjection::verify(
    const StableOwnerBodyQueryKey& owner, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const CanonicalSequence<StableClosureFact>& closures,
    const CanonicalSequence<StableResolutionFact>& resolutions,
    const CanonicalSequence<StableClosureFreeVariableFact>& freeVariables) {
  zc::Vector<PendingClosureFreeVariables> pending(closures.values().size());
  for (size_t closureIndex = closures.values().size(); closureIndex != 0; --closureIndex) {
    const auto& closure = closures.values()[closureIndex - 1];
    if (closure.owner() != owner) { return false; }
    pending.add(
        PendingClosureFreeVariables{closure.closure().clone(), zc::Vector<PendingFreeVariable>()});
  }
  for (size_t resolutionIndex = resolutions.values().size(); resolutionIndex != 0;
       --resolutionIndex) {
    const auto& resolution = resolutions.values()[resolutionIndex - 1];
    if (resolution.owner() != owner || resolution.nameSpace() != Namespace::Value ||
        resolution.origin() != BindingOrigin::LocalDeclaration ||
        resolution.binding() != resolution.canonicalTarget()) {
      continue;
    }
    bool capturable = false;
    auto targetScope =
        verifierCapturableTargetScope(owner, skeleton, bindings, resolution.binding(), capturable);
    if (!capturable) { continue; }
    if (targetScope == zc::none) { return false; }
    for (size_t closureIndex = closures.values().size(); closureIndex != 0; --closureIndex) {
      const auto& closure = closures.values()[closureIndex - 1];
      if (!isStrictAncestorPath(closure.closure().path(), resolution.usePath()) ||
          verifierScopeIsWithin(ZC_ASSERT_NONNULL(targetScope), closure.scope(), skeleton,
                                scopes)) {
        continue;
      }
      if (!appendVerifierFreeVariable(pending, closure.closure(), resolution.binding(),
                                      resolution.usePath())) {
        return false;
      }
    }
  }
  zc::Vector<StableClosureFreeVariableFact> expected(pending.size());
  for (size_t closureIndex = pending.size(); closureIndex != 0; --closureIndex) {
    auto& closure = pending[closureIndex - 1];
    zc::Vector<StableClosureFreeVariable> variables(closure.variables.size());
    for (size_t variableIndex = closure.variables.size(); variableIndex != 0; --variableIndex) {
      auto& variable = closure.variables[variableIndex - 1];
      sortCanonical(variable.referencePaths);
      auto references = StableBindingSequenceBuilder<LocalSyntaxPath>::fromNonEmpty(
          zc::mv(variable.referencePaths));
      if (references == zc::none) { return false; }
      variables.add(StableClosureFreeVariable::from(zc::mv(variable.target),
                                                    zc::mv(ZC_ASSERT_NONNULL(references))));
    }
    sortCanonical(variables);
    auto admittedVariables =
        StableBindingSequenceBuilder<StableClosureFreeVariable>::from(zc::mv(variables));
    if (admittedVariables == zc::none) { return false; }
    auto fact = StableClosureFreeVariableFact::from(owner.clone(), zc::mv(closure.closure),
                                                    zc::mv(ZC_ASSERT_NONNULL(admittedVariables)));
    if (fact == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(expected);
  auto admitted =
      StableBindingSequenceBuilder<StableClosureFreeVariableFact>::from(zc::mv(expected));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == freeVariables;
}

const CanonicalSequence<StableClosureFreeVariableFact>&
OwnerBodyFreeVariableProjection::freeVariables() const noexcept {
  return impl->freeVariables;
}

OwnerBodyExplicitCaptureProjection::OwnerBodyExplicitCaptureProjection(
    zc::Own<owner_body_query_detail::OwnerBodyExplicitCaptureProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyExplicitCaptureProjection::~OwnerBodyExplicitCaptureProjection() noexcept(false) = default;
OwnerBodyExplicitCaptureProjection::OwnerBodyExplicitCaptureProjection(
    OwnerBodyExplicitCaptureProjection&&) noexcept = default;
OwnerBodyExplicitCaptureProjection& OwnerBodyExplicitCaptureProjection::operator=(
    OwnerBodyExplicitCaptureProjection&&) noexcept = default;

zc::Maybe<OwnerBodyExplicitCaptureProjection> OwnerBodyExplicitCaptureProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const CanonicalSequence<StableClosureFact>& closures) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<StableExplicitClosureCaptureFact> rows;
  for (const auto& entry : entries) {
    if (entry.syntaxKind != ast::SyntaxKind::FunctionExpression) { continue; }
    auto captureField = syntax.nodes()[entry.nodeIndex].childField(2);
    if (captureField == zc::none) { return zc::none; }
    if (!ZC_ASSERT_NONNULL(captureField).present) { continue; }
    if (ZC_ASSERT_NONNULL(captureField).childCount != 1) { return zc::none; }
    auto capturePath =
        providerChildPath(entry.path, ZC_ASSERT_NONNULL(captureField).firstChildOrdinal);
    auto captureIndex = capturePath == zc::none
                            ? zc::Maybe<size_t>()
                            : entryAtPath(entries, ZC_ASSERT_NONNULL(capturePath));
    if (captureIndex == zc::none ||
        entries[ZC_ASSERT_NONNULL(captureIndex)].syntaxKind != ast::SyntaxKind::CaptureList)
      return zc::none;
    auto closure = AnonymousOwnerLocalKey::from(owner.owner().clone(), entry.path.clone(),
                                                AnonymousOwnerLocalRole::FunctionExpression);
    auto closureScope = providerNodeScope(entry.path, nodeScopes);
    auto enclosingScope = closureScope == zc::none
                              ? zc::Maybe<StableScopeOwnerKey>()
                              : scopeParent(ZC_ASSERT_NONNULL(closureScope), skeleton, scopes);
    auto items = syntax.nodes()[entries[ZC_ASSERT_NONNULL(captureIndex)].nodeIndex].childField(1);
    if (closure == zc::none || enclosingScope == zc::none || items == zc::none) return zc::none;
    zc::Vector<StableExplicitCaptureBindingFact> captures;
    for (uint32_t ordinal = 0; ordinal < ZC_ASSERT_NONNULL(items).childCount; ++ordinal) {
      auto itemPath = providerChildPath(ZC_ASSERT_NONNULL(capturePath),
                                        ZC_ASSERT_NONNULL(items).firstChildOrdinal + ordinal);
      auto itemIndex = itemPath == zc::none ? zc::Maybe<size_t>()
                                            : entryAtPath(entries, ZC_ASSERT_NONNULL(itemPath));
      if (itemIndex == zc::none ||
          entries[ZC_ASSERT_NONNULL(itemIndex)].syntaxKind != ast::SyntaxKind::CaptureItem)
        return zc::none;
      const auto& item = syntax.nodes()[entries[ZC_ASSERT_NONNULL(itemIndex)].nodeIndex];
      auto name = item.identifierField(1);
      auto mode = explicitCaptureMode(item);
      if (name == zc::none || mode == zc::none) return zc::none;
      zc::Maybe<StableBindingTargetKey> target;
      if (ZC_ASSERT_NONNULL(mode) == StableExplicitCaptureMode::This) {
        auto receiver = providerReceiver(owner, skeleton);
        target =
            receiver == zc::none
                ? zc::Maybe<StableBindingTargetKey>()
                : StableBindingTargetKey::callableParameter(zc::mv(ZC_ASSERT_NONNULL(receiver)));
      } else {
        auto candidates = lexicalCandidates(
            owner, ZC_ASSERT_NONNULL(enclosingScope), ZC_ASSERT_NONNULL(name), Namespace::Value,
            entries, ZC_ASSERT_NONNULL(itemIndex), skeleton, scopes, bindings);
        if (candidates == zc::none) { return zc::none; }
        if (ZC_ASSERT_NONNULL(candidates).values.empty()) {
          // A capture item that names nothing in the enclosing scope is a source
          // error. The lookup projection owns the failure rail for a capture
          // item's name, so skip here and let it publish ZOM3001; failing the
          // whole owner body turned an undeclared capture into an incident.
          continue;
        }
        if (ZC_ASSERT_NONNULL(candidates).values.size() != 1) { return zc::none; }
        target = ZC_ASSERT_NONNULL(candidates).values[0].binding.clone();
      }
      if (target == zc::none) {
        // `use [this]` in an owner with no receiver captures nothing; the
        // lookup projection records it on the same failure rail.
        continue;
      }
      auto capture = StableExplicitCaptureBindingFact::from(ZC_ASSERT_NONNULL(itemPath).clone(),
                                                            zc::mv(ZC_ASSERT_NONNULL(target)),
                                                            ZC_ASSERT_NONNULL(mode));
      if (capture == zc::none) return zc::none;
      captures.add(zc::mv(ZC_ASSERT_NONNULL(capture)));
    }
    sortCanonical(captures);
    auto admitted =
        StableBindingSequenceBuilder<StableExplicitCaptureBindingFact>::from(zc::mv(captures));
    if (admitted == zc::none) return zc::none;
    auto row = StableExplicitClosureCaptureFact::from(
        owner.clone(), ZC_ASSERT_NONNULL(closure).clone(), ZC_ASSERT_NONNULL(capturePath).clone(),
        zc::mv(ZC_ASSERT_NONNULL(admitted)));
    if (row == zc::none) return zc::none;
    rows.add(zc::mv(ZC_ASSERT_NONNULL(row)));
  }
  sortCanonical(rows);
  auto admitted =
      StableBindingSequenceBuilder<StableExplicitClosureCaptureFact>::from(zc::mv(rows));
  if (admitted == zc::none) return zc::none;
  return OwnerBodyExplicitCaptureProjection(
      zc::heap<owner_body_query_detail::OwnerBodyExplicitCaptureProjectionData>(
          owner_body_query_detail::OwnerBodyExplicitCaptureProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(admitted))}));
}

bool OwnerBodyExplicitCaptureProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const CanonicalSequence<StableClosureFact>& closures,
    const CanonicalSequence<StableExplicitClosureCaptureFact>& captures) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return false; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  size_t expectedRows = 0;
  for (size_t entryIndex = entries.size(); entryIndex != 0; --entryIndex) {
    const auto& entry = entries[entryIndex - 1];
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::FunctionExpression) {
      continue;
    }
    const auto& function = syntax.nodes()[entry.nodeIndex];
    auto captureField = function.childField(2);
    if (captureField == zc::none) { return false; }
    if (!ZC_ASSERT_NONNULL(captureField).present) { continue; }
    if (ZC_ASSERT_NONNULL(captureField).childCount != 1) { return false; }
    auto captureListPath =
        verifierChildPath(entry.path, ZC_ASSERT_NONNULL(captureField).firstChildOrdinal);
    auto captureListIndex = captureListPath == zc::none
                                ? zc::Maybe<size_t>()
                                : entryAtPath(entries, ZC_ASSERT_NONNULL(captureListPath));
    auto captureClosure = AnonymousOwnerLocalKey::from(owner.owner().clone(), entry.path.clone(),
                                                       AnonymousOwnerLocalRole::FunctionExpression);
    auto closureKey = AnonymousOwnerLocalKey::from(owner.owner().clone(), entry.path.clone(),
                                                   AnonymousOwnerLocalRole::Closure);
    auto closureScope = verifierNodeScope(entry.path, nodeScopes);
    auto enclosingScope =
        closureScope == zc::none
            ? zc::Maybe<StableScopeOwnerKey>()
            : verifierScopeParent(ZC_ASSERT_NONNULL(closureScope), skeleton, scopes);
    if (captureListIndex == zc::none ||
        entries[ZC_ASSERT_NONNULL(captureListIndex)].syntaxKind != ast::SyntaxKind::CaptureList ||
        captureClosure == zc::none || closureKey == zc::none || closureScope == zc::none ||
        enclosingScope == zc::none) {
      return false;
    }
    size_t closureMatches = 0;
    for (size_t index = closures.values().size(); index != 0; --index) {
      const auto& candidate = closures.values()[index - 1];
      if (candidate.owner() == owner && candidate.closure() == ZC_ASSERT_NONNULL(closureKey) &&
          candidate.scope() == ZC_ASSERT_NONNULL(closureScope)) {
        ++closureMatches;
      }
    }
    if (closureMatches != 1) { return false; }
    zc::Maybe<size_t> rowIndex;
    for (size_t index = captures.values().size(); index != 0; --index) {
      const auto& candidate = captures.values()[index - 1];
      if (candidate.closure() != ZC_ASSERT_NONNULL(captureClosure)) { continue; }
      if (rowIndex != zc::none) { return false; }
      rowIndex = index - 1;
    }
    if (rowIndex == zc::none) { return false; }
    const auto& row = captures.values()[ZC_ASSERT_NONNULL(rowIndex)];
    if (row.owner() != owner || row.captureListPath() != ZC_ASSERT_NONNULL(captureListPath)) {
      return false;
    }
    auto items =
        syntax.nodes()[entries[ZC_ASSERT_NONNULL(captureListIndex)].nodeIndex].childField(1);
    if (items == zc::none) { return false; }
    size_t resolvedItems = 0;
    for (uint32_t ordinal = 0; ordinal < ZC_ASSERT_NONNULL(items).childCount; ++ordinal) {
      auto itemPath = verifierChildPath(ZC_ASSERT_NONNULL(captureListPath),
                                        ZC_ASSERT_NONNULL(items).firstChildOrdinal + ordinal);
      if (itemPath == zc::none) { return false; }
      zc::Maybe<size_t> captureIndex;
      for (size_t index = row.captures().values().size(); index != 0; --index) {
        if (row.captures().values()[index - 1].itemPath() != ZC_ASSERT_NONNULL(itemPath)) {
          continue;
        }
        if (captureIndex != zc::none) { return false; }
        captureIndex = index - 1;
      }
      auto itemIndex = entryAtPath(entries, ZC_ASSERT_NONNULL(itemPath));
      if (itemIndex == zc::none ||
          entries[ZC_ASSERT_NONNULL(itemIndex)].syntaxKind != ast::SyntaxKind::CaptureItem) {
        return false;
      }
      const auto& item = syntax.nodes()[entries[ZC_ASSERT_NONNULL(itemIndex)].nodeIndex];
      auto name = item.identifierField(1);
      auto mode = explicitCaptureMode(item);
      if (name == zc::none || mode == zc::none) { return false; }
      if (captureIndex == zc::none) {
        // Mirror the producer: an item that resolved to no binding is absent
        // from the row. The lookup projection owns the failure rail for it.
        continue;
      }
      ++resolvedItems;
      const auto& capture = row.captures().values()[ZC_ASSERT_NONNULL(captureIndex)];
      if (ZC_ASSERT_NONNULL(mode) != capture.mode()) { return false; }
      zc::Maybe<StableBindingTargetKey> target;
      if (ZC_ASSERT_NONNULL(mode) == StableExplicitCaptureMode::This) {
        auto receiver = verifierReceiver(owner, skeleton);
        target =
            receiver == zc::none
                ? zc::Maybe<StableBindingTargetKey>()
                : StableBindingTargetKey::callableParameter(zc::mv(ZC_ASSERT_NONNULL(receiver)));
      } else {
        auto candidates = verifierLexicalCandidates(
            owner, ZC_ASSERT_NONNULL(enclosingScope), ZC_ASSERT_NONNULL(name), Namespace::Value,
            entries, ZC_ASSERT_NONNULL(itemIndex), skeleton, scopes, bindings);
        if (candidates == zc::none || ZC_ASSERT_NONNULL(candidates).values.size() != 1) {
          return false;
        }
        target = ZC_ASSERT_NONNULL(candidates).values[0].binding.clone();
      }
      if (target == zc::none || ZC_ASSERT_NONNULL(target) != capture.target()) { return false; }
    }
    if (row.captures().values().size() != resolvedItems) { return false; }
    ++expectedRows;
  }
  return expectedRows == captures.values().size();
}

const CanonicalSequence<StableExplicitClosureCaptureFact>&
OwnerBodyExplicitCaptureProjection::captures() const noexcept {
  return impl->captures;
}

OwnerBodyLabelProjection::OwnerBodyLabelProjection(
    zc::Own<owner_body_query_detail::OwnerBodyLabelProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyLabelProjection::~OwnerBodyLabelProjection() noexcept(false) = default;
OwnerBodyLabelProjection::OwnerBodyLabelProjection(OwnerBodyLabelProjection&&) noexcept = default;
OwnerBodyLabelProjection& OwnerBodyLabelProjection::operator=(OwnerBodyLabelProjection&&) noexcept =
    default;

zc::Maybe<OwnerBodyLabelProjection> OwnerBodyLabelProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<StableLabelFact> facts;
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::LabeledStatement) {
      continue;
    }
    const auto& node = syntax.nodes()[entry.nodeIndex];
    auto name = node.identifierField(0);
    auto child = node.childField(1);
    if (name == zc::none || child == zc::none || !ZC_ASSERT_NONNULL(child).present ||
        ZC_ASSERT_NONNULL(child).childCount != 1) {
      return zc::none;
    }
    auto statementPath = providerChildPath(entry.path, ZC_ASSERT_NONNULL(child).firstChildOrdinal);
    if (statementPath == zc::none) { return zc::none; }
    // A label chain (`outer: inner: while ...`) nests LabeledStatement nodes, so
    // the immediate child of an outer label is the inner label, not the loop.
    // Every label in the chain targets the same terminal statement, so walk past
    // the nested labels before asking what kind of statement is labelled.
    while (true) {
      auto nested = providerEntryAtPath(entries, ZC_ASSERT_NONNULL(statementPath));
      if (nested == zc::none) { return zc::none; }
      if (ZC_ASSERT_NONNULL(nested).syntaxKind != ast::SyntaxKind::LabeledStatement) { break; }
      auto innerChild = syntax.nodes()[ZC_ASSERT_NONNULL(nested).nodeIndex].childField(1);
      if (innerChild == zc::none || !ZC_ASSERT_NONNULL(innerChild).present ||
          ZC_ASSERT_NONNULL(innerChild).childCount != 1) {
        return zc::none;
      }
      auto innerPath = providerChildPath(ZC_ASSERT_NONNULL(nested).path,
                                         ZC_ASSERT_NONNULL(innerChild).firstChildOrdinal);
      if (innerPath == zc::none) { return zc::none; }
      statementPath = zc::mv(innerPath);
    }
    auto statement = providerEntryAtPath(entries, ZC_ASSERT_NONNULL(statementPath));
    auto scope = providerNodeScope(ZC_ASSERT_NONNULL(statementPath), nodeScopes);
    if (statement == zc::none || scope == zc::none) { return zc::none; }
    auto target = labelTargetForSyntaxKind(ZC_ASSERT_NONNULL(statement).syntaxKind,
                                           zc::mv(ZC_ASSERT_NONNULL(scope)));
    if (target == zc::none) { return zc::none; }
    auto key = StableLabelKey::from(owner.clone(), entry.path.clone());
    auto fact = StableLabelFact::from(zc::mv(key), zc::mv(ZC_ASSERT_NONNULL(name)),
                                      zc::mv(ZC_ASSERT_NONNULL(statementPath)),
                                      zc::mv(ZC_ASSERT_NONNULL(target)));
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(facts);
  auto labels = StableBindingSequenceBuilder<StableLabelFact>::from(zc::mv(facts));
  if (labels == zc::none) { return zc::none; }
  return OwnerBodyLabelProjection(zc::heap<owner_body_query_detail::OwnerBodyLabelProjectionData>(
      owner_body_query_detail::OwnerBodyLabelProjectionData{zc::mv(ZC_ASSERT_NONNULL(labels))}));
}

bool OwnerBodyLabelProjection::verify(const StableOwnerBodyQueryKey& owner,
                                      const ModuleBodySyntax& syntax,
                                      const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
                                      const CanonicalSequence<StableLabelFact>& labels) {
  zc::Vector<VerifierLabelNode> entries;
  zc::Vector<VerifierClosurePendingNode> pending;
  uint32_t rootIndex = 0;
  for (size_t nodeIndex = 0; nodeIndex < syntax.nodes().size(); ++nodeIndex) {
    while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
      pending.removeLast();
    }
    const auto& node = syntax.nodes()[nodeIndex];
    zc::Maybe<LocalSyntaxPath> path;
    if (pending.empty()) {
      if (rootIndex == syntax.rootCount()) { return false; }
      path = verifierRootPath(rootIndex++);
    } else {
      auto& parent = pending.back();
      path = verifierChildPath(parent.path, parent.nextChild++);
    }
    const auto syntaxKind = node.syntaxKind();
    if (path == zc::none ||
        (node.kind() != DetachedModuleBodyNodeKind::Syntax && node.childCount()) ||
        (node.kind() == DetachedModuleBodyNodeKind::Syntax) != (syntaxKind != zc::none)) {
      return false;
    }
    if (node.kind() != DetachedModuleBodyNodeKind::Syntax) { continue; }
    entries.add(VerifierLabelNode{ZC_ASSERT_NONNULL(path).clone(), static_cast<uint32_t>(nodeIndex),
                                  ZC_ASSERT_NONNULL(syntaxKind)});
    if (node.childCount() != 0) {
      pending.add(
          VerifierClosurePendingNode{zc::mv(ZC_ASSERT_NONNULL(path)), node.childCount(), 0});
    }
  }
  while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
    pending.removeLast();
  }
  if (!pending.empty() || rootIndex != syntax.rootCount()) { return false; }

  zc::Vector<StableLabelFact> expected;
  for (const auto& entry : entries) {
    if (entry.syntaxKind != ast::SyntaxKind::LabeledStatement) { continue; }
    const auto& node = syntax.nodes()[entry.nodeIndex];
    auto name = node.identifierField(0);
    auto child = node.childField(1);
    if (name == zc::none || child == zc::none || !ZC_ASSERT_NONNULL(child).present ||
        ZC_ASSERT_NONNULL(child).childCount != 1) {
      return false;
    }
    auto statementPath = verifierChildPath(entry.path, ZC_ASSERT_NONNULL(child).firstChildOrdinal);
    if (statementPath == zc::none) { return false; }
    // Mirror the producer: walk past nested labels to the terminal statement the
    // whole chain targets.
    while (true) {
      auto nested = verifierEntryAtPath(entries.asPtr(), ZC_ASSERT_NONNULL(statementPath));
      if (nested == zc::none) { return false; }
      if (ZC_ASSERT_NONNULL(nested).syntaxKind != ast::SyntaxKind::LabeledStatement) { break; }
      auto innerChild = syntax.nodes()[ZC_ASSERT_NONNULL(nested).nodeIndex].childField(1);
      if (innerChild == zc::none || !ZC_ASSERT_NONNULL(innerChild).present ||
          ZC_ASSERT_NONNULL(innerChild).childCount != 1) {
        return false;
      }
      auto innerPath = verifierChildPath(ZC_ASSERT_NONNULL(nested).path,
                                         ZC_ASSERT_NONNULL(innerChild).firstChildOrdinal);
      if (innerPath == zc::none) { return false; }
      statementPath = zc::mv(innerPath);
    }
    auto statement = verifierEntryAtPath(entries.asPtr(), ZC_ASSERT_NONNULL(statementPath));
    auto scope = verifierNodeScope(ZC_ASSERT_NONNULL(statementPath), nodeScopes);
    if (statement == zc::none || scope == zc::none) { return false; }
    auto target = labelTargetForSyntaxKind(ZC_ASSERT_NONNULL(statement).syntaxKind,
                                           zc::mv(ZC_ASSERT_NONNULL(scope)));
    if (target == zc::none) { return false; }
    auto key = StableLabelKey::from(owner.clone(), entry.path.clone());
    auto fact = StableLabelFact::from(zc::mv(key), zc::mv(ZC_ASSERT_NONNULL(name)),
                                      zc::mv(ZC_ASSERT_NONNULL(statementPath)),
                                      zc::mv(ZC_ASSERT_NONNULL(target)));
    if (fact == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(expected);
  auto admitted = StableBindingSequenceBuilder<StableLabelFact>::from(zc::mv(expected));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == labels;
}

const CanonicalSequence<StableLabelFact>& OwnerBodyLabelProjection::labels() const noexcept {
  return impl->labels;
}

OwnerBodyControlProjection::OwnerBodyControlProjection(
    zc::Own<owner_body_query_detail::OwnerBodyControlProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyControlProjection::~OwnerBodyControlProjection() noexcept(false) = default;
OwnerBodyControlProjection::OwnerBodyControlProjection(OwnerBodyControlProjection&&) noexcept =
    default;
OwnerBodyControlProjection& OwnerBodyControlProjection::operator=(
    OwnerBodyControlProjection&&) noexcept = default;

zc::Maybe<OwnerBodyControlProjection> OwnerBodyControlProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableLabelFact>& labels) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none ||
      !OwnerBodyLabelProjection::verify(owner, syntax, nodeScopes, labels)) {
    return zc::none;
  }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<StableControlTransferFact> facts;
  zc::Vector<StableFailedControlTransferFact> failedFacts;
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        (entry.syntaxKind != ast::SyntaxKind::BreakStmt &&
         entry.syntaxKind != ast::SyntaxKind::ContinueStatement)) {
      continue;
    }
    const auto kind = entry.syntaxKind == ast::SyntaxKind::BreakStmt
                          ? ControlTransferKind::Break
                          : ControlTransferKind::Continue;
    auto labelName = syntax.nodes()[entry.nodeIndex].identifierField(0);
    zc::Maybe<StableControlTarget> target;
    if (labelName != zc::none) {
      target = explicitControlTarget(ZC_ASSERT_NONNULL(labelName), entry.path, kind, labels);
      if (target == zc::none) {
        auto reason =
            explicitControlTargetFailure(ZC_ASSERT_NONNULL(labelName), entry.path, kind, labels);
        if (reason == zc::none) { return zc::none; }
        auto failed = StableFailedControlTransferFact::from(owner.clone(), entry.path.clone(), kind,
                                                            ZC_ASSERT_NONNULL(reason));
        if (failed == zc::none) { return zc::none; }
        failedFacts.add(zc::mv(ZC_ASSERT_NONNULL(failed)));
        continue;
      }
    } else {
      uint32_t ancestorIndex = entry.parentIndex;
      while (ancestorIndex != kNoParent) {
        if (ancestorIndex >= entries.size()) { return zc::none; }
        const auto& ancestor = entries[ancestorIndex];
        if (isLoopSyntaxKind(ancestor.syntaxKind)) {
          auto scope = providerNodeScope(ancestor.path, nodeScopes);
          if (scope == zc::none) { return zc::none; }
          target = StableControlTarget::loop(zc::mv(ZC_ASSERT_NONNULL(scope)));
          break;
        }
        if (kind == ControlTransferKind::Break &&
            ancestor.syntaxKind == ast::SyntaxKind::MatchStmt) {
          auto scope = providerNodeScope(ancestor.path, nodeScopes);
          if (scope == zc::none) { return zc::none; }
          target = StableControlTarget::match(zc::mv(ZC_ASSERT_NONNULL(scope)));
          break;
        }
        ancestorIndex = ancestor.parentIndex;
      }
      if (target == zc::none) {
        const auto reason = kind == ControlTransferKind::Break
                                ? StableFailedControlTransferReason::BreakTargetNotFound
                                : StableFailedControlTransferReason::ContinueTargetNotFound;
        auto failed =
            StableFailedControlTransferFact::from(owner.clone(), entry.path.clone(), kind, reason);
        if (failed == zc::none) { return zc::none; }
        failedFacts.add(zc::mv(ZC_ASSERT_NONNULL(failed)));
        continue;
      }
    }
    auto fact = StableControlTransferFact::from(owner.clone(), entry.path.clone(), kind,
                                                zc::mv(ZC_ASSERT_NONNULL(target)));
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(facts);
  sortCanonical(failedFacts);
  auto transfers = StableBindingSequenceBuilder<StableControlTransferFact>::from(zc::mv(facts));
  auto failedTransfers =
      StableBindingSequenceBuilder<StableFailedControlTransferFact>::from(zc::mv(failedFacts));
  if (transfers == zc::none || failedTransfers == zc::none) { return zc::none; }
  return OwnerBodyControlProjection(
      zc::heap<owner_body_query_detail::OwnerBodyControlProjectionData>(
          owner_body_query_detail::OwnerBodyControlProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(transfers)), zc::mv(ZC_ASSERT_NONNULL(failedTransfers))}));
}

bool OwnerBodyControlProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableLabelFact>& labels,
    const CanonicalSequence<StableControlTransferFact>& transfers,
    const CanonicalSequence<StableFailedControlTransferFact>& failedTransfers) {
  if (!OwnerBodyLabelProjection::verify(owner, syntax, nodeScopes, labels)) { return false; }
  zc::Vector<VerifierControlNode> entries;
  zc::Vector<VerifierControlPendingNode> pending;
  uint32_t rootIndex = 0;
  for (size_t nodeIndex = 0; nodeIndex < syntax.nodes().size(); ++nodeIndex) {
    while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
      pending.removeLast();
    }
    const auto& node = syntax.nodes()[nodeIndex];
    zc::Maybe<LocalSyntaxPath> path;
    uint32_t parentIndex = kNoParent;
    if (pending.empty()) {
      if (rootIndex == syntax.rootCount()) { return false; }
      path = verifierRootPath(rootIndex++);
    } else {
      auto& parent = pending.back();
      path = verifierChildPath(parent.path, parent.nextChild++);
      parentIndex = parent.nodeIndex;
    }
    const auto syntaxKind = node.syntaxKind();
    if (path == zc::none ||
        (node.kind() != DetachedModuleBodyNodeKind::Syntax && node.childCount()) ||
        (node.kind() == DetachedModuleBodyNodeKind::Syntax) != (syntaxKind != zc::none)) {
      return false;
    }
    if (node.kind() != DetachedModuleBodyNodeKind::Syntax) { continue; }
    entries.add(VerifierControlNode{ZC_ASSERT_NONNULL(path).clone(),
                                    static_cast<uint32_t>(nodeIndex), parentIndex,
                                    ZC_ASSERT_NONNULL(syntaxKind)});
    if (node.childCount() != 0) {
      pending.add(VerifierControlPendingNode{zc::mv(ZC_ASSERT_NONNULL(path)),
                                             static_cast<uint32_t>(entries.size() - 1),
                                             node.childCount(), 0});
    }
  }
  while (!pending.empty() && pending.back().nextChild == pending.back().childCount) {
    pending.removeLast();
  }
  if (!pending.empty() || rootIndex != syntax.rootCount()) { return false; }

  zc::Vector<StableControlTransferFact> expected;
  zc::Vector<StableFailedControlTransferFact> expectedFailed;
  for (const auto& entry : entries) {
    if (entry.syntaxKind != ast::SyntaxKind::BreakStmt &&
        entry.syntaxKind != ast::SyntaxKind::ContinueStatement) {
      continue;
    }
    const auto kind = entry.syntaxKind == ast::SyntaxKind::BreakStmt
                          ? ControlTransferKind::Break
                          : ControlTransferKind::Continue;
    auto labelName = syntax.nodes()[entry.nodeIndex].identifierField(0);
    zc::Maybe<StableControlTarget> target;
    if (labelName != zc::none) {
      target = explicitControlTarget(ZC_ASSERT_NONNULL(labelName), entry.path, kind, labels);
      if (target == zc::none) {
        auto reason =
            explicitControlTargetFailure(ZC_ASSERT_NONNULL(labelName), entry.path, kind, labels);
        if (reason == zc::none) { return false; }
        auto failed = StableFailedControlTransferFact::from(owner.clone(), entry.path.clone(), kind,
                                                            ZC_ASSERT_NONNULL(reason));
        if (failed == zc::none) { return false; }
        expectedFailed.add(zc::mv(ZC_ASSERT_NONNULL(failed)));
        continue;
      }
    } else {
      uint32_t ancestorIndex = entry.parentIndex;
      while (ancestorIndex != kNoParent) {
        if (ancestorIndex >= entries.size()) { return false; }
        const auto& ancestor = entries[ancestorIndex];
        if (isLoopSyntaxKind(ancestor.syntaxKind)) {
          auto scope = verifierNodeScope(ancestor.path, nodeScopes);
          if (scope == zc::none) { return false; }
          target = StableControlTarget::loop(zc::mv(ZC_ASSERT_NONNULL(scope)));
          break;
        }
        if (kind == ControlTransferKind::Break &&
            ancestor.syntaxKind == ast::SyntaxKind::MatchStmt) {
          auto scope = verifierNodeScope(ancestor.path, nodeScopes);
          if (scope == zc::none) { return false; }
          target = StableControlTarget::match(zc::mv(ZC_ASSERT_NONNULL(scope)));
          break;
        }
        ancestorIndex = ancestor.parentIndex;
      }
      if (target == zc::none) {
        const auto reason = kind == ControlTransferKind::Break
                                ? StableFailedControlTransferReason::BreakTargetNotFound
                                : StableFailedControlTransferReason::ContinueTargetNotFound;
        auto failed =
            StableFailedControlTransferFact::from(owner.clone(), entry.path.clone(), kind, reason);
        if (failed == zc::none) { return false; }
        expectedFailed.add(zc::mv(ZC_ASSERT_NONNULL(failed)));
        continue;
      }
    }
    auto fact = StableControlTransferFact::from(owner.clone(), entry.path.clone(), kind,
                                                zc::mv(ZC_ASSERT_NONNULL(target)));
    if (fact == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(expected);
  sortCanonical(expectedFailed);
  auto admitted = StableBindingSequenceBuilder<StableControlTransferFact>::from(zc::mv(expected));
  auto admittedFailed =
      StableBindingSequenceBuilder<StableFailedControlTransferFact>::from(zc::mv(expectedFailed));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == transfers &&
         admittedFailed != zc::none && ZC_ASSERT_NONNULL(admittedFailed) == failedTransfers;
}

const CanonicalSequence<StableControlTransferFact>& OwnerBodyControlProjection::transfers()
    const noexcept {
  return impl->transfers;
}

const CanonicalSequence<StableFailedControlTransferFact>&
OwnerBodyControlProjection::failedTransfers() const noexcept {
  return impl->failedTransfers;
}

}  // namespace zomlang::compiler::binder
