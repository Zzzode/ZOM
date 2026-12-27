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

#include "compiler/diagnostics/fact/source-diagnostic-sink.h"
#include "compiler/lexer/lexer.h"
#include "compiler/source/manager.h"
#include "tests/unittests/compiler/lexer/utils.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace compiler {
namespace lexer {

ZC_TEST("LexerLiteralTest.StringLiterals") {
  // Case 1: Empty double-quoted string
  {
    auto tokens = tokenize("\"\""_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == ""_zc);
  }

  // Case 2: Empty single-quoted literal is recoverable but invalid
  {
    auto diagnosticEngine = zc::heap<CapturedLexerDiagnostics>();

    auto tokens = tokenize("''"_zc, *diagnosticEngine);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == ""_zc);
    ZC_EXPECT(diagnosticEngine->hasErrors());
  }

  // Case 3: Simple double-quoted string
  {
    auto tokens = tokenize("\"hello\""_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "hello"_zc);
  }

  // Case 4: Single-quoted character literal uses the CharacterLiteral token
  {
    auto tokens = tokenize("'w'"_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::CharacterLiteral));
    ZC_EXPECT(tokens[0].getValue() == "w"_zc);
  }

  // Case 5: Escaped quotes
  {
    auto tokens = tokenize("\"\\\"\""_zc);  // "\""
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "\""_zc);

    auto tokens2 = tokenize("'\\''"_zc);  // '\''
    ZC_EXPECT(tokens2.size() == 2);
    ZC_EXPECT(tokens2[0].is(ast::SyntaxKind::CharacterLiteral));
    ZC_EXPECT(tokens2[0].getValue() == "'"_zc);
  }

  // Case 6: Mixed quotes
  {
    auto tokens = tokenize("\"'\""_zc);  // "'"
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "'"_zc);

    auto tokens2 = tokenize("'\"'"_zc);  // '"'
    ZC_EXPECT(tokens2.size() == 2);
    ZC_EXPECT(tokens2[0].is(ast::SyntaxKind::CharacterLiteral));
    ZC_EXPECT(tokens2[0].getValue() == "\""_zc);
  }

  // Case 7: Common escapes
  {
    auto tokens = tokenize("\"\\n\\t\\r\\\\\""_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "\n\t\r\\"_zc);
  }

  // Case 8: Unicode escape
  {
    // \u0041 is 'A'
    auto tokens = tokenize("\"\\u0041\""_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "A"_zc);
  }

  // Case 9: Unicode content in string literal
  {
    auto tokens = tokenize("\"hello \xC3\xA9 world\""_zc);  // "hello e with acute"
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "hello \xC3\xA9 world"_zc);
  }

  // Case 10: Unicode character literal (single multi-byte scalar)
  {
    auto tokens = tokenize("'\xC3\xA9'"_zc);  // e with acute
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::CharacterLiteral));
    ZC_EXPECT(tokens[0].getValue() == "\xC3\xA9"_zc);
  }

  // Case 11: CJK character literal
  {
    auto tokens = tokenize("'\xE4\xB8\xAD'"_zc);  // CJK ideograph
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::CharacterLiteral));
    ZC_EXPECT(tokens[0].getValue() == "\xE4\xB8\xAD"_zc);
  }

  // Case 12: Empty single-quoted literal (invalid - empty)
  {
    auto diags = zc::heap<CapturedLexerDiagnostics>();
    auto tokens = tokenize("''"_zc, *diags);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == ""_zc);
    ZC_EXPECT(diags->hasErrors());
  }

  // Case 13: Multi-scalar single-quoted literal (invalid - multiple code points)
  {
    auto diags = zc::heap<CapturedLexerDiagnostics>();
    auto tokens = tokenize("'ab'"_zc, *diags);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(diags->hasErrors());
  }
}

ZC_TEST("LexerLiteralTest.MultiCharacterSingleQuotedLiteralReportsError") {
  auto diagnosticEngine = zc::heap<CapturedLexerDiagnostics>();

  auto tokens = tokenize("'world'"_zc, *diagnosticEngine);

  ZC_EXPECT(tokens.size() == 2);
  ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
  ZC_EXPECT(diagnosticEngine->hasErrors());
}

ZC_TEST("LexerLiteralTest.RejectsUnknownStringEscape") {
  auto diagnosticEngine = zc::heap<CapturedLexerDiagnostics>();

  auto tokens = tokenize("\"\\q\""_zc, *diagnosticEngine);
  ZC_REQUIRE(tokens.size() == 2);
  ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
  ZC_EXPECT(tokens[0].hasFlag(TokenFlags::ContainsInvalidEscape));
  ZC_REQUIRE(diagnosticEngine->diagnostics().size() == 1);
  ZC_EXPECT(diagnosticEngine->diagnostics()[0].code ==
            diagnostics::DiagID::EscapeSequenceNotAllowed);
}

ZC_TEST("LexerLiteralTest.AcceptsEveryLineContinuation") {
  const zc::StringPtr sources[] = {
      "\"left\\\nright\""_zc,           "\"left\\\r\nright\""_zc,         "\"left\\\rright\""_zc,
      "\"left\\\xE2\x80\xA8right\""_zc, "\"left\\\xE2\x80\xA9right\""_zc,
  };
  for (const auto source : sources) {
    auto tokens = tokenize(source);
    ZC_REQUIRE(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    ZC_EXPECT(tokens[0].getValue() == "leftright"_zc);
    ZC_EXPECT(!tokens[0].hasFlag(TokenFlags::ContainsInvalidEscape));
  }
}

ZC_TEST("LexerLiteralTest.OctalEscapeSequence") {
  auto diagnosticEngine = zc::heap<CapturedLexerDiagnostics>();

  // Test case from user query: \47
  // In TypeScript:
  // parseInt("47", 8) -> 39 (0x27)
  // \x27 is '
  // Error message should use \x27

  // First run to check for errors
  tokenize("\"\\47\"", *diagnosticEngine);
  ZC_EXPECT(diagnosticEngine->hasErrors());

  // Re-lex to trigger diagnostic again
  tokenize("\"\\47\"", *diagnosticEngine);

  // \47 -> 39 decimal -> 0x27 hex
  // Expected hex string in error: "27" (or "\\x27" depending on how it's formatted in the
  // diagnostic) The diagnostic format is: "Octal escape sequences are not allowed. Use the syntax
  // '\\x{0}'" So the argument should be "27".

  // If the current implementation is incorrect, it might be parsing "47" as decimal or doing
  // something else. TypeScript does `parseInt("47", 8)` which is 39. 39 in hex is 27.

  ZC_REQUIRE(diagnosticEngine->diagnostics().size() == 2);
  const auto& captured = diagnosticEngine->diagnostics()[1];
  ZC_REQUIRE(captured.code == diagnostics::DiagID::OctalEscapeSequencesNotAllowed);
  ZC_REQUIRE(captured.arguments.size() == 1);
  ZC_EXPECT(captured.arguments[0] == "27");
}

ZC_TEST("LexerLiteralTest.TemplateLiterals") {
  // NoSubstitutionTemplateLiteral
  {
    auto tokens = tokenize("`hello world`"_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::NoSubstitutionTemplateLiteral));
    ZC_EXPECT(tokens[0].getValue() == "hello world"_zc);
  }

  // TemplateHead
  {
    auto tokens = tokenize("`hello ${"_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[0].getValue() == "hello "_zc);
  }

  // TemplateExpression
  {
    auto tokens = tokenize("`hello ${name}`"_zc);
    ZC_EXPECT(tokens.size() == 4);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[0].getValue() == "hello "_zc);
    ZC_EXPECT(tokens[1].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[1].getValue() == "name"_zc);
    ZC_EXPECT(tokens[2].is(ast::SyntaxKind::TemplateTail));
    ZC_EXPECT(tokens[2].getValue() == ""_zc);
  }

  // NestedTemplateExpression
  {
    auto tokens = tokenize("`outer ${`inner ${value}`}`"_zc);
    ZC_EXPECT(tokens.size() == 6);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[0].getValue() == "outer "_zc);
    ZC_EXPECT(tokens[1].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[1].getValue() == "inner "_zc);
    ZC_EXPECT(tokens[2].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[2].getValue() == "value"_zc);
    ZC_EXPECT(tokens[3].is(ast::SyntaxKind::TemplateTail));
    ZC_EXPECT(tokens[3].getValue() == ""_zc);
    ZC_EXPECT(tokens[4].is(ast::SyntaxKind::TemplateTail));
    ZC_EXPECT(tokens[4].getValue() == ""_zc);
  }

  // TemplateSubstitutionBraceDepth
  {
    auto tokens = tokenize("`value ${call({ nested: value })} tail`"_zc);
    ZC_EXPECT(tokens.size() == 11);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[0].getValue() == "value "_zc);
    ZC_EXPECT(tokens[1].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[1].getValue() == "call"_zc);
    ZC_EXPECT(tokens[2].is(ast::SyntaxKind::LeftParen));
    ZC_EXPECT(tokens[3].is(ast::SyntaxKind::LeftBrace));
    ZC_EXPECT(tokens[4].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[4].getValue() == "nested"_zc);
    ZC_EXPECT(tokens[5].is(ast::SyntaxKind::Colon));
    ZC_EXPECT(tokens[6].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[6].getValue() == "value"_zc);
    ZC_EXPECT(tokens[7].is(ast::SyntaxKind::RightBrace));
    ZC_EXPECT(tokens[8].is(ast::SyntaxKind::RightParen));
    ZC_EXPECT(tokens[9].is(ast::SyntaxKind::TemplateTail));
    ZC_EXPECT(tokens[9].getValue() == " tail"_zc);
  }

  // EmptyTemplateLiteral
  {
    auto tokens = tokenize("``"_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::NoSubstitutionTemplateLiteral));
    ZC_EXPECT(tokens[0].getValue() == ""_zc);
  }

  // MultilineTemplateLiteral
  {
    auto tokens = tokenize("`line1\nline2`"_zc);
    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::NoSubstitutionTemplateLiteral));
    ZC_EXPECT(tokens[0].getValue() == "line1\nline2"_zc);
  }

  // UnterminatedTemplateLiteral
  {
    auto diags = zc::heap<CapturedLexerDiagnostics>();
    auto tokens = tokenize("`hello"_zc, diags.get());

    ZC_EXPECT(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::NoSubstitutionTemplateLiteral));
    ZC_EXPECT(tokens[0].hasFlag(TokenFlags::Unterminated));
    ZC_EXPECT(tokens[0].getValue() == "hello"_zc);
    ZC_EXPECT(diags->hasErrors());
  }

  // MultipleSubstitutions: `${a} + ${b} = ${c}`
  {
    auto tokens = tokenize("`${a} + ${b} = ${c}`"_zc);
    // Expected: TemplateHead(""), Identifier(a), TemplateMiddle(" + "),
    //           Identifier(b), TemplateMiddle(" = "), Identifier(c), TemplateTail(""), EOF
    ZC_EXPECT(tokens.size() == 8);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[0].getValue() == ""_zc);
    ZC_EXPECT(tokens[1].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[1].getValue() == "a"_zc);
    ZC_EXPECT(tokens[2].is(ast::SyntaxKind::TemplateMiddle));
    ZC_EXPECT(tokens[2].getValue() == " + "_zc);
    ZC_EXPECT(tokens[3].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[3].getValue() == "b"_zc);
    ZC_EXPECT(tokens[4].is(ast::SyntaxKind::TemplateMiddle));
    ZC_EXPECT(tokens[4].getValue() == " = "_zc);
    ZC_EXPECT(tokens[5].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[5].getValue() == "c"_zc);
    ZC_EXPECT(tokens[6].is(ast::SyntaxKind::TemplateTail));
    ZC_EXPECT(tokens[6].getValue() == ""_zc);
    ZC_EXPECT(tokens[7].is(ast::SyntaxKind::EndOfFile));
  }

  // ObjectLiteralInSubstitution: `${{x: 1}}`
  {
    auto tokens = tokenize("`${{x: 1}}`"_zc);
    // The outer braces are template delimiters, inner braces are object literal.
    // Expected: TemplateHead(""), LeftBrace, Identifier(x), Colon,
    //           IntegerLiteral(1), RightBrace, TemplateTail(""), EOF
    ZC_EXPECT(tokens.size() == 8);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::TemplateHead));
    ZC_EXPECT(tokens[0].getValue() == ""_zc);
    ZC_EXPECT(tokens[1].is(ast::SyntaxKind::LeftBrace));
    ZC_EXPECT(tokens[2].is(ast::SyntaxKind::Identifier));
    ZC_EXPECT(tokens[2].getValue() == "x"_zc);
    ZC_EXPECT(tokens[3].is(ast::SyntaxKind::Colon));
    ZC_EXPECT(tokens[4].is(ast::SyntaxKind::IntegerLiteral));
    ZC_EXPECT(tokens[4].getValue() == "1"_zc);
    ZC_EXPECT(tokens[5].is(ast::SyntaxKind::RightBrace));
    ZC_EXPECT(tokens[6].is(ast::SyntaxKind::TemplateTail));
    ZC_EXPECT(tokens[6].getValue() == ""_zc);
    ZC_EXPECT(tokens[7].is(ast::SyntaxKind::EndOfFile));
  }
}

namespace {

struct CapturedEscapeExpectation final {
  diagnostics::DiagID code;
  unsigned offset;
  unsigned length;
};

}  // namespace

ZC_TEST("LexerLiteralTest.RejectsInvalidEscapePayloadsWithExactSpans") {
  const auto expectEscapes = [](zc::StringPtr source,
                                zc::ArrayPtr<const CapturedEscapeExpectation> expected) {
    auto& sourceManager = getSourceManager();
    auto bufferId = sourceManager.addMemBufferCopy(source.asBytes(), "test.zom");
    basic::StringPool stringPool;
    CapturedLexerDiagnostics sink;
    Lexer lexer(sourceManager, sink, basic::LangOptions(), stringPool, bufferId);
    Token token;
    do { lexer.lex(token); } while (token.getKind() != ast::SyntaxKind::EndOfFile);
    const auto captured = sink.diagnostics();
    ZC_REQUIRE(captured.size() == expected.size());
    for (size_t index = 0; index < expected.size(); ++index) {
      ZC_EXPECT(captured[index].code == expected[index].code);
      ZC_REQUIRE(captured[index].highlights.size() == 1);
      ZC_EXPECT(captured[index].highlights[0].getStart() ==
                sourceManager.getLocForOffset(bufferId, expected[index].offset));
      ZC_EXPECT(captured[index].highlights[0].length() == expected[index].length);
    }
  };

  const CapturedEscapeExpectation singleHighByte[] = {
      {diagnostics::DiagID::InvalidUtf8Escape, 1, 4}};
  for (const auto source :
       {"\"\\xFF\""_zc, "\"\\x80\""_zc, "\"\\xff\""_zc, "'\\x80'"_zc, "`\\xFF`"_zc}) {
    expectEscapes(source, zc::arrayPtr(singleHighByte));
  }

  const CapturedEscapeExpectation twoHighBytes[] = {{diagnostics::DiagID::InvalidUtf8Escape, 1, 4},
                                                    {diagnostics::DiagID::InvalidUtf8Escape, 5, 4}};
  expectEscapes("\"\\xC3\\xA9\""_zc, zc::arrayPtr(twoHighBytes));
  expectEscapes("`\\xC3\\xA9`"_zc, zc::arrayPtr(twoHighBytes));

  const CapturedEscapeExpectation threeHighBytes[] = {
      {diagnostics::DiagID::InvalidUtf8Escape, 1, 4},
      {diagnostics::DiagID::InvalidUtf8Escape, 5, 4},
      {diagnostics::DiagID::InvalidUtf8Escape, 9, 4}};
  expectEscapes("\"\\xE2\\x82\\xAC\""_zc, zc::arrayPtr(threeHighBytes));

  const CapturedEscapeExpectation templateHeadHighByte[] = {
      {diagnostics::DiagID::InvalidUtf8Escape, 2, 4}};
  expectEscapes("`a\\xFF${x}`"_zc, zc::arrayPtr(templateHeadHighByte));
  const CapturedEscapeExpectation templateTailHighByte[] = {
      {diagnostics::DiagID::InvalidUtf8Escape, 5, 4}};
  expectEscapes("`${x}\\xFF`"_zc, zc::arrayPtr(templateTailHighByte));

  const CapturedEscapeExpectation fixedSurrogate[] = {
      {diagnostics::DiagID::UnicodeEscapeSurrogate, 1, 6}};
  for (const auto source : {"\"\\uD800\""_zc, "\"\\uDFFF\""_zc, "'\\uD800'"_zc, "`\\uD800`"_zc}) {
    expectEscapes(source, zc::arrayPtr(fixedSurrogate));
  }
  const CapturedEscapeExpectation templateHeadSurrogate[] = {
      {diagnostics::DiagID::UnicodeEscapeSurrogate, 2, 6}};
  expectEscapes("`a\\uDFFF${x}`"_zc, zc::arrayPtr(templateHeadSurrogate));

  const CapturedEscapeExpectation bracedSurrogate[] = {
      {diagnostics::DiagID::UnicodeEscapeSurrogate, 1, 8}};
  for (const auto source : {"\"\\u{D800}\""_zc, "\"\\u{DFFF}\""_zc, "`\\u{D800}`"_zc}) {
    expectEscapes(source, zc::arrayPtr(bracedSurrogate));
  }

  const CapturedEscapeExpectation extendedOutOfRange[] = {
      {diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 6}};
  expectEscapes("\"\\u{110000}\""_zc, zc::arrayPtr(extendedOutOfRange));
  const CapturedEscapeExpectation overlongOutOfRange[] = {
      {diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9}};
  expectEscapes("\"\\u{100000000}\""_zc, zc::arrayPtr(overlongOutOfRange));
  expectEscapes("\"\\u{10000D800}\""_zc, zc::arrayPtr(overlongOutOfRange));
  const CapturedEscapeExpectation maxHexOutOfRange[] = {
      {diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 8}};
  expectEscapes("\"\\u{FFFFFFFF}\""_zc, zc::arrayPtr(maxHexOutOfRange));
}

ZC_TEST("LexerLiteralTest.RecoversMalformedUnicodeEscapesAsReplacementScalar") {
  struct RecoveryCase final {
    zc::StringPtr source;
    ast::SyntaxKind kind;
    diagnostics::DiagID code;
    unsigned offset;
    unsigned length;
  };
  const RecoveryCase cases[] = {
      {"\"\\u{100000000}\""_zc, ast::SyntaxKind::StringLiteral,
       diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9},
      {"'\\u{100000000}'"_zc, ast::SyntaxKind::CharacterLiteral,
       diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9},
      {"`\\u{100000000}`"_zc, ast::SyntaxKind::NoSubstitutionTemplateLiteral,
       diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9},
      {"\"\\u{10000D800}\""_zc, ast::SyntaxKind::StringLiteral,
       diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9},
      {"'\\u{10000D800}'"_zc, ast::SyntaxKind::CharacterLiteral,
       diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9},
      {"`\\u{10000D800}`"_zc, ast::SyntaxKind::NoSubstitutionTemplateLiteral,
       diagnostics::DiagID::ExtendedUnicodeEscapeValueOutOfRange, 4, 9},
      {"\"\\u{}\""_zc, ast::SyntaxKind::StringLiteral,
       diagnostics::DiagID::HexadecimalDigitExpected, 0, 1},
      {"'\\u{}'"_zc, ast::SyntaxKind::CharacterLiteral,
       diagnostics::DiagID::HexadecimalDigitExpected, 0, 1},
      {"`\\u{}`"_zc, ast::SyntaxKind::NoSubstitutionTemplateLiteral,
       diagnostics::DiagID::HexadecimalDigitExpected, 0, 1},
  };
  for (const auto& test : cases) {
    auto& sourceManager = getSourceManager();
    auto bufferId = sourceManager.addMemBufferCopy(test.source.asBytes(), "test.zom");
    basic::StringPool stringPool;
    CapturedLexerDiagnostics sink;
    Lexer lexer(sourceManager, sink, basic::LangOptions(), stringPool, bufferId);
    Token token;
    lexer.lex(token);
    const auto firstKind = token.getKind();
    const auto firstValue = token.getValue();
    size_t tokenCount = 1;
    while (token.getKind() != ast::SyntaxKind::EndOfFile) {
      lexer.lex(token);
      if (token.getKind() != ast::SyntaxKind::EndOfFile) ++tokenCount;
    }

    const auto captured = sink.diagnostics();
    ZC_REQUIRE(captured.size() == 1);
    ZC_EXPECT(captured[0].code == test.code);
    ZC_EXPECT(captured[0].location == sourceManager.getLocForOffset(bufferId, test.offset));
    ZC_REQUIRE(captured[0].highlights.size() == 1);
    ZC_EXPECT(captured[0].highlights[0].getStart() ==
              sourceManager.getLocForOffset(bufferId, test.offset));
    ZC_EXPECT(captured[0].highlights[0].length() == test.length);
    ZC_EXPECT(tokenCount == 1);
    ZC_EXPECT(firstKind == test.kind);
    ZC_EXPECT(firstValue == "\xEF\xBF\xBD"_zc);
  }
}

ZC_TEST("LexerLiteralTest.AcceptsAsciiHexEscapes") {
  const char hexDigits[] = "0123456789ABCDEF";
  for (int value = 0; value <= 0x7F; ++value) {
    char source[] = {'"', '\\', 'x', hexDigits[value >> 4], hexDigits[value & 0xF], '"', '\0'};
    auto sink = zc::heap<CapturedLexerDiagnostics>();
    auto tokens = tokenize(zc::StringPtr(source, sizeof(source) - 1), *sink);
    ZC_EXPECT(!sink->hasErrors());
    ZC_REQUIRE(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
  }

  auto sink = zc::heap<CapturedLexerDiagnostics>();
  auto ascii = tokenize("\"\\x41\""_zc, *sink);
  ZC_REQUIRE(ascii.size() == 2);
  ZC_EXPECT(ascii[0].getValue() == "A"_zc);
  auto maxAscii = tokenize("\"\\x7F\""_zc, *sink);
  ZC_REQUIRE(maxAscii.size() == 2);
  ZC_EXPECT(maxAscii[0].getValue().size() == 1);
  ZC_EXPECT(static_cast<uint8_t>(maxAscii[0].getValue()[0]) == 0x7F);

  for (int value = 0x80; value <= 0xFF; ++value) {
    char source[] = {'"', '\\', 'x', hexDigits[value >> 4], hexDigits[value & 0xF], '"', '\0'};
    auto highSink = zc::heap<CapturedLexerDiagnostics>();
    auto tokens = tokenize(zc::StringPtr(source, sizeof(source) - 1), *highSink);
    ZC_REQUIRE(tokens.size() == 2);
    ZC_EXPECT(tokens[0].is(ast::SyntaxKind::StringLiteral));
    const auto captured = highSink->diagnostics();
    ZC_REQUIRE(captured.size() == 1);
    ZC_EXPECT(captured[0].code == diagnostics::DiagID::InvalidUtf8Escape);
    ZC_REQUIRE(captured[0].highlights.size() == 1);
    ZC_EXPECT(captured[0].highlights[0].length() == 4);
  }
}

ZC_TEST("LexerLiteralTest.AcceptsValidUnicodeScalarEscapesAndTemplateEscapes") {
  const zc::StringPtr accepted[] = {
      "\"\\u00E9\""_zc,
      "\"\\u{00E9}\""_zc,
      "\"\\u{1F600}\""_zc,
      "\"\\uD7FF\""_zc,
      "\"\\uE000\""_zc,
      "\"\\u{10FFFF}\""_zc,
      "\"\\u{000010FFFF}\""_zc,
      "\"\xC3\xA9\""_zc,
      "'\\u{1F600}'"_zc,
      "`\\x41`"_zc,
      "`\\x7F`"_zc,
      "`\\u{1F600}`"_zc,
      "`\xC3\xA9`"_zc,
  };
  for (const auto source : accepted) {
    auto sink = zc::heap<CapturedLexerDiagnostics>();
    auto tokens = tokenize(source, *sink);
    ZC_EXPECT(!sink->hasErrors());
    ZC_REQUIRE(tokens.size() == 2);
  }

  auto sink = zc::heap<CapturedLexerDiagnostics>();
  auto accented = tokenize("\"\\u00E9\""_zc, *sink);
  ZC_REQUIRE(accented.size() == 2);
  ZC_EXPECT(accented[0].getValue() == "\xC3\xA9"_zc);
  auto bracedAccented = tokenize("\"\\u{00E9}\""_zc, *sink);
  ZC_REQUIRE(bracedAccented.size() == 2);
  ZC_EXPECT(bracedAccented[0].getValue() == "\xC3\xA9"_zc);
  auto rawAccented = tokenize("\"\xC3\xA9\""_zc, *sink);
  ZC_REQUIRE(rawAccented.size() == 2);
  ZC_EXPECT(rawAccented[0].getValue() == "\xC3\xA9"_zc);
  auto emoji = tokenize("\"\\u{1F600}\""_zc, *sink);
  ZC_REQUIRE(emoji.size() == 2);
  ZC_EXPECT(emoji[0].getValue() == "\xF0\x9F\x98\x80"_zc);
  auto maxScalar = tokenize("\"\\u{000010FFFF}\""_zc, *sink);
  ZC_REQUIRE(maxScalar.size() == 2);
  ZC_EXPECT(maxScalar[0].getValue() == "\xF4\x8F\xBF\xBF"_zc);
  auto templateAscii = tokenize("`\\x41`"_zc, *sink);
  ZC_REQUIRE(templateAscii.size() == 2);
  ZC_EXPECT(templateAscii[0].getValue() == "A"_zc);
  auto templateEmoji = tokenize("`\\u{1F600}`"_zc, *sink);
  ZC_REQUIRE(templateEmoji.size() == 2);
  ZC_EXPECT(templateEmoji[0].getValue() == "\xF0\x9F\x98\x80"_zc);
  ZC_EXPECT(!sink->hasErrors());
}

}  // namespace lexer
}  // namespace compiler
}  // namespace zomlang
