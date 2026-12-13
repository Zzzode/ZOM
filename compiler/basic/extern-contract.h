// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "zc/core/string.h"

namespace zomlang::compiler::basic {

/// \brief Upper bound on physical arguments in a native external declaration.
inline constexpr uint32_t kMaxExternCallArguments = 64;

/// \brief Symbol prefix reserved for compiler-owned runtime declarations.
inline constexpr zc::StringPtr kRuntimeReferenceDomain = "__zom_"_zc;

/// \brief True for a portable C identifier admitted as an external symbol.
inline bool isCIdentifier(zc::StringPtr symbol) noexcept {
  const auto isLetter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  if (symbol.size() == 0 || !isLetter(symbol[0])) return false;
  for (char c : symbol) {
    if (!isLetter(c) && (c < '0' || c > '9')) return false;
  }
  return true;
}

}  // namespace zomlang::compiler::basic
