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

#include <unistd.h>

#include "compiler/basic/io-utils.h"
#include "compiler/basic/string-pool.h"
#include "compiler/cst/lexeme-stream-builder.h"
#include "compiler/diagnostics/fact/source-diagnostic-draft-buffer.h"
#include "compiler/format/lexeme-printer.h"
#include "compiler/lexer/lexer.h"
#include "compiler/lsp/frame.h"
#include "compiler/lsp/json-parse.h"
#include "compiler/lsp/json-serialize.h"
#include "compiler/lsp/lifecycle.h"
#include "compiler/source/manager.h"
#include "tools/zomc/zomc-internal.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/io.h"

namespace zomlang::compiler::utils {

//
// RFC 0044 O6/KR6.2: the deterministic source formatter. `fmt` normalizes each
// source in place; `fmt --check` reports formatting drift without writing. The
// formatter consumes the RFC 0023 verified lexeme stream and applies only the
// whitespace normalizations RFC 0044 permits (trailing-whitespace strip, one
// final newline, one space after a comma) -- each proven to re-lex to the
// identical token sequence. Structural indentation and line reflow are later
// RFC 0044 refinements layered on this base.

zc::MainFunc CompilerMain::getFmtMain() {
  zc::MainBuilder builder(context, VERSION_STRING,
                          "Formats Zomlang sources with the fixed project style.");
  return builder
      .addOption({"check"}, ZC_BIND_METHOD(*this, enableFmtCheck),
                 "Report formatting drift without writing; exit non-zero if any file would change.")
      .expectOneOrMoreArgs("<source>", ZC_BIND_METHOD(*this, addFmtSource))
      .callAfterParsing(ZC_BIND_METHOD(*this, runFmt))
      .build();
}

zc::MainBuilder::Validity CompilerMain::enableFmtCheck() {
  fmtCheckOnly = true;
  return true;
}

zc::MainBuilder::Validity CompilerMain::addFmtSource(zc::StringPtr value) {
  fmtSources.add(zc::str(value));
  return true;
}

zc::MainBuilder::Validity CompilerMain::runFmt() {
  uint64_t driftedFiles = 0;
  for (const zc::String& sourcePath : fmtSources) {
    auto formatted = formatSourceFile(sourcePath);
    ZC_IF_SOME(canonical, formatted) {
      if (canonical.changed) {
        ++driftedFiles;
        if (fmtCheckOnly) {
          context.warning(zc::str(sourcePath, ": formatting drift"));
        } else if (!writeSourceFile(sourcePath, canonical.text)) {
          return zc::str("Failed to write formatted output to ", sourcePath, ".");
        }
      }
    } else {
      return zc::str("Failed to format ", sourcePath, ".");
    }
  }
  if (fmtCheckOnly && driftedFiles > 0) {
    return zc::str(driftedFiles, " file(s) are not formatted; run `zomc fmt` to fix.");
  }
  return true;
}

// =====================================================================================
// "lsp" command
//
// RFC 0023: the Language Server Protocol entry point. This slice serves the
// lifecycle only -- initialize, initialized, shutdown, exit -- and answers
// every other request with MethodNotFound. Document synchronization is
// deliberately absent: `ide::EditorDocumentAdapter` requires a resolved
// `identity::CrateKey`, which needs workspace resolution that this slice does
// not perform, and accepting didOpen without it would publish snapshots
// scoped to a fabricated crate.

zc::MainFunc CompilerMain::getLspMain() {
  zc::MainBuilder builder(context, VERSION_STRING,
                          "Serves the Language Server Protocol over stdio.");
  return builder.callAfterParsing(ZC_BIND_METHOD(*this, runLsp)).build();
}

zc::MainBuilder::Validity CompilerMain::runLsp() {
  lsp::LifecycleHandler handler;
  zc::FdInputStream input(STDIN_FILENO);
  zc::FdOutputStream output(STDOUT_FILENO);

  // One growing buffer holds whatever has been read but not yet consumed, so a
  // frame split across reads is reassembled rather than dropped.
  zc::Vector<uint8_t> pending;
  auto chunk = zc::heapArray<uint8_t>(16384);

  for (;;) {
    size_t consumed = 0;
    bool exhausted = false;

    // Drain every complete frame the buffer already holds before reading more.
    while (!exhausted) {
      auto decoded = lsp::decodeFrame(pending.asPtr().slice(consumed, pending.size()));
      if (decoded.is<lsp::FrameDecodeFailure>()) {
        const auto failure = decoded.get<lsp::FrameDecodeFailure>();
        if (failure == lsp::FrameDecodeFailure::Incomplete) {
          exhausted = true;
          break;
        }
        // A malformed header leaves the next frame boundary unknowable, so the
        // connection cannot be resynchronized.
        return operationalFailure("lsp"_zc, "malformed-frame"_zc);
      }

      const auto& frame = decoded.get<lsp::DecodedFrame>();
      const size_t frameEnd = consumed + frame.consumed;
      auto message = lsp::parseJson(frame.payload);

      lsp::LifecycleOutcome outcome =
          message == zc::none ? lsp::LifecycleOutcome(lsp::LifecycleAction::Respond,
                                                      lsp::LifecycleHandler::parseErrorResponse())
                              : handler.handle(ZC_ASSERT_NONNULL(message));
      consumed = frameEnd;

      switch (outcome.action) {
        case lsp::LifecycleAction::Respond: {
          auto body = lsp::serializeJson(outcome.response);
          auto encoded = lsp::encodeFrame(body.asPtr());
          output.write(encoded.asPtr());
          break;
        }
        case lsp::LifecycleAction::Silent:
          break;
        case lsp::LifecycleAction::ExitSuccess:
          return true;
        case lsp::LifecycleAction::ExitFailure:
          return operationalFailure("lsp"_zc, "exit-without-shutdown"_zc);
      }
    }

    // Drop the consumed prefix so the buffer tracks the unparsed tail only.
    if (consumed > 0) {
      zc::Vector<uint8_t> remainder(pending.size() - consumed);
      for (size_t index = consumed; index < pending.size(); ++index) {
        remainder.add(pending[index]);
      }
      pending = zc::mv(remainder);
    }

    const size_t read = input.tryRead(chunk.asPtr(), 1);
    if (read == 0) {
      // The client closed the stream. A clean shutdown already returned above,
      // so reaching EOF here means the session ended without one.
      return operationalFailure("lsp"_zc, "unexpected-end-of-input"_zc);
    }
    for (size_t index = 0; index < read; ++index) { pending.add(chunk[index]); }
  }
}

// Reads, lexes, and normalizes one source file. Returns none only when the file
// cannot be read or its bytes do not partition into a verified lexeme stream.
zc::Maybe<CompilerMain::FormattedSource> CompilerMain::formatSourceFile(zc::StringPtr sourcePath) {
  zc::Maybe<zc::String> sourceBytes = readSourceFile(sourcePath);
  ZC_IF_SOME(source, sourceBytes) {
    source::SourceManager sourceManager;
    basic::StringPool stringPool;
    basic::LangOptions options;
    auto bufferId = sourceManager.addMemBufferCopy(source.asBytes(), sourcePath);
    diagnostics::SourceDiagnosticDraftBuffer diagnosticFacts(sourceManager, bufferId);
    lexer::Lexer lexer(sourceManager, diagnosticFacts.lexerSink(), options, stringPool, bufferId);
    zc::Vector<lexer::Token> tokens;
    lexer::Token token;
    do {
      lexer.lex(token);
      tokens.add(token);
    } while (token.getKind() != ast::SyntaxKind::EndOfFile);

    auto bufferBytes = sourceManager.getEntireTextForBuffer(bufferId);
    auto built = cst::buildLexemeStreamFromTokens(bufferBytes, tokens.asPtr());
    if (!built.is<cst::VerifiedLexemeStream>()) { return zc::none; }
    const cst::VerifiedLexemeStream& stream = built.get<cst::VerifiedLexemeStream>();

    auto result = format::normalizeTriviaWhitespace(stream);
    zc::String canonical = result.apply(source);
    const bool changed = canonical != source;
    return FormattedSource{zc::mv(canonical), changed};
  }
  return zc::none;
}

// Reads a source file into a String, resolving absolute and relative paths the
// same way the object writer does. Returns none if the file cannot be opened.
zc::Maybe<zc::String> CompilerMain::readSourceFile(zc::StringPtr sourcePath) {
  zc::Maybe<zc::String> contents;
  auto exception = zc::runCatchingExceptions([&]() {
    auto filesystem = zc::newDiskFilesystem();
    const bool isAbsolute = sourcePath.size() > 0 && sourcePath[0] == '/';
    const zc::Directory& baseDir = isAbsolute ? filesystem->getRoot() : filesystem->getCurrent();
    const zc::StringPtr pathText = isAbsolute ? sourcePath.slice(1) : sourcePath;
    auto file = baseDir.openFile(zc::Path::parse(pathText));
    contents = file->readAllText();
  });
  if (exception != zc::none) { return zc::none; }
  return contents;
}

// Replaces a source file with the formatted bytes, resolving paths like the
// object writer. Returns false if the write fails.
bool CompilerMain::writeSourceFile(zc::StringPtr sourcePath, zc::StringPtr text) {
  bool ok = false;
  auto exception = zc::runCatchingExceptions([&]() {
    auto filesystem = zc::newDiskFilesystem();
    const bool isAbsolute = sourcePath.size() > 0 && sourcePath[0] == '/';
    const zc::Directory& baseDir = isAbsolute ? filesystem->getRoot() : filesystem->getCurrent();
    const zc::StringPtr pathText = isAbsolute ? sourcePath.slice(1) : sourcePath;
    auto file =
        baseDir.openFile(zc::Path::parse(pathText), zc::WriteMode::MODIFY | zc::WriteMode::CREATE);
    file->writeAll(text);
    ok = true;
  });
  if (exception != zc::none) { return false; }
  return ok;
}

}  // namespace zomlang::compiler::utils
