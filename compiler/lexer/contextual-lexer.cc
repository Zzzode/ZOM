// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/lexer/contextual-lexer.h"

#include "compiler/syntax/utils.h"

namespace zomlang::compiler::lexer {

// Distinguish a region name from a character literal only at a direct
// parameter or return type in an extern function. These references always
// reach the unverified-borrow diagnostic and never acquire a region contract.
static bool externReference(zc::ArrayPtr<const lexer::Token> tokens) {
  using enum ast::SyntaxKind;
  size_t i = tokens.size();
  if (i < 2 || (!tokens[i - 2].is(Colon) && !tokens[i - 2].is(Arrow))) return false;
  while (i > 0 && !tokens[i - 1].is(FnKeyword)) {
    if (tokens[i - 1].is(Semicolon) || tokens[i - 1].is(LeftBrace) || tokens[i - 1].is(RightBrace))
      return false;
    --i;
  }
  while (i > 0 && !tokens[i - 1].is(LeftBrace)) {
    if (tokens[i - 1].is(RightBrace)) return false;
    --i;
  }
  if (i < 2) return false;
  --i;
  if (tokens[i - 1].is(StringLiteral)) --i;
  return i > 0 && tokens[i - 1].is(Identifier) && tokens[i - 1].getValue() == "extern"_zc;
}

ContextualLexer::ContextualLexer(const source::SourceManager& source,
                                 diagnostics::SourceDiagnosticSink& diagnostics,
                                 const basic::LangOptions& options, basic::StringPool& pool,
                                 const source::BufferId& id)
    : bytes(source.getEntireTextForBuffer(id)),
      diagnostics(diagnostics),
      options(options),
      pool(pool),
      buffer(id),
      scanner(zc::heap<lexer::Lexer>(source, diagnostics, options, pool, buffer)) {}

void ContextualLexer::lex(Token& token, zc::ArrayPtr<const Token> prefix) {
  if (prefix.size() != 0 && prefix.back().is(ast::SyntaxKind::Ampersand) &&
      readExternRegion(token, prefix))
    return;
  scanner->lex(token);
}

bool ContextualLexer::readExternRegion(Token& token, zc::ArrayPtr<const Token> tokens) {
  const auto start = tokens.back().getRange().getEnd().getOpaqueValue();
  if (start == bytes.end() || *start != '\'' || !externReference(tokens)) return false;
  auto next = start + 1;
  while (next < bytes.end()) {
    const auto [code, size] = lexer::charWithSize(next, bytes.end());
    if (size == 0 ||
        !(next == start + 1 ? lexer::isIdentifierStart(code) : lexer::isIdentifierPart(code)))
      break;
    next += size;
  }
  if (next == start + 1 || next == bytes.end() ||
      (*next != ' ' && *next != '\t' && *next != '\n' && *next != '\r'))
    return false;
  token = Token(ast::SyntaxKind::Identifier, source::SourceRange(start, next),
                pool.intern(start, next));
  // A view preserves original SourceLoc addresses for tokens and diagnostics.
  // The parser's source owns the bytes for the lifetime of the token stream.
  scanner = nullptr;
  suffix = zc::heap<source::SourceManager>();
  buffer = suffix->addNewSourceBuffer(
      zc::Array<const zc::byte>(next, bytes.end() - next, zc::NullArrayDisposer::instance),
      "extern signature"_zc);
  scanner = zc::heap<lexer::Lexer>(*suffix, diagnostics, options, pool, buffer);
  return true;
}

}  // namespace zomlang::compiler::lexer
