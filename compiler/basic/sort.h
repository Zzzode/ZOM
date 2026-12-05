// Copyright (c) 2024-2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include "zc/core/common.h"
#include "zc/core/vector.h"

// std:: required: zc has no stable sorting algorithm.
#include <algorithm>

namespace zomlang::compiler::basic {

namespace detail {

template <typename T, typename CompareIndex>
void applyStableOrder(zc::ArrayPtr<T> values, CompareIndex less) {
  zc::Vector<size_t> order(values.size());
  for (size_t index = 0; index < values.size(); ++index) { order.add(index); }
  std::sort(order.begin(), order.end(), [&](size_t left, size_t right) {
    if (less(left, right)) return true;
    if (less(right, left)) return false;
    return left < right;
  });

  // Apply each cycle in place. Restore the source index to mark a filled slot.
  for (size_t index = 0; index < values.size(); ++index) {
    if (order[index] == index) continue;
    auto saved = zc::mv(values[index]);
    size_t slot = index;
    while (order[slot] != index) {
      const auto source = order[slot];
      values[slot] = zc::mv(values[source]);
      order[slot] = slot;
      slot = source;
    }
    values[slot] = zc::mv(saved);
    order[slot] = slot;
  }
}

}  // namespace detail

/// \brief Orders the range while preserving the input order of equivalent elements.
/// \param values The mutable contiguous range.
/// \param less Strict weak ordering over the elements.
template <typename T, typename Compare>
void stableSort(zc::ArrayPtr<T> values, Compare less) {
  if (values.size() < 2) return;
  detail::applyStableOrder(
      values, [&](size_t left, size_t right) { return less(values[left], values[right]); });
}

/// \brief Sorts a mutable range stably, projecting each comparison key once.
/// \param values The mutable contiguous range.
/// \param project Computes a key from one element before any element moves.
/// \param less Strict weak ordering over the keys.
template <typename T, typename Project, typename Compare>
void stableSortByKey(zc::ArrayPtr<T> values, Project project, Compare less) {
  if (values.size() < 2) return;
  using Key = zc::Decay<decltype(project(zc::instance<const T&>()))>;
  zc::Vector<Key> keys(values.size());
  for (const auto& value : values.asConst()) { keys.add(project(value)); }
  detail::applyStableOrder(
      values, [&](size_t left, size_t right) { return less(keys[left], keys[right]); });
}

template <typename T, typename Project, typename Compare>
void stableSortByKey(zc::Vector<T>& values, Project project, Compare less) {
  stableSortByKey(values.asPtr(), project, less);
}

}  // namespace zomlang::compiler::basic
