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

#pragma once

#include "compiler/interface/module-interface.h"

namespace zomlang::compiler::interface::detail {

inline void append(zc::Vector<uint8_t>& output, zc::ArrayPtr<const uint8_t> bytes) {
  output.addAll(bytes);
}

inline bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  if (left.size() != right.size()) { return false; }
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index] != right[index]) { return false; }
  }
  return true;
}

inline zc::Maybe<identity::SourceSpan> cloneSpan(
    const zc::Maybe<identity::SourceSpan>& sourceSpan) {
  ZC_IF_SOME(value, sourceSpan) { return value.clone(); }
  return zc::none;
}

inline zc::Array<uint8_t> cloneBytes(zc::ArrayPtr<const uint8_t> bytes) {
  zc::Vector<uint8_t> result(bytes.size());
  result.addAll(bytes);
  return result.releaseAsArray();
}

inline void append(zc::Vector<uint8_t>& output, zc::Array<uint8_t>&& bytes) {
  output.addAll(bytes.asPtr());
}

inline bool canonicalLess(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] != right[index]) { return left[index] < right[index]; }
  }
  return left.size() < right.size();
}

}  // namespace zomlang::compiler::interface::detail

namespace zomlang::compiler::interface {

/// \brief One verified interface originating from any compilation unit.
///
/// Core library modules now go through the normal parser-binder-checker pipeline
/// and produce ordinary VerifiedModuleInterface objects, so no separate
/// toolchain-core wrapper is needed.
struct VerifiedInterfaceSource final {
  const VerifiedModuleInterface& interface;
};

}  // namespace zomlang::compiler::interface
