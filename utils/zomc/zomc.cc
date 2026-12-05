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

#if defined(__linux__)
#include <unistd.h>

#include <cstdlib>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <stdlib.h>
#endif

#include "compiler/ast/dump.h"
#include "compiler/ast/tree.h"
#include "compiler/basic/compiler-opts.h"
#include "compiler/basic/io-utils.h"
#include "compiler/basic/string-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/cst/lexeme-stream-builder.h"
#include "compiler/diagnostics/consumer/terminal-diagnostic-renderer.h"
#include "compiler/diagnostics/fact/source-diagnostic-draft-buffer.h"
#include "compiler/diagnostics/incident/compiler-incident.h"
#include "compiler/driver/core/diagnostic-projector.h"
#include "compiler/driver/package/lockfile.h"
#include "compiler/driver/package/package-compilation-request.h"
#include "compiler/driver/package/package-diagnostic.h"
#include "compiler/driver/package/source-record.h"
#include "compiler/driver/package/workspace-loader.h"
#include "compiler/driver/package/workspace-package-resolver.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/format/lexeme-printer.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/crypto/sha256.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/ir/diagnostics/ir-capability-failure-projector.h"
#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/ir/link/link-plan-codec.h"
#include "compiler/ir/publication/executable-publication.h"
#include "compiler/ir/target/host-execution-profile.h"
#include "compiler/ir/target/target-registry.h"
#include "compiler/lexer/lexer.h"
#include "compiler/lsp/frame.h"
#include "compiler/lsp/json-parse.h"
#include "compiler/lsp/json-serialize.h"
#include "compiler/lsp/lifecycle.h"
#include "compiler/source/core-distribution.h"
#include "compiler/source/manager.h"
#include "zc/core/common.h"
#include "zc/core/encoding.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/io.h"
#include "zc/core/main.h"
#include "zc/core/one-of.h"
#include "zc/core/string.h"
#include "zc/core/subprocess.h"
#include "zc/core/time.h"
#include "zc/core/vector.h"

#if ZOM_ENABLE_LLVM_BACKEND
// RFC 0021 O5/KR5.1: the object-emission path is compiled only when the LLVM
// backend is built. These headers stay behind the flag so the frontend-only
// build never references the isolation-wall shim or LIR lowering.
#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verification-failure.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/lir/verify/translation-validator.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-set.h"
#endif

#ifndef VERSION
#define VERSION "(unknown)"
#endif

namespace zomlang {
namespace compiler {
namespace utils {

namespace package = driver::package;

static constexpr char VERSION_STRING[] = "ZomLang Version " VERSION;

zc::Maybe<zc::Path> currentExecutablePath(const zc::Filesystem& filesystem) {
#if defined(__linux__)
  size_t capacity = 256;
  for (;;) {
    zc::Vector<char> path;
    path.resize(capacity);
    const ssize_t length = readlink("/proc/self/exe", path.begin(), path.size());
    if (length <= 0) return zc::none;
    if (static_cast<size_t>(length) < path.size()) {
      path[static_cast<size_t>(length)] = '\0';
      return filesystem.getCurrentPath().eval(zc::StringPtr(path.begin()));
    }
    if (capacity > static_cast<size_t>(-1) / 2) return zc::none;
    capacity *= 2;
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  if (_NSGetExecutablePath(nullptr, &size) != -1 || size == 0) { return zc::none; }
  zc::Vector<char> path(size);
  path.resize(size);
  if (_NSGetExecutablePath(path.begin(), &size) != 0 || size == 0) { return zc::none; }
  char* resolved = realpath(path.begin(), nullptr);
  if (resolved == nullptr) { return zc::none; }
  auto evaluated = filesystem.getCurrentPath().eval(zc::StringPtr(resolved));
  free(resolved);
  return evaluated;
#else
  (void)filesystem;
  return zc::none;
#endif
}

struct HostTargetConfiguration final {
  zc::StringPtr architecture;
  zc::StringPtr vendor;
  zc::StringPtr operatingSystem;
  zc::StringPtr environment;
  zc::StringPtr triple;
  zc::StringPtr dataLayout;
  ir::ObjectFormat objectFormat;
};

HostTargetConfiguration hostTargetConfiguration() {
#if defined(__aarch64__) || defined(__arm64__)
#if defined(__APPLE__)
  return {"aarch64"_zc,
          "apple"_zc,
          "darwin"_zc,
          "unknown"_zc,
          "aarch64-apple-darwin"_zc,
          "e-m:o-i64:64-i128:128-n32:64-S128-Fn32"_zc,
          ir::ObjectFormat::MachO};
#elif defined(__linux__)
  return {"aarch64"_zc,
          "unknown"_zc,
          "linux"_zc,
          "gnu"_zc,
          "aarch64-unknown-linux-gnu"_zc,
          "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
          ir::ObjectFormat::Elf};
#else
#error "The compiler host target must have a registered profile."
#endif
#elif defined(__x86_64__)
#if defined(__APPLE__)
  return {"x86_64"_zc,
          "apple"_zc,
          "darwin"_zc,
          "unknown"_zc,
          "x86_64-apple-darwin"_zc,
          "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
          ir::ObjectFormat::MachO};
#elif defined(__linux__)
  return {"x86_64"_zc,
          "unknown"_zc,
          "linux"_zc,
          "gnu"_zc,
          "x86_64-unknown-linux-gnu"_zc,
          "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
          ir::ObjectFormat::Elf};
#else
#error "The compiler host target must have a registered profile."
#endif
#elif defined(__i386__) && defined(__linux__)
  return {
      "i686"_zc,
      "unknown"_zc,
      "linux"_zc,
      "gnu"_zc,
      "i686-unknown-linux-gnu"_zc,
      "e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-i128:128-f64:32:64-f80:32-n8:16:32-S128"_zc,
      ir::ObjectFormat::Elf};
#else
#error "The compiler host target must have a registered profile."
#endif
}

// The cross-compilation target registered alongside the host: the other Linux
// architecture this compiler can describe but cannot execute. macOS gets no
// cross profile because `zomc run` is Linux-only.
zc::Maybe<HostTargetConfiguration> crossTargetConfiguration() {
#if defined(__x86_64__) && defined(__linux__)
  return HostTargetConfiguration{"aarch64"_zc,
                                 "unknown"_zc,
                                 "linux"_zc,
                                 "gnu"_zc,
                                 "aarch64-unknown-linux-gnu"_zc,
                                 "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
                                 ir::ObjectFormat::Elf};
#elif (defined(__aarch64__) || defined(__arm64__)) && defined(__linux__)
  return HostTargetConfiguration{
      "x86_64"_zc,
      "unknown"_zc,
      "linux"_zc,
      "gnu"_zc,
      "x86_64-unknown-linux-gnu"_zc,
      "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
      ir::ObjectFormat::Elf};
#else
  return zc::none;
#endif
}

class CompilerMain {
public:
  explicit CompilerMain(zc::ProcessContext& context) : context(context) {
    session = sessionSpace.construct(contextFactory, langOpts, compilerOpts);
  }

  zc::MainFunc getMain() {
    return zc::MainBuilder(context, VERSION_STRING, "Command-line tool for Zomlang Compiler.")
        .addSubCommand("compile", ZC_BIND_METHOD(*this, getCompileMain),
                       "Compiles source code in one or more target.")
        .addSubCommand("build", ZC_BIND_METHOD(*this, getBuildMain),
                       "Build a selected package target through verified Built MIR.")
        .addSubCommand("run", ZC_BIND_METHOD(*this, getRunMain),
                       "Run a zomlang program with project configuration.")
        .addSubCommand("fmt", ZC_BIND_METHOD(*this, getFmtMain),
                       "Format Zomlang sources in place, or check for drift with --check.")
        .addSubCommand("lsp", ZC_BIND_METHOD(*this, getLspMain),
                       "Serve the Language Server Protocol over stdio.")
        .build();
  }

  zc::MainFunc getCompileMain() {
    action = CompilationAction::Emit;
    zc::MainBuilder builder(context, VERSION_STRING,
                            "Compiles Zomlang sources and generates one or more targets.");
    addCompileOptions(builder);
    return builder.build();
  }

  ZC_NODISCARD zc::MainFunc getBuildMain() {
    action = CompilationAction::FrontendOnly;
    zc::MainBuilder builder(context, VERSION_STRING,
                            "Build one selected package target through verified Built MIR.");
    addBuildOptions(builder);
    return builder.build();
  }

  ZC_NODISCARD zc::MainFunc getRunMain() {
    action = CompilationAction::Run;
    zc::MainBuilder builder(context, VERSION_STRING,
                            "Compile, link, and execute one selected package target.");
    addCompileOptions(builder);
    return builder.build();
  }

  // =====================================================================================
  // "fmt" command
  //
  // RFC 0044 O6/KR6.2: the deterministic source formatter. `fmt` normalizes each
  // source in place; `fmt --check` reports formatting drift without writing. The
  // formatter consumes the RFC 0023 verified lexeme stream and applies only the
  // whitespace normalizations RFC 0044 permits (trailing-whitespace strip, one
  // final newline, one space after a comma) -- each proven to re-lex to the
  // identical token sequence. Structural indentation and line reflow are later
  // RFC 0044 refinements layered on this base.

  ZC_NODISCARD zc::MainFunc getFmtMain() {
    zc::MainBuilder builder(context, VERSION_STRING,
                            "Formats Zomlang sources with the fixed project style.");
    return builder
        .addOption(
            {"check"}, ZC_BIND_METHOD(*this, enableFmtCheck),
            "Report formatting drift without writing; exit non-zero if any file would change.")
        .expectOneOrMoreArgs("<source>", ZC_BIND_METHOD(*this, addFmtSource))
        .callAfterParsing(ZC_BIND_METHOD(*this, runFmt))
        .build();
  }

  zc::MainBuilder::Validity enableFmtCheck() {
    fmtCheckOnly = true;
    return true;
  }

  zc::MainBuilder::Validity addFmtSource(zc::StringPtr value) {
    fmtSources.add(zc::str(value));
    return true;
  }

  zc::MainBuilder::Validity runFmt() {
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

  ZC_NODISCARD zc::MainFunc getLspMain() {
    zc::MainBuilder builder(context, VERSION_STRING,
                            "Serves the Language Server Protocol over stdio.");
    return builder.callAfterParsing(ZC_BIND_METHOD(*this, runLsp)).build();
  }

  zc::MainBuilder::Validity runLsp() {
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

  // The canonical bytes for one formatted source plus whether they differ from
  // the input.
  struct FormattedSource final {
    zc::String text;
    bool changed;
  };

  // Reads, lexes, and normalizes one source file. Returns none only when the file
  // cannot be read or its bytes do not partition into a verified lexeme stream.
  ZC_NODISCARD zc::Maybe<FormattedSource> formatSourceFile(zc::StringPtr sourcePath) {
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
  ZC_NODISCARD zc::Maybe<zc::String> readSourceFile(zc::StringPtr sourcePath) {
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
  ZC_NODISCARD bool writeSourceFile(zc::StringPtr sourcePath, zc::StringPtr text) {
    bool ok = false;
    auto exception = zc::runCatchingExceptions([&]() {
      auto filesystem = zc::newDiskFilesystem();
      const bool isAbsolute = sourcePath.size() > 0 && sourcePath[0] == '/';
      const zc::Directory& baseDir = isAbsolute ? filesystem->getRoot() : filesystem->getCurrent();
      const zc::StringPtr pathText = isAbsolute ? sourcePath.slice(1) : sourcePath;
      auto file = baseDir.openFile(zc::Path::parse(pathText),
                                   zc::WriteMode::MODIFY | zc::WriteMode::CREATE);
      file->writeAll(text);
      ok = true;
    });
    if (exception != zc::none) { return false; }
    return ok;
  }

  void addPackageSelectionOptions(zc::MainBuilder& builder) {
    builder
        .addOptionWithArg({"manifest-path"}, ZC_BIND_METHOD(*this, setManifestPath),
                          "<path-to-Zom.toml>", "Select the package manifest.")
        .addOptionWithArg({"package"}, ZC_BIND_METHOD(*this, addPackageSelection), "<name>",
                          "Select one workspace package.")
        .addOption({"lib"}, ZC_BIND_METHOD(*this, addLibraryTarget),
                   "Compile the package library target.")
        .addOptionWithArg({"bin"}, ZC_BIND_METHOD(*this, addBinaryTarget), "<name>",
                          "Compile a named binary target.")
        .addOptionWithArg({"test"}, ZC_BIND_METHOD(*this, addTestTarget), "<name>",
                          "Compile a named test target.")
        .addOptionWithArg({"bench"}, ZC_BIND_METHOD(*this, addBenchmarkTarget), "<name>",
                          "Compile a named benchmark target.")
        .addOptionWithArg({"example"}, ZC_BIND_METHOD(*this, addExampleTarget), "<name>",
                          "Compile a named example target.")
        .addOptionWithArg({"features"}, ZC_BIND_METHOD(*this, addFeatureList), "<name[,name...]>",
                          "Enable package features.")
        .addOption({"no-default-features"}, ZC_BIND_METHOD(*this, disableDefaultFeatures),
                   "Disable the package default feature set.")
        .addOptionWithArg({"target"}, ZC_BIND_METHOD(*this, addTargetProfile), "<profile>",
                          "Select a registered target profile.")
        .addOption({"locked"}, ZC_BIND_METHOD(*this, enableLockedMode),
                   "Require the existing canonical lock graph.")
        .addOption({"update-lock"}, ZC_BIND_METHOD(*this, enableUpdateLockMode),
                   "Resolve and atomically update Zom.lock.");
  }

  void addCompilationPolicyOptions(zc::MainBuilder& builder) {
    builder
        .addOptionWithArg({'O', "optimize"}, ZC_BIND_METHOD(*this, setOptimizationLevel), "<level>",
                          "Set optimization level: 0, 1, 2, 3 (default: 0)")
        .addOptionWithArg({"panic"}, ZC_BIND_METHOD(*this, setPanicStrategy), "<strategy>",
                          "Set panic strategy: abort, unwind (default: abort)")
        .addOption({"no-unicode"}, ZC_BIND_METHOD(*this, disableUnicode),
                   "Disable Unicode support in identifiers")
        .addOption({"allow-dollar-identifiers"}, ZC_BIND_METHOD(*this, enableDollarIdentifiers),
                   "Allow dollar signs in identifiers")
        .addOption({"experimental-captures"}, ZC_BIND_METHOD(*this, enableExperimentalCaptures),
                   "Enable the experimental single-Copy-scalar capturing-closure slice")
        .addOption({"no-regex-literals"}, ZC_BIND_METHOD(*this, disableRegexLiterals),
                   "Disable regex literal syntax")
        .expectZeroOrMoreArgs("<source>", ZC_BIND_METHOD(*this, rejectPositionalSource))
        .callAfterParsing(ZC_BIND_METHOD(*this, emitOutput));
  }

  void addCompileOptions(zc::MainBuilder& builder) {
    addPackageSelectionOptions(builder);
    builder
        .addOptionWithArg({'o', "output"}, ZC_BIND_METHOD(*this, addOutput), "<dir>",
                          "Specify the output directory or file path.")
        .addOptionWithArg({"emit"}, ZC_BIND_METHOD(*this, setEmitType), "<type>",
                          "Set output type: ast, dispatch, binary (default: binary)")
        .addOptionWithArg({"ast-format"}, ZC_BIND_METHOD(*this, setASTDumpFormat), "<format>",
                          "Set AST dump format: tree, json, raw (default: tree)")
        .addOption({"dump-ast"}, ZC_BIND_METHOD(*this, enableASTDump),
                   "Dump AST to stdout (shorthand for --emit=ast)")
        .addOption({"dump-dispatch"}, ZC_BIND_METHOD(*this, enableDispatchDump),
                   "Dump checked call dispatch records to stdout (shorthand for --emit=dispatch)")
        .addOption({"dump-hir"}, ZC_BIND_METHOD(*this, enableHirDump),
                   "Dump the verified semantic HIR to stdout (shorthand for --emit=hir)")
        .addOption({"dump-mir"}, ZC_BIND_METHOD(*this, enableMirDump),
                   "Dump canonical Built MIR function records to stdout (shorthand for --emit=mir)")
        .addOption({"check"}, ZC_BIND_METHOD(*this, enableCheck),
                   "Check sources without emitting an artifact");
    addCompilationPolicyOptions(builder);
  }

  void addBuildOptions(zc::MainBuilder& builder) {
    addPackageSelectionOptions(builder);
    addCompilationPolicyOptions(builder);
  }

  // =====================================================================================
  // "compile" command

  zc::MainBuilder::Validity rejectPositionalSource(zc::StringPtr value) {
    packageRequest.positionalArguments.add(zc::str(value));
    return true;
  }

  zc::MainBuilder::Validity setManifestPath(zc::StringPtr value) {
    manifestPaths.add(zc::str(value));
    return true;
  }

  zc::MainBuilder::Validity addPackageSelection(zc::StringPtr value) {
    packageRequest.packageSelections.add(zc::str(value));
    return true;
  }

  zc::MainBuilder::Validity addLibraryTarget() {
    zc::Maybe<identity::TargetName> noName;
    packageRequest.targetSelections.add(
        package::RequestedTargetSelection(identity::CrateTargetKind::Library, zc::mv(noName)));
    return true;
  }

  zc::MainBuilder::Validity addNamedTarget(identity::CrateTargetKind kind, zc::StringPtr value) {
    auto name = identity::TargetName::fromSource(value);
    if (name == zc::none) { return zc::str("Invalid target name."); }
    ZC_IF_SOME(admitted, name) {
      zc::Maybe<identity::TargetName> selected = zc::mv(admitted);
      packageRequest.targetSelections.add(
          package::RequestedTargetSelection(kind, zc::mv(selected)));
    }
    return true;
  }

  zc::MainBuilder::Validity addBinaryTarget(zc::StringPtr value) {
    return addNamedTarget(identity::CrateTargetKind::Binary, value);
  }
  zc::MainBuilder::Validity addTestTarget(zc::StringPtr value) {
    return addNamedTarget(identity::CrateTargetKind::Test, value);
  }
  zc::MainBuilder::Validity addBenchmarkTarget(zc::StringPtr value) {
    return addNamedTarget(identity::CrateTargetKind::Benchmark, value);
  }
  zc::MainBuilder::Validity addExampleTarget(zc::StringPtr value) {
    return addNamedTarget(identity::CrateTargetKind::Example, value);
  }

  zc::MainBuilder::Validity addFeatureList(zc::StringPtr value) {
    packageRequest.featureLists.add(zc::str(value));
    return true;
  }
  zc::MainBuilder::Validity disableDefaultFeatures() {
    packageRequest.useDefaultFeatures = false;
    return true;
  }
  zc::MainBuilder::Validity addTargetProfile(zc::StringPtr value) {
    packageRequest.targetProfiles.add(zc::str(value));
    return true;
  }
  zc::MainBuilder::Validity enableLockedMode() {
    ++packageRequest.lockedCount;
    return true;
  }
  zc::MainBuilder::Validity enableUpdateLockMode() {
    ++packageRequest.updateLockCount;
    return true;
  }

  zc::MainBuilder::Validity addOutput(zc::StringPtr spec) {
    if (action == CompilationAction::FrontendOnly) {
      return "Cannot combine --check with an output selector.";
    }
    outputActionRequested = true;
    compilerOpts.emission.outputPath = zc::str(spec);
    return true;
  }

  zc::MainBuilder::Validity setEmitType(zc::StringPtr type) {
    if (action == CompilationAction::FrontendOnly) {
      return "Cannot combine --check with an output selector.";
    }
    outputActionRequested = true;
    if (type == "ast") {
      compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::AST;
    } else if (type == "dispatch") {
      compilerOpts.emission.outputType =
          basic::CompilerOptions::EmissionOptions::OutputType::Dispatch;
    } else if (type == "hir") {
      compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Hir;
    } else if (type == "mir") {
      compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Mir;
    } else if (type == "binary") {
      compilerOpts.emission.outputType =
          basic::CompilerOptions::EmissionOptions::OutputType::Binary;
    } else {
      return zc::str("Invalid output type: ", type,
                     ". Valid types are: ast, dispatch, hir, mir, binary");
    }
    return true;
  }

  zc::MainBuilder::Validity setASTDumpFormat(zc::StringPtr format) {
    if (format == "tree") {
      compilerOpts.emission.astDumpFormat =
          basic::CompilerOptions::EmissionOptions::ASTDumpFormat::Tree;
    } else if (format == "json") {
      compilerOpts.emission.astDumpFormat =
          basic::CompilerOptions::EmissionOptions::ASTDumpFormat::Json;
    } else if (format == "raw") {
      compilerOpts.emission.astDumpFormat =
          basic::CompilerOptions::EmissionOptions::ASTDumpFormat::Raw;
    } else {
      return zc::str("Invalid AST format: ", format, ". Valid formats are: tree, json, raw");
    }
    return true;
  }

  zc::MainBuilder::Validity enableASTDump() {
    if (action == CompilationAction::FrontendOnly) {
      return "Cannot combine --check with an output selector.";
    }
    outputActionRequested = true;
    compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::AST;
    return true;
  }

  zc::MainBuilder::Validity enableDispatchDump() {
    if (action == CompilationAction::FrontendOnly) {
      return "Cannot combine --check with an output selector.";
    }
    outputActionRequested = true;
    compilerOpts.emission.outputType =
        basic::CompilerOptions::EmissionOptions::OutputType::Dispatch;
    return true;
  }

  zc::MainBuilder::Validity enableHirDump() {
    if (action == CompilationAction::FrontendOnly) {
      return "Cannot combine --check with an output selector.";
    }
    outputActionRequested = true;
    compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Hir;
    return true;
  }

  zc::MainBuilder::Validity enableMirDump() {
    if (action == CompilationAction::FrontendOnly) {
      return "Cannot combine --check with an output selector.";
    }
    outputActionRequested = true;
    compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Mir;
    return true;
  }

  zc::MainBuilder::Validity enableCheck() {
    if (outputActionRequested) { return "Cannot combine --check with an output selector."; }
    action = CompilationAction::FrontendOnly;
    return true;
  }

  zc::MainBuilder::Validity setOptimizationLevel(zc::StringPtr level) {
    if (level == "0") {
      compilerOpts.optimization.level = 0;
    } else if (level == "1") {
      compilerOpts.optimization.level = 1;
    } else if (level == "2") {
      compilerOpts.optimization.level = 2;
    } else if (level == "3") {
      compilerOpts.optimization.level = 3;
    } else {
      return zc::str("Invalid optimization level: ", level, ". Valid levels are: 0, 1, 2, 3");
    }
    return true;
  }

  zc::MainBuilder::Validity setPanicStrategy(zc::StringPtr strategy) {
    ++packageRequest.panicCount;
    packageRequest.panicStrategy = zc::str(strategy);
    if (strategy == "abort") {
      compilerOpts.panicStrategy = basic::CompilerOptions::PanicStrategy::Abort;
    } else if (strategy == "unwind") {
      compilerOpts.panicStrategy = basic::CompilerOptions::PanicStrategy::Unwind;
    } else {
      return true;
    }
    return true;
  }

  zc::MainBuilder::Validity disableUnicode() {
    langOpts.useUnicode = false;
    packageRequest.languageOptions.useUnicode = false;
    return true;
  }

  zc::MainBuilder::Validity enableDollarIdentifiers() {
    langOpts.allowDollarIdentifiers = true;
    packageRequest.languageOptions.allowDollarIdentifiers = true;
    return true;
  }

  // Session-scoped experimental gate only: deliberately not copied onto the
  // package request, so it stays out of the canonical request, crate identity,
  // and every persisted artifact.
  zc::MainBuilder::Validity enableExperimentalCaptures() {
    langOpts.experimentalCaptures = true;
    return true;
  }

  zc::MainBuilder::Validity disableRegexLiterals() {
    langOpts.supportRegexLiterals = false;
    packageRequest.languageOptions.supportRegexLiterals = false;
    return true;
  }

  template <typename Scalar>
  static Scalar requireScalar(zc::StringPtr text) {
    auto result = Scalar::fromCanonical(text);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
    ZC_UNREACHABLE;
  }

  static identity::CanonicalTargetSpecificationKey semanticProjection(
      const HostTargetConfiguration& config, uint32_t pointerWidth) {
    zc::Vector<identity::TargetFeatureName> features;
    auto sortedFeatures = identity::SortedTargetFeatureSet::from(zc::mv(features));
    ZC_IF_SOME(featureValues, sortedFeatures) {
      auto projection = identity::CanonicalTargetSpecificationKey::from(
          requireScalar<identity::TargetComponentName>(config.architecture),
          requireScalar<identity::TargetComponentName>(config.vendor),
          requireScalar<identity::TargetComponentName>(config.operatingSystem),
          requireScalar<identity::TargetComponentName>(config.environment),
          requireScalar<identity::TargetComponentName>("zom"_zc), pointerWidth,
          identity::Endianness::Little, zc::mv(featureValues));
      ZC_IF_SOME(value, projection) { return zc::mv(value); }
    }
    ZC_UNREACHABLE;
  }

  static ir::TargetRegistrySnapshot targetRegistry() {
    zc::Vector<ir::RegisteredTargetProfileRecord> profiles;
    // Builds one registered profile record from a target configuration. The
    // profile name selects the profile through `--target <name>`; the host
    // profile is always named "host" and the cross profile uses its triple.
    auto addProfile = [&](const HostTargetConfiguration& config, zc::StringPtr profileName,
                          uint32_t pointerWidth) {
      zc::Vector<ir::CanonicalTargetFeature> backendFeatures;
      auto specification = ir::CanonicalTargetSpec::from(
          config.triple, config.dataLayout, "generic"_zc, zc::mv(backendFeatures), "zom"_zc,
          ir::BackendPanicStrategy::Abort, config.objectFormat);
      auto name = package::RegisteredTargetProfileName::from(profileName);
      ZC_IF_SOME(profileNameValue, name) {
        ZC_IF_SOME(specificationValue, specification) {
          zc::Vector<identity::TargetFeatureName> semanticFeatures;
          zc::Vector<ir::CanonicalTargetSpec> specifications;
          specifications.add(zc::mv(specificationValue));
          auto profile = ir::RegisteredTargetProfileRecord::from(
              zc::mv(profileNameValue), semanticProjection(config, pointerWidth),
              zc::mv(semanticFeatures), zc::mv(specifications));
          ZC_IF_SOME(profileValue, profile) {
            profiles.add(zc::mv(profileValue));
            return;
          }
        }
      }
      ZC_UNREACHABLE;
    };

    const auto host = hostTargetConfiguration();
    addProfile(host, "host"_zc, static_cast<uint32_t>(sizeof(void*) * 8));
    ZC_IF_SOME(cross, crossTargetConfiguration()) { addProfile(cross, cross.triple, 64); }

    auto hostName = package::RegisteredTargetProfileName::from("host"_zc);
    ZC_IF_SOME(hostProfileName, hostName) {
      auto registry = ir::TargetRegistrySnapshot::from(zc::mv(hostProfileName), zc::mv(profiles));
      ZC_IF_SOME(value, registry) { return zc::mv(value); }
    }
    ZC_UNREACHABLE;
  }

  static package::RegisteredTargetService packageTargetService(
      const ir::TargetRegistrySnapshot& registry) {
    auto service = registry.packageTargetService();
    ZC_IF_SOME(value, service) { return zc::mv(value); }
    ZC_UNREACHABLE;
  }

  zc::MainBuilder::Validity diagnoseTargetSelectionIssue(
      ir::TargetSelectionVerificationIssue issue,
      package::PackagePanicStrategy requestedPanicStrategy) {
    if (issue == ir::TargetSelectionVerificationIssue::CapabilityUnavailable) {
      if (requestedPanicStrategy == package::PackagePanicStrategy::Unwind) {
        return operationalFailure("target"_zc, "panic-unwind-unsupported"_zc);
      }
      return operationalFailure("target"_zc, "capability-unavailable"_zc);
    }
    ZC_REQUIRE(commandIncidents.add(ir::IrDiagnosticProjector::project(issue)),
               "target-selection incident must fit the registered inventory");
    reportSessionIncident();
    return true;
  }

  zc::Maybe<zc::Vector<driver::CoreSourceInput>> readCoreSources(
      const zc::Filesystem& filesystem) const {
    try {
      auto executable = currentExecutablePath(filesystem);
      if (executable == zc::none) { return zc::none; }
      // The core library is a standard ZOM package rooted at share/zom/core/.
      // Its Zom.toml manifest declares the lib target whose path locates the
      // source tree, so the compiler discovers core sources the same way it
      // would for any user project.
      const auto packageRoot = ZC_ASSERT_NONNULL(executable)
                                   .parent()
                                   .parent()
                                   .append(zc::Path({"share"_zc, "zom"_zc, "core"_zc}));
      auto packageDir = filesystem.getRoot().tryOpenSubdir(packageRoot);
      if (packageDir == zc::none) { return zc::none; }
      auto& dir = ZC_ASSERT_NONNULL(packageDir);
      auto manifestSource = dir->openFile(zc::Path("Zom.toml"_zc))->readAllText();
      auto inventory = package::PackageSourceInventory::walk(*dir);
      if (inventory == zc::none) { return zc::none; }
      zc::Vector<identity::CanonicalPathSegment> manifestSegments;
      auto manifestSegment = identity::CanonicalPathSegment::fromSource("Zom.toml"_zc);
      if (manifestSegment == zc::none) { return zc::none; }
      manifestSegments.add(zc::mv(ZC_ASSERT_NONNULL(manifestSegment)));
      auto manifestPath =
          identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(manifestSegments));
      package::ManifestParser parser;
      auto parsed = parser.parseWorkspaceManifest(zc::mv(manifestPath), manifestSource,
                                                  ZC_ASSERT_NONNULL(inventory));
      if (parsed.is<package::ManifestFailure>()) { return zc::none; }
      const auto& manifest = parsed.get<package::NormalizedManifest>();
      if (!manifest.hasLibrary()) { return zc::none; }
      // The lib path is package-root-relative (e.g. "src/core.zom"). Its
      // parent directory is the source root for recursive collection.
      zc::Path libRelativePath(nullptr);
      for (const auto& segment : manifest.library().path().segments()) {
        libRelativePath = zc::mv(libRelativePath).append(segment.text());
      }
      auto sourceRoot = packageRoot.append(libRelativePath.parent());
      auto sourceDir = filesystem.getRoot().tryOpenSubdir(sourceRoot);
      if (sourceDir == zc::none) { return zc::none; }
      zc::Vector<driver::CoreSourceInput> sources;
      ZC_IF_SOME(root, sourceDir) { collectCoreSources(*root, ""_zc, sources); }
      if (sources.empty()) { return zc::none; }
      return zc::mv(sources);
    } catch (const zc::Exception&) { return zc::none; }
  }

  void collectCoreSources(const zc::ReadableDirectory& directory, zc::StringPtr prefix,
                          zc::Vector<driver::CoreSourceInput>& sources) const {
    for (const auto& entry : directory.listEntries()) {
      auto path = prefix.size() == 0 ? zc::str(entry.name) : zc::str(prefix, "/"_zc, entry.name);
      if (entry.type == zc::FsNode::Type::DIRECTORY) {
        auto subdir = directory.tryOpenSubdir(zc::Path::parse(entry.name));
        ZC_IF_SOME(child, subdir) { collectCoreSources(*child, path, sources); }
        continue;
      }
      if (entry.type != zc::FsNode::Type::FILE) { continue; }
      if (!path.endsWith(".zom"_zc)) { continue; }
      auto file = directory.openFile(zc::Path::parse(entry.name));
      auto bytes = file->readAllBytes();
      auto modulePath = zc::heapString(path.slice(0, path.size() - 4));
      auto dottedModulePath = modulePath.replace("/"_zc, "."_zc);
      sources.add(driver::CoreSourceInput{zc::mv(dottedModulePath), zc::mv(path), zc::mv(bytes)});
    }
  }

  zc::Maybe<package::InstalledPackageInputs> resolvePackageInput(
      const zc::Filesystem& filesystem, zc::PathPtr workspaceRoot,
      const package::NormalizedPackageCompilationRequest& normalizedRequest,
      package::VerifiedPackageCompilationRequest&& request,
      ir::VerifiedTargetSelection&& verifiedHostTarget,
      ir::VerifiedTargetSelection&& verifiedTarget, const package::NormalizedWorkspace& workspace) {
    auto& resolverMemory = session->getPackageResolutionMemoryResource();
    auto snapshotParent =
        filesystem.getRoot().tryOpenSubdir(workspaceRoot.parent(), zc::WriteMode::MODIFY);
    if (snapshotParent == zc::none) {
      reportOperationalFailure("package-materialization"_zc, "fresh-directory-create-failed"_zc);
      return zc::none;
    }
    zc::Own<const zc::Directory> snapshotParentDirectory;
    ZC_IF_SOME(directory, snapshotParent) { snapshotParentDirectory = zc::mv(directory); }
    package::ReplacementFreshSourceDirectoryFactory factory(*snapshotParentDirectory);

    auto resolved = package::resolveWorkspacePackageInput(
        filesystem, workspaceRoot, resolverMemory, normalizedRequest, zc::mv(request),
        zc::mv(verifiedHostTarget), zc::mv(verifiedTarget), workspace, factory);
    ZC_SWITCH_ONEOF(resolved) {
      ZC_CASE_ONEOF(inputs, package::InstalledPackageInputs) { return zc::mv(inputs); }
      ZC_CASE_ONEOF(failure, package::ResolveFailure) {
        emitResolveFailure(failure);
        return zc::none;
      }
      ZC_CASE_ONEOF(failure, package::VerifyFailure) {
        reportOperationalFailure("package-verification"_zc, package::verifyFailureDisplay(failure));
        return zc::none;
      }
    }
    ZC_UNREACHABLE;
  }

  // Reports each source-less workspace-resolution failure on the operational rail.
  void emitResolveFailure(const package::ResolveFailure& failure) {
    ZC_SWITCH_ONEOF(failure) {
      ZC_CASE_ONEOF(materialization, package::SourceMaterializationFailed) {
        reportOperationalFailure("package-materialization"_zc,
                                 package::materializationIssueDisplay(materialization.issue));
      }
      ZC_CASE_ONEOF(_, package::SnapshotParentUnavailable) {
        reportOperationalFailure("package-materialization"_zc, "fresh-directory-create-failed"_zc);
      }
      ZC_CASE_ONEOF(_, package::PackageNameOrVersionInvalid) {
        reportOperationalFailure("package-resolution"_zc, "package-name-or-version-invalid"_zc);
      }
      ZC_CASE_ONEOF(_, package::LocalRecordRejected) {
        reportOperationalFailure("package-resolution"_zc, "local-record-rejected"_zc);
      }
      ZC_CASE_ONEOF(_, package::LockReadFailed) {
        reportOperationalFailure("package-resolution"_zc, "lock-read-failed"_zc);
      }
      ZC_CASE_ONEOF(_, package::LockTrustDomainMismatch) {
        reportOperationalFailure("package-resolution"_zc, "lock-trust-domain-mismatch"_zc);
      }
      ZC_CASE_ONEOF(_, package::LockedResolveFailed) {
        reportOperationalFailure("package-resolution"_zc, "locked-resolve-failed"_zc);
      }
      ZC_CASE_ONEOF(_, package::LockWriteFailed) {
        reportOperationalFailure("package-resolution"_zc, "lock-write-failed"_zc);
      }
      ZC_CASE_ONEOF(_, package::ResolveFailed) {
        reportOperationalFailure("package-resolution"_zc, "resolve-failed"_zc);
      }
    }
  }

  zc::MainBuilder::Validity emitOutput() {
    auto result = emitOutputImpl();
    ZC_IF_SOME(issue, session->finishResolvedPackageSnapshots()) {
      reportOperationalFailure("package-materialization"_zc,
                               package::materializationIssueDisplay(issue));
      result = true;
    }
    if (reportSessionIncident()) return true;
    if (!diagnosticsPublished) {
      if (!session->finalizeDiagnostics()) {
        reportSessionIncident();
        return true;
      }
      ZC_IF_SOME(diagnostics, session->getDiagnostics()) {
        if (diagnostics.displayedCount() != 0) return publishDiagnostics();
      }
    }
    return result;
  }

  zc::MainBuilder::Validity emitOutputImpl() {
    if (reportSessionIncident()) { return true; }
    if (manifestPaths.size() > 1) {
      return operationalFailure("package-invocation"_zc, "invalid-manifest-path"_zc);
    }
    auto registry = targetRegistry();
    auto targets = packageTargetService(registry);
    auto normalized = package::normalizePackageCompilationRequest(zc::mv(packageRequest), targets);
    if (normalized.is<package::InvocationIssue>()) {
      return operationalFailure(
          "package-invocation"_zc,
          package::invocationIssueDisplay(normalized.get<package::InvocationIssue>()));
    }
    const auto& normalizedRequest = normalized.get<package::NormalizedPackageCompilationRequest>();
    auto verifiedHostTarget = registry.verify(normalizedRequest.hostTarget());
    if (verifiedHostTarget.is<ir::TargetSelectionVerificationIssue>()) {
      return diagnoseTargetSelectionIssue(
          verifiedHostTarget.get<ir::TargetSelectionVerificationIssue>(),
          normalizedRequest.hostTarget().panicStrategy());
    }
    auto verifiedTarget = registry.verify(normalizedRequest.target());
    if (verifiedTarget.is<ir::TargetSelectionVerificationIssue>()) {
      return diagnoseTargetSelectionIssue(
          verifiedTarget.get<ir::TargetSelectionVerificationIssue>(),
          normalizedRequest.target().panicStrategy());
    }
    auto filesystem = zc::newDiskFilesystem();
    auto manifest = package::discoverManifestPath(*filesystem, manifestPaths.asPtr());
    if (manifest.is<package::InvocationIssue>()) {
      return operationalFailure(
          "package-invocation"_zc,
          package::invocationIssueDisplay(manifest.get<package::InvocationIssue>()));
    }
    auto loadResult = package::loadWorkspace(*filesystem, zc::mv(manifest.get<zc::Path>()));
    if (loadResult.is<package::WorkspaceLoadFailure>()) {
      auto& failure = loadResult.get<package::WorkspaceLoadFailure>();
      ZC_SWITCH_ONEOF(failure) {
        ZC_CASE_ONEOF(parseFailure, package::ManifestParseFailed) {
          ZC_REQUIRE(session->addPackageDiagnostics(
                         package::projectManifestFailure(parseFailure.diagnosticDocuments.asPtr(),
                                                         parseFailure.failure),
                         parseFailure.diagnosticDocuments.asPtr()),
                     "manifest parse failure must resolve its retained provenance");
          return publishDiagnostics();
        }
        ZC_CASE_ONEOF(normalizeFailure, package::WorkspaceNormalizeFailed) {
          ZC_REQUIRE(
              session->addPackageDiagnostics(
                  package::projectManifestFailure(normalizeFailure.diagnosticDocuments.asPtr(),
                                                  normalizeFailure.failure),
                  normalizeFailure.diagnosticDocuments.asPtr()),
              "workspace normalize failure must resolve its retained provenance");
          return publishDiagnostics();
        }
        ZC_CASE_ONEOF(_, package::ManifestReadFailed) {
          return operationalFailure("package-manifest"_zc, "manifest-read-failed"_zc);
        }
        ZC_CASE_ONEOF(_, package::InventoryRejected) {
          return operationalFailure("package-input"_zc, "source-inventory-rejected"_zc);
        }
        ZC_CASE_ONEOF(_, package::DiagnosticDocumentRejected) {
          return operationalFailure("package-diagnostics"_zc, "diagnostic-document-rejected"_zc);
        }
      }
      ZC_UNREACHABLE
    }
    {
      auto& workspace = loadResult.get<package::LoadedWorkspace>();
      auto verified = package::verifyPackageCompilationRequest(
          normalized.get<package::NormalizedPackageCompilationRequest>(), workspace.workspace);
      if (verified.is<package::TargetSelectionIssue>()) {
        return operationalFailure(
            "package-target-selection"_zc,
            package::targetSelectionIssueDisplay(verified.get<package::TargetSelectionIssue>()));
      }
      if (verified.is<package::PackageToolchainModuleRootFailure>()) {
        const auto& failure = verified.get<package::PackageToolchainModuleRootFailure>();
        ZC_REQUIRE(
            session->addPackageDiagnostics(package::projectToolchainModuleRootFailure(
                                               workspace.diagnosticDocuments.asPtr(), failure),
                                           workspace.diagnosticDocuments.asPtr()),
            "verified package reservation failure must resolve its retained manifest");
        return publishDiagnostics();
      }
      auto& verifiedRequest = verified.get<package::VerifiedPackageCompilationRequest>();
      auto packageInput = resolvePackageInput(
          *filesystem, workspace.rootPath, normalizedRequest, zc::mv(verifiedRequest),
          zc::mv(verifiedHostTarget.get<ir::VerifiedTargetSelection>()),
          zc::mv(verifiedTarget.get<ir::VerifiedTargetSelection>()), workspace.workspace);
      if (packageInput == zc::none) {
        return operationalFailure("package-session"_zc, "input-verification-failed"_zc);
      }
      ZC_IF_SOME(input, packageInput) {
        if (!session->installVerifiedPackageInput(zc::mv(input))) {
          return operationalFailure("package-session"_zc, "input-installation-failed"_zc);
        }
      }
      auto coreSources = readCoreSources(*filesystem);
      if (coreSources == zc::none) {
        return operationalFailure("core-distribution"_zc, "core-source-read-failed"_zc);
      }
      if (!session->installCoreSources(zc::mv(ZC_ASSERT_NONNULL(coreSources)))) {
        if (reportSessionIncident()) return true;
        return operationalFailure("core-distribution"_zc, "installation-unavailable"_zc);
      }
      auto finalizedRoots = session->getFinalizedCompilationRoots();
      bool rootsAdmitted = finalizedRoots.size() != 0;
      for (const auto& root : finalizedRoots) {
        rootsAdmitted = session->addVerifiedPackageRoot(root) != zc::none && rootsAdmitted;
      }
      if (!rootsAdmitted) {
        return operationalFailure("package-build"_zc, "build-result-integrity-violation"_zc);
      }
    }

    const auto& options = session->getCompilerOptions();

    // 1. Parsing and structural discovery
    const bool frontendReady = session->parseSources();

    // 2. Early AST emission skips graph, binding, and checker failures after verified parsing.
    if (options.emission.outputType == basic::CompilerOptions::EmissionOptions::OutputType::AST &&
        session->hasVerifiedParsedSyntax()) {
      return emitAST();
    }
    if (!frontendReady || session->hasDiagnosticErrors()) {
      if (reportSessionIncident()) { return true; }
      if (session->hasDiagnosticErrors()) return publishDiagnostics();
      return zc::str("Compilation failed during parsing or module discovery.");
    }

    // 3. Binding
    if (!session->bindSources() || session->hasDiagnosticErrors()) {
      if (reportSessionIncident()) { return true; }
      if (session->hasDiagnosticErrors()) return publishDiagnostics();
      return zc::str("Compilation failed due to binding errors.");
    }

    // 4. Type checking (this also constructs and verifies HIR, Built MIR, and the
    // ownership overlays for every ordinary module).
    if (!session->checkSources() || session->hasDiagnosticErrors()) {
      if (reportSessionIncident()) { return true; }
      if (session->hasDiagnosticErrors()) return publishDiagnostics();
      if (reportIrOperationalFailures()) return true;
      return zc::str("Compilation failed due to type checking errors.");
    }

    // 4b. IR dumps run after the full HIR/MIR pipeline succeeds and stop here.
    if (options.emission.outputType == basic::CompilerOptions::EmissionOptions::OutputType::Hir) {
      return emitHir();
    }
    if (options.emission.outputType == basic::CompilerOptions::EmissionOptions::OutputType::Mir) {
      return emitMir();
    }

    if (action == CompilationAction::Run) {
#if ZOM_ENABLE_LLVM_BACKEND
      return runNativeExecutable();
#else
      return "The run command requires native code generation.";
#endif
    }
    if (action == CompilationAction::FrontendOnly) return true;

    // 5. Dispatch Dump
    if (options.emission.outputType ==
        basic::CompilerOptions::EmissionOptions::OutputType::Dispatch) {
      return emitDispatch();
    }

    // 6. Final Emission
    if (options.panicStrategy == basic::CompilerOptions::PanicStrategy::Unwind) {
      return operationalFailure("target"_zc, "panic-unwind-unsupported"_zc);
    }
    switch (options.emission.outputType) {
      case basic::CompilerOptions::EmissionOptions::OutputType::Binary:
        return emitBinary();

      default:
        return zc::str("Unknown or unsupported output type specified.");
    }
  }

  zc::MainBuilder::Validity emitAST() {
    const auto modules = session->retainedParsedModules();
    if (modules.size() == 0) { return "Failed to retain verified parser results."; }
    const auto& options = session->getCompilerOptions();

    zc::Maybe<zc::Own<zc::OutputStream>> outputStream = createOutputStream(
        options.emission.outputPath, options.emission.astDumpFormat, DumpOutputKind::Ast);
    ZC_IF_SOME(stream, outputStream) {
      return dumpASTsToStream(*stream, modules, options.emission.astDumpFormat);
    }

    return "Failed to create output stream.";
  }

  zc::MainBuilder::Validity emitDispatch() {
    zc::Maybe<zc::Own<zc::OutputStream>> outputStream = createOutputStream(
        compilerOpts.emission.outputPath, ASTDumpFormat::Tree, DumpOutputKind::Dispatch);
    ZC_IF_SOME(stream, outputStream) { return dumpDispatchToStream(*stream); }

    return "Failed to create output stream.";
  }

  // RFC 0048 deterministic IR dumps. HIR uses its canonical textual dump; MIR uses
  // the canonical per-function framed records rendered as hex. Both are
  // build-path independent and stable across processes, so the corpus parity
  // tool can diff them across builds for accepted programs.
  zc::MainBuilder::Validity emitHir() {
    zc::Maybe<zc::Own<zc::OutputStream>> outputStream = createOutputStream(
        compilerOpts.emission.outputPath, ASTDumpFormat::Tree, DumpOutputKind::Hir);
    ZC_IF_SOME(stream, outputStream) {
      const auto modules = session->getVerifiedHirModules();
      for (size_t index = 0; index < modules.size(); ++index) {
        stream->write(zc::str("=== module ", index, " ===\n").asBytes());
        auto text = modules[index].dump();
        if (text == zc::none) { return "HIR dump is unavailable."; }
        ZC_IF_SOME(value, text) { stream->write(value.asBytes()); }
        stream->write("\n"_zcb);
      }
      return true;
    }
    return "Failed to create output stream.";
  }

  zc::MainBuilder::Validity emitMir() {
    zc::Maybe<zc::Own<zc::OutputStream>> outputStream = createOutputStream(
        compilerOpts.emission.outputPath, ASTDumpFormat::Tree, DumpOutputKind::Mir);
    ZC_IF_SOME(stream, outputStream) {
      const auto modules = session->getOwnershipCheckedMirModules();
      const auto types = session->getSemanticTypeStore();
      const auto repository = session->getCheckedFactsRepository();
      if (types == zc::none || repository == zc::none) { return "MIR dump is unavailable."; }
      const auto leases = session->getCheckedEvidenceLeases();
      for (size_t moduleIndex = 0; moduleIndex < modules.size(); ++moduleIndex) {
        const auto& built = modules[moduleIndex].builtMir();
        zc::Maybe<checker::checked::CheckedFactsRecordView> records;
        for (const auto& lease : leases) {
          if (lease.module() == built.module()) {
            records.emplace(ZC_ASSERT_NONNULL(repository), lease);
            break;
          }
        }
        const auto functions = built.functions();
        stream->write(zc::str("=== module ", moduleIndex, " revision ",
                              zc::encodeHex(built.revision().digest().bytes()), " functions ",
                              functions.size(), " ===\n")
                          .asBytes());
        for (size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex) {
          auto encoded = built.encodeFunctionRecord(functions[functionIndex],
                                                    ZC_ASSERT_NONNULL(types), records);
          if (encoded == zc::none) { return "MIR function encoding failed."; }
          const auto& bytes = ZC_ASSERT_NONNULL(encoded);
          stream->write(
              zc::str("--- function ", functionIndex, " bytes ", bytes.size(), " ---\n").asBytes());
          stream->write(zc::encodeHex(bytes.asPtr()).asBytes());
          stream->write("\n"_zcb);
        }
      }
      // RFC 0056: the monomorphized instances are post-MIR artifacts, so they
      // render in their own deterministic section in byte-sorted identity
      // order: the derived object symbol, the length-framed identity, and the
      // canonical substituted body. A module with zero instances prints
      // nothing, so generic-parametric-only and instance-free sources keep
      // their source-only dump. Generic templates stay in the source function
      // section above; instances never replace them there.
      const auto monoSets = session->getVerifiedMonoInstanceSets();
      for (size_t moduleIndex = 0; moduleIndex < monoSets.size(); ++moduleIndex) {
        const auto& instances = monoSets[moduleIndex].instances();
        if (instances.size() == 0) { continue; }
        stream->write(zc::str("=== module ", moduleIndex, " instances ", instances.size(), " ===\n")
                          .asBytes());
        for (size_t instanceIndex = 0; instanceIndex < instances.size(); ++instanceIndex) {
          const auto& instance = instances[instanceIndex];
          auto symbol = ir::deriveMonoInstanceSymbol(instance.identityFrame.asPtr());
          if (symbol == zc::none) { return "Mono instance identity frame is malformed."; }
          const auto& built = modules[moduleIndex].builtMir();
          auto encoded = built.encodeFunctionRecord(instance.body, ZC_ASSERT_NONNULL(types));
          if (encoded == zc::none) { return "Mono instance body encoding failed."; }
          const auto& body = ZC_ASSERT_NONNULL(encoded);
          stream->write(zc::str("--- instance ", instanceIndex, " symbol ",
                                ZC_ASSERT_NONNULL(symbol), " identity ",
                                instance.identityFrame.size(), " bytes body ", body.size(),
                                " bytes ---\n")
                            .asBytes());
          stream->write(zc::encodeHex(instance.identityFrame.asPtr()).asBytes());
          stream->write("\n"_zcb);
          stream->write(zc::encodeHex(body.asPtr()).asBytes());
          stream->write("\n"_zcb);
        }
      }
      return true;
    }
    return "Failed to create output stream.";
  }

private:
  enum class CompilationAction : uint8_t { Emit, FrontendOnly, Run };

  using ASTDumpFormat = basic::CompilerOptions::EmissionOptions::ASTDumpFormat;

  enum class DumpOutputKind {
    Ast,
    Dispatch,
    Hir,
    Mir,
  };

  static ast::AstDumpFormat toAstDumpFormat(ASTDumpFormat format) {
    switch (format) {
      case ASTDumpFormat::Tree:
        return ast::AstDumpFormat::Tree;
      case ASTDumpFormat::Json:
        return ast::AstDumpFormat::Json;
      case ASTDumpFormat::Raw:
        return ast::AstDumpFormat::Raw;
    }
    ZC_UNREACHABLE;
  }

  /// Creates an appropriate output stream based on the given path and format
  zc::Maybe<zc::Own<zc::OutputStream>> createOutputStream(
      const zc::Maybe<zc::StringPtr>& outputPath, ASTDumpFormat format, DumpOutputKind kind) {
    ZC_IF_SOME(path, outputPath) { return createFileOutputStream(path, format, kind); }
    // Use stdout file descriptor to ensure shell redirection works properly
    return zc::heap<zc::FdOutputStream>(STDOUT_FILENO);
  }

  /// Creates a file output stream, handling directory paths appropriately
  zc::Maybe<zc::Own<zc::OutputStream>> createFileOutputStream(zc::StringPtr outputPath,
                                                              ASTDumpFormat format,
                                                              DumpOutputKind kind) {
    zc::Maybe<zc::Own<zc::OutputStream>> result;
    auto exception = zc::runCatchingExceptions([&]() {
      auto filesystem = zc::newDiskFilesystem();
      const bool isAbsolute = outputPath.size() > 0 && outputPath[0] == '/';

      const zc::Directory& baseDir = isAbsolute ? filesystem->getRoot() : filesystem->getCurrent();
      const zc::StringPtr pathText = isAbsolute ? outputPath.slice(1) : outputPath;
      const zc::Path path = resolveOutputPath(pathText, format, kind, baseDir);

      auto file = baseDir.openFile(
          path, zc::WriteMode::CREATE | zc::WriteMode::MODIFY | zc::WriteMode::CREATE_PARENT);
      result = zc::heap<basic::FileOutputStream>(zc::mv(file));
    });
    if (exception != zc::none) { return zc::none; }
    return result;
  }

  /// Resolves the final output path, generating filename if path is a directory
  zc::Path resolveOutputPath(zc::StringPtr outputPath, ASTDumpFormat format, DumpOutputKind kind,
                             const zc::Directory& currentDir) {
    zc::Path path = zc::Path::parse(outputPath);

    if (currentDir.exists(path)) {
      auto stat = currentDir.lstat(path);
      if (stat.type == zc::FsNode::Type::DIRECTORY) {
        zc::String filename = generateDefaultFilename(format, kind);
        path = path.append(zc::mv(filename));
      }
    }

    return path;
  }

  /// Generates a default filename based on the first source file and format
  zc::String generateDefaultFilename(ASTDumpFormat format, DumpOutputKind kind) {
    static constexpr char kDefaultBaseName[] = "ast_dump";

    auto maybeBaseName = extractSourceBaseName();
    zc::String baseName;
    ZC_IF_SOME(name, maybeBaseName) {
      baseName = zc::mv(name);
    } else {
      baseName = zc::str(kDefaultBaseName);
    }
    zc::StringPtr extension;
    switch (kind) {
      case DumpOutputKind::Ast:
        extension = ast::astDumpFileExtension(toAstDumpFormat(format));
        break;
      case DumpOutputKind::Dispatch:
        extension = ".dispatch.txt"_zc;
        break;
      case DumpOutputKind::Hir:
        extension = ".hir.txt"_zc;
        break;
      case DumpOutputKind::Mir:
        extension = ".mir.txt"_zc;
        break;
    }

    return zc::str(baseName, extension);
  }

  /// Extracts base name from the first source file
  zc::Maybe<zc::String> extractSourceBaseName() {
    auto modules = session->materializeParsedModules();
    if (modules == zc::none || ZC_ASSERT_NONNULL(modules).size() == 0) { return zc::none; }

    const source::BufferId& firstBufferId = ZC_ASSERT_NONNULL(modules)[0].buffer();

    const auto& sourceManager = session->getSourceManager();
    zc::StringPtr filePath = sourceManager.getIdentifierForBuffer(firstBufferId);

    zc::Path sourcePath = zc::Path::parse(filePath);
    auto basenamePath = sourcePath.basename();

    if (basenamePath.size() == 0) return zc::none;

    zc::StringPtr filename = basenamePath[0];
    return filename.endsWith(".zom") ? zc::str(filename.slice(0, filename.size() - 4))
                                     : zc::str(filename);
  }

  zc::MainBuilder::Validity dumpASTsToStream(zc::OutputStream& outputStream, const auto& modules,
                                             ASTDumpFormat format) {
    for (const auto& module : modules) {
      const auto& parsedModule = module.parsedModule();
      if (parsedModule.source().crate().unit().kind() !=
          identity::CompilationUnitKind::UserPackage) {
        continue;
      }
      const auto syntax = parsedModule.sourceBackedSyntax();

      ZC_IF_SOME(error, ast::dumpTree(outputStream, syntax.tree(), syntax.sourceManager(),
                                      toAstDumpFormat(format))) {
        return zc::mv(error);
      }
    }

    return true;
  }

  zc::MainBuilder::Validity dumpDispatchToStream(zc::OutputStream&) {
    return "Verified checked dispatch facts are unavailable.";
  }

  zc::MainBuilder::Validity emitBinary() {
#if ZOM_ENABLE_LLVM_BACKEND
    return emitNativeObject();
#else
    return operationalFailure("backend"_zc, "binary-emission-unavailable"_zc);
#endif
  }

#if ZOM_ENABLE_LLVM_BACKEND
  using NativeObjectResult = zc::OneOf<zc::Array<uint8_t>, zc::String>;

  // Sentinel returned from buildNativeObject when an LIR verification finding
  // was projected onto commandIncidents; callers detect it and surface the
  // incident rail instead of treating it as an ordinary operational error.
  static bool isLirVerificationSentinel(const zc::String& value) {
    return value == "__zom_lir_verification_incident__"_zc;
  }

  bool lirVerificationIncident = false;

  // Whether the lowered LIR module declares the reserved `zom.module_init`
  // entry the runtime `_start` calls. Object emission does not need it, but
  // `zomc run` cannot link without it, and a linker failure would surface as an
  // opaque operational error instead of the actual reason.
  bool moduleInitAbsent = false;

  NativeObjectResult buildNativeObject() {
    lirVerificationIncident = false;
    moduleInitAbsent = false;
    const auto mirModules = session->getOwnershipCheckedMirModules();
    if (mirModules.size() != 1) {
      return NativeObjectResult(zc::str(
          "Binary emission currently supports exactly one module; got ", mirModules.size(), "."));
    }
    const auto functions = mirModules[0].builtMir().functions();
    if (functions.size() == 0) {
      return NativeObjectResult(zc::str("Binary emission requires at least one function."));
    }
    auto semanticTypes = session->getSemanticTypeStore();
    if (semanticTypes == zc::none) {
      return NativeObjectResult(zc::str("No semantic type store is available."));
    }
    // Select the MIR -> LIR lowering by module shape. A single function is
    // tried against every single-function lowering shape in order (the
    // scalar-initializer slice, then the boolean-conditional diamond, the
    // reducible while-loop, the do-while loop-body, the comparison-driven
    // conditional, the aggregate
    // field-return, and so on through the full ladder). A two-function module
    // is tried against the same-module direct-call slices (KR5.2 C4/C5): the
    // caller and the callee are identified by block count, and the deeper
    // `lowerCallModule` / `lowerCallModuleWithArgument` gates (including the
    // call targeting the identified callee and the argument count) fail-close
    // any residual mismatch. A three-function module is tried against the
    // three-function call-chain slices (direct-call-with-leaf, receiver
    // self-call, void-setter-then-value-getter, two-impl devirtualization,
    // dyn live-erase, stored-erase). When no call-chain shape matches -- or
    // the module has four or more functions -- every function is lowered
    // independently through the full single-function ladder and combined
    // into one LIR module. The multi-block single-function slices keep their
    // own parameterized symbols (`zom.conditional`, `zom.loop`,
    // `zom.conditional_cmp`), so they produce a relocatable object only. The
    // call slices fold a parameter-free caller to the reserved no-argument
    // `zom.module_init` entry the runtime `_start` calls, so they run
    // natively; a parameterized caller keeps `zom.caller` and stays
    // object-only. The scalar and aggregate field-return slices fold to
    // `zom.module_init` unconditionally. When independently-lowered functions
    // collide on a symbol (most commonly `zom.module_init`), all but the
    // first are renamed to a unique `zom.standalone_<N>` symbol so the
    // structural verifier's unique-symbol invariant holds. Every other shape
    // stays fail-closed here, and `zomc run` remains gated on the
    // host-compatibility path regardless.
    zc::Maybe<lir::Module> lir;
    // Populated by the RFC 0056 monomorphic instance-call slice so translation
    // validation outside the semantic-types block can present the joined
    // caller/instance module with its Source and Instance identities.
    zc::Vector<lir::MonoCallUnit> monomorphicUnits;
    ZC_IF_SOME(types, semanticTypes) {
      // Standalone single-function ladder: tries every single-function
      // lowering shape in order. Shared by the one-function path and the
      // multi-function standalone fallback so both admit the same shapes.
      auto lowerStandaloneFunction = [&](const mir::MirFunction& fn) -> zc::Maybe<lir::Module> {
        if (fn.kind == mir::MirFunctionKind::ModuleInitializer) {
          return lir::MirToLirLowering::lowerScalarInitializer(fn, types);
        }
        if (fn.kind != mir::MirFunctionKind::Function) { return zc::none; }
        zc::Maybe<lir::Module> lowered = lir::MirToLirLowering::lowerConditionalReturn(fn, types);
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerLoopBodyReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerDoWhileLoopBodyReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerWhileLoopBodyComparisonReturn(fn, types);
        }
        if (lowered == zc::none) { lowered = lir::MirToLirLowering::lowerForLoopReturn(fn, types); }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerNestedForLoopAccumulatorReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerForLoopAccumulatorReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerEqualityConditionalReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerLeadingLocalConditionalReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerTernaryLocalReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerAggregateFieldInitializer(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerAggregateReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerLocalFieldBinaryReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerDynFieldAggregateReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerExistentialReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerScalarConstantReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerArithmeticReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerScalarLocalOverwriteReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerSequentialLocalReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerRawPointerWriteReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerRawDereferenceReturn(fn, types);
        }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerArrayIndexFoldReturn(fn, types);
        }
        if (lowered == zc::none) { lowered = lir::MirToLirLowering::lowerScalarReturn(fn, types); }
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerEmptyBodyVoidFunction(fn, types);
        }
        // General construct-level lowering, appended last so every shape
        // template above keeps its current lowering byte-for-byte. It serves
        // the scalar bodies no template enumerates (a leading initialized user
        // local, a derived bool temporary, a diamond overwriting a local that
        // already holds a value) and declines everything else.
        if (lowered == zc::none) {
          lowered = lir::MirToLirLowering::lowerGeneralScalarFunction(fn, types);
        }
        return lowered;
      };
      // Standalone multi-function fallback: lower each function independently
      // through the full single-function ladder and combine into one LIR
      // module. The LIR structural verifier rejects duplicate symbols, so any
      // function whose lowered symbol collides with an already-added function
      // is renamed to a unique standalone symbol.
      auto lowerStandaloneModule =
          [&](zc::ArrayPtr<const mir::MirFunction> fns) -> zc::Maybe<lir::Module> {
        zc::Vector<lir::Function> loweredFunctions;
        for (const auto& fn : fns) {
          auto lowered = lowerStandaloneFunction(fn);
          if (lowered == zc::none) { return zc::none; }
          auto singleFns = ZC_ASSERT_NONNULL(lowered).takeFunctions();
          if (singleFns.size() != 1) { return zc::none; }
          auto function = zc::mv(singleFns[0]);
          for (const auto& existing : loweredFunctions) {
            if (existing.symbolName() == function.symbolName()) {
              function =
                  zc::mv(function).withSymbol(zc::str("zom.standalone_", loweredFunctions.size()));
              break;
            }
          }
          loweredFunctions.add(zc::mv(function));
        }
        if (loweredFunctions.size() != fns.size()) { return zc::none; }
        return lir::Module(zc::mv(loweredFunctions));
      };

      // Monomorphic call slice: every source caller whose entry Call edge names
      // an Instance identity is paired with its verified substituted instance
      // body from the published mono set, not with the parameterized source
      // template. All such callers are lowered together as one joined module:
      // the first parameter-free caller folds to zom.module_init and every
      // distinct instance is emitted once under its derived zom.mono symbol.
      // It runs before the block-count ladder because an Instance edge never
      // matches a Source-owner lookup. An unresolved instance or any caller
      // outside the admitted single-argument scalar shape abandons the plan and
      // falls through to the fail-closed block-count ladder.
      if (lir == zc::none) {
        zc::Vector<lir::MonoCallUnit> units;
        bool planComplete = true;
        for (const auto& caller : functions) {
          if (caller.blocks.size() < 1 ||
              caller.blocks[0].terminator.kind() != mir::MirTerminatorKind::Call) {
            continue;
          }
          const auto& edge = caller.blocks[0].terminator.callValue();
          if (edge.callee.kind() != mir::MirCallableIdentityKind::Instance) { continue; }
          const mir::MirFunction* instanceBody = nullptr;
          zc::ArrayPtr<const uint8_t> instanceFrame;
          for (const auto& monoSet : session->getVerifiedMonoInstanceSets()) {
            for (const auto& instance : monoSet.instances()) {
              if (instance.identity == edge.callee.instanceValue()) {
                instanceBody = &instance.body;
                instanceFrame = instance.identityFrame.asPtr();
                break;
              }
            }
            if (instanceBody != nullptr) { break; }
          }
          if (instanceBody == nullptr) {
            planComplete = false;
            break;
          }
          units.add(lir::MonoCallUnit{&caller, instanceBody, edge.callee.clone(), instanceFrame});
        }
        if (planComplete && units.size() > 0) {
          auto lowered = lir::MirToLirLowering::lowerMonomorphicCallModule(units.asPtr(), types);
          if (lowered != zc::none) {
            lir = zc::mv(ZC_ASSERT_NONNULL(lowered));
            monomorphicUnits = zc::mv(units);
          }
        }
      }

      if (lir != zc::none) {
        // Monomorphic instance call already lowered above.
      } else if (functions.size() == 1) {
        lir = lowerStandaloneFunction(functions[0]);
      } else if (functions.size() == 2) {
        // RFC 0066 G4-4: a two-block task-spawn caller whose entry block ends in
        // a TaskSpawn terminator, paired with the entry thunk function. Detect
        // the unique TaskSpawn caller before the direct-call classification.
        // lowerTaskSpawnModule self-validates every shape constraint (two
        // blocks, Source thunk identity, constant or unprojected-place i64
        // argument, Return continuation) and returns none for anything else, so
        // a decline leaves `lir` unset for the call ladders below.
        {
          zc::Maybe<size_t> spawnCallerIndex;
          for (size_t index = 0; index < functions.size(); ++index) {
            const auto& spawnCandidate = functions[index];
            if (!spawnCandidate.blocks.empty() &&
                spawnCandidate.blocks[0].terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
              if (spawnCallerIndex != zc::none) {
                spawnCallerIndex = zc::none;
                break;
              }
              spawnCallerIndex = index;
            }
          }
          ZC_IF_SOME(spawnCaller, spawnCallerIndex) {
            const size_t thunkIndex = spawnCaller == 0 ? 1 : 0;
            lir = lir::MirToLirLowering::lowerTaskSpawnModule(functions[spawnCaller],
                                                              functions[thunkIndex], types);
            // RFC 0060: the three-block combined spawn-join caller (spawn,
            // join, return) has its own module-level lowerer; the standalone
            // two-block shape above declines it on block count.
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCombinedTaskSpawnJoinModule(
                  functions[spawnCaller], functions[thunkIndex], types);
            }
          }
        }
        // Two functions: identify the unique direct-call caller/callee pair by
        // block count. The caller is a `Function` with two blocks (entry Call,
        // continuation Return); the callee is a Method with one block (the
        // constant/field/parameter slices) or four blocks (the receiver method
        // conditional diamond). If both roles are filled by exactly one distinct
        // function, lower the pair -- first as a zero-argument call (KR5.2 C4),
        // then a single-argument call (KR5.2 C5), then a two-argument call
        // (multi-argument slice). The three lowerings' internal gates (callee
        // local/parameter count, call argument count, and the call targeting the
        // identified callee) select at most one; any ambiguity (same-shape
        // pair, missing role) or residual mismatch leaves `lir` as none.
        auto isCaller = [](const mir::MirFunction& fn) {
          if (fn.kind != mir::MirFunctionKind::Function) { return false; }
          if (fn.blocks.size() == 2 || fn.blocks.size() == 3) { return true; }
          // The forced-unwrap (`!!`) caller has a 4-block CFG whose entry
          // block is a Call terminator; distinguish it from a 4-block
          // conditional callee whose entry block is a SwitchInt.
          if (fn.blocks.size() == 4 && !fn.blocks.empty() &&
              fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call) {
            return true;
          }
          // The call-in-condition caller has a 5-block CFG whose entry
          // block is a Call terminator (entry Call, switch SwitchInt,
          // then/else Assign+Goto, join Return).
          if (fn.blocks.size() == 5 && !fn.blocks.empty() &&
              fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call) {
            return true;
          }
          return false;
        };
        auto isCallee = [](const mir::MirFunction& fn) {
          return fn.kind == mir::MirFunctionKind::Function &&
                 (fn.blocks.size() == 1 || fn.blocks.size() == 4 ||
                  (fn.blocks.size() >= 6 && fn.blocks.size() % 2 == 0));
        };
        zc::Maybe<size_t> callerIndex;
        zc::Maybe<size_t> calleeIndex;
        for (size_t index = 0; index < functions.size(); ++index) {
          if (isCaller(functions[index])) {
            if (callerIndex != zc::none) {
              callerIndex = zc::none;
              break;
            }
            callerIndex = index;
          } else if (isCallee(functions[index])) {
            if (calleeIndex != zc::none) {
              calleeIndex = zc::none;
              break;
            }
            calleeIndex = index;
          }
        }
        ZC_IF_SOME(caller, callerIndex) {
          ZC_IF_SOME(callee, calleeIndex) {
            // Guarded like every later ladder entry so a module already lowered
            // by the TaskSpawn arm above is never replaced by a none result.
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModule(functions[caller], functions[callee],
                                                           types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModuleWithArgument(functions[caller],
                                                                       functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModuleWithConditionalCallee(
                  functions[caller], functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModuleWithLeadingLocalCallee(
                  functions[caller], functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModuleWithChainedConditionalCallee(
                  functions[caller], functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerScalarLocalCallModule(functions[caller],
                                                                      functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallThenLocalArithmeticModule(
                  functions[caller], functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModuleWithArithmeticCallee(
                  functions[caller], functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallModuleWithArguments(functions[caller],
                                                                        functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCodePointerCallModule(functions[caller],
                                                                      functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerByValueAggregateCallModule(
                  functions[caller], functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerReceiverCallModule(functions[caller],
                                                                   functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerReceiverCallTwiceModule(functions[caller],
                                                                        functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerErrorUnwrapCallModule(functions[caller],
                                                                      functions[callee], types);
            }
            if (lir == zc::none) {
              lir = lir::MirToLirLowering::lowerCallInConditionModule(functions[caller],
                                                                      functions[callee], types);
            }
          }
        }
        if (lir == zc::none) {
          // Dyn field-access module: one Function-sourced two-block entry
          // whose entry block ends in an IndirectCall, plus one Method-sourced
          // one-block constant-return leaf. The entry constructs a struct
          // with a per-field erased dyn-typed field, reads the field into a
          // dyn-typed local, and dispatches through the vtable to the leaf.
          zc::Maybe<size_t> dynEntryIndex;
          zc::Maybe<size_t> dynLeafIndex;
          for (size_t index = 0; index < functions.size(); ++index) {
            const auto& fn = functions[index];
            if (fn.kind == mir::MirFunctionKind::Function &&
                fn.sourceDefinitionKind == identity::DefinitionKind::Function &&
                fn.blocks.size() == 2 &&
                fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
              if (dynEntryIndex != zc::none) {
                dynEntryIndex = zc::none;
                break;
              }
              dynEntryIndex = index;
            } else if (fn.kind == mir::MirFunctionKind::Function &&
                       fn.sourceDefinitionKind == identity::DefinitionKind::Method &&
                       fn.blocks.size() == 1) {
              if (dynLeafIndex != zc::none) {
                dynLeafIndex = zc::none;
                break;
              }
              dynLeafIndex = index;
            }
          }
          if (dynEntryIndex != zc::none && dynLeafIndex != zc::none &&
              ZC_ASSERT_NONNULL(dynEntryIndex) != ZC_ASSERT_NONNULL(dynLeafIndex)) {
            lir = lir::MirToLirLowering::lowerDynFieldAccessReturnModule(
                functions[ZC_ASSERT_NONNULL(dynEntryIndex)],
                functions[ZC_ASSERT_NONNULL(dynLeafIndex)], types);
          }
        }
        if (lir == zc::none) {
          // Standalone multi-function module: no caller/callee pair exists.
          // Lower each function individually through the full single-function
          // ladder and combine into one LIR module.
          lir = lowerStandaloneModule(functions);
        }
      } else {
        // Three or more functions. A three-function module is tried against
        // the three-function call-chain slices below; a module with four or
        // more functions skips them and falls through to the standalone
        // fallback, which lowers each function independently.
        if (functions.size() == 3) {
          // Three functions: either one same-module direct-call caller plus its
          // callee plus one standalone scalar leaf (S-call), or a receiver
          // self-call chain (module caller -> forwarding Method -> leaf Method).
          // The self-call chain is distinguished by two Method-sourced functions
          // whose two-block member forwards its leading receiver parameter, so it
          // is classified before the generic unique-caller scan.
          {
            // Void-then-value receiver module: one Function-sourced three-block
            // caller (bb0 mutating unit Call, bb1 shared value Call, bb2 value
            // Return) and two one-block Method owners, each resolved from one Call
            // terminator's callee owner. A non-unique caller or owner leaves lir
            // unset so the later ladders reject the module.
            zc::Maybe<size_t> voidCallerIndex;
            for (size_t index = 0; index < functions.size(); ++index) {
              const auto& fn = functions[index];
              if (fn.kind == mir::MirFunctionKind::Function &&
                  fn.sourceDefinitionKind == identity::DefinitionKind::Function &&
                  fn.blocks.size() == 3 &&
                  fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call &&
                  fn.blocks[1].terminator.kind() == mir::MirTerminatorKind::Call &&
                  fn.blocks[2].terminator.kind() == mir::MirTerminatorKind::Return) {
                if (voidCallerIndex != zc::none) {
                  voidCallerIndex = zc::none;
                  break;
                }
                voidCallerIndex = index;
              }
            }
            ZC_IF_SOME(caller, voidCallerIndex) {
              const auto& callerFn = functions[caller];
              const auto& mutatingCall = callerFn.blocks[0].terminator.callValue();
              const auto& readCall = callerFn.blocks[1].terminator.callValue();
              auto resolveMethod = [&](const mir::MirCallableIdentity& owner) -> zc::Maybe<size_t> {
                zc::Maybe<size_t> hit;
                for (size_t index = 0; index < functions.size(); ++index) {
                  if (index == caller) continue;
                  if (owner.isSourceFor(functions[index].owner) &&
                      functions[index].kind == mir::MirFunctionKind::Function &&
                      functions[index].sourceDefinitionKind == identity::DefinitionKind::Method &&
                      functions[index].blocks.size() == 1) {
                    if (hit != zc::none) return zc::none;
                    hit = index;
                  }
                }
                return hit;
              };
              auto setterIndex = resolveMethod(mutatingCall.callee);
              auto getterIndex = resolveMethod(readCall.callee);
              if (setterIndex != zc::none && getterIndex != zc::none &&
                  ZC_ASSERT_NONNULL(setterIndex) != ZC_ASSERT_NONNULL(getterIndex)) {
                lir = lir::MirToLirLowering::lowerReceiverVoidThenValueCallModule(
                    functions[caller], functions[ZC_ASSERT_NONNULL(setterIndex)],
                    functions[ZC_ASSERT_NONNULL(getterIndex)], types);
              }
            }
          }
          zc::Maybe<size_t> receiverCallerIndex;
          zc::Maybe<size_t> forwarderIndex;
          zc::Maybe<size_t> selfCallLeafIndex;
          for (size_t index = 0; index < functions.size(); ++index) {
            const auto& fn = functions[index];
            if (fn.kind != mir::MirFunctionKind::Function || fn.blocks.size() != 2) { continue; }
            if (fn.sourceDefinitionKind == identity::DefinitionKind::Function) {
              if (receiverCallerIndex == zc::none) receiverCallerIndex = index;
            } else if (fn.sourceDefinitionKind == identity::DefinitionKind::Method) {
              // The forwarding Method calls a Method with exactly one argument.
              if (fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call &&
                  fn.blocks[0].terminator.callValue().arguments.size() == 1 &&
                  forwarderIndex == zc::none) {
                forwarderIndex = index;
              }
            }
          }
          ZC_IF_SOME(forwarder, forwarderIndex) {
            const auto& forwarderFn = functions[forwarder];
            if (forwarderFn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call) {
              const auto& forwardCall = forwarderFn.blocks[0].terminator.callValue();
              for (size_t index = 0; index < functions.size(); ++index) {
                if (index == forwarder) { continue; }
                if (forwardCall.callee.isSourceFor(functions[index].owner) &&
                    functions[index].kind == mir::MirFunctionKind::Function &&
                    functions[index].sourceDefinitionKind == identity::DefinitionKind::Method &&
                    functions[index].blocks.size() == 1) {
                  selfCallLeafIndex = index;
                  break;
                }
              }
            }
          }
          if (receiverCallerIndex != zc::none && forwarderIndex != zc::none &&
              selfCallLeafIndex != zc::none) {
            ZC_IF_SOME(caller, receiverCallerIndex) {
              ZC_IF_SOME(forward, forwarderIndex) {
                ZC_IF_SOME(leaf, selfCallLeafIndex) {
                  lir = lir::MirToLirLowering::lowerReceiverSelfCallModule(
                      functions[caller], functions[forward], functions[leaf], types);
                }
              }
            }
          }
          if (lir == zc::none) {
            // Same-module call chain `entry -> middle -> leaf`. Unlike the
            // direct-call ladder below, TWO functions here have the two-block
            // call shape, so that ladder's uniqueness test would clear the
            // caller index and skip this shape entirely. Identify the chain by
            // following calls instead: the caller is the two-block function
            // whose call target is itself called by no other function, its
            // callee is the function it names, and the leaf is the callee's own
            // call target. Any other topology leaves `lir` as none.
            auto isChainLink = [](const mir::MirFunction& fn) {
              return fn.kind == mir::MirFunctionKind::Function && fn.blocks.size() == 2 &&
                     !fn.blocks.empty() &&
                     fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call;
            };
            zc::Maybe<size_t> outermost;
            for (size_t index = 0; index < functions.size(); ++index) {
              if (!isChainLink(functions[index])) { continue; }
              const auto& target = functions[index].blocks[0].terminator.callValue().callee;
              // The outermost link is the one nobody else calls.
              bool calledByAnother = false;
              for (size_t other = 0; other < functions.size(); ++other) {
                if (other == index || !isChainLink(functions[other])) { continue; }
                if (functions[other].blocks[0].terminator.callValue().callee.isSourceFor(
                        functions[index].owner)) {
                  calledByAnother = true;
                  break;
                }
              }
              if (!calledByAnother && !target.isSourceFor(functions[index].owner)) {
                if (outermost != zc::none) {
                  outermost = zc::none;
                  break;
                }
                outermost = index;
              }
            }
            ZC_IF_SOME(outer, outermost) {
              const auto& outerFn = functions[outer];
              const auto& middleOwner = outerFn.blocks[0].terminator.callValue().callee;
              zc::Maybe<size_t> middleIndex;
              for (size_t index = 0; index < functions.size(); ++index) {
                if (middleOwner.isSourceFor(functions[index].owner)) { middleIndex = index; }
              }
              ZC_IF_SOME(middle, middleIndex) {
                if (isChainLink(functions[middle])) {
                  const auto& leafOwner = functions[middle].blocks[0].terminator.callValue().callee;
                  zc::Maybe<size_t> leafIndex;
                  for (size_t index = 0; index < functions.size(); ++index) {
                    if (index != outer && index != middle &&
                        leafOwner.isSourceFor(functions[index].owner)) {
                      leafIndex = index;
                    }
                  }
                  ZC_IF_SOME(leaf, leafIndex) {
                    lir = lir::MirToLirLowering::lowerCallChainModule(
                        functions[outer], functions[middle], functions[leaf], types);
                  }
                }
              }
            }
          }
          if (lir == zc::none) {
            // Three-function direct-call ladder. Identify the unique caller by the
            // two-block Call+Return shape, locate its callee among the other two
            // functions by owner match (`call.callee == other.owner`), and require
            // the remaining third function to be the unique scalar leaf. The
            // emitted LIR module fixes the order [caller, callee, leaf], so the
            // caller's call index (1) is the callee's emission-order position,
            // independent of the MIR array order. Any ambiguity -- more than one
            // caller-shaped function, no or multiple owner-matched callees, or a
            // non-leaf third function -- leaves `lir` as none and the module fails
            // closed.
            auto isCaller = [](const mir::MirFunction& fn) {
              return fn.kind == mir::MirFunctionKind::Function && fn.blocks.size() == 2 &&
                     !fn.blocks.empty() &&
                     fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call;
            };
            zc::Maybe<size_t> callerIndex;
            bool callerAmbiguous = false;
            for (size_t index = 0; index < functions.size(); ++index) {
              if (isCaller(functions[index])) {
                if (callerIndex != zc::none) {
                  callerAmbiguous = true;
                  break;
                }
                callerIndex = index;
              }
            }
            if (!callerAmbiguous) {
              ZC_IF_SOME(caller, callerIndex) {
                // The caller's single call terminator names the callee's owner.
                // Locate the unique other function whose owner matches; the last
                // remaining function is the leaf candidate.
                const auto& callerFn = functions[caller];
                zc::Maybe<size_t> calleeIndex;
                bool calleeAmbiguous = false;
                if (callerFn.blocks.size() == 2 &&
                    callerFn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call) {
                  const auto& call = callerFn.blocks[0].terminator.callValue();
                  for (size_t index = 0; index < functions.size(); ++index) {
                    if (index == caller) { continue; }
                    if (call.callee.isSourceFor(functions[index].owner)) {
                      if (calleeIndex != zc::none) {
                        calleeAmbiguous = true;
                        break;
                      }
                      calleeIndex = index;
                    }
                  }
                }
                if (!calleeAmbiguous) {
                  ZC_IF_SOME(callee, calleeIndex) {
                    // The leaf is the one remaining function that is neither the
                    // caller nor the owner-matched callee.
                    zc::Maybe<size_t> leafIndex;
                    for (size_t index = 0; index < functions.size(); ++index) {
                      if (index != caller && index != callee) {
                        leafIndex = index;
                        break;
                      }
                    }
                    ZC_IF_SOME(leaf, leafIndex) {
                      // A dead-folded destructor (empty body, ReturnVoid) is not
                      // a scalar leaf; it is never called at runtime. When the
                      // leaf is a dead-folded destructor, lower the caller/callee
                      // pair as a two-function receiver-call module, then append
                      // the destructor as a third LIR function so the translation
                      // validator sees the full MIR function set.
                      const auto& leafFn = functions[leaf];
                      const bool leafIsDeadFoldedDestructor =
                          leafFn.sourceDefinitionKind == identity::DefinitionKind::Destructor &&
                          leafFn.blocks.size() == 1 && leafFn.blocks[0].statements.size() == 0 &&
                          leafFn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return &&
                          leafFn.blocks[0].terminator.returnValue().value == zc::none;
                      if (leafIsDeadFoldedDestructor) {
                        auto pair = lir::MirToLirLowering::lowerReceiverCallModule(
                            functions[caller], functions[callee], types);
                        if (pair != zc::none) {
                          auto loweredFns = zc::mv(ZC_ASSERT_NONNULL(pair)).takeFunctions();
                          auto entryId = lir::LirBlockId::fromOrdinal(1);
                          if (entryId != zc::none) {
                            zc::Vector<lir::BasicBlock> destructorBlocks;
                            destructorBlocks.add(lir::BasicBlock(ZC_ASSERT_NONNULL(entryId),
                                                                 lir::Terminator::returnVoid()));
                            loweredFns.add(
                                lir::Function(leafFn.owner, zc::heapString("zom.destructor"),
                                              lir::ValueType::unit(), zc::mv(destructorBlocks)));
                            lir = lir::Module(zc::mv(loweredFns));
                          }
                        }
                      }
                      if (lir == zc::none) {
                        lir = lir::MirToLirLowering::lowerCallModuleWithLeaf(
                            functions[caller], functions[callee], functions[leaf], types);
                      }
                      // Two-impl devirtualization: the caller/callee/leaf triple
                      // is the same identification, but the callee and leaf are
                      // Method-sourced constant-return functions (one receiver
                      // parameter local each) rather than zero-local functions.
                      if (lir == zc::none) {
                        lir = lir::MirToLirLowering::lowerReceiverCallModuleWithLeaf(
                            functions[caller], functions[callee], functions[leaf], types);
                      }
                      // Dyn live-erase: the caller/callee/leaf triple is the same
                      // identification, but the callee has an IndirectCall
                      // terminator (dyn-trait method dispatch) rather than a
                      // direct Call terminator.
                      if (lir == zc::none) {
                        lir = lir::MirToLirLowering::lowerIndirectCallModuleWithLeaf(
                            functions[caller], functions[callee], functions[leaf], types);
                      }
                      // Stored-erase: the caller/callee/leaf triple is the same
                      // identification, but the caller has a 3-local shape with
                      // an Erase assignment (stored existential local erased
                      // from a concrete aggregate temporary).
                      if (lir == zc::none) {
                        lir = lir::MirToLirLowering::lowerErasedAggregateCallModule(
                            functions[caller], functions[callee], functions[leaf], types);
                      }
                    }
                  }
                }
              }
            }
          }
        }
        if (functions.size() == 4) {
          // Four functions: one existential-call-result caller (three blocks,
          // two Call terminators, two locals), one existential-return callee
          // (one block, Erase rvalue), one indirect-call callee (two blocks,
          // IndirectCall terminator), and one standalone scalar leaf (one
          // block, Method-sourced, one receiver parameter). The caller's first
          // call targets the existential callee and its second call targets
          // the indirect callee. Any ambiguity leaves lir unset and the module
          // fails closed.
          auto isExistentialCallResultCaller = [](const mir::MirFunction& fn) {
            return fn.kind == mir::MirFunctionKind::Function &&
                   fn.sourceDefinitionKind == identity::DefinitionKind::Function &&
                   fn.locals.size() == 2 && fn.blocks.size() == 3 &&
                   fn.locals[0].kind == mir::MirLocalKind::UserLocal &&
                   fn.locals[1].kind == mir::MirLocalKind::Temporary &&
                   fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call &&
                   fn.blocks[1].terminator.kind() == mir::MirTerminatorKind::Call;
          };
          auto isExistentialCallee = [](const mir::MirFunction& fn) {
            return fn.kind == mir::MirFunctionKind::Function &&
                   fn.sourceDefinitionKind == identity::DefinitionKind::Function &&
                   fn.locals.size() == 2 && fn.blocks.size() == 1 &&
                   fn.locals[0].kind == mir::MirLocalKind::Temporary &&
                   fn.locals[1].kind == mir::MirLocalKind::Temporary &&
                   fn.blocks[0].statements.size() == 4 &&
                   fn.blocks[0].statements[3].kind() == mir::MirStatementKind::Assign;
          };
          auto isIndirectCallee = [](const mir::MirFunction& fn) {
            return fn.kind == mir::MirFunctionKind::Function &&
                   fn.sourceDefinitionKind == identity::DefinitionKind::Function &&
                   fn.locals.size() == 2 && fn.blocks.size() == 2 &&
                   fn.locals[0].kind == mir::MirLocalKind::Parameter &&
                   fn.locals[1].kind == mir::MirLocalKind::Temporary &&
                   fn.blocks[0].terminator.kind() == mir::MirTerminatorKind::IndirectCall;
          };
          auto isLeaf = [](const mir::MirFunction& fn) {
            return fn.kind == mir::MirFunctionKind::Function &&
                   fn.sourceDefinitionKind == identity::DefinitionKind::Method &&
                   fn.locals.size() == 1 && fn.blocks.size() == 1 &&
                   fn.locals[0].kind == mir::MirLocalKind::Parameter;
          };
          zc::Maybe<size_t> callerIndex;
          zc::Maybe<size_t> existentialCalleeIndex;
          zc::Maybe<size_t> indirectCalleeIndex;
          zc::Maybe<size_t> leafIndex;
          bool ambiguous = false;
          for (size_t index = 0; index < functions.size(); ++index) {
            const auto& fn = functions[index];
            if (isExistentialCallResultCaller(fn)) {
              if (callerIndex != zc::none) {
                ambiguous = true;
                break;
              }
              callerIndex = index;
            } else if (isExistentialCallee(fn)) {
              if (existentialCalleeIndex != zc::none) {
                ambiguous = true;
                break;
              }
              existentialCalleeIndex = index;
            } else if (isIndirectCallee(fn)) {
              if (indirectCalleeIndex != zc::none) {
                ambiguous = true;
                break;
              }
              indirectCalleeIndex = index;
            } else if (isLeaf(fn)) {
              if (leafIndex != zc::none) {
                ambiguous = true;
                break;
              }
              leafIndex = index;
            }
          }
          if (!ambiguous) {
            ZC_IF_SOME(caller, callerIndex) {
              ZC_IF_SOME(existentialCallee, existentialCalleeIndex) {
                ZC_IF_SOME(indirectCallee, indirectCalleeIndex) {
                  ZC_IF_SOME(leaf, leafIndex) {
                    const auto& callerFn = functions[caller];
                    const auto& initCall = callerFn.blocks[0].terminator.callValue();
                    const auto& returnCall = callerFn.blocks[1].terminator.callValue();
                    if (initCall.callee.isSourceFor(functions[existentialCallee].owner) &&
                        returnCall.callee.isSourceFor(functions[indirectCallee].owner)) {
                      lir = lir::MirToLirLowering::lowerExistentialCallResultModule(
                          functions[caller], functions[existentialCallee],
                          functions[indirectCallee], functions[leaf], types);
                    }
                  }
                }
              }
            }
          }
        }
        if (lir == zc::none) {
          // Standalone fallback for 3+ functions: no call-chain shape matched
          // (or the module has 4+ functions). Lower each function independently
          // through the full single-function ladder and combine into one LIR
          // module, renaming symbol collisions.
          lir = lowerStandaloneModule(functions);
        }
      }
    }
    if (lir == zc::none) {
      // The per-shape ladders above are an implementation detail: a user can
      // neither read nor act on the inventory of slices. The condition that
      // rejected the module is already reported as a capability diagnostic on
      // the source path; this string is the backstop for a module that no
      // ladder claimed, so it stays short and stable.
      return NativeObjectResult(
          zc::str("MIR -> LIR lowering rejected this module: no backend slice "
                  "generates code for its shape yet."));
    }
    backend::llvm::LlvmTranslator translator;
    ZC_IF_SOME(lirModule, lir) {
      // Record whether the lowered module declares the reserved entry before
      // the object is built, so `zomc run` can explain a missing entry instead
      // of reporting whatever the linker said.
      moduleInitAbsent = true;
      for (const auto& function : lirModule.functions()) {
        if (function.symbolName() == "zom.module_init"_zc) {
          moduleInitAbsent = false;
          break;
        }
      }
      // Test-only fault injection: when ZOM_FORCE_LIR_VERIFICATION_FAULT is set,
      // force a structural finding through the production fail-closed path so
      // the CLI e2e test can assert incident + non-zero exit + no output file.
      if (const char* forced = getenv("ZOM_FORCE_LIR_VERIFICATION_FAULT")) {
        if (forced[0] != '\0') {
          auto rejected = lir::projectLirVerificationIncident(lir::LirVerificationFinding{
              lir::LirVerificationFaultKind::DanglingBlockTarget, 1, 1, 0});
          ZC_REQUIRE(rejected != zc::none, "forced LIR verification fault must admit");
          ZC_REQUIRE(commandIncidents.merge(zc::mv(ZC_ASSERT_NONNULL(rejected).incidents)),
                     "LIR verification incident must fit the registered inventory");
          lirVerificationIncident = true;
          return NativeObjectResult(zc::str("__zom_lir_verification_incident__"));
        }
      }
      // RFC 0053: independently verify LIR structure and prove the module
      // preserves the verified MIR it was lowered from before any LLVM
      // translation. A failure here is a compiler defect, not a user error.
      // zom.lir-verification.structural-stage: this call site is asserted by
      // scripts/check-lir-verification-gate.py so the structural verifier
      // cannot be disabled in production without a gate failure.
      auto structural = lir::LirStructuralVerifier::verify(lirModule);
      if (structural != zc::none) {
        // RFC 0053: a structural verification rejection is a compiler self-
        // consistency defect, not a source error. Project it through the IR
        // failure algebra at IrFailurePhase::LirVerification onto the internal
        // incident rail and abort emission without writing an output file.
        auto rejected = lir::projectLirVerificationIncident(ZC_ASSERT_NONNULL(structural));
        if (rejected == zc::none) {
          return NativeObjectResult(
              zc::str("Internal compiler error: LIR structural verification failed (fault ",
                      static_cast<unsigned>(ZC_ASSERT_NONNULL(structural).fault), ")."));
        }
        ZC_REQUIRE(commandIncidents.merge(zc::mv(ZC_ASSERT_NONNULL(rejected).incidents)),
                   "LIR verification incident must fit the registered inventory");
        lirVerificationIncident = true;
        return NativeObjectResult(zc::str("__zom_lir_verification_incident__"));
      }
      // Source-order presented MIR for every non-monomorphic module.
      auto presentedMirAll = zc::heapArray<const mir::MirFunction*>(functions.size());
      for (size_t index = 0; index < functions.size(); ++index) {
        presentedMirAll[index] = &functions[index];
      }
      // The monomorphic LIR module lays callers out first (in plan order) and
      // distinct instance bodies after them (in first-reference order), so
      // translation validation presents the functions in exactly that order
      // with their Source and Instance identities. Every other module presents
      // the source functions in session order with no identity array, which
      // restores Source-owner matching.
      zc::ArrayPtr<const mir::MirFunction* const> presentedMir;
      zc::Array<const mir::MirFunction*> monoPresentedMir;
      zc::Vector<mir::MirCallableIdentity> monoPresentedIdentities;
      zc::Vector<zc::ArrayPtr<const uint8_t>> monoPresentedFrames;
      if (monomorphicUnits.size() > 0) {
        struct PresentedInstance {
          const mir::MirFunction* body;
          ir::InstanceId identity;
          zc::ArrayPtr<const uint8_t> frame;
        };
        zc::Vector<PresentedInstance> distinctInstances;
        for (const auto& unit : monomorphicUnits) {
          const auto identity = unit.calleeIdentity.instanceValue();
          bool seen = false;
          for (const auto& presented : distinctInstances) {
            if (presented.identity == identity) {
              seen = true;
              break;
            }
          }
          if (!seen) {
            distinctInstances.add(PresentedInstance{unit.callee, identity, unit.calleeFrame});
          }
        }
        const size_t presentedCount = monomorphicUnits.size() + distinctInstances.size();
        monoPresentedMir = zc::heapArray<const mir::MirFunction*>(presentedCount);
        size_t presentedIndex = 0;
        for (const auto& unit : monomorphicUnits) {
          monoPresentedMir[presentedIndex] = unit.caller;
          monoPresentedIdentities.add(mir::MirCallableIdentity::source(unit.caller->owner));
          monoPresentedFrames.add(zc::ArrayPtr<const uint8_t>{});
          ++presentedIndex;
        }
        for (const auto& instance : distinctInstances) {
          monoPresentedMir[presentedIndex] = instance.body;
          monoPresentedIdentities.add(mir::MirCallableIdentity::instance(instance.identity));
          monoPresentedFrames.add(instance.frame);
          ++presentedIndex;
        }
        ZC_REQUIRE(presentedIndex == presentedCount, "mono presented set must fill the module");
        presentedMir = monoPresentedMir.asPtr();
      } else {
        presentedMir = presentedMirAll.asPtr();
      }
      ZC_IF_SOME(types, semanticTypes) {
        // zom.lir-verification.translation-stage: asserted by
        // scripts/check-lir-verification-gate.py so the MIR-to-LIR translation
        // validator cannot be disabled in production without a gate failure.
        auto translation =
            monomorphicUnits.size() > 0
                ? lir::TranslationValidator::validate(presentedMir, monoPresentedIdentities.asPtr(),
                                                      monoPresentedFrames.asPtr(), lirModule, types)
                : lir::TranslationValidator::validate(presentedMir, lirModule, types);
        if (translation != zc::none) {
          // RFC 0053: route the translation validation finding through the IR
          // failure algebra at IrFailurePhase::LirVerification to the incident
          // rail instead of flattening it to an operational error string.
          auto rejected = lir::projectLirVerificationIncident(ZC_ASSERT_NONNULL(translation));
          if (rejected == zc::none) {
            return NativeObjectResult(
                zc::str("Internal compiler error: MIR-to-LIR translation validation failed (fault ",
                        static_cast<unsigned>(ZC_ASSERT_NONNULL(translation).fault), ")."));
          }
          ZC_REQUIRE(commandIncidents.merge(zc::mv(ZC_ASSERT_NONNULL(rejected).incidents)),
                     "LIR verification incident must fit the registered inventory");
          lirVerificationIncident = true;
          return NativeObjectResult(zc::str("__zom_lir_verification_incident__"));
        }
      }
      auto result = translator.translate(lirModule);
      if (!result.verified()) {
        return NativeObjectResult(zc::str("LLVM translation failed: ", result.diagnostic()));
      }
      const auto object = result.objectCode();
      auto owned = zc::heapArray<uint8_t>(object.size());
      for (size_t index = 0; index < object.size(); ++index) owned[index] = object[index];
      return NativeObjectResult(zc::mv(owned));
    }
    ZC_UNREACHABLE;
  }

  // RFC 0043 "Host Execution": the pre-build compatibility gate. Compares the
  // session's verified target with the running host and returns a descriptive
  // rejection when the intended artifact cannot execute on this host. This
  // runs before any object is built, so `zomc run --target <cross>` and
  // `zomc compile --emit=binary --target <cross>` fail fast instead of
  // silently producing a host-architecture artifact. The post-link inspection
  // check remains as defense-in-depth for a produced artifact that does not
  // match its target spec.
  zc::Maybe<zc::String> crossTargetRejection() {
    auto hostProfile = ir::currentHostExecutionProfile();
    if (hostProfile == zc::none) { return zc::none; }
    ZC_IF_SOME(target, session->getVerifiedTarget()) {
      auto artifactProfile = ir::artifactExecutionProfileFromTargetSpec(target.targetSpec());
      if (artifactProfile == zc::none) { return zc::none; }
      auto compatibility = ir::runCompatibility(ZC_REQUIRE_NONNULL(artifactProfile),
                                                ZC_REQUIRE_NONNULL(hostProfile));
      if (compatibility.isCompatible()) { return zc::none; }
      zc::StringPtr dimension;
      switch (compatibility.reason()) {
        case ir::HostMismatchReason::OperatingSystem:
          dimension = "operating system"_zc;
          break;
        case ir::HostMismatchReason::CpuArchitecture:
          dimension = "CPU architecture"_zc;
          break;
        case ir::HostMismatchReason::ObjectFormatKind:
          dimension = "object format"_zc;
          break;
        case ir::HostMismatchReason::PointerWidth:
          dimension = "pointer width"_zc;
          break;
        case ir::HostMismatchReason::AbiCapability:
          dimension = "ABI capability"_zc;
          break;
      }
      return zc::str("Cannot execute target '", target.targetSpec().triple(), "': ", dimension,
                     " mismatch with this host.");
    }
    return zc::none;
  }

  zc::MainBuilder::Validity emitNativeObject() {
    ZC_IF_SOME(rejection, crossTargetRejection()) { return zc::mv(rejection); }
    NativeObjectResult result = buildNativeObject();
    if (result.is<zc::String>()) {
      auto error = zc::mv(result).get<zc::String>();
      if (lirVerificationIncident && isLirVerificationSentinel(error)) {
        reportSessionIncident();
        return true;
      }
      return zc::mv(error);
    }
    const auto& options = session->getCompilerOptions();
    if (options.emission.outputPath == zc::none) {
      return zc::str("Binary emission requires an output path (-o <file>).");
    }
    ZC_IF_SOME(path, options.emission.outputPath) {
      auto bytes = zc::mv(result).get<zc::Array<uint8_t>>();
      if (!writeObjectFile(path, bytes.asPtr())) {
        return zc::str("Failed to write the object file to ", path, ".");
      }
    }
    return true;
  }

  ZC_NODISCARD zc::Maybe<zc::Array<zc::byte>> readAbsoluteBytes(zc::StringPtr path) {
    if (path.size() < 2 || path[0] != '/') return zc::none;
    zc::Maybe<zc::Array<zc::byte>> result;
    auto exception = zc::runCatchingExceptions([&]() {
      auto filesystem = zc::newDiskFilesystem();
      result = filesystem->getRoot().openFile(zc::Path::parse(path.slice(1)))->readAllBytes();
    });
    if (exception != zc::none) return zc::none;
    return result;
  }

  ZC_NODISCARD zc::Maybe<zc::String> absoluteParent(zc::StringPtr path) {
    if (path.size() < 2 || path[0] != '/') return zc::none;
    size_t slash = path.size();
    while (slash > 0 && path[slash - 1] != '/') --slash;
    if (slash == 0 || slash == path.size()) return zc::none;
    return slash == 1 ? zc::str("/") : zc::heapString(path.slice(0, slash - 1));
  }

  // Routes an RFC 0010 operation rejection to its public capability or internal incident rail.
  template <typename VerifiedValue>
  void materializeIrRejection(const ir::IrOperationResult<VerifiedValue>& result) {
    if (result.isCapabilityRejected()) {
      auto groups = ir::groupIrCapabilityFailures(result.capabilityFailures());
      for (const auto& group : groups) {
        reportOperationalFailure("ir"_zc, ir::irOperationalFailureDisplay(group.facts()[0].kind()));
      }
    } else if (result.isIrInvariantRejected()) {
      auto projected = ir::IrDiagnosticProjector::projectAll(result.invariantFailures());
      ZC_REQUIRE(projected != zc::none && commandIncidents.merge(ZC_ASSERT_NONNULL(projected)),
                 "IR incident projection must fit the registered inventory");
    } else if (result.isIdentityInvariantRejected()) {
      auto projected =
          identity::IdentityDiagnosticProjector::projectAll(result.identityFailures().facts());
      ZC_REQUIRE(projected != zc::none && commandIncidents.merge(ZC_ASSERT_NONNULL(projected)),
                 "IR identity incident projection must fit the registered inventory");
    }
  }

  zc::MainBuilder::Validity runNativeExecutable() {
#if defined(__linux__) && defined(__x86_64__) && defined(ZOM_RUNTIME_ENTRY_OBJECT) && \
    defined(ZOM_HOST_LINKER)
    ZC_IF_SOME(rejection, crossTargetRejection()) { return zc::mv(rejection); }
    NativeObjectResult objectResult = buildNativeObject();
    if (objectResult.is<zc::String>()) {
      auto error = zc::mv(objectResult).get<zc::String>();
      if (lirVerificationIncident && isLirVerificationSentinel(error)) {
        reportSessionIncident();
        return zc::String();
      }
      return zc::mv(error);
    }
    // The runtime `_start` provides the process entry and calls the reserved
    // `zom.module_init` symbol. A lowered module that declares no such symbol
    // (the parameterized-body shapes, which keep an index-independent
    // `zom.arithmetic` symbol and are object-only) cannot be linked into a
    // runnable program. Report that reason instead of letting the linker fail
    // and reporting an opaque output-creation failure.
    if (moduleInitAbsent) {
      return zc::str(
          "This program cannot be run: no argument-less function lowers to the "
          "reserved `zom.module_init` entry the runtime starts. Object emission "
          "(`zomc compile --emit=binary`) still supports this module.");
    }
    zc::Array<uint8_t> moduleObject = zc::mv(objectResult).get<zc::Array<uint8_t>>();
    auto entryBytesMaybe = readAbsoluteBytes(ZOM_RUNTIME_ENTRY_OBJECT ""_zc);
    auto linkerBytesMaybe = readAbsoluteBytes(ZOM_HOST_LINKER ""_zc);
    if (entryBytesMaybe == zc::none || linkerBytesMaybe == zc::none) {
      return zc::str("Native runtime entry or linker bytes are unavailable.");
    }
    zc::Array<zc::byte> entryBytes = ZC_REQUIRE_NONNULL(zc::mv(entryBytesMaybe));
    zc::Array<zc::byte> linkerBytes = ZC_REQUIRE_NONNULL(zc::mv(linkerBytesMaybe));
    // The freestanding task runtime object is linked whenever the build exposed
    // its path, for every native-run program, and its two __zom_ runtime symbols
    // are required in the inspection profile. The object is bundled into the
    // compiler and extracted into the run root, so it joins objectRecords as an
    // ObjectArtifact exactly like the entry object: the verifier's
    // RuntimeObject channel is restricted to sysroot-resident inputs and cannot
    // address a run-root file. The inspection profile enforces the runtime ABI
    // through the required-symbol and unresolved-domain checks. A program that
    // uses no task operations simply carries the unused task object and symbols.
#if defined(ZOM_RUNTIME_TASK_OBJECT)
    auto taskBytesMaybe = readAbsoluteBytes(ZOM_RUNTIME_TASK_OBJECT ""_zc);
    if (taskBytesMaybe == zc::none) {
      return zc::str("Native task runtime bytes are unavailable.");
    }
    zc::Array<zc::byte> taskBytes = ZC_REQUIRE_NONNULL(zc::mv(taskBytesMaybe));
    auto taskDigest = identity::sha256(taskBytes.asPtr());
    if (taskDigest == zc::none) {
      return zc::str("Native task artifact digest computation failed.");
    }
#endif
    auto moduleDigest = identity::sha256(moduleObject.asPtr());
    auto entryDigest = identity::sha256(entryBytes.asPtr());
    auto linkerDigest = identity::sha256(linkerBytes.asPtr());
    if (moduleDigest == zc::none || entryDigest == zc::none || linkerDigest == zc::none) {
      return zc::str("Native artifact digest computation failed.");
    }

    zc::String runRoot = zc::str("/tmp/zom-run-", getpid());
    auto filesystem = zc::newDiskFilesystem();
    zc::Path runRootPath = zc::Path::parse(runRoot.slice(1));
    (void)filesystem->getRoot().tryRemove(runRootPath);
    auto runDirectory = filesystem->getRoot().openSubdir(
        runRootPath, zc::WriteMode::CREATE | zc::WriteMode::MODIFY | zc::WriteMode::CREATE_PARENT |
                         zc::WriteMode::PRIVATE);
    runDirectory->openFile(zc::Path("module.o"_zc), zc::WriteMode::CREATE)
        ->writeAll(moduleObject.asPtr());
    runDirectory->openFile(zc::Path("entry.o"_zc), zc::WriteMode::CREATE)
        ->writeAll(entryBytes.asPtr());
#if defined(ZOM_RUNTIME_TASK_OBJECT)
    runDirectory->openFile(zc::Path("task.o"_zc), zc::WriteMode::CREATE)
        ->writeAll(taskBytes.asPtr());
#endif

    const auto host = hostTargetConfiguration();
    zc::Vector<ir::CanonicalTargetFeature> backendFeatures;
    auto specification = ir::CanonicalTargetSpec::from(
        host.triple, host.dataLayout, "generic"_zc, zc::mv(backendFeatures), "zom"_zc,
        ir::BackendPanicStrategy::Abort, host.objectFormat);
    auto linkerParent = absoluteParent(ZOM_HOST_LINKER ""_zc);
    if (specification == zc::none || linkerParent == zc::none) {
      return zc::str("Host target or linker identity is unavailable.");
    }
    const auto& target = ZC_REQUIRE_NONNULL(specification);
    auto closure = ir::ToolchainClosureRecord::make(
        target.targetSpecId().bytes(), ZC_REQUIRE_NONNULL(linkerParent),
        ir::LinkerDriverKind::ElfDriver, ZOM_HOST_LINKER ""_zc, ZC_REQUIRE_NONNULL(linkerDigest),
        linkerBytes.size(), zc::Array<ir::LinkInputRecord>(), zc::Array<ir::LinkInputRecord>());
    if (closure == zc::none) return zc::str("Host linker closure verification failed.");

    auto objectRecords = zc::heapArrayBuilder<ir::LinkInputRecord>(
#if defined(ZOM_RUNTIME_TASK_OBJECT)
        3
#else
        2
#endif
    );
    objectRecords.add(ZC_REQUIRE_NONNULL(
        ir::LinkInputRecord::make(zc::str(runRoot, "/entry.o"), ir::LinkInputRole::ObjectArtifact,
                                  ZC_REQUIRE_NONNULL(entryDigest), entryBytes.size())));
    objectRecords.add(ZC_REQUIRE_NONNULL(
        ir::LinkInputRecord::make(zc::str(runRoot, "/module.o"), ir::LinkInputRole::ObjectArtifact,
                                  ZC_REQUIRE_NONNULL(moduleDigest), moduleObject.size())));
#if defined(ZOM_RUNTIME_TASK_OBJECT)
    objectRecords.add(ZC_REQUIRE_NONNULL(
        ir::LinkInputRecord::make(zc::str(runRoot, "/task.o"), ir::LinkInputRole::ObjectArtifact,
                                  ZC_REQUIRE_NONNULL(taskDigest), taskBytes.size())));
    // Strict ascending order required by the inspection profile: join before
    // spawn. These are the only symbols the freestanding task object exports.
    auto runtimeSymbolBuilder = zc::heapArrayBuilder<zc::String>(2);
    runtimeSymbolBuilder.add(zc::heapString("__zom_task_join"));
    runtimeSymbolBuilder.add(zc::heapString("__zom_task_spawn"));
    zc::Array<zc::String> runtimeSymbols = runtimeSymbolBuilder.finish();
#else
    zc::Array<zc::String> runtimeSymbols;
#endif
    auto inspection =
        ir::ExecutableInspectionProfile::make(ir::ObjectFormat::Elf, ir::ExecutableMachine::X86_64,
                                              64, zc::mv(runtimeSymbols), zc::str("__zom_"));
    if (inspection == zc::none) return zc::str("Host inspection profile verification failed.");
    // Build the artifact side of the host-compatibility comparison from the
    // artifact's real target now, before the inspection profile is moved into the
    // link request: the CPU architecture and operating system are parsed from the
    // canonical target triple and the machine, object format, and pointer width
    // come from these inspection facts. It must never be derived from the running
    // host, or a cross-target artifact would compare host-vs-host and never be
    // rejected.
    auto artifactProfile =
        ir::artifactExecutionProfileFromInspection(target.triple(), ZC_REQUIRE_NONNULL(inspection));
    ir::ExecutableLinkRequest request{ZC_REQUIRE_NONNULL(zc::mv(closure)),
                                      ZC_REQUIRE_NONNULL(zc::mv(inspection)),
                                      zc::heapArray<uint8_t>({'_', 's', 't', 'a', 'r', 't'}),
                                      objectRecords.finish(),
                                      zc::Array<ir::LinkInputRecord>(),
                                      zc::str(runRoot),
                                      zc::str(runRoot, "/program")};
    auto plan = ir::LinkPlanVerifier::verify(zc::mv(request));
    if (!plan.isVerified()) {
      materializeIrRejection(plan);
      if (reportSessionIncident()) { return true; }
      return zc::str("Native link plan verification failed.");
    }

    ir::PublicationOutcome publication =
        ir::linkAndPublish(zc::mv(plan).takeVerified(), *filesystem);
    if (publication.isRecoveryRequired()) {
      // A recovery-required outcome still carries the failure algebra that forced
      // recovery: the snapshot arm always carries a primary rejection, and the
      // publication arm carries one when a primary cause was recorded. Route it
      // through the request failure rails before returning the neutral recovery
      // message, so the RFC 0010 facts are not discarded.
      ir::LinkRecoveryRequired recovery = zc::mv(publication).takeRecoveryRequired();
      if (recovery.isSnapshotRecoveryRequired()) {
        ir::SnapshotRecoveryRequired snapshot = zc::mv(recovery).takeSnapshot();
        materializeIrRejection(snapshot.primary);
      } else {
        ir::PublicationRecoveryRequired pub = zc::mv(recovery).takePublication();
        ZC_IF_SOME(primary, pub.primary) { materializeIrRejection(primary); }
      }
      if (reportSessionIncident()) { return true; }
      return zc::str("Native publication requires explicit recovery.");
    }
    if (publication.isRejected()) {
      ir::PublicationRejection rejection = zc::mv(publication).takeRejected();
      materializeIrRejection(rejection);
      if (reportSessionIncident()) { return true; }
      return zc::str("Native linking or publication failed.");
    }
    ir::PublishedExecutableArtifact artifact = zc::mv(publication).takePublished();

    // The host side describes the running compiler host. A genuine cross-target
    // artifact (a differing OS, CPU architecture, object format, or pointer
    // width) is rejected before any process spawn.
    auto hostProfile = ir::currentHostExecutionProfile();
    if (artifactProfile == zc::none || hostProfile == zc::none ||
        !ir::runCompatibility(ZC_REQUIRE_NONNULL(artifactProfile), ZC_REQUIRE_NONNULL(hostProfile))
             .isCompatible()) {
      return zc::str("Published executable is not compatible with this host.");
    }

    zc::SubprocessCommand command(artifact.finalDestination());
    command.envPolicy(zc::SubprocessEnvPolicy::Inherit);
    zc::SubprocessResult executed = command.run();
    // A spawn failure or a signal termination is a run error: the program never
    // produced an exit status to propagate.
    if (!executed.spawned()) { return zc::str("Published executable failed to start."); }
    const zc::SubprocessOutput& output = executed.output();
    if (output.terminationKind != zc::SubprocessTerminationKind::Exited) {
      return zc::str("Published executable was terminated by signal ", output.signal, ".");
    }
    // Clean up the transaction root before exiting so no artifact leaks; a
    // cleanup failure is a run error and does not propagate the exit code.
    if (!filesystem->getRoot().tryRemove(runRootPath)) {
      return zc::str("Published executable ran, but temporary artifact cleanup failed.");
    }
    // The program exited normally: propagate its exit status as this process's
    // own. The Validity framework can only express 0/1, so exit directly after
    // flushing output. POSIX exit statuses are in [0, 255].
    ::fflush(nullptr);
    _exit(output.code & 0xff);
#else
    return "The run command requires the Linux x86-64 LLVM backend and runtime entry object.";
#endif
  }

  // Writes raw object bytes to `outputPath`, honoring the same absolute/relative
  // base-directory resolution as the text dump writer but without formatting.
  ZC_NODISCARD bool writeObjectFile(zc::StringPtr outputPath, zc::ArrayPtr<const uint8_t> bytes) {
    bool ok = false;
    auto exception = zc::runCatchingExceptions([&]() {
      auto filesystem = zc::newDiskFilesystem();
      const bool isAbsolute = outputPath.size() > 0 && outputPath[0] == '/';
      const zc::Directory& baseDir = isAbsolute ? filesystem->getRoot() : filesystem->getCurrent();
      const zc::StringPtr pathText = isAbsolute ? outputPath.slice(1) : outputPath;
      auto file = baseDir.openFile(zc::Path::parse(pathText), zc::WriteMode::CREATE |
                                                                  zc::WriteMode::MODIFY |
                                                                  zc::WriteMode::CREATE_PARENT);
      file->writeAll(bytes);
      ok = true;
    });
    if (exception != zc::none) return false;
    return ok;
  }
#endif

private:
  void reportOperationalFailure(zc::StringPtr domain, zc::StringPtr reason) {
    context.error(zc::str("error: operational failure [", domain, "]: ", reason));
  }

  zc::MainBuilder::Validity operationalFailure(zc::StringPtr domain, zc::StringPtr reason) {
    reportOperationalFailure(domain, reason);
    return true;
  }

  bool reportIrOperationalFailures() {
    const auto groups = session->getIrCapabilityFailureGroups();
    if (groups.size() == 0) return false;
    for (const auto& group : groups) {
      reportOperationalFailure("ir"_zc, ir::irOperationalFailureDisplay(group.facts()[0].kind()));
    }
    return true;
  }

  zc::MainBuilder::Validity publishDiagnostics() {
    if (diagnosticsPublished) return true;
    if (!session->finalizeDiagnostics()) {
      reportSessionIncident();
      return true;
    }
    auto diagnostics = session->getDiagnostics();
    if (diagnostics == zc::none) {
      context.error("error: operational failure [diagnostics]: publication-unavailable"_zc);
      return true;
    }
    zc::FdOutputStream output(STDERR_FILENO);
    auto failure = diagnostics::renderTerminalDiagnostics(ZC_ASSERT_NONNULL(diagnostics), *session,
                                                          output, false);
    if (failure != zc::none) {
      context.error("error: operational failure [diagnostics]: terminal-render-failed"_zc);
      return true;
    }
    diagnosticsPublished = true;
    context.error(zc::StringPtr());
    return true;
  }

  bool reportSessionIncident() {
    basic::BoundedIncidentSet incidents;
    ZC_REQUIRE(incidents.merge(session->getIncidents()) && incidents.merge(commandIncidents),
               "request incidents must fit the registered inventory");
    if (incidents.empty()) { return false; }
    auto record = diagnostics::renderCompilerIncident(VERSION_STRING, incidents);
    context.error(record == zc::none ? "error: internal compiler error"_zc
                                     : zc::StringPtr(ZC_ASSERT_NONNULL(record)));
    return true;
  }

  zc::ProcessContext& context;
  identity::SemanticContextFactory contextFactory;
  zc::Own<driver::CompilerSession> session;
  zc::SpaceFor<driver::CompilerSession> sessionSpace;
  basic::CompilerOptions compilerOpts;
  basic::LangOptions langOpts;
  CompilationAction action = CompilationAction::Emit;
  bool outputActionRequested = false;
  package::RawPackageCompilationRequest packageRequest;
  zc::Vector<zc::String> manifestPaths;
  basic::BoundedIncidentSet commandIncidents;
  bool diagnosticsPublished = false;
  bool fmtCheckOnly = false;
  zc::Vector<zc::String> fmtSources;
};

}  // namespace utils
}  // namespace compiler
}  // namespace zomlang

ZC_MAIN(zomlang::compiler::utils::CompilerMain)
