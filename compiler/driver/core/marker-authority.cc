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

#include "compiler/driver/core/marker-authority.h"

#include "zc/core/debug.h"

namespace zomlang::compiler::driver::core {
namespace {

uint8_t roleTag(source::core::CoreSemanticRole role) { return static_cast<uint8_t>(role); }

size_t roleIndex(source::core::CoreSemanticRole role) noexcept {
  switch (role) {
    case source::core::CoreSemanticRole::Copy:
      return 0;
    case source::core::CoreSemanticRole::Linear:
      return 1;
    case source::core::CoreSemanticRole::Send:
      return 2;
    case source::core::CoreSemanticRole::Sync:
      return 3;
  }
  ZC_UNREACHABLE
}

bool isStandardRole(source::core::CoreSemanticRole role) {
  return role == source::core::CoreSemanticRole::Copy ||
         role == source::core::CoreSemanticRole::Linear ||
         role == source::core::CoreSemanticRole::Send ||
         role == source::core::CoreSemanticRole::Sync;
}

}  // namespace

struct VerifiedCoreStandardMarkerAuthority::Impl final {
  Impl(identity::SemanticContextBrand context, identity::ContextFingerprint&& fingerprint,
       zc::Vector<CoreStandardMarkerBinding>&& bindings) noexcept
      : context(context), fingerprint(zc::mv(fingerprint)), bindings(zc::mv(bindings)) {}

  identity::SemanticContextBrand context;
  identity::ContextFingerprint fingerprint;
  zc::Vector<CoreStandardMarkerBinding> bindings;
};

VerifiedCoreStandardMarkerAuthority::VerifiedCoreStandardMarkerAuthority(
    zc::Own<Impl>&& value) noexcept
    : impl(zc::mv(value)) {}
VerifiedCoreStandardMarkerAuthority::~VerifiedCoreStandardMarkerAuthority() noexcept(false) =
    default;
VerifiedCoreStandardMarkerAuthority::VerifiedCoreStandardMarkerAuthority(
    VerifiedCoreStandardMarkerAuthority&&) noexcept = default;
VerifiedCoreStandardMarkerAuthority& VerifiedCoreStandardMarkerAuthority::operator=(
    VerifiedCoreStandardMarkerAuthority&&) noexcept = default;

zc::Maybe<VerifiedCoreStandardMarkerAuthority> VerifiedCoreStandardMarkerAuthority::from(
    identity::SemanticContextBrand context, identity::ContextFingerprint&& fingerprint,
    zc::Vector<CoreStandardMarkerBinding>&& bindings) {
  if (!context.isValid() || bindings.size() != 4) { return zc::none; }
  // Insertion sort by role tag: four elements, and the tags are already a closed
  // set, so this keeps the canonical order without a general sort dependency.
  for (size_t index = 1; index < bindings.size(); ++index) {
    auto current = zc::mv(bindings[index]);
    size_t insertion = index;
    while (insertion > 0 && roleTag(current.role) < roleTag(bindings[insertion - 1].role)) {
      bindings[insertion] = zc::mv(bindings[insertion - 1]);
      --insertion;
    }
    bindings[insertion] = zc::mv(current);
  }
  for (size_t index = 0; index < bindings.size(); ++index) {
    const auto& binding = bindings[index];
    if (!isStandardRole(binding.role) || roleTag(binding.role) != index + 1 ||
        !binding.definition.isValid()) {
      return zc::none;
    }
    for (size_t other = 0; other < index; ++other) {
      if (bindings[other].definition == binding.definition || bindings[other].key == binding.key) {
        return zc::none;
      }
    }
  }
  return VerifiedCoreStandardMarkerAuthority(
      zc::heap<Impl>(context, zc::mv(fingerprint), zc::mv(bindings)));
}

identity::SemanticContextBrand VerifiedCoreStandardMarkerAuthority::context() const noexcept {
  return impl->context;
}

const identity::ContextFingerprint& VerifiedCoreStandardMarkerAuthority::fingerprint()
    const noexcept {
  return impl->fingerprint;
}

identity::DefId VerifiedCoreStandardMarkerAuthority::definition(
    source::core::CoreSemanticRole role) const noexcept {
  return impl->bindings[roleIndex(role)].definition;
}

const identity::DefinitionKey& VerifiedCoreStandardMarkerAuthority::key(
    source::core::CoreSemanticRole role) const noexcept {
  return impl->bindings[roleIndex(role)].key;
}

namespace {

zc::Maybe<checker::signature::MarkerPolicyReferenceConfiguration> buildReference(
    const source::core::CoreMarkerReferenceTemplateEntry& rule,
    const VerifiedCoreStandardMarkerAuthority& authority) {
  if (rule.rule.kind() == source::core::CoreMarkerReferenceTemplateRuleKind::Requires) {
    auto requiredRole = rule.rule.requiredRole();
    if (requiredRole == zc::none) { return zc::none; }
    return checker::signature::MarkerPolicyReferenceConfiguration{
        rule.mutability, authority.key(ZC_ASSERT_NONNULL(requiredRole)).clone()};
  }
  if (rule.rule.kind() != source::core::CoreMarkerReferenceTemplateRuleKind::Unconditional ||
      rule.rule.requiredRole() != zc::none) {
    return zc::none;
  }
  return checker::signature::MarkerPolicyReferenceConfiguration{rule.mutability, zc::none};
}

}  // namespace

zc::Maybe<checker::signature::MarkerPolicyConfiguration> buildMarkerPolicyConfiguration(
    const source::core::CoreStandardMarkerPolicyTemplate& policyTemplate,
    const VerifiedCoreStandardMarkerAuthority& authority) {
  zc::Vector<checker::signature::MarkerPolicyConfigurationEntry> entries(
      policyTemplate.entries().size() + 1);
  zc::Maybe<size_t> sendEntryIndex;
  for (const auto& entry : policyTemplate.entries()) {
    if (entry.role != source::core::CoreSemanticRole::Copy &&
        entry.role != source::core::CoreSemanticRole::Send) {
      return zc::none;
    }
    zc::Vector<checker::signature::MarkerStructuralSubject> subjects(
        entry.policy.structuralSubjects().size());
    for (const auto subject : entry.policy.structuralSubjects()) {
      subjects.add(static_cast<checker::signature::MarkerStructuralSubject>(subject));
    }
    zc::Vector<type::semantic::PrimitiveKind> primitives(entry.policy.builtinPrimitives().size());
    for (const auto primitive : entry.policy.builtinPrimitives()) { primitives.add(primitive); }
    zc::Vector<checker::signature::MarkerPolicyReferenceConfiguration> references(
        entry.policy.referenceRules().size());
    for (const auto& rule : entry.policy.referenceRules()) {
      auto reference = buildReference(rule, authority);
      if (reference == zc::none) { return zc::none; }
      references.add(zc::mv(ZC_ASSERT_NONNULL(reference)));
    }
    zc::Vector<type::semantic::Mutability> pointers(entry.policy.rawPointerMutabilities().size());
    for (const auto pointer : entry.policy.rawPointerMutabilities()) { pointers.add(pointer); }
    if (entry.role == source::core::CoreSemanticRole::Send) { sendEntryIndex = entries.size(); }
    entries.add(checker::signature::MarkerPolicyConfigurationEntry{
        authority.key(entry.role).clone(), zc::mv(subjects), zc::mv(primitives), zc::mv(references),
        zc::mv(pointers)});
  }
  if (sendEntryIndex == zc::none) { return zc::none; }
  // Sync is the Send policy under the Sync identity: the shared-reference rule
  // therefore demands `T: Sync` for both `&T: Send` and `&T: Sync`.
  auto syncEntry = entries[ZC_ASSERT_NONNULL(sendEntryIndex)].clone();
  syncEntry.marker = authority.key(source::core::CoreSemanticRole::Sync).clone();
  entries.add(zc::mv(syncEntry));
  return checker::signature::MarkerPolicyConfiguration::from(zc::mv(entries));
}

}  // namespace zomlang::compiler::driver::core
