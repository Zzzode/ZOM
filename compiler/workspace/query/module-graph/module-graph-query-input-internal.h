// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/basic/sort.h"
#include "compiler/workspace/query/module-graph/module-graph-query-input.h"

namespace zomlang::compiler::workspace::module_graph_query::detail {

inline constexpr uint64_t kMaximumCanonicalInputSequenceRecords = UINT32_MAX;
inline constexpr uint64_t kMaximumCanonicalInputValueBytes = SIZE_MAX;

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;
bool sameCrate(const identity::CrateKey& left, const identity::CrateKey& right);
bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right);
bool sameSource(const identity::SourceFileKey& left, const identity::SourceFileKey& right);
zc::Array<uint8_t> frame(zc::StringPtr domain, zc::ArrayPtr<const uint8_t> payload);
zc::Maybe<zc::ArrayPtr<const uint8_t>> unframeCanonicalInput(zc::StringPtr domain,
                                                             zc::ArrayPtr<const uint8_t> bytes);
zc::Maybe<identity::CrateKey> decodeCrate(zc::ArrayPtr<const uint8_t> bytes);
zc::Maybe<identity::ModuleKey> decodeModule(zc::ArrayPtr<const uint8_t> bytes);
zc::Maybe<identity::SourceFileKey> decodeSource(zc::ArrayPtr<const uint8_t> bytes);
bool isCoreCrate(const identity::CrateKey& crate);

template <typename T, typename Bytes>
void sortByBytes(zc::Vector<T>& values, Bytes bytes) {
  basic::stableSortByKey(values, bytes, [](const auto& left, const auto& right) {
    return compareBytes(left, right) < 0;
  });
}

}  // namespace zomlang::compiler::workspace::module_graph_query::detail
