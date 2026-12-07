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

#pragma once

#include <cstdint>

#include "compiler/basic/sort.h"
#include "compiler/binder/stable/stable-binding-codec.h"
#include "compiler/binder/surface/surface-owner-body-query.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::binder::owner_body_query_detail {

inline constexpr uint32_t kNoParent = UINT32_MAX;

/// \brief The syntactic construct that introduces a pattern binding.
enum class BindingIntroducer : uint8_t {
  None = 0,
  VariableDeclarator = 1,
  MatchArm = 2,
  ForIn = 3,
  ClosureParameter = 4
};

struct LookupCandidate final {
  StableBindingTargetKey binding;
  StableBindingTargetKey canonicalTarget;
  BindingOrigin origin;
};

struct LookupCandidates final {
  zc::Vector<LookupCandidate> values;
};

template <typename T>
void sortCanonical(zc::Vector<T>& values) {
  basic::stableSortByKey(
      values, StableBindingCodec<T>::encode, [](const auto& left, const auto& right) {
        return stable_binding_codec_detail::compareBytes(left.asPtr(), right.asPtr()) < 0;
      });
}

zc::Maybe<LocalSyntaxPath> providerChildPath(const LocalSyntaxPath& parent, uint32_t childIndex);

zc::Maybe<LocalSyntaxPath> verifierRootPath(uint32_t rootIndex);

zc::Maybe<LocalSyntaxPath> verifierChildPath(const LocalSyntaxPath& parent, uint32_t childIndex);

zc::Maybe<StableExplicitCaptureMode> explicitCaptureMode(const DetachedModuleBodyNode& node);

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right);

zc::Maybe<StableScopeOwnerKey> providerNodeScope(
    const LocalSyntaxPath& path, const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes);

zc::Maybe<StableScopeOwnerKey> verifierNodeScope(
    const LocalSyntaxPath& path, const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes);

zc::Maybe<size_t> entryAtPath(zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
                              const LocalSyntaxPath& path);

zc::Maybe<StableScopeOwnerKey> scopeParent(
    const StableScopeOwnerKey& scope, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableBodyScopeFact>& bodyScopes);

zc::Maybe<LookupCandidates> lexicalCandidates(
    const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& useScope,
    const identity::DeclaredDefinitionName& name, Namespace nameSpace,
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, size_t useIndex,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings);

zc::Maybe<StableScopeOwnerKey> verifierScopeParent(
    const StableScopeOwnerKey& scope, const BoundModuleSkeleton& skeleton,
    const CanonicalSequence<StableBodyScopeFact>& bodyScopes);

zc::Maybe<LookupCandidates> verifierLexicalCandidates(
    const StableOwnerBodyQueryKey& owner, const StableScopeOwnerKey& useScope,
    const identity::DeclaredDefinitionName& name, Namespace nameSpace,
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, size_t useIndex,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings);

zc::Maybe<StableCallableParameterQueryKey> providerReceiver(const StableOwnerBodyQueryKey& owner,
                                                            const BoundModuleSkeleton& skeleton);

zc::Maybe<StableCallableParameterQueryKey> verifierReceiver(const StableOwnerBodyQueryKey& owner,
                                                            const BoundModuleSkeleton& skeleton);

zc::Maybe<const OwnerBodySyntaxPathEntry&> providerEntryAtPath(
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries, const LocalSyntaxPath& path);

bool appendProviderCaptureItemFailures(
    const StableOwnerBodyQueryKey& owner, const ModuleBodySyntax& syntax,
    const BoundModuleSkeleton& skeleton, const CanonicalSequence<StableBodyScopeFact>& scopes,
    const CanonicalSequence<StableBodyNodeScopeFact>& nodeScopes,
    const CanonicalSequence<StableOwnerLocalBindingFact>& bindings,
    zc::ArrayPtr<const OwnerBodySyntaxPathEntry> entries,
    zc::Vector<StableFailedLookupFact>& failedLookups);

}  // namespace zomlang::compiler::binder::owner_body_query_detail
