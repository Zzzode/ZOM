// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/lexer/lexer.h"
#include "compiler/source/manager.h"

namespace zomlang::compiler::lexer {

/// \brief One-pass tokenization with contextual recognition of extern reference names.
class ContextualLexer final {
public:
  ContextualLexer(const source::SourceManager& source,
                  diagnostics::SourceDiagnosticSink& diagnostics, const basic::LangOptions& options,
                  basic::StringPool& pool, const source::BufferId& id);
  ZC_DISALLOW_COPY_AND_MOVE(ContextualLexer);

  /// \brief Emit the next token using the already retained prefix for disambiguation.
  void lex(Token& token, zc::ArrayPtr<const Token> prefix);

private:
  bool readExternRegion(Token& token, zc::ArrayPtr<const Token> tokens);
  const zc::ArrayPtr<const zc::byte> bytes;
  diagnostics::SourceDiagnosticSink& diagnostics;
  const basic::LangOptions& options;
  basic::StringPool& pool;
  zc::Own<source::SourceManager> suffix;
  source::BufferId buffer;
  zc::Own<lexer::Lexer> scanner;
};

}  // namespace zomlang::compiler::lexer
