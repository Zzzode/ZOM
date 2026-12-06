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

#include "compiler/syntax/kinds.h"
#include "compiler/syntax/unicode-data.h"
#include "compiler/syntax/utils.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lexer {

ZC_TEST("Lexical utilities distinguish keywords from identifiers and punctuation") {
  ZC_EXPECT(isKeyword(ast::SyntaxKind::FnKeyword));
  ZC_EXPECT(!isKeyword(ast::SyntaxKind::Identifier));
  ZC_EXPECT(isIdentifierOrKeyword(ast::SyntaxKind::Identifier));
  ZC_EXPECT(!isIdentifierOrKeyword(ast::SyntaxKind::LeftParen));
}

ZC_TEST("Unicode identifier tables distinguish start and continuation code points") {
  constexpr uint32_t greekAlpha = 0x03B1;
  constexpr uint32_t combiningAcuteAccent = 0x0301;
  constexpr uint32_t surrogate = 0xD800;

  ZC_EXPECT(isIdStart(greekAlpha));
  ZC_EXPECT(isIdPart(greekAlpha));
  ZC_EXPECT(!isIdStart(combiningAcuteAccent));
  ZC_EXPECT(isIdPart(combiningAcuteAccent));
  ZC_EXPECT(!isIdPart(surrogate));
  ZC_EXPECT(isIdentifierStart(greekAlpha));
  ZC_EXPECT(!isIdentifierStart(combiningAcuteAccent));
  ZC_EXPECT(isIdentifierPart(combiningAcuteAccent));
}

}  // namespace zomlang::compiler::lexer
