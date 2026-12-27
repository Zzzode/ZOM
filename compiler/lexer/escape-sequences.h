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

#include <cstdint>

#include "zc/core/common.h"
#include "zc/core/string.h"

namespace zomlang {
namespace compiler {
namespace lexer {

enum class EscapeSequenceScanningFlags : uint8_t {
  String = 1 << 0,
  ReportErrors = 1 << 1,

  RegularExpression = 1 << 2,
  AnnexB = 1 << 3,
  AnyUnicodeMode = 1 << 4,
  AtomEscape = 1 << 5,

  ReportInvalidEscapeErrors = RegularExpression | ReportErrors,
  AllowExtendedUnicodeEscape = String | AnyUnicodeMode,
};

constexpr EscapeSequenceScanningFlags operator|(EscapeSequenceScanningFlags a,
                                                EscapeSequenceScanningFlags b) {
  return static_cast<EscapeSequenceScanningFlags>(static_cast<uint8_t>(a) |
                                                  static_cast<uint8_t>(b));
}

constexpr EscapeSequenceScanningFlags operator&(EscapeSequenceScanningFlags a,
                                                EscapeSequenceScanningFlags b) {
  return static_cast<EscapeSequenceScanningFlags>(static_cast<uint8_t>(a) &
                                                  static_cast<uint8_t>(b));
}

constexpr EscapeSequenceScanningFlags operator|=(EscapeSequenceScanningFlags& a,
                                                 EscapeSequenceScanningFlags b) {
  return a = a | b;
}

constexpr bool hasFlag(EscapeSequenceScanningFlags flags, EscapeSequenceScanningFlags flag) {
  return (static_cast<uint8_t>(flags) & static_cast<uint8_t>(flag)) != 0;
}

/// \brief Decode a single-character escape sequence.
/// \param c The escaped character byte.
/// \return The decoded byte value, or -1 when c is not a fixed escape.
int32_t simpleEscapeValue(zc::byte c);

/// \brief Decoded and range-classified Unicode escape payload.
struct UnicodeEscapeValue final {
  uint32_t codePoint;
  bool outOfRange;
  bool surrogate;
};

/// \brief Parse and classify a Unicode escape code point.
/// \param hexDigits The hexadecimal digits between the escape introducer and
/// terminator, or the four digits of a fixed escape.
/// \return The saturated parsed value with scalar-range and surrogate flags.
UnicodeEscapeValue classifyUnicodeEscapeValue(zc::StringPtr hexDigits);

}  // namespace lexer
}  // namespace compiler
}  // namespace zomlang
