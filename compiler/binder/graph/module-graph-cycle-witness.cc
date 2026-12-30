// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/binder/graph/module-graph-cycle-witness.h"

#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "zc/core/debug.h"
#include "zc/core/string.h"

namespace zomlang::compiler::binder {
namespace {

constexpr zc::StringPtr kCycleWitnessDomain = "zom.module-graph-cycle-witness"_zc;
constexpr uint64_t kMaximumCycleEdges = 4096;
constexpr uint64_t kMaximumModuleKeyBytes = 64 * 1024;
constexpr uint64_t kMaximumRequestBytes = 1024 * 1024;
constexpr uint64_t kMaximumWitnessBytes = 128 * 1024 * 1024;

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

bool sameCrate(const identity::CrateKey& left, const identity::CrateKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

zc::Maybe<identity::ModuleKey> decodeModule(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumModuleKeyBytes) { return zc::none; }
  identity::CanonicalDecoder decoder(bytes);
  auto value = identity::ModuleKey::decodeCanonical(decoder);
  if (value == zc::none || !decoder.finished() ||
      ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

zc::Maybe<identity::ModuleResolutionKey> decodeRequest(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0 || bytes.size() > kMaximumRequestBytes) { return zc::none; }
  auto value = identity::ModuleResolutionKey::decodeCanonical(bytes);
  if (value == zc::none || ZC_ASSERT_NONNULL(value).encode().asPtr() != bytes) { return zc::none; }
  return zc::mv(ZC_ASSERT_NONNULL(value));
}

}  // namespace

ModuleGraphCycleEdge::ModuleGraphCycleEdge(identity::ModuleResolutionKey&& request,
                                           identity::ModuleKey&& dependency) noexcept
    : requestValue(zc::mv(request)), dependencyValue(zc::mv(dependency)) {}

zc::Maybe<ModuleGraphCycleEdge> ModuleGraphCycleEdge::from(identity::ModuleResolutionKey&& request,
                                                           identity::ModuleKey&& dependency) {
  if (!sameCrate(request.requester().crate(), dependency.crate())) { return zc::none; }
  return ModuleGraphCycleEdge(zc::mv(request), zc::mv(dependency));
}

ModuleGraphCycleEdge ModuleGraphCycleEdge::clone() const {
  return ModuleGraphCycleEdge(requestValue.clone(), dependencyValue.clone());
}

const identity::ModuleResolutionKey& ModuleGraphCycleEdge::request() const noexcept {
  return requestValue;
}

const identity::ModuleKey& ModuleGraphCycleEdge::dependency() const noexcept {
  return dependencyValue;
}

ModuleGraphCycleWitness::ModuleGraphCycleWitness(zc::Vector<ModuleGraphCycleEdge>&& edges) noexcept
    : edgeValues(zc::mv(edges)) {}

zc::Maybe<ModuleGraphCycleWitness> ModuleGraphCycleWitness::from(
    zc::Vector<ModuleGraphCycleEdge>&& edges) {
  if (edges.size() == 0 || edges.size() > kMaximumCycleEdges) { return zc::none; }
  for (const auto& edge : edges) {
    if (edge.request().dependencyKind() == identity::ModuleDependencyKind::Prelude) {
      return zc::none;
    }
  }
  for (size_t index = 0; index < edges.size(); ++index) {
    const auto& current = edges[index];
    const auto& next = edges[(index + 1) % edges.size()];
    if (!sameModule(current.dependency(), next.request().requester())) { return zc::none; }
    if (!sameCrate(current.dependency().crate(), current.request().requester().crate())) {
      return zc::none;
    }
    for (size_t prior = 0; prior < index; ++prior) {
      if (sameModule(edges[prior].request().requester(), current.request().requester())) {
        return zc::none;
      }
    }
  }
  ModuleGraphCycleWitness result(zc::mv(edges));
  if (result.encodeCanonical().size() > kMaximumWitnessBytes) { return zc::none; }
  return zc::mv(result);
}

zc::Maybe<ModuleGraphCycleWitness> ModuleGraphCycleWitness::decodeCanonical(
    zc::ArrayPtr<const uint8_t> bytes) {
  const size_t prefixSize = kCycleWitnessDomain.size() + 1;
  if (bytes.size() <= prefixSize || bytes.size() > kMaximumWitnessBytes ||
      bytes.slice(0, kCycleWitnessDomain.size()) != kCycleWitnessDomain.asBytes() ||
      bytes[kCycleWitnessDomain.size()] != 0) {
    return zc::none;
  }
  identity::CanonicalDecoder decoder(bytes.slice(prefixSize, bytes.size()));
  auto count = decoder.decodeSequenceSize(kMaximumCycleEdges);
  if (count == zc::none || ZC_ASSERT_NONNULL(count) == 0) { return zc::none; }
  zc::Vector<ModuleGraphCycleEdge> edges(static_cast<size_t>(ZC_ASSERT_NONNULL(count)));
  for (uint64_t index = 0; index < ZC_ASSERT_NONNULL(count); ++index) {
    auto requestBytes = decoder.decodeByteString(kMaximumRequestBytes);
    auto dependencyBytes = decoder.decodeByteString(kMaximumModuleKeyBytes);
    if (requestBytes == zc::none || dependencyBytes == zc::none) { return zc::none; }
    auto request = decodeRequest(ZC_ASSERT_NONNULL(requestBytes).asPtr());
    auto dependency = decodeModule(ZC_ASSERT_NONNULL(dependencyBytes).asPtr());
    if (request == zc::none || dependency == zc::none) { return zc::none; }
    auto edge = ModuleGraphCycleEdge::from(zc::mv(ZC_ASSERT_NONNULL(request)),
                                           zc::mv(ZC_ASSERT_NONNULL(dependency)));
    if (edge == zc::none) { return zc::none; }
    edges.add(zc::mv(ZC_ASSERT_NONNULL(edge)));
  }
  if (!decoder.finished()) { return zc::none; }
  auto result = from(zc::mv(edges));
  if (result == zc::none || ZC_ASSERT_NONNULL(result).encodeCanonical().asPtr() != bytes) {
    return zc::none;
  }
  return zc::mv(ZC_ASSERT_NONNULL(result));
}

ModuleGraphCycleWitness ModuleGraphCycleWitness::clone() const {
  zc::Vector<ModuleGraphCycleEdge> edges(edgeValues.size());
  for (const auto& edge : edgeValues) { edges.add(edge.clone()); }
  return ModuleGraphCycleWitness(zc::mv(edges));
}

zc::ArrayPtr<const ModuleGraphCycleEdge> ModuleGraphCycleWitness::edges() const noexcept {
  return edgeValues.asPtr();
}

const ModuleGraphCycleEdge& ModuleGraphCycleWitness::closingEdge() const noexcept {
  ZC_IREQUIRE(edgeValues.size() != 0, "cycle witness must contain a closing edge");
  return edgeValues.back();
}

bool ModuleGraphCycleWitness::usesForeignReexport() const noexcept {
  for (const auto& edge : edgeValues) {
    if (edge.request().dependencyKind() == identity::ModuleDependencyKind::ForeignReexport) {
      return true;
    }
  }
  return false;
}

zc::Array<uint8_t> ModuleGraphCycleWitness::encodeCanonical() const {
  identity::CanonicalEncoder payload;
  payload.encodeSequenceSize(edgeValues.size());
  for (const auto& edge : edgeValues) {
    const auto requestBytes = edge.request().encode();
    const auto dependencyBytes = edge.dependency().encode();
    payload.encodeByteString(requestBytes.asPtr());
    payload.encodeByteString(dependencyBytes.asPtr());
  }
  const auto encoded = payload.finish();
  auto result = zc::heapArray<uint8_t>(kCycleWitnessDomain.size() + 1 + encoded.size());
  size_t cursor = 0;
  for (const auto byte : kCycleWitnessDomain.asBytes()) { result[cursor++] = byte; }
  result[cursor++] = 0;
  for (const auto byte : encoded) { result[cursor++] = byte; }
  return result;
}

}  // namespace zomlang::compiler::binder
