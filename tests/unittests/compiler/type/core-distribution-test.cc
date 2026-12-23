// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/type/core-distribution.h"

#include "zc/ztest/test.h"

namespace zomlang::compiler::source::core {
namespace {

zc::Vector<CoreMarkerStructuralSubject> structuralSubjects() {
  zc::Vector<CoreMarkerStructuralSubject> subjects(6);
  subjects.add(CoreMarkerStructuralSubject::Tuple);
  subjects.add(CoreMarkerStructuralSubject::Object);
  subjects.add(CoreMarkerStructuralSubject::FixedArray);
  subjects.add(CoreMarkerStructuralSubject::NominalStruct);
  subjects.add(CoreMarkerStructuralSubject::NominalEnum);
  subjects.add(CoreMarkerStructuralSubject::Union);
  return zc::mv(subjects);
}

zc::Vector<type::semantic::PrimitiveKind> builtinPrimitives() {
  zc::Vector<type::semantic::PrimitiveKind> primitives(18);
  for (uint8_t tag = static_cast<uint8_t>(type::semantic::PrimitiveKind::I8);
       tag <= static_cast<uint8_t>(type::semantic::PrimitiveKind::Never); ++tag) {
    primitives.add(static_cast<type::semantic::PrimitiveKind>(tag));
  }
  primitives.add(type::semantic::PrimitiveKind::Null);
  return zc::mv(primitives);
}

CoreMarkerPolicyTemplate copyPolicy() {
  zc::Vector<CoreMarkerReferenceTemplateEntry> references(1);
  references.add(CoreMarkerReferenceTemplateEntry{
      type::semantic::Mutability::Const, CoreMarkerReferenceTemplateRule::unconditional()});
  zc::Vector<type::semantic::Mutability> pointers(2);
  pointers.add(type::semantic::Mutability::Const);
  pointers.add(type::semantic::Mutability::Mutable);
  auto policy = CoreMarkerPolicyTemplate::from(structuralSubjects(), builtinPrimitives(),
                                               zc::mv(references), zc::mv(pointers));
  return zc::mv(ZC_REQUIRE_NONNULL(policy));
}

CoreMarkerPolicyTemplate sendPolicy(CoreMarkerReferenceTemplateRule&& referenceRule,
                                    size_t rawPointerCount) {
  zc::Vector<CoreMarkerReferenceTemplateEntry> references(1);
  references.add(
      CoreMarkerReferenceTemplateEntry{type::semantic::Mutability::Const, zc::mv(referenceRule)});
  zc::Vector<type::semantic::Mutability> pointers(rawPointerCount);
  if (rawPointerCount > 0) { pointers.add(type::semantic::Mutability::Const); }
  if (rawPointerCount > 1) { pointers.add(type::semantic::Mutability::Mutable); }
  auto policy = CoreMarkerPolicyTemplate::from(structuralSubjects(), builtinPrimitives(),
                                               zc::mv(references), zc::mv(pointers));
  return zc::mv(ZC_REQUIRE_NONNULL(policy));
}

}  // namespace

ZC_TEST("initialCoreMarkerPolicyTemplate carries Copy and Send and round-trips") {
  auto policyTemplate = initialCoreMarkerPolicyTemplate();
  ZC_REQUIRE(policyTemplate != zc::none);
  const auto& entries = ZC_REQUIRE_NONNULL(policyTemplate).entries();
  ZC_REQUIRE(entries.size() == 2);
  ZC_EXPECT(entries[0].role == CoreSemanticRole::Copy);
  ZC_EXPECT(entries[1].role == CoreSemanticRole::Send);

  const auto sendRules = entries[1].policy.referenceRules();
  ZC_REQUIRE(sendRules.size() == 1);
  ZC_EXPECT(sendRules[0].mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(sendRules[0].rule.kind() == CoreMarkerReferenceTemplateRuleKind::Requires);
  ZC_REQUIRE(sendRules[0].rule.requiredRole() != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(sendRules[0].rule.requiredRole()) == CoreSemanticRole::Sync);
  ZC_EXPECT(entries[1].policy.rawPointerMutabilities().size() == 0);

  const auto encoded = ZC_REQUIRE_NONNULL(policyTemplate).encode();
  auto decoded = CoreStandardMarkerPolicyTemplate::decodeCanonical(encoded.asPtr());
  ZC_REQUIRE(decoded != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(decoded).revision() ==
            ZC_REQUIRE_NONNULL(policyTemplate).revision());
  ZC_EXPECT(ZC_REQUIRE_NONNULL(decoded).entries().size() == 2);
}

ZC_TEST("CoreStandardMarkerPolicyTemplate rejects a Copy-only template") {
  zc::Vector<CoreMarkerPolicyTemplateEntry> entries(1);
  entries.add(CoreMarkerPolicyTemplateEntry{CoreSemanticRole::Copy, copyPolicy()});
  ZC_EXPECT(CoreStandardMarkerPolicyTemplate::from(zc::mv(entries)) == zc::none);
}

ZC_TEST("CoreStandardMarkerPolicyTemplate rejects a Send policy that admits raw pointers") {
  zc::Vector<CoreMarkerPolicyTemplateEntry> entries(2);
  entries.add(CoreMarkerPolicyTemplateEntry{CoreSemanticRole::Copy, copyPolicy()});
  entries.add(CoreMarkerPolicyTemplateEntry{
      CoreSemanticRole::Send,
      sendPolicy(CoreMarkerReferenceTemplateRule::required(CoreSemanticRole::Sync), 2)});
  ZC_EXPECT(CoreStandardMarkerPolicyTemplate::from(zc::mv(entries)) == zc::none);
}

ZC_TEST("CoreStandardMarkerPolicyTemplate rejects a Send policy requiring another marker") {
  zc::Vector<CoreMarkerPolicyTemplateEntry> entries(2);
  entries.add(CoreMarkerPolicyTemplateEntry{CoreSemanticRole::Copy, copyPolicy()});
  entries.add(CoreMarkerPolicyTemplateEntry{
      CoreSemanticRole::Send,
      sendPolicy(CoreMarkerReferenceTemplateRule::required(CoreSemanticRole::Linear), 0)});
  ZC_EXPECT(CoreStandardMarkerPolicyTemplate::from(zc::mv(entries)) == zc::none);
}

ZC_TEST("CoreStandardMarkerPolicyTemplate rejects a Send policy with no reference rule") {
  zc::Vector<CoreMarkerReferenceTemplateEntry> references(0);
  zc::Vector<type::semantic::Mutability> pointers(0);
  auto policy = CoreMarkerPolicyTemplate::from(structuralSubjects(), builtinPrimitives(),
                                               zc::mv(references), zc::mv(pointers));
  ZC_REQUIRE(policy != zc::none);
  zc::Vector<CoreMarkerPolicyTemplateEntry> entries(2);
  entries.add(CoreMarkerPolicyTemplateEntry{CoreSemanticRole::Copy, copyPolicy()});
  entries.add(
      CoreMarkerPolicyTemplateEntry{CoreSemanticRole::Send, zc::mv(ZC_REQUIRE_NONNULL(policy))});
  ZC_EXPECT(CoreStandardMarkerPolicyTemplate::from(zc::mv(entries)) == zc::none);
}

}  // namespace zomlang::compiler::source::core
