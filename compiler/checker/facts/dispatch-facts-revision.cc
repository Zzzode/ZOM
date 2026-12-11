// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/sort.h"
#include "compiler/checker/facts/dispatch-facts-internal.h"

namespace zomlang::compiler::checker::dispatch {

namespace {
void append(zc::Vector<uint8_t>& output, zc::ArrayPtr<const uint8_t> bytes) {
  output.addAll(bytes);
}

void appendUint64(zc::Vector<uint8_t>& output, uint64_t value) {
  for (uint32_t index = 0; index < 8; ++index) {
    output.add(static_cast<uint8_t>((value >> (56U - index * 8U)) & 0xffU));
  }
}

void appendByteString(zc::Vector<uint8_t>& output, zc::ArrayPtr<const uint8_t> bytes) {
  appendUint64(output, bytes.size());
  append(output, bytes);
}

}  // namespace

namespace detail {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  return left.size() == right.size() && !lessBytes(left, right) && !lessBytes(right, left);
}

namespace {

checked::CoercionStep cloneCoercionStep(const checked::CoercionStep& step) {
  const auto& value = step.variant();
  if (value.is<checked::NeverToStep>()) return checked::CoercionStep(checked::NeverToStep{});
  if (value.is<checked::ToAnyStep>()) return checked::CoercionStep(checked::ToAnyStep{});
  if (value.is<checked::ReborrowSharedStep>()) {
    return checked::CoercionStep(checked::ReborrowSharedStep{});
  }
  if (value.is<checked::ReferenceToRawConstStep>()) {
    return checked::CoercionStep(checked::ReferenceToRawConstStep{});
  }
  if (value.is<checked::ReferenceToRawMutableStep>()) {
    return checked::CoercionStep(checked::ReferenceToRawMutableStep{});
  }
  if (value.is<checked::RawMutToConstStep>()) {
    return checked::CoercionStep(checked::RawMutToConstStep{});
  }
  if (value.is<checked::UnionInjectStep>()) {
    return checked::CoercionStep(value.get<checked::UnionInjectStep>());
  }
  if (value.is<checked::DynEraseStep>()) {
    const auto& erase = value.get<checked::DynEraseStep>();
    zc::Vector<identity::SemanticTypeId> arguments(erase.interface.arguments.size());
    for (const auto argument : erase.interface.arguments) arguments.add(argument);
    return checked::CoercionStep(checked::DynEraseStep{
        checked::InterfaceInstantiation{erase.interface.interface, zc::mv(arguments)}, erase.impl,
        erase.witnesses});
  }
  const auto& upcast = value.get<checked::DynUpcastStep>();
  zc::Vector<identity::DefId> path(upcast.path.size());
  for (const auto definition : upcast.path) path.add(definition);
  return checked::CoercionStep(checked::DynUpcastStep{zc::mv(path)});
}

checked::CoercionAdjustment cloneCoercion(const checked::CoercionAdjustment& adjustment) {
  zc::Vector<checked::CoercionStep> steps(adjustment.steps.size());
  for (const auto& step : adjustment.steps) steps.add(cloneCoercionStep(step));
  return checked::CoercionAdjustment{adjustment.site, adjustment.source, adjustment.destination,
                                     zc::mv(steps), adjustment.sourceSpan.clone()};
}

}  // namespace

zc::Maybe<checked::CoercionAdjustment> cloneCoercion(
    const zc::Maybe<checked::CoercionAdjustment>& adjustment) {
  ZC_IF_SOME(value, adjustment) { return cloneCoercion(value); }
  return zc::none;
}

}  // namespace detail

DispatchFactsRevision::DispatchFactsRevision(const identity::Sha256Digest& digest) noexcept
    : value(digest) {}
const identity::Sha256Digest& DispatchFactsRevision::digest() const noexcept { return value; }

zc::Maybe<DispatchFactsRevision> DispatchFactsRevision::computeFramed(
    const identity::Sha256Digest& contextFingerprint, zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checked::CheckedFactsRevision& checkedFactsRevision,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> completeCanonicalRecords) {
  return computeFramedDigest(contextFingerprint, expandedModuleKey, checkedFactsRevision.digest(),
                             completeCanonicalRecords);
}

zc::Maybe<DispatchFactsRevision> DispatchFactsRevision::computeFramedDigest(
    const identity::Sha256Digest& contextFingerprint, zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const identity::Sha256Digest& checkedFactsRevision,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> completeCanonicalRecords) {
  if (expandedModuleKey.size() == 0) return zc::none;
  zc::Vector<zc::ArrayPtr<const uint8_t>> sorted(completeCanonicalRecords.size());
  for (const auto record : completeCanonicalRecords) {
    if (record.size() == 0) return zc::none;
    sorted.add(record);
  }
  basic::stableSort(sorted.asPtr(), [&](const auto& left, const auto& right) {
    return detail::lessBytes(left, right);
  });
  for (size_t index = 1; index < sorted.size(); ++index) {
    if (detail::sameBytes(sorted[index - 1], sorted[index])) return zc::none;
  }

  zc::Vector<uint8_t> preimage;
  constexpr zc::StringPtr domain = "zom.dispatch-facts-revision"_zcc;
  for (const auto character : domain) preimage.add(static_cast<uint8_t>(character));
  preimage.add(0);
  append(preimage, contextFingerprint.bytes());
  appendByteString(preimage, expandedModuleKey);
  append(preimage, checkedFactsRevision.bytes());
  appendUint64(preimage, sorted.size());
  for (const auto record : sorted) appendByteString(preimage, record);
  ZC_IF_SOME(digest, identity::sha256(preimage.asPtr())) { return DispatchFactsRevision(digest); }
  return zc::none;
}

}  // namespace zomlang::compiler::checker::dispatch
