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

#include "compiler/lexer/escape-sequences.h"

#include "compiler/syntax/utils.h"

namespace zomlang {
namespace compiler {
namespace lexer {

int32_t simpleEscapeValue(zc::byte c) {
  switch (c) {
    case 'b':
      return '\b';
    case 't':
      return '\t';
    case 'n':
      return '\n';
    case 'v':
      return '\v';
    case 'f':
      return '\f';
    case 'r':
      return '\r';
    case '\\':
      return '\\';
    case '\'':
      return '\'';
    case '"':
      return '"';
    default:
      return -1;
  }
}

UnicodeEscapeValue classifyUnicodeEscapeValue(zc::StringPtr hexDigits) {
  const uint32_t codePoint = parseHexValue(hexDigits);
  return UnicodeEscapeValue{codePoint, codePoint > 0x10FFFF,
                            codePoint >= 0xD800 && codePoint <= 0xDFFF};
}

}  // namespace lexer
}  // namespace compiler
}  // namespace zomlang
