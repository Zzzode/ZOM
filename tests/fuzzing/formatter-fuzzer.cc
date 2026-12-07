// Copyright (c) 2026 Zode.Z. All rights reserved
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

#include <cstddef>
#include <cstdint>

#include "compiler/basic/string-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/cst/lexeme-stream-builder.h"
#include "compiler/diagnostics/fact/source-diagnostic-draft-buffer.h"
#include "compiler/format/lexeme-printer.h"
#include "compiler/lexer/lexer.h"
#include "compiler/lexer/token.h"
#include "compiler/source/manager.h"
#include "compiler/syntax/kinds.h"
#include "zc/core/array.h"
#include "zc/core/debug.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

using namespace zomlang::compiler;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const auto bytes = zc::arrayPtr(data, size);
  source::SourceManager sources;
  basic::StringPool strings;
  basic::LangOptions options;
  const auto bufferId = sources.addMemBufferCopy(bytes, "fuzz.zom");
  diagnostics::SourceDiagnosticDraftBuffer diagnostics(sources, bufferId);
  lexer::Lexer sourceLexer(sources, diagnostics.lexerSink(), options, strings, bufferId);

  zc::Vector<lexer::Token> tokens;
  lexer::Token token;
  do {
    sourceLexer.lex(token);
    tokens.add(token);
  } while (!token.is(ast::SyntaxKind::EndOfFile));

  const auto lexemes = cst::buildLexemeStreamFromSource(sources, bufferId, tokens.asPtr());
  if (lexemes.is<cst::VerifiedLexemeStream>()) {
    const auto& stream = lexemes.get<cst::VerifiedLexemeStream>();
    const auto source = zc::heapString(bytes.asChars());
    ZC_REQUIRE(format::formatLexemeStream(stream) == source, "formatter changed verbatim text");

    const auto edits = format::normalizeTriviaWhitespace(stream);
    for (const auto& replacement : edits.replacements()) {
      ZC_REQUIRE(replacement.end() <= size, "formatter emitted an out-of-range edit");
    }
    (void)edits.apply(source);
  }

  return 0;
}
