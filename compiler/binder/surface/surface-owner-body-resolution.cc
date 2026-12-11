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
#include "compiler/basic/sort.h"
#include "compiler/binder/stable/stable-binding-facts.h"
#include "compiler/binder/surface/surface-owner-body-query-internal.h"
#include "compiler/binder/surface/surface-owner-body-query.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "zc/core/debug.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::binder {

namespace owner_body_query_detail {

struct OwnerBodyLookupProjectionData final {
  CanonicalSequence<StableResolutionFact> resolutions;
  CanonicalSequence<StableFailedLookupFact> failedLookups;
};

struct OwnerBodySelfTypeProjectionData final {
  CanonicalSequence<StableSelfTypeFact> selfTypes;
};

struct OwnerBodyReceiverProjectionData final {
  CanonicalSequence<StableThisBindingFact> bindings;
};

struct OwnerBodyDeferredMemberProjectionData final {
  CanonicalSequence<StableDeferredMemberFact> deferredMembers;
};

}  // namespace owner_body_query_detail

using owner_body_query_detail::appendProviderCaptureItemFailures;
using owner_body_query_detail::BindingIntroducer;
using owner_body_query_detail::entryAtPath;
using owner_body_query_detail::explicitCaptureMode;
using owner_body_query_detail::kNoParent;
using owner_body_query_detail::lexicalCandidates;
using owner_body_query_detail::LookupCandidate;
using owner_body_query_detail::LookupCandidates;
using owner_body_query_detail::providerChildPath;
using owner_body_query_detail::providerEntryAtPath;
using owner_body_query_detail::providerNodeScope;
using owner_body_query_detail::providerReceiver;
using owner_body_query_detail::sameModule;
using owner_body_query_detail::sortCanonical;
using owner_body_query_detail::verifierChildPath;
using owner_body_query_detail::verifierLexicalCandidates;
using owner_body_query_detail::verifierNodeScope;
using owner_body_query_detail::verifierReceiver;
using owner_body_query_detail::verifierScopeParent;

namespace {

/// \brief Attribute arguments are a closed declarative vocabulary, not lexical
/// expressions: identifiers inside an `#[...]` subtree must never enter value
/// or type name resolution. The resolution producer and its verifier both skip
/// any entry whose ancestor chain contains an Attribute node, so a built-in
/// attribute such as `#[zom::intrinsic(role = task_spawn)]` does not publish
/// ZOM3001 failed lookups for its keyword arguments.
bool isWithinAttributeSubtree(uint32_t index,
                              zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries) {
  uint32_t cursor = index;
  while (cursor != kNoParent) {
    if (cursor >= entries.size()) { return false; }
    const auto& ancestor = entries[cursor];
    if (ancestor.kind == DetachedModuleBodyNodeKind::Syntax &&
        ancestor.syntaxKind == ast::SyntaxKind::Attribute) {
      return true;
    }
    cursor = ancestor.parentIndex;
  }
  return false;
}

struct OwnerBodyLookupFacts final {
  CanonicalSequence<StableResolutionFact> resolutions;
  CanonicalSequence<StableFailedLookupFact> failedLookups;
};

zc::Maybe<MemberAccessKind> memberAccessKind(const DetachedModuleBodyNode& node) {
  if (node.kind() != DetachedModuleBodyNodeKind::Syntax ||
      node.syntaxKind() != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  identity::CanonicalDecoder decoder(node.canonicalPayload());
  auto fields = decoder.decodeSequenceSize(3);
  auto objectStorage = decoder.decodeUint8();
  auto objectOptional = decoder.decodeBool();
  auto objectPresent = decoder.decodeBool();
  auto propertyStorage = decoder.decodeUint8();
  auto propertyOptional = decoder.decodeBool();
  auto propertyPresent = decoder.decodeBool();
  auto property = propertyPresent == zc::none || !ZC_ASSERT_NONNULL(propertyPresent)
                      ? zc::Maybe<zc::Array<uint8_t>>()
                      : decoder.decodeByteString(64 * 1024);
  auto accessStorage = decoder.decodeUint8();
  auto accessOptional = decoder.decodeBool();
  auto access = decoder.decodeUint32();
  if (fields == zc::none || ZC_ASSERT_NONNULL(fields) != 3 || objectStorage == zc::none ||
      objectOptional == zc::none || objectPresent == zc::none || propertyStorage == zc::none ||
      propertyOptional == zc::none || propertyPresent == zc::none || property == zc::none ||
      accessStorage == zc::none || accessOptional == zc::none || access == zc::none ||
      ZC_ASSERT_NONNULL(objectStorage) !=
          static_cast<uint8_t>(ast::NodeSchemaFieldStorage::NodeId) + 1 ||
      ZC_ASSERT_NONNULL(objectOptional) || !ZC_ASSERT_NONNULL(objectPresent) ||
      ZC_ASSERT_NONNULL(propertyStorage) !=
          static_cast<uint8_t>(ast::NodeSchemaFieldStorage::IdentId) + 1 ||
      ZC_ASSERT_NONNULL(propertyOptional) ||
      ZC_ASSERT_NONNULL(accessStorage) !=
          static_cast<uint8_t>(ast::NodeSchemaFieldStorage::Enum) + 1 ||
      ZC_ASSERT_NONNULL(accessOptional) || !decoder.finished()) {
    return zc::none;
  }
  switch (ZC_ASSERT_NONNULL(access)) {
    case 0:
      return MemberAccessKind::Dot;
    case 1:
      return MemberAccessKind::Optional;
    case 2:
      return MemberAccessKind::Qualified;
    default:
      return zc::none;
  }
}

// A qualified member access such as `Color::Red` names a type as its base. The
// base identifier is resolved in the type namespace rather than the value
// namespace so the enum definition resolves and the deferred member projection
// can record the variant access.
bool isQualifiedMemberBase(const OwnerBodySyntaxPathEntry& entry,
                           zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
                           const ModuleBodySyntax& syntax) {
  if (entry.syntaxKind != ast::SyntaxKind::IdentExpr || entry.parentIndex == kNoParent ||
      entry.parentIndex >= entries.size()) {
    return false;
  }
  const auto& parent = entries[entry.parentIndex];
  if (parent.syntaxKind != ast::SyntaxKind::MemberExpression) { return false; }
  // The object field is the first (and only NodeId) child of a MemberExpression.
  const auto components = entry.path.components();
  if (components.size() == 0 || components[components.size() - 1] != 0) { return false; }
  auto access = memberAccessKind(syntax.nodes()[parent.nodeIndex]);
  return access != zc::none && ZC_ASSERT_NONNULL(access) == MemberAccessKind::Qualified;
}

BindingIntroducer introducerForActivation(DefinitionActivation activation) noexcept {
  if (activation == DefinitionActivation::MatchPattern) { return BindingIntroducer::MatchArm; }
  if (activation == DefinitionActivation::LoopPattern) { return BindingIntroducer::ForIn; }
  if (activation == DefinitionActivation::ParameterList) {
    return BindingIntroducer::ClosureParameter;
  }
  return BindingIntroducer::VariableDeclarator;
}

bool pathHasPrefix(const LocalSyntaxPath& path, const LocalSyntaxPath& prefix) {
  if (prefix.components().size() > path.components().size()) { return false; }
  for (size_t index = 0; index < prefix.components().size(); ++index) {
    if (path.components()[index] != prefix.components()[index]) { return false; }
  }
  return true;
}

zc::Maybe<size_t> bindingActivationEnd(zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
                                       const LocalSyntaxPath& bindingPath,
                                       BindingIntroducer introducer) {
  auto binding = entryAtPath(entries, bindingPath);
  if (binding == zc::none) { return zc::none; }
  size_t current = ZC_ASSERT_NONNULL(binding);
  if (introducer == BindingIntroducer::ClosureParameter) {
    // A closure parameter is in scope for the whole closure body, so it
    // activates at the closure node itself: every use inside that subtree has
    // useIndex >= the closure entry's own index.
    while (entries[current].parentIndex != kNoParent) {
      current = entries[current].parentIndex;
      if (current >= entries.size()) { return zc::none; }
      if (entries[current].syntaxKind == ast::SyntaxKind::FunctionExpression ||
          entries[current].syntaxKind == ast::SyntaxKind::LambdaExpression) {
        return current + 1;
      }
    }
    return zc::none;
  }
  if (introducer == BindingIntroducer::ForIn) {
    // Collection expressions are evaluated in the enclosing lexical scope.
    // The third direct child of the loop is its body, after pattern and collection.
    while (entries[current].parentIndex != kNoParent) {
      current = entries[current].parentIndex;
      if (current >= entries.size()) return zc::none;
      if (entries[current].syntaxKind != ast::SyntaxKind::ForInStatement) continue;
      size_t child = 0;
      for (size_t index = current + 1;
           index < entries.size() && pathHasPrefix(entries[index].path, entries[current].path);
           ++index) {
        if (entries[index].parentIndex == current && ++child == 3) return index;
      }
      return zc::none;
    }
    return zc::none;
  }
  if (introducer != BindingIntroducer::MatchArm) {
    while (entries[current].parentIndex != kNoParent) {
      current = entries[current].parentIndex;
      if (current >= entries.size()) return zc::none;
      if (entries[current].syntaxKind == ast::SyntaxKind::VariableDeclarator) break;
    }
    if (entries[current].syntaxKind != ast::SyntaxKind::VariableDeclarator) return zc::none;
  }
  size_t end = current + 1;
  while (end < entries.size() && pathHasPrefix(entries[end].path, entries[current].path)) { ++end; }
  return end;
}

bool appendLocalCandidates(const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& scope,
                           const identity::DeclaredDefinitionName& name,
                           zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, size_t useIndex,
                           const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
                           zc::Vector<LookupCandidate>& candidates) {
  for (const auto& binding : bindings.values()) {
    if (binding.declaringScope() != scope || binding.nameSpace() != Namespace::Value ||
        binding.name() != name) {
      continue;
    }
    auto activationEnd = bindingActivationEnd(entries, binding.key().path(),
                                              introducerForActivation(binding.activation()));
    if (activationEnd == zc::none) { return false; }
    if (useIndex < ZC_ASSERT_NONNULL(activationEnd)) { continue; }
    auto target = StableBindingTargetKey::ownerLocal(owner.clone(), binding.key().clone());
    if (target == zc::none) { return false; }
    candidates.add(LookupCandidate{ZC_ASSERT_NONNULL(target).clone(),
                                   zc::mv(ZC_ASSERT_NONNULL(target)),
                                   BindingOrigin::LocalDeclaration});
  }
  return true;
}

void appendSkeletonCandidates(const StableScopeOwnerKey& scope,
                              const identity::DeclaredDefinitionName& name, Namespace nameSpace,
                              const BoundModuleSkeleton& skeleton,
                              zc::Vector<LookupCandidate>& candidates) {
  for (const auto& declaration : skeleton.declarations().values()) {
    if (declaration.declaringScope() != scope || declaration.nameSpace() != nameSpace ||
        declaration.name() != name ||
        (declaration.activation() != DefinitionActivation::ModuleSkeleton &&
         declaration.activation() != DefinitionActivation::ImportSurface)) {
      continue;
    }
    candidates.add(
        LookupCandidate{StableBindingTargetKey::definition(declaration.queryKey().clone()),
                        StableBindingTargetKey::definition(declaration.queryKey().clone()),
                        BindingOrigin::LocalDeclaration});
  }
  for (const auto& parameter : skeleton.genericParameterDeclarations().values()) {
    if (parameter.declaringScope() != scope || nameSpace != Namespace::Type ||
        parameter.name() != name) {
      continue;
    }
    candidates.add(
        LookupCandidate{StableBindingTargetKey::genericParameter(parameter.queryKey().clone()),
                        StableBindingTargetKey::genericParameter(parameter.queryKey().clone()),
                        BindingOrigin::LocalDeclaration});
  }
  for (const auto& parameter : skeleton.callableParameterDeclarations().values()) {
    ZC_IF_SOME(parameterName, parameter.name()) {
      if (parameter.declaringScope() != scope || nameSpace != Namespace::Value ||
          parameterName != name) {
        continue;
      }
      candidates.add(
          LookupCandidate{StableBindingTargetKey::callableParameter(parameter.queryKey().clone()),
                          StableBindingTargetKey::callableParameter(parameter.queryKey().clone()),
                          BindingOrigin::LocalDeclaration});
    }
  }
  for (const auto& import : skeleton.imports().values()) {
    if (import.declaringScope() != scope || import.nameSpace() != nameSpace ||
        import.queryKey().binding().localName() != name) {
      continue;
    }
    candidates.add(LookupCandidate{import.target().clone(), import.canonicalTarget().clone(),
                                   import.origin()});
  }
}

bool appendVerifierLocalCandidates(const StableOwnerBodyQueryKey& owner,
                                   const StableScopeOwnerKey& scope,
                                   const identity::DeclaredDefinitionName& name,
                                   zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
                                   size_t useIndex,
                                   const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
                                   zc::Vector<LookupCandidate>& candidates) {
  for (size_t index = bindings.values().size(); index != 0; --index) {
    const auto& binding = bindings.values()[index - 1];
    if (binding.declaringScope() != scope || binding.nameSpace() != Namespace::Value ||
        binding.name() != name) {
      continue;
    }
    auto activationEnd = bindingActivationEnd(entries, binding.key().path(),
                                              introducerForActivation(binding.activation()));
    if (activationEnd == zc::none) { return false; }
    if (useIndex < ZC_ASSERT_NONNULL(activationEnd)) { continue; }
    auto target = StableBindingTargetKey::ownerLocal(owner.clone(), binding.key().clone());
    if (target == zc::none) { return false; }
    candidates.add(LookupCandidate{ZC_ASSERT_NONNULL(target).clone(),
                                   zc::mv(ZC_ASSERT_NONNULL(target)),
                                   BindingOrigin::LocalDeclaration});
  }
  return true;
}

void appendVerifierSkeletonCandidates(const StableScopeOwnerKey& scope,
                                      const identity::DeclaredDefinitionName& name,
                                      Namespace nameSpace, const BoundModuleSkeleton& skeleton,
                                      zc::Vector<LookupCandidate>& candidates) {
  for (size_t index = skeleton.imports().values().size(); index != 0; --index) {
    const auto& imported = skeleton.imports().values()[index - 1];
    if (imported.declaringScope() != scope || imported.nameSpace() != nameSpace ||
        imported.queryKey().binding().localName() != name) {
      continue;
    }
    candidates.add(LookupCandidate{imported.target().clone(), imported.canonicalTarget().clone(),
                                   imported.origin()});
  }
  for (size_t index = skeleton.callableParameterDeclarations().values().size(); index != 0;
       --index) {
    const auto& parameter = skeleton.callableParameterDeclarations().values()[index - 1];
    const auto& parameterName = parameter.name();
    if (parameterName == zc::none || parameter.declaringScope() != scope ||
        nameSpace != Namespace::Value || ZC_ASSERT_NONNULL(parameterName) != name) {
      continue;
    }
    candidates.add(
        LookupCandidate{StableBindingTargetKey::callableParameter(parameter.queryKey().clone()),
                        StableBindingTargetKey::callableParameter(parameter.queryKey().clone()),
                        BindingOrigin::LocalDeclaration});
  }
  for (size_t index = skeleton.genericParameterDeclarations().values().size(); index != 0;
       --index) {
    const auto& parameter = skeleton.genericParameterDeclarations().values()[index - 1];
    if (parameter.declaringScope() != scope || nameSpace != Namespace::Type ||
        parameter.name() != name) {
      continue;
    }
    candidates.add(
        LookupCandidate{StableBindingTargetKey::genericParameter(parameter.queryKey().clone()),
                        StableBindingTargetKey::genericParameter(parameter.queryKey().clone()),
                        BindingOrigin::LocalDeclaration});
  }
  for (size_t index = skeleton.declarations().values().size(); index != 0; --index) {
    const auto& declaration = skeleton.declarations().values()[index - 1];
    if (declaration.declaringScope() != scope || declaration.nameSpace() != nameSpace ||
        declaration.name() != name ||
        (declaration.activation() != DefinitionActivation::ModuleSkeleton &&
         declaration.activation() != DefinitionActivation::ImportSurface)) {
      continue;
    }
    candidates.add(
        LookupCandidate{StableBindingTargetKey::definition(declaration.queryKey().clone()),
                        StableBindingTargetKey::definition(declaration.queryKey().clone()),
                        BindingOrigin::LocalDeclaration});
  }
}

zc::Maybe<StableFailedLookupOutcome> ambiguousLookupOutcome(const LookupCandidates& candidates) {
  if (candidates.values.size() < 2) { return zc::none; }
  zc::Vector<StableBindingTargetKey> targets(candidates.values.size());
  for (const auto& candidate : candidates.values) { targets.add(candidate.binding.clone()); }
  sortCanonical(targets);
  auto admitted =
      StableBindingSequenceBuilder<StableBindingTargetKey>::fromNonEmpty(zc::mv(targets));
  if (admitted == zc::none) { return zc::none; }
  return StableFailedLookupOutcome::ambiguous(zc::mv(ZC_ASSERT_NONNULL(admitted)));
}

zc::Maybe<StableFailedLookupOutcome> verifierAmbiguousLookupOutcome(
    const LookupCandidates& candidates) {
  if (candidates.values.size() < 2) { return zc::none; }
  zc::Vector<StableBindingTargetKey> targets(candidates.values.size());
  for (size_t index = candidates.values.size(); index != 0; --index) {
    targets.add(candidates.values[index - 1].binding.clone());
  }
  sortCanonical(targets);
  auto admitted =
      StableBindingSequenceBuilder<StableBindingTargetKey>::fromNonEmpty(zc::mv(targets));
  if (admitted == zc::none) { return zc::none; }
  return StableFailedLookupOutcome::ambiguous(zc::mv(ZC_ASSERT_NONNULL(admitted)));
}

bool isContextualSelfTypePath(const OwnerBodySyntaxPathEntry& entry,
                              zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
                              const ModuleBodySyntax& syntax) {
  if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
      entry.syntaxKind != ast::SyntaxKind::ModulePath || entry.parentIndex == kNoParent ||
      entry.parentIndex >= entries.size() ||
      entries[entry.parentIndex].syntaxKind != ast::SyntaxKind::NamedTypeExpr) {
    return false;
  }
  auto segments = syntax.nodes()[entry.nodeIndex].identifierListField(0);
  return segments != zc::none && ZC_ASSERT_NONNULL(segments).size() == 1 &&
         ZC_ASSERT_NONNULL(segments)[0].text() == "Self"_zc;
}

bool isImplementationSyntax(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::StandaloneImplDecl || kind == ast::SyntaxKind::MarkerImpl;
}

// The detached forest starts at the selected module's items. Its root index
// excludes the optional declaration or path child included in the source tree.
bool matchesImplementationSite(const LocalSyntaxPath& detached, const IdentitySyntaxSiteKey& site) {
  const auto relative = detached.components();
  const auto absolute = site.moduleSyntaxPath();
  if (relative.size() == 0 || absolute.size() < relative.size()) { return false; }
  const auto suffix = absolute.slice(absolute.size() - relative.size());
  return (suffix[0] == relative[0] || (suffix[0] != 0 && suffix[0] - 1 == relative[0])) &&
         suffix.slice(1) == relative.slice(1);
}

bool supportsUnconstrainedImplGenerics(const StableImplementationOccurrenceFact& occurrence) {
  const auto& header = occurrence.record().header();
  return header.genericParameters().size() != 0 && header.obligations().size() == 0 &&
         header.safety() == identity::ImplSafety::Safe;
}

zc::Maybe<bool> hasBlanketBehavior(const LookupCandidate& candidate,
                                   OwnerBodyLookupProjection::InterfaceSyntaxBehavior& behavior) {
  if (candidate.origin != BindingOrigin::LocalDeclaration) { return true; }
  const auto& target = candidate.canonicalTarget.value();
  if (!target.is<StableDefinitionBindingTarget>()) { return false; }
  return behavior(target.get<StableDefinitionBindingTarget>().definition);
}

zc::Maybe<bool> hasImplementationInterfaceHead(
    const StableImplementationOccurrenceFact& occurrence, const BoundModuleSkeleton& skeleton,
    OwnerBodyLookupProjection::InterfaceSyntaxBehavior& behavior) {
  const auto& header = occurrence.record().header();
  const auto path = header.trait().name().suffix();
  // Qualified paths use the deferred import lookup for their terminal name.
  if (path.size() > 1) { return true; }
  if (path.size() == 0) { return false; }
  ZC_IF_SOME(name, identity::DeclaredDefinitionName::fromCanonical(path[0].text())) {
    LookupCandidates candidates;
    appendSkeletonCandidates(occurrence.declaringScope(), name, Namespace::Type, skeleton,
                             candidates.values);
    if (candidates.values.size() != 1) { return false; }
    ZC_IF_SOME(self, header.selfType().namedType()) {
      if (self.name().root().kind() == identity::CanonicalNameRootKind::Generic) {
        return hasBlanketBehavior(candidates.values.front(), behavior);
      }
    }
    return true;
  }
  return false;
}

using ImplementationGenericScopes = zc::Vector<zc::Maybe<StableScopeOwnerKey>>;

zc::Maybe<ImplementationGenericScopes> implementationGenericScopes(
    const StableOwnerBodyQueryKey& owner, zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
    const BoundModuleSkeleton& skeleton,
    OwnerBodyLookupProjection::InterfaceSyntaxBehavior& behavior) {
  if (owner.owner().kind() != StableBodyOwnerKind::Module) { return ImplementationGenericScopes(); }
  const auto occurrences = skeleton.implementationOccurrences().values();
  zc::Vector<size_t> order(occurrences.size());
  bool hasUnconstrainedGenerics = false;
  for (size_t index = 0; index < occurrences.size(); ++index) {
    order.add(index);
    hasUnconstrainedGenerics |= supportsUnconstrainedImplGenerics(occurrences[index]);
  }
  if (!hasUnconstrainedGenerics) { return ImplementationGenericScopes(); }

  // The skeleton orders its occurrences by identity. The detached traversal
  // visits the same declarations in source schema order.
  basic::stableSort(order.asPtr(), [&](size_t left, size_t right) {
    const auto a = occurrences[left].occurrence().occurrence().site().moduleSyntaxPath();
    const auto b = occurrences[right].occurrence().occurrence().site().moduleSyntaxPath();
    for (size_t index = 0; index < a.size() && index < b.size(); ++index) {
      if (a[index] != b[index]) { return a[index] < b[index]; }
    }
    return a.size() < b.size();
  });

  size_t ordinal = 0;
  ImplementationGenericScopes implementationScopes(entries.size());
  implementationScopes.resize(entries.size());
  for (const auto& candidate : entries) {
    if (!isImplementationSyntax(candidate.syntaxKind)) { continue; }
    if (ordinal >= order.size()) { return ImplementationGenericScopes(); }
    const auto& occurrence = occurrences[order[ordinal++]];
    if (!matchesImplementationSite(candidate.path, occurrence.occurrence().occurrence().site())) {
      return ImplementationGenericScopes();
    }
    if (candidate.syntaxKind != ast::SyntaxKind::StandaloneImplDecl ||
        !supportsUnconstrainedImplGenerics(occurrence)) {
      continue;
    }
    auto admitted = hasImplementationInterfaceHead(occurrence, skeleton, behavior);
    if (admitted == zc::none) { return zc::none; }
    if (ZC_ASSERT_NONNULL(admitted)) {
      implementationScopes[candidate.nodeIndex] = StableScopeOwnerKey::implementationOccurrence(
          occurrence.occurrence().clone(), ScopeRole::Generic);
    }
  }
  if (ordinal != order.size()) { return ImplementationGenericScopes(); }
  return implementationScopes;
}

zc::Maybe<const StableScopeOwnerKey&> enclosingImplementationGenericScope(
    const OwnerBodySyntaxPathEntry& entry, zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
    zc::ArrayPtr<const zc::Maybe<StableScopeOwnerKey>> implementationScopes) {
  if (implementationScopes.size() == 0) { return zc::none; }
  uint32_t ancestor = entry.parentIndex;
  while (ancestor != kNoParent) {
    if (isImplementationSyntax(entries[ancestor].syntaxKind)) {
      ZC_IF_SOME(scope, implementationScopes[ancestor]) { return scope; }
      return zc::none;
    }
    ancestor = entries[ancestor].parentIndex;
  }
  return zc::none;
}

zc::Maybe<identity::DeclaredDefinitionName> markerImplPathTerminalName(
    zc::ArrayPtr<const identity::DeclaredDefinitionName> segments,
    const identity::ModuleKey& module) {
  if (segments.size() == 0) { return zc::none; }
  if (segments.size() == 1) { return segments[0].clone(); }
  const auto modulePath = module.path();
  if (modulePath.size() + 1 != segments.size()) { return zc::none; }
  for (size_t index = 0; index < modulePath.size(); ++index) {
    if (modulePath[index].text() != segments[index].text()) { return zc::none; }
  }
  return segments[segments.size() - 1].clone();
}

bool isNominalSelfOwnerKind(identity::DefinitionKind kind) {
  switch (kind) {
    case identity::DefinitionKind::Class:
    case identity::DefinitionKind::Struct:
    case identity::DefinitionKind::Enum:
    case identity::DefinitionKind::Error:
      return true;
    default:
      return false;
  }
}

zc::Maybe<StableSelfOwner> providerSelfOwnerForDefinition(const identity::DefinitionKey& definition,
                                                          const BoundModuleSkeleton& skeleton) {
  zc::Maybe<const StableDeclarationFact&> selected;
  for (const auto& declaration : skeleton.declarations().values()) {
    if (declaration.queryKey().definition() != definition) { continue; }
    if (selected != zc::none) { return zc::none; }
    selected = declaration;
  }
  if (selected == zc::none) { return zc::none; }
  const auto& declaration = ZC_ASSERT_NONNULL(selected);
  if (isNominalSelfOwnerKind(declaration.kind())) {
    return StableSelfOwner::nominal(declaration.queryKey().clone());
  }
  if (declaration.kind() == identity::DefinitionKind::Interface) {
    return StableSelfOwner::interface(declaration.queryKey().clone());
  }
  return zc::none;
}

zc::Maybe<StableSelfOwner> providerContextualSelfOwner(const StableOwnerBodyQueryKey& owner,
                                                       const BoundModuleSkeleton& skeleton) {
  ZC_IF_SOME(definition, owner.owner().definitionKey()) {
    auto direct = providerSelfOwnerForDefinition(definition, skeleton);
    if (direct != zc::none) { return direct; }

    zc::Maybe<const StableDeclarationFact&> bodyDeclaration;
    for (const auto& declaration : skeleton.declarations().values()) {
      if (declaration.queryKey().definition() != definition) { continue; }
      if (bodyDeclaration != zc::none) { return zc::none; }
      bodyDeclaration = declaration;
    }
    if (bodyDeclaration == zc::none) { return zc::none; }
    const auto owners = ZC_ASSERT_NONNULL(bodyDeclaration).record().owners();
    for (size_t index = owners.size(); index != 0; --index) {
      ZC_IF_SOME(enclosing, owners[index - 1].definitionKey()) {
        auto selfOwner = providerSelfOwnerForDefinition(enclosing, skeleton);
        if (selfOwner != zc::none) { return selfOwner; }
      }
    }
  }
  return zc::none;
}

zc::Maybe<StableSelfOwner> verifierSelfOwnerForDefinition(const identity::DefinitionKey& definition,
                                                          const BoundModuleSkeleton& skeleton) {
  zc::Maybe<const StableDeclarationFact&> selected;
  const auto declarations = skeleton.declarations().values();
  for (size_t index = declarations.size(); index != 0; --index) {
    const auto& declaration = declarations[index - 1];
    if (declaration.queryKey().definition() != definition) { continue; }
    if (selected != zc::none) { return zc::none; }
    selected = declaration;
  }
  if (selected == zc::none) { return zc::none; }
  const auto& declaration = ZC_ASSERT_NONNULL(selected);
  if (declaration.kind() == identity::DefinitionKind::Interface) {
    return StableSelfOwner::interface(declaration.queryKey().clone());
  }
  if (isNominalSelfOwnerKind(declaration.kind())) {
    return StableSelfOwner::nominal(declaration.queryKey().clone());
  }
  return zc::none;
}

zc::Maybe<StableSelfOwner> verifierContextualSelfOwner(const StableOwnerBodyQueryKey& owner,
                                                       const BoundModuleSkeleton& skeleton) {
  ZC_IF_SOME(definition, owner.owner().definitionKey()) {
    auto direct = verifierSelfOwnerForDefinition(definition, skeleton);
    if (direct != zc::none) { return direct; }

    zc::Maybe<const StableDeclarationFact&> bodyDeclaration;
    const auto declarations = skeleton.declarations().values();
    for (size_t index = declarations.size(); index != 0; --index) {
      const auto& declaration = declarations[index - 1];
      if (declaration.queryKey().definition() != definition) { continue; }
      if (bodyDeclaration != zc::none) { return zc::none; }
      bodyDeclaration = declaration;
    }
    if (bodyDeclaration == zc::none) { return zc::none; }
    const auto owners = ZC_ASSERT_NONNULL(bodyDeclaration).record().owners();
    for (size_t index = owners.size(); index != 0; --index) {
      ZC_IF_SOME(enclosing, owners[index - 1].definitionKey()) {
        auto selfOwner = verifierSelfOwnerForDefinition(enclosing, skeleton);
        if (selfOwner != zc::none) { return selfOwner; }
      }
    }
  }
  return zc::none;
}

zc::Maybe<OwnerBodyLookupFacts> projectOwnerBodyLookups(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    OwnerBodyLookupProjection::InterfaceSyntaxBehavior& behavior) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none || !sameModule(owner.module(), skeleton.module())) { return zc::none; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  const auto implementationScopes = implementationGenericScopes(owner, entries, skeleton, behavior);
  if (implementationScopes == zc::none) { return zc::none; }
  zc::Vector<StableResolutionFact> resolutions;
  zc::Vector<StableFailedLookupFact> failedLookups;
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax) { continue; }
    if (isWithinAttributeSubtree(entry.nodeIndex, entries)) { continue; }
    if (isContextualSelfTypePath(entry, entries, syntax)) { continue; }
    zc::Maybe<identity::DeclaredDefinitionName> name;
    Namespace nameSpace = Namespace::Value;
    bool deferredTypePath = false;
    if (entry.syntaxKind == ast::SyntaxKind::IdentExpr) {
      name = syntax.nodes()[entry.nodeIndex].identifierField(0);
      if (isQualifiedMemberBase(entry, entries, syntax)) { nameSpace = Namespace::Type; }
    } else if (entry.syntaxKind == ast::SyntaxKind::ModulePath ||
               entry.syntaxKind == ast::SyntaxKind::AttributePath) {
      if (entry.parentIndex == kNoParent || entry.parentIndex >= entries.size()) { continue; }
      const auto parentKind = entries[entry.parentIndex].syntaxKind;
      if ((entry.syntaxKind == ast::SyntaxKind::ModulePath &&
           parentKind != ast::SyntaxKind::NamedTypeExpr) ||
          (entry.syntaxKind == ast::SyntaxKind::AttributePath &&
           parentKind != ast::SyntaxKind::MarkerImpl)) {
        continue;
      }
      auto segments = syntax.nodes()[entry.nodeIndex].identifierListField(0);
      if (segments == zc::none || ZC_ASSERT_NONNULL(segments).size() == 0) { return zc::none; }
      if (entry.syntaxKind == ast::SyntaxKind::AttributePath) {
        auto terminal = markerImplPathTerminalName(ZC_ASSERT_NONNULL(segments), skeleton.module());
        if (terminal == zc::none) {
          // A module-qualified marker path (`impl !std::marker::Shared for T`)
          // names its trait through the module system, not through the lexical
          // scope this projection publishes. Skipping keeps the projection on
          // its own contract; failing the query instead turned every such
          // source into a binder runtime failure before any later stage could
          // resolve or reject the path.
          continue;
        }
        name = zc::mv(terminal);
      } else {
        name = ZC_ASSERT_NONNULL(segments)[0].clone();
        deferredTypePath = ZC_ASSERT_NONNULL(segments).size() > 1;
      }
      nameSpace = Namespace::Type;
    } else {
      continue;
    }
    auto scope = providerNodeScope(entry.path, nodeScopes);
    if (name == zc::none || scope == zc::none) { return zc::none; }
    if (nameSpace == Namespace::Type) {
      ZC_IF_SOME(generics, enclosingImplementationGenericScope(
                               entry, entries, ZC_ASSERT_NONNULL(implementationScopes))) {
        scope = generics.clone();
      }
    }
    auto candidates =
        lexicalCandidates(owner, ZC_ASSERT_NONNULL(scope), ZC_ASSERT_NONNULL(name), nameSpace,
                          entries, entry.nodeIndex, skeleton, scopes, bindings);
    if (candidates == zc::none) { return zc::none; }
    if (ZC_ASSERT_NONNULL(candidates).values.size() == 1) {
      const auto& candidate = ZC_ASSERT_NONNULL(candidates).values[0];
      auto fact = StableResolutionFact::from(owner.clone(), entry.path.clone(), nameSpace,
                                             candidate.binding.clone(),
                                             candidate.canonicalTarget.clone(), candidate.origin);
      if (fact == zc::none) { return zc::none; }
      resolutions.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
      continue;
    }
    // The deferred member fact carries the full path to the checker, which
    // can distinguish a module-qualified type from a lexical type member.
    if (deferredTypePath) { continue; }
    StableFailedLookupOutcome outcome = StableFailedLookupOutcome::missing();
    if (ZC_ASSERT_NONNULL(candidates).values.size() > 1) {
      auto ambiguous = ambiguousLookupOutcome(ZC_ASSERT_NONNULL(candidates));
      if (ambiguous == zc::none) { return zc::none; }
      outcome = zc::mv(ZC_ASSERT_NONNULL(ambiguous));
    } else {
      const auto alternateNamespace =
          nameSpace == Namespace::Value ? Namespace::Type : Namespace::Value;
      auto alternates = lexicalCandidates(owner, ZC_ASSERT_NONNULL(scope), ZC_ASSERT_NONNULL(name),
                                          alternateNamespace, entries, entry.nodeIndex, skeleton,
                                          scopes, bindings);
      if (alternates == zc::none) { return zc::none; }
      if (!ZC_ASSERT_NONNULL(alternates).values.empty()) {
        zc::Vector<Namespace> namespaces;
        namespaces.add(alternateNamespace);
        auto available = StableBindingSequenceBuilder<Namespace>::fromNonEmpty(zc::mv(namespaces));
        if (available == zc::none) { return zc::none; }
        outcome =
            StableFailedLookupOutcome::namespaceMismatch(zc::mv(ZC_ASSERT_NONNULL(available)));
      }
    }
    auto fact =
        StableFailedLookupFact::from(BinderQueryOwner::body(owner.clone()), entry.path.clone(),
                                     nameSpace, zc::mv(ZC_ASSERT_NONNULL(name)), zc::mv(outcome));
    if (fact == zc::none) { return zc::none; }
    failedLookups.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  if (!appendProviderCaptureItemFailures(owner, syntax, skeleton, scopes, nodeScopes, bindings,
                                         entries, failedLookups)) {
    return zc::none;
  }
  sortCanonical(resolutions);
  sortCanonical(failedLookups);
  auto admittedResolutions =
      StableBindingSequenceBuilder<StableResolutionFact>::from(zc::mv(resolutions));
  auto admittedFailedLookups =
      StableBindingSequenceBuilder<StableFailedLookupFact>::from(zc::mv(failedLookups));
  if (admittedResolutions == zc::none || admittedFailedLookups == zc::none) { return zc::none; }
  return OwnerBodyLookupFacts{zc::mv(ZC_ASSERT_NONNULL(admittedResolutions)),
                              zc::mv(ZC_ASSERT_NONNULL(admittedFailedLookups))};
}

}  // namespace

namespace owner_body_query_detail {

zc::Maybe<LookupCandidates> lexicalCandidates(
    const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& useScope,
    const identity::DeclaredDefinitionName& name, Namespace nameSpace,
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, size_t useIndex,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings) {
  auto scope = useScope.clone();
  const size_t maximumDepth = scopes.values().size() + skeleton.scopes().values().size() + 1;
  for (size_t depth = 0; depth < maximumDepth; ++depth) {
    LookupCandidates candidates;
    if (nameSpace == Namespace::Value) {
      if (!appendLocalCandidates(owner, scope, name, entries, useIndex, bindings,
                                 candidates.values)) {
        return zc::none;
      }
      if (candidates.values.empty()) {
        appendSkeletonCandidates(scope, name, nameSpace, skeleton, candidates.values);
      }
    } else {
      appendSkeletonCandidates(scope, name, nameSpace, skeleton, candidates.values);
    }
    if (!candidates.values.empty()) { return candidates; }
    auto parent = scopeParent(scope, skeleton, scopes);
    if (parent == zc::none) { return LookupCandidates{}; }
    scope = zc::mv(ZC_ASSERT_NONNULL(parent));
  }
  return zc::none;
}

zc::Maybe<LookupCandidates> verifierLexicalCandidates(
    const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& useScope,
    const identity::DeclaredDefinitionName& name, Namespace nameSpace,
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, size_t useIndex,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings) {
  auto scope = useScope.clone();
  const size_t maximumDepth = scopes.values().size() + skeleton.scopes().values().size() + 1;
  for (size_t depth = 0; depth < maximumDepth; ++depth) {
    LookupCandidates candidates;
    if (nameSpace == Namespace::Value) {
      if (!appendVerifierLocalCandidates(owner, scope, name, entries, useIndex, bindings,
                                         candidates.values)) {
        return zc::none;
      }
      if (candidates.values.empty()) {
        appendVerifierSkeletonCandidates(scope, name, nameSpace, skeleton, candidates.values);
      }
    } else {
      appendVerifierSkeletonCandidates(scope, name, nameSpace, skeleton, candidates.values);
    }
    if (!candidates.values.empty()) { return candidates; }
    auto parent = verifierScopeParent(scope, skeleton, scopes);
    if (parent == zc::none) { return LookupCandidates{}; }
    scope = zc::mv(ZC_ASSERT_NONNULL(parent));
  }
  return zc::none;
}

zc::Maybe<StableCallableParameterQueryKey> providerReceiver(const StableOwnerBodyQueryKey& owner,
                                                            const BoundModuleSkeleton& skeleton) {
  ZC_IF_SOME(definition, owner.owner().definitionKey()) {
    zc::Maybe<StableCallableParameterQueryKey> receiver;
    for (const auto& parameter : skeleton.callableParameterDeclarations().values()) {
      if (parameter.record().owner() != definition ||
          parameter.record().position().kind() !=
              identity::CallableParameterPositionKind::Receiver) {
        continue;
      }
      if (receiver != zc::none) { return zc::none; }
      receiver = parameter.queryKey().clone();
    }
    return receiver;
  }
  return zc::none;
}

zc::Maybe<StableCallableParameterQueryKey> verifierReceiver(const StableOwnerBodyQueryKey& owner,
                                                            const BoundModuleSkeleton& skeleton) {
  ZC_IF_SOME(definition, owner.owner().definitionKey()) {
    zc::Maybe<StableCallableParameterQueryKey> receiver;
    const auto parameters = skeleton.callableParameterDeclarations().values();
    for (size_t index = parameters.size(); index != 0; --index) {
      const auto& parameter = parameters[index - 1];
      if (parameter.record().position().kind() !=
              identity::CallableParameterPositionKind::Receiver ||
          parameter.record().owner() != definition) {
        continue;
      }
      if (receiver != zc::none) { return zc::none; }
      receiver = parameter.queryKey().clone();
    }
    return receiver;
  }
  return zc::none;
}

}  // namespace owner_body_query_detail

OwnerBodyLookupProjection::OwnerBodyLookupProjection(
    zc::Own<owner_body_query_detail::OwnerBodyLookupProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyLookupProjection::~OwnerBodyLookupProjection() noexcept(false) = default;
OwnerBodyLookupProjection::OwnerBodyLookupProjection(OwnerBodyLookupProjection&&) noexcept =
    default;
OwnerBodyLookupProjection& OwnerBodyLookupProjection::operator=(
    OwnerBodyLookupProjection&&) noexcept = default;

zc::Maybe<OwnerBodyLookupProjection> OwnerBodyLookupProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    InterfaceSyntaxBehavior interfaceSyntaxBehavior) {
  auto facts = projectOwnerBodyLookups(owner, syntax, skeleton, scopes, nodeScopes, bindings,
                                       interfaceSyntaxBehavior);
  if (facts == zc::none) { return zc::none; }
  return OwnerBodyLookupProjection(zc::heap<owner_body_query_detail::OwnerBodyLookupProjectionData>(
      owner_body_query_detail::OwnerBodyLookupProjectionData{
          zc::mv(ZC_ASSERT_NONNULL(facts).resolutions),
          zc::mv(ZC_ASSERT_NONNULL(facts).failedLookups)}));
}

bool OwnerBodyLookupProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    const CanonicalSequence<StableResolutionFact>& resolutions,
    const CanonicalSequence<StableFailedLookupFact>& failedLookups,
    InterfaceSyntaxBehavior interfaceSyntaxBehavior) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none ||
      owner.module().encode().asPtr() != skeleton.module().encode().asPtr()) {
    return false;
  }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  const auto implementationScopes =
      implementationGenericScopes(owner, entries, skeleton, interfaceSyntaxBehavior);
  if (implementationScopes == zc::none) { return false; }
  zc::Vector<StableResolutionFact> expectedResolutions;
  zc::Vector<StableFailedLookupFact> expectedFailedLookups;
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax) { continue; }
    if (isWithinAttributeSubtree(entry.nodeIndex, entries)) { continue; }
    if (isContextualSelfTypePath(entry, entries, syntax)) { continue; }
    zc::Maybe<identity::DeclaredDefinitionName> name;
    Namespace nameSpace = Namespace::Value;
    bool deferredTypePath = false;
    if (entry.syntaxKind == ast::SyntaxKind::IdentExpr) {
      name = syntax.nodes()[entry.nodeIndex].identifierField(0);
      if (isQualifiedMemberBase(entry, entries, syntax)) { nameSpace = Namespace::Type; }
    } else if (entry.syntaxKind == ast::SyntaxKind::ModulePath ||
               entry.syntaxKind == ast::SyntaxKind::AttributePath) {
      if (entry.parentIndex == kNoParent || entry.parentIndex >= entries.size()) { continue; }
      const auto parentKind = entries[entry.parentIndex].syntaxKind;
      if ((entry.syntaxKind == ast::SyntaxKind::ModulePath &&
           parentKind != ast::SyntaxKind::NamedTypeExpr) ||
          (entry.syntaxKind == ast::SyntaxKind::AttributePath &&
           parentKind != ast::SyntaxKind::MarkerImpl)) {
        continue;
      }
      auto segments = syntax.nodes()[entry.nodeIndex].identifierListField(0);
      if (segments == zc::none || ZC_ASSERT_NONNULL(segments).size() == 0) { return false; }
      if (entry.syntaxKind == ast::SyntaxKind::AttributePath) {
        // Mirrors from(): a module-qualified marker path is resolved by the
        // module system, not by this lexical projection.
        auto terminal = markerImplPathTerminalName(ZC_ASSERT_NONNULL(segments), skeleton.module());
        if (terminal == zc::none) { continue; }
        name = zc::mv(terminal);
      } else {
        name = ZC_ASSERT_NONNULL(segments)[0].clone();
        deferredTypePath = ZC_ASSERT_NONNULL(segments).size() > 1;
      }
      nameSpace = Namespace::Type;
    } else {
      continue;
    }
    auto scope = verifierNodeScope(entry.path, nodeScopes);
    if (name == zc::none || scope == zc::none) { return false; }
    if (nameSpace == Namespace::Type) {
      ZC_IF_SOME(generics, enclosingImplementationGenericScope(
                               entry, entries, ZC_ASSERT_NONNULL(implementationScopes))) {
        scope = generics.clone();
      }
    }
    auto candidates =
        verifierLexicalCandidates(owner, ZC_ASSERT_NONNULL(scope), ZC_ASSERT_NONNULL(name),
                                  nameSpace, entries, entry.nodeIndex, skeleton, scopes, bindings);
    if (candidates == zc::none) { return false; }
    if (ZC_ASSERT_NONNULL(candidates).values.size() == 1) {
      const auto& candidate = ZC_ASSERT_NONNULL(candidates).values[0];
      auto fact = StableResolutionFact::from(owner.clone(), entry.path.clone(), nameSpace,
                                             candidate.binding.clone(),
                                             candidate.canonicalTarget.clone(), candidate.origin);
      if (fact == zc::none) { return false; }
      expectedResolutions.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
      continue;
    }
    if (deferredTypePath) { continue; }
    StableFailedLookupOutcome outcome = StableFailedLookupOutcome::missing();
    if (ZC_ASSERT_NONNULL(candidates).values.size() > 1) {
      auto ambiguous = verifierAmbiguousLookupOutcome(ZC_ASSERT_NONNULL(candidates));
      if (ambiguous == zc::none) { return false; }
      outcome = zc::mv(ZC_ASSERT_NONNULL(ambiguous));
    } else {
      const auto alternateNamespace =
          nameSpace == Namespace::Value ? Namespace::Type : Namespace::Value;
      auto alternates = verifierLexicalCandidates(
          owner, ZC_ASSERT_NONNULL(scope), ZC_ASSERT_NONNULL(name), alternateNamespace, entries,
          entry.nodeIndex, skeleton, scopes, bindings);
      if (alternates == zc::none) { return false; }
      if (!ZC_ASSERT_NONNULL(alternates).values.empty()) {
        zc::Vector<Namespace> namespaces;
        namespaces.add(alternateNamespace);
        auto available = StableBindingSequenceBuilder<Namespace>::fromNonEmpty(zc::mv(namespaces));
        if (available == zc::none) { return false; }
        outcome =
            StableFailedLookupOutcome::namespaceMismatch(zc::mv(ZC_ASSERT_NONNULL(available)));
      }
    }
    auto fact =
        StableFailedLookupFact::from(BinderQueryOwner::body(owner.clone()), entry.path.clone(),
                                     nameSpace, zc::mv(ZC_ASSERT_NONNULL(name)), zc::mv(outcome));
    if (fact == zc::none) { return false; }
    expectedFailedLookups.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  // A closure `use [...]` capture item resolves its name in the enclosing
  // scope. An item that names nothing contributes a failed lookup at the item
  // path, published through this projection's own failure sequence so the
  // owner body keeps a single failure rail.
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
        verifierChildPath(entry.path, ZC_ASSERT_NONNULL(captureField).firstChildOrdinal);
    if (captureListPath == zc::none) { continue; }
    auto captureListIndex = entryAtPath(entries, ZC_ASSERT_NONNULL(captureListPath));
    if (captureListIndex == zc::none) { continue; }
    auto items =
        syntax.nodes()[entries[ZC_ASSERT_NONNULL(captureListIndex)].nodeIndex].childField(1);
    if (items == zc::none) { continue; }
    auto closureScope = verifierNodeScope(entry.path, nodeScopes);
    auto enclosingScope =
        closureScope == zc::none
            ? zc::Maybe<StableScopeOwnerKey>()
            : verifierScopeParent(ZC_ASSERT_NONNULL(closureScope), skeleton, scopes);
    for (uint32_t ordinal = 0; ordinal < ZC_ASSERT_NONNULL(items).childCount; ++ordinal) {
      auto itemPath = verifierChildPath(ZC_ASSERT_NONNULL(captureListPath),
                                        ZC_ASSERT_NONNULL(items).firstChildOrdinal + ordinal);
      if (itemPath == zc::none) { continue; }
      auto itemIndex = entryAtPath(entries, ZC_ASSERT_NONNULL(itemPath));
      if (itemIndex == zc::none ||
          entries[ZC_ASSERT_NONNULL(itemIndex)].syntaxKind != ast::SyntaxKind::CaptureItem) {
        continue;
      }
      const auto& item = syntax.nodes()[entries[ZC_ASSERT_NONNULL(itemIndex)].nodeIndex];
      auto name = item.identifierField(1);
      auto mode = explicitCaptureMode(item);
      if (name == zc::none || mode == zc::none) { continue; }
      if (ZC_ASSERT_NONNULL(mode) == StableExplicitCaptureMode::This) {
        // `this` resolves through the receiver, not the lexical scope; a
        // receiver-less owner records the same missing lookup the capture
        // projection records.
        if (verifierReceiver(owner, skeleton) != zc::none || enclosingScope == zc::none) {
          continue;
        }
      } else {
        if (enclosingScope == zc::none) { continue; }
        auto candidates = verifierLexicalCandidates(
            owner, ZC_ASSERT_NONNULL(enclosingScope), ZC_ASSERT_NONNULL(name), Namespace::Value,
            entries, ZC_ASSERT_NONNULL(itemIndex), skeleton, scopes, bindings);
        if (candidates == zc::none || !ZC_ASSERT_NONNULL(candidates).values.empty()) { continue; }
      }
      auto fact = StableFailedLookupFact::from(
          BinderQueryOwner::body(owner.clone()), ZC_ASSERT_NONNULL(itemPath).clone(),
          Namespace::Value, ZC_ASSERT_NONNULL(name).clone(), StableFailedLookupOutcome::missing());
      if (fact == zc::none) { return false; }
      expectedFailedLookups.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
    }
  }
  sortCanonical(expectedResolutions);
  sortCanonical(expectedFailedLookups);
  auto admittedResolutions =
      StableBindingSequenceBuilder<StableResolutionFact>::from(zc::mv(expectedResolutions));
  auto admittedFailedLookups =
      StableBindingSequenceBuilder<StableFailedLookupFact>::from(zc::mv(expectedFailedLookups));
  return admittedResolutions != zc::none && admittedFailedLookups != zc::none &&
         ZC_ASSERT_NONNULL(admittedResolutions) == resolutions &&
         ZC_ASSERT_NONNULL(admittedFailedLookups) == failedLookups;
}

const CanonicalSequence<StableResolutionFact>& OwnerBodyLookupProjection::resolutions()
    const noexcept {
  return impl->resolutions;
}

const CanonicalSequence<StableFailedLookupFact>& OwnerBodyLookupProjection::failedLookups()
    const noexcept {
  return impl->failedLookups;
}

OwnerBodySelfTypeProjection::OwnerBodySelfTypeProjection(
    zc::Own<owner_body_query_detail::OwnerBodySelfTypeProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodySelfTypeProjection::~OwnerBodySelfTypeProjection() noexcept(false) = default;
OwnerBodySelfTypeProjection::OwnerBodySelfTypeProjection(OwnerBodySelfTypeProjection&&) noexcept =
    default;
OwnerBodySelfTypeProjection& OwnerBodySelfTypeProjection::operator=(
    OwnerBodySelfTypeProjection&&) noexcept = default;

zc::Maybe<OwnerBodySelfTypeProjection> OwnerBodySelfTypeProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none || !sameModule(owner.module(), skeleton.module())) { return zc::none; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<StableSelfTypeFact> facts;
  for (const auto& entry : entries) {
    if (!isContextualSelfTypePath(entry, entries, syntax)) { continue; }
    auto selfOwner = providerContextualSelfOwner(owner, skeleton);
    if (selfOwner == zc::none) { return zc::none; }
    auto fact = StableSelfTypeFact::from(owner.clone(), entries[entry.parentIndex].path.clone(),
                                         zc::mv(ZC_ASSERT_NONNULL(selfOwner)));
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(facts);
  auto selfTypes = StableBindingSequenceBuilder<StableSelfTypeFact>::from(zc::mv(facts));
  if (selfTypes == zc::none) { return zc::none; }
  return OwnerBodySelfTypeProjection(
      zc::heap<owner_body_query_detail::OwnerBodySelfTypeProjectionData>(
          owner_body_query_detail::OwnerBodySelfTypeProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(selfTypes))}));
}

bool OwnerBodySelfTypeProjection::verify(const StableOwnerBodyQueryKey& owner,
                                         const ModuleBodySyntax& syntax,
                                         const BoundModuleSkeleton& skeleton,
                                         const CanonicalSequence<StableSelfTypeFact>& selfTypes) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none ||
      owner.module().encode().asPtr() != skeleton.module().encode().asPtr()) {
    return false;
  }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<StableSelfTypeFact> expected;
  for (size_t index = entries.size(); index != 0; --index) {
    const auto& entry = entries[index - 1];
    if (!isContextualSelfTypePath(entry, entries, syntax)) { continue; }
    auto selfOwner = verifierContextualSelfOwner(owner, skeleton);
    if (selfOwner == zc::none) { return false; }
    auto fact = StableSelfTypeFact::from(owner.clone(), entries[entry.parentIndex].path.clone(),
                                         zc::mv(ZC_ASSERT_NONNULL(selfOwner)));
    if (fact == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(expected);
  auto admitted = StableBindingSequenceBuilder<StableSelfTypeFact>::from(zc::mv(expected));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == selfTypes;
}

const CanonicalSequence<StableSelfTypeFact>& OwnerBodySelfTypeProjection::selfTypes()
    const noexcept {
  return impl->selfTypes;
}

OwnerBodyReceiverProjection::OwnerBodyReceiverProjection(
    zc::Own<owner_body_query_detail::OwnerBodyReceiverProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyReceiverProjection::~OwnerBodyReceiverProjection() noexcept(false) = default;
OwnerBodyReceiverProjection::OwnerBodyReceiverProjection(OwnerBodyReceiverProjection&&) noexcept =
    default;
OwnerBodyReceiverProjection& OwnerBodyReceiverProjection::operator=(
    OwnerBodyReceiverProjection&&) noexcept = default;

zc::Maybe<OwnerBodyReceiverProjection> OwnerBodyReceiverProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton) {
  if (!sameModule(owner.module(), skeleton.module())) { return zc::none; }
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }
  auto receiver = providerReceiver(owner, skeleton);
  zc::Vector<StableThisBindingFact> bindings;
  for (const auto& entry : ZC_ASSERT_NONNULL(traversal).entries()) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::ThisExpr) {
      continue;
    }
    if (receiver == zc::none) {
      // The owner has no receiver parameter to bind `this` to. A destructor or
      // receiver-less constructor has that shape by design (RFC 0014: the
      // destruction place is not an ordinary receiver), and so does ordinary
      // source where `this` has no meaning, such as a free function body or a
      // module-scope expression. This projection publishes receiver facts; it
      // does not adjudicate whether `this` is legal here. Failing the query
      // instead collapsed that judgement into a binder runtime failure, which
      // the session reports as an internal compiler error before the checker
      // can diagnose the expression.
      continue;
    }
    auto binding = StableThisBindingFact::from(owner.clone(), entry.path.clone(),
                                               ZC_ASSERT_NONNULL(receiver).clone());
    if (binding == zc::none) { return zc::none; }
    bindings.add(zc::mv(ZC_ASSERT_NONNULL(binding)));
  }
  sortCanonical(bindings);
  auto admitted = StableBindingSequenceBuilder<StableThisBindingFact>::from(zc::mv(bindings));
  if (admitted == zc::none) { return zc::none; }
  return OwnerBodyReceiverProjection(
      zc::heap<owner_body_query_detail::OwnerBodyReceiverProjectionData>(
          owner_body_query_detail::OwnerBodyReceiverProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(admitted))}));
}

bool OwnerBodyReceiverProjection::verify(const StableOwnerBodyQueryKey& owner,
                                         const ModuleBodySyntax& syntax,
                                         const BoundModuleSkeleton& skeleton,
                                         const CanonicalSequence<StableThisBindingFact>& bindings) {
  if (!sameModule(owner.module(), skeleton.module())) { return false; }
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return false; }
  auto receiver = verifierReceiver(owner, skeleton);
  zc::Vector<StableThisBindingFact> expected;
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  for (size_t index = entries.size(); index != 0; --index) {
    const auto& entry = entries[index - 1];
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::ThisExpr) {
      continue;
    }
    if (receiver == zc::none) {
      // Mirrors from(): an owner with no receiver publishes no binding. The
      // verifier must agree with the producer or every such module fails
      // verification.
      continue;
    }
    auto binding = StableThisBindingFact::from(owner.clone(), entry.path.clone(),
                                               ZC_ASSERT_NONNULL(receiver).clone());
    if (binding == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(binding)));
  }
  sortCanonical(expected);
  auto admitted = StableBindingSequenceBuilder<StableThisBindingFact>::from(zc::mv(expected));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == bindings;
}

const CanonicalSequence<StableThisBindingFact>& OwnerBodyReceiverProjection::bindings()
    const noexcept {
  return impl->bindings;
}

OwnerBodyDeferredMemberProjection::OwnerBodyDeferredMemberProjection(
    zc::Own<owner_body_query_detail::OwnerBodyDeferredMemberProjectionData>&& impl) noexcept
    : impl(zc::mv(impl)) {}

OwnerBodyDeferredMemberProjection::~OwnerBodyDeferredMemberProjection() noexcept(false) = default;
OwnerBodyDeferredMemberProjection::OwnerBodyDeferredMemberProjection(
    OwnerBodyDeferredMemberProjection&&) noexcept = default;
OwnerBodyDeferredMemberProjection& OwnerBodyDeferredMemberProjection::operator=(
    OwnerBodyDeferredMemberProjection&&) noexcept = default;

zc::Maybe<OwnerBodyDeferredMemberProjection> OwnerBodyDeferredMemberProjection::from(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return zc::none; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  zc::Vector<StableDeferredMemberFact> facts;
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::MemberExpression) {
      continue;
    }
    const auto& node = syntax.nodes()[entry.nodeIndex];
    auto base = node.childField(0);
    auto member = node.identifierField(1);
    auto access = memberAccessKind(node);
    if (base == zc::none || !ZC_ASSERT_NONNULL(base).present ||
        ZC_ASSERT_NONNULL(base).childCount != 1 || member == zc::none || access == zc::none) {
      return zc::none;
    }
    auto basePath = providerChildPath(entry.path, ZC_ASSERT_NONNULL(base).firstChildOrdinal);
    if (basePath == zc::none ||
        providerEntryAtPath(entries, ZC_ASSERT_NONNULL(basePath)) == zc::none) {
      return zc::none;
    }
    zc::Vector<LocalSyntaxPath> arguments;
    if (entry.parentIndex != kNoParent) {
      if (entry.parentIndex >= entries.size()) { return zc::none; }
      const auto& parentEntry = entries[entry.parentIndex];
      if (parentEntry.syntaxKind == ast::SyntaxKind::CallExpression) {
        const auto& parent = syntax.nodes()[parentEntry.nodeIndex];
        auto callee = parent.childField(0);
        auto typeArguments = parent.childField(1);
        if (callee == zc::none || typeArguments == zc::none || !ZC_ASSERT_NONNULL(callee).present) {
          return zc::none;
        }
        auto calleePath =
            providerChildPath(parentEntry.path, ZC_ASSERT_NONNULL(callee).firstChildOrdinal);
        if (calleePath == zc::none) { return zc::none; }
        if (ZC_ASSERT_NONNULL(calleePath) == entry.path) {
          for (uint32_t index = 0; index < ZC_ASSERT_NONNULL(typeArguments).childCount; ++index) {
            auto argumentPath = providerChildPath(
                parentEntry.path, ZC_ASSERT_NONNULL(typeArguments).firstChildOrdinal + index);
            if (argumentPath == zc::none ||
                providerEntryAtPath(entries, ZC_ASSERT_NONNULL(argumentPath)) == zc::none) {
              return zc::none;
            }
            arguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentPath)));
          }
        }
      }
    }
    zc::Vector<Namespace> namespaces;
    namespaces.add(Namespace::Value);
    auto expectedNamespaces =
        StableBindingSequenceBuilder<Namespace>::fromNonEmpty(zc::mv(namespaces));
    auto genericArguments = StableBindingSequenceBuilder<LocalSyntaxPath>::from(zc::mv(arguments));
    if (expectedNamespaces == zc::none || genericArguments == zc::none) { return zc::none; }
    auto fact = StableDeferredMemberFact::from(
        owner.clone(), entry.path.clone(), zc::mv(ZC_ASSERT_NONNULL(basePath)),
        ZC_ASSERT_NONNULL(access), zc::mv(ZC_ASSERT_NONNULL(member)),
        zc::mv(ZC_ASSERT_NONNULL(expectedNamespaces)), zc::mv(ZC_ASSERT_NONNULL(genericArguments)));
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::NamedTypeExpr) {
      continue;
    }
    const auto& node = syntax.nodes()[entry.nodeIndex];
    auto path = node.childField(0);
    auto arguments = node.childField(1);
    if (path == zc::none || arguments == zc::none || !ZC_ASSERT_NONNULL(path).present ||
        ZC_ASSERT_NONNULL(path).childCount != 1) {
      return zc::none;
    }
    auto basePath = providerChildPath(entry.path, ZC_ASSERT_NONNULL(path).firstChildOrdinal);
    auto baseEntry = basePath == zc::none
                         ? zc::Maybe<const OwnerBodySyntaxPathEntry&>()
                         : providerEntryAtPath(entries, ZC_ASSERT_NONNULL(basePath));
    if (baseEntry == zc::none ||
        ZC_ASSERT_NONNULL(baseEntry).syntaxKind != ast::SyntaxKind::ModulePath) {
      return zc::none;
    }
    const auto& pathNode = syntax.nodes()[ZC_ASSERT_NONNULL(baseEntry).nodeIndex];
    auto segments = pathNode.identifierListField(0);
    if (segments == zc::none || ZC_ASSERT_NONNULL(segments).size() < 2) { continue; }
    zc::Vector<LocalSyntaxPath> genericArguments(ZC_ASSERT_NONNULL(arguments).childCount);
    for (uint32_t index = 0; index < ZC_ASSERT_NONNULL(arguments).childCount; ++index) {
      auto argumentPath =
          providerChildPath(entry.path, ZC_ASSERT_NONNULL(arguments).firstChildOrdinal + index);
      if (argumentPath == zc::none ||
          providerEntryAtPath(entries, ZC_ASSERT_NONNULL(argumentPath)) == zc::none) {
        return zc::none;
      }
      genericArguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentPath)));
    }
    zc::Vector<Namespace> namespaces;
    namespaces.add(Namespace::Type);
    auto expectedNamespaces =
        StableBindingSequenceBuilder<Namespace>::fromNonEmpty(zc::mv(namespaces));
    auto admittedGenericArguments =
        StableBindingSequenceBuilder<LocalSyntaxPath>::from(zc::mv(genericArguments));
    if (expectedNamespaces == zc::none || admittedGenericArguments == zc::none) { return zc::none; }
    auto fact = StableDeferredMemberFact::from(
        owner.clone(), entry.path.clone(), zc::mv(ZC_ASSERT_NONNULL(basePath)),
        MemberAccessKind::Qualified, ZC_ASSERT_NONNULL(segments).back().clone(),
        zc::mv(ZC_ASSERT_NONNULL(expectedNamespaces)),
        zc::mv(ZC_ASSERT_NONNULL(admittedGenericArguments)));
    if (fact == zc::none) { return zc::none; }
    facts.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(facts);
  auto deferredMembers =
      StableBindingSequenceBuilder<StableDeferredMemberFact>::from(zc::mv(facts));
  if (deferredMembers == zc::none) { return zc::none; }
  return OwnerBodyDeferredMemberProjection(
      zc::heap<owner_body_query_detail::OwnerBodyDeferredMemberProjectionData>(
          owner_body_query_detail::OwnerBodyDeferredMemberProjectionData{
              zc::mv(ZC_ASSERT_NONNULL(deferredMembers))}));
}

bool OwnerBodyDeferredMemberProjection::verify(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const CanonicalSequence<StableDeferredMemberFact>& deferredMembers) {
  auto traversal = OwnerBodySyntaxTraversal::from(syntax);
  if (traversal == zc::none) { return false; }
  const auto entries = ZC_ASSERT_NONNULL(traversal).entries();
  const auto containsPath = [&](const LocalSyntaxPath& path) {
    for (const auto& entry : entries) {
      if (entry.path == path) { return true; }
    }
    return false;
  };
  zc::Vector<StableDeferredMemberFact> expected;
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::MemberExpression) {
      continue;
    }
    const auto& node = syntax.nodes()[entry.nodeIndex];
    auto base = node.childField(0);
    auto member = node.identifierField(1);
    auto access = memberAccessKind(node);
    if (base == zc::none || !ZC_ASSERT_NONNULL(base).present ||
        ZC_ASSERT_NONNULL(base).childCount != 1 || member == zc::none || access == zc::none) {
      return false;
    }
    auto basePath = verifierChildPath(entry.path, ZC_ASSERT_NONNULL(base).firstChildOrdinal);
    if (basePath == zc::none || !containsPath(ZC_ASSERT_NONNULL(basePath))) { return false; }
    zc::Vector<LocalSyntaxPath> arguments;
    if (entry.parentIndex != kNoParent) {
      if (entry.parentIndex >= entries.size()) { return false; }
      const auto& parentEntry = entries[entry.parentIndex];
      if (parentEntry.syntaxKind == ast::SyntaxKind::CallExpression) {
        const auto& parent = syntax.nodes()[parentEntry.nodeIndex];
        auto callee = parent.childField(0);
        auto typeArguments = parent.childField(1);
        if (callee == zc::none || typeArguments == zc::none || !ZC_ASSERT_NONNULL(callee).present) {
          return false;
        }
        auto calleePath =
            verifierChildPath(parentEntry.path, ZC_ASSERT_NONNULL(callee).firstChildOrdinal);
        if (calleePath == zc::none) { return false; }
        if (ZC_ASSERT_NONNULL(calleePath) == entry.path) {
          for (uint32_t index = 0; index < ZC_ASSERT_NONNULL(typeArguments).childCount; ++index) {
            auto argumentPath = verifierChildPath(
                parentEntry.path, ZC_ASSERT_NONNULL(typeArguments).firstChildOrdinal + index);
            if (argumentPath == zc::none || !containsPath(ZC_ASSERT_NONNULL(argumentPath))) {
              return false;
            }
            arguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentPath)));
          }
        }
      }
    }
    zc::Vector<Namespace> namespaces;
    namespaces.add(Namespace::Value);
    auto expectedNamespaces =
        StableBindingSequenceBuilder<Namespace>::fromNonEmpty(zc::mv(namespaces));
    auto genericArguments = StableBindingSequenceBuilder<LocalSyntaxPath>::from(zc::mv(arguments));
    if (expectedNamespaces == zc::none || genericArguments == zc::none) { return false; }
    auto fact = StableDeferredMemberFact::from(
        owner.clone(), entry.path.clone(), zc::mv(ZC_ASSERT_NONNULL(basePath)),
        ZC_ASSERT_NONNULL(access), zc::mv(ZC_ASSERT_NONNULL(member)),
        zc::mv(ZC_ASSERT_NONNULL(expectedNamespaces)), zc::mv(ZC_ASSERT_NONNULL(genericArguments)));
    if (fact == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  for (const auto& entry : entries) {
    if (entry.kind != DetachedModuleBodyNodeKind::Syntax ||
        entry.syntaxKind != ast::SyntaxKind::NamedTypeExpr) {
      continue;
    }
    const auto& node = syntax.nodes()[entry.nodeIndex];
    auto path = node.childField(0);
    auto arguments = node.childField(1);
    if (path == zc::none || arguments == zc::none || !ZC_ASSERT_NONNULL(path).present ||
        ZC_ASSERT_NONNULL(path).childCount != 1) {
      return false;
    }
    auto basePath = verifierChildPath(entry.path, ZC_ASSERT_NONNULL(path).firstChildOrdinal);
    zc::Maybe<const OwnerBodySyntaxPathEntry&> baseEntry;
    if (basePath != zc::none) {
      for (const auto& candidate : entries) {
        if (candidate.path == ZC_ASSERT_NONNULL(basePath)) {
          if (baseEntry != zc::none) { return false; }
          baseEntry = candidate;
        }
      }
    }
    if (baseEntry == zc::none ||
        ZC_ASSERT_NONNULL(baseEntry).syntaxKind != ast::SyntaxKind::ModulePath) {
      return false;
    }
    const auto& pathNode = syntax.nodes()[ZC_ASSERT_NONNULL(baseEntry).nodeIndex];
    auto segments = pathNode.identifierListField(0);
    if (segments == zc::none || ZC_ASSERT_NONNULL(segments).size() < 2) { continue; }
    zc::Vector<LocalSyntaxPath> genericArguments(ZC_ASSERT_NONNULL(arguments).childCount);
    for (uint32_t index = 0; index < ZC_ASSERT_NONNULL(arguments).childCount; ++index) {
      auto argumentPath =
          verifierChildPath(entry.path, ZC_ASSERT_NONNULL(arguments).firstChildOrdinal + index);
      if (argumentPath == zc::none || !containsPath(ZC_ASSERT_NONNULL(argumentPath))) {
        return false;
      }
      genericArguments.add(zc::mv(ZC_ASSERT_NONNULL(argumentPath)));
    }
    zc::Vector<Namespace> namespaces;
    namespaces.add(Namespace::Type);
    auto expectedNamespaces =
        StableBindingSequenceBuilder<Namespace>::fromNonEmpty(zc::mv(namespaces));
    auto admittedGenericArguments =
        StableBindingSequenceBuilder<LocalSyntaxPath>::from(zc::mv(genericArguments));
    if (expectedNamespaces == zc::none || admittedGenericArguments == zc::none) { return false; }
    auto fact = StableDeferredMemberFact::from(
        owner.clone(), entry.path.clone(), zc::mv(ZC_ASSERT_NONNULL(basePath)),
        MemberAccessKind::Qualified, ZC_ASSERT_NONNULL(segments).back().clone(),
        zc::mv(ZC_ASSERT_NONNULL(expectedNamespaces)),
        zc::mv(ZC_ASSERT_NONNULL(admittedGenericArguments)));
    if (fact == zc::none) { return false; }
    expected.add(zc::mv(ZC_ASSERT_NONNULL(fact)));
  }
  sortCanonical(expected);
  auto admitted = StableBindingSequenceBuilder<StableDeferredMemberFact>::from(zc::mv(expected));
  return admitted != zc::none && ZC_ASSERT_NONNULL(admitted) == deferredMembers;
}

const CanonicalSequence<StableDeferredMemberFact>&
OwnerBodyDeferredMemberProjection::deferredMembers() const noexcept {
  return impl->deferredMembers;
}

}  // namespace zomlang::compiler::binder
