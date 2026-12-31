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

#include <stdio.h>
#include <unistd.h>

#include <cstdio>

#include "compiler/ast/dump.h"
#include "compiler/ast/tree.h"
#include "compiler/basic/io-utils.h"
#include "compiler/diagnostics/consumer/terminal-diagnostic-renderer.h"
#include "compiler/diagnostics/core/diagnostic-info.h"
#include "compiler/diagnostics/incident/compiler-incident-renderer.h"
#include "compiler/driver/core/diagnostic-projector.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/ir/diagnostics/ir-capability-failure-projector.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/package/lockfile.h"
#include "compiler/package/package-diagnostic.h"
#include "compiler/package/source-record.h"
#include "compiler/package/workspace-loader.h"
#include "compiler/package/workspace-package-resolver.h"
#include "tools/zomc/zomc-internal.h"
#include "zc/core/encoding.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/io.h"

namespace zomlang::compiler::utils {

zc::MainBuilder::Validity CompilerMain::emitOutput() {
  auto result = emitOutputImpl();
  ZC_IF_SOME(issue, session->finishResolvedPackageSnapshots()) {
#if ZOM_ENABLE_LLVM_BACKEND
    nativeExitStatus = zc::none;
#endif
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
#if ZOM_ENABLE_LLVM_BACKEND
  if (result.getError() == zc::none) {
    ZC_IF_SOME(status, nativeExitStatus) {
      ::fflush(nullptr);
      _exit(status);
    }
  }
#endif
  return result;
}

zc::MainBuilder::Validity CompilerMain::emitOutputImpl() {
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
  if (verifiedHostTarget.is<target::TargetSelectionVerificationIssue>()) {
    return diagnoseTargetSelectionIssue(
        verifiedHostTarget.get<target::TargetSelectionVerificationIssue>(),
        normalizedRequest.hostTarget().panicStrategy());
  }
  auto verifiedTarget = registry.verify(normalizedRequest.target());
  if (verifiedTarget.is<target::TargetSelectionVerificationIssue>()) {
    return diagnoseTargetSelectionIssue(
        verifiedTarget.get<target::TargetSelectionVerificationIssue>(),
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
        ZC_REQUIRE(session->addPackageDiagnostics(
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
      ZC_REQUIRE(session->addPackageDiagnostics(package::projectToolchainModuleRootFailure(
                                                    workspace.diagnosticDocuments.asPtr(), failure),
                                                workspace.diagnosticDocuments.asPtr()),
                 "verified package reservation failure must resolve its retained manifest");
      return publishDiagnostics();
    }
    auto& verifiedRequest = verified.get<package::VerifiedPackageCompilationRequest>();
    auto packageInput = resolvePackageInput(
        *filesystem, workspace.rootPath, normalizedRequest, zc::mv(verifiedRequest),
        zc::mv(verifiedHostTarget.get<target::VerifiedTargetSelection>()),
        zc::mv(verifiedTarget.get<target::VerifiedTargetSelection>()), workspace.workspace);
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
    case basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr:
      return emitBinary();

    default:
      return zc::str("Unknown or unsupported output type specified.");
  }
}

zc::MainBuilder::Validity CompilerMain::emitAST() {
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

zc::MainBuilder::Validity CompilerMain::emitDispatch() {
  zc::Maybe<zc::Own<zc::OutputStream>> outputStream = createOutputStream(
      compilerOpts.emission.outputPath, ASTDumpFormat::Tree, DumpOutputKind::Dispatch);
  ZC_IF_SOME(stream, outputStream) { return dumpDispatchToStream(*stream); }

  return "Failed to create output stream.";
}

// RFC 0048 deterministic IR dumps. HIR uses its canonical textual dump; MIR uses
// the canonical per-function framed records rendered as hex. Both are
// build-path independent and stable across processes, so the corpus parity
// tool can diff them across builds for accepted programs.
zc::MainBuilder::Validity CompilerMain::emitHir() {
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

zc::MainBuilder::Validity CompilerMain::emitMir() {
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
        auto encoded =
            built.encodeFunctionRecord(functions[functionIndex], ZC_ASSERT_NONNULL(types), records);
        if (encoded == zc::none) { return "MIR function encoding failed."; }
        const auto& bytes = ZC_ASSERT_NONNULL(encoded);
        stream->write(
            zc::str("--- function ", functionIndex, " bytes ", bytes.size(), " ---\n").asBytes());
        stream->write(zc::encodeHex(bytes.asPtr()).asBytes());
        stream->write("\n"_zcb);
      }
      const auto globals = built.globals();
      if (globals.size() != 0) {
        stream->write(
            zc::str("=== module ", moduleIndex, " globals ", globals.size(), " ===\n").asBytes());
        for (size_t globalIndex = 0; globalIndex < globals.size(); ++globalIndex) {
          auto encoded = built.encodeGlobalRecord(globals[globalIndex], ZC_ASSERT_NONNULL(types));
          if (encoded == zc::none) { return "MIR global encoding failed."; }
          const auto& bytes = ZC_ASSERT_NONNULL(encoded);
          stream->write(
              zc::str("--- global ", globalIndex, " bytes ", bytes.size(), " ---\n").asBytes());
          stream->write(zc::encodeHex(bytes.asPtr()).asBytes());
          stream->write("\n"_zcb);
        }
      }
      const auto initializationPlan = built.initializationPlanRecord();
      if (initializationPlan.size() == 0) {
        return "MIR initialization plan manifest is unavailable.";
      }
      stream->write(zc::str("=== module ", moduleIndex, " initialization plan bytes ",
                            initializationPlan.size(), " ===\n")
                        .asBytes());
      stream->write(zc::encodeHex(initializationPlan).asBytes());
      stream->write("\n"_zcb);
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
      stream->write(
          zc::str("=== module ", moduleIndex, " instances ", instances.size(), " ===\n").asBytes());
      for (size_t instanceIndex = 0; instanceIndex < instances.size(); ++instanceIndex) {
        const auto& instance = instances[instanceIndex];
        auto symbol = ir::deriveMonoInstanceSymbol(instance.identityFrame.asPtr());
        if (symbol == zc::none) { return "Mono instance identity frame is malformed."; }
        const auto& built = modules[moduleIndex].builtMir();
        auto encoded = built.encodeFunctionRecord(instance.body, ZC_ASSERT_NONNULL(types));
        if (encoded == zc::none) { return "Mono instance body encoding failed."; }
        const auto& body = ZC_ASSERT_NONNULL(encoded);
        stream->write(zc::str("--- instance ", instanceIndex, " symbol ", ZC_ASSERT_NONNULL(symbol),
                              " identity ", instance.identityFrame.size(), " bytes body ",
                              body.size(), " bytes ---\n")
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
ast::AstDumpFormat CompilerMain::toAstDumpFormat(ASTDumpFormat format) {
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
zc::Maybe<zc::Own<zc::OutputStream>> CompilerMain::createOutputStream(
    const zc::Maybe<zc::StringPtr>& outputPath, ASTDumpFormat format, DumpOutputKind kind) {
  ZC_IF_SOME(path, outputPath) { return createFileOutputStream(path, format, kind); }
  // Use stdout file descriptor to ensure shell redirection works properly
  return zc::heap<zc::FdOutputStream>(STDOUT_FILENO);
}

/// Creates a file output stream, handling directory paths appropriately
zc::Maybe<zc::Own<zc::OutputStream>> CompilerMain::createFileOutputStream(zc::StringPtr outputPath,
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
zc::Path CompilerMain::resolveOutputPath(zc::StringPtr outputPath, ASTDumpFormat format,
                                         DumpOutputKind kind, const zc::Directory& currentDir) {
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
zc::String CompilerMain::generateDefaultFilename(ASTDumpFormat format, DumpOutputKind kind) {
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
zc::Maybe<zc::String> CompilerMain::extractSourceBaseName() {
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

zc::MainBuilder::Validity CompilerMain::dumpASTsToStream(
    zc::OutputStream& outputStream, zc::ArrayPtr<const driver::ParsedModuleRecord> modules,
    ASTDumpFormat format) {
  for (const auto& module : modules) {
    const auto& parsedModule = module.parsedModule();
    if (parsedModule.source().crate().unit().kind() != identity::CompilationUnitKind::UserPackage) {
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

zc::MainBuilder::Validity CompilerMain::dumpDispatchToStream(zc::OutputStream&) {
  return "Verified checked dispatch facts are unavailable.";
}
void CompilerMain::reportOperationalFailure(zc::StringPtr domain, zc::StringPtr reason) {
  context.error(zc::str("error: operational failure [", domain, "]: ", reason));
}

zc::MainBuilder::Validity CompilerMain::operationalFailure(zc::StringPtr domain,
                                                           zc::StringPtr reason) {
  reportOperationalFailure(domain, reason);
  return true;
}

bool CompilerMain::reportIrOperationalFailures() {
  const auto groups = session->getIrCapabilityFailureGroups();
  if (groups.size() == 0) return false;
  for (const auto& group : groups) {
    reportOperationalFailure("ir"_zc, ir::irOperationalFailureDisplay(group.facts()[0].kind()));
  }
  return true;
}

zc::MainBuilder::Validity CompilerMain::publishDiagnostics() {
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
  const char* tracePath = getenv("ZOM_TEST_INIT_TRACE");
  if (tracePath != nullptr && tracePath[0] != '\0') {
    const auto& resolved = ZC_ASSERT_NONNULL(diagnostics);
    bool importGateEmitted = false;
    for (size_t index = 0; index < resolved.displayedCount(); ++index) {
      const auto code = resolved.displayed(index).code();
      const auto& info = diagnostics::getDiagnosticInfo(code);
      if (info.severity != diagnostics::DiagSeverity::kError &&
          info.severity != diagnostics::DiagSeverity::kFatal) {
        continue;
      }
      char formatted[8];
      std::snprintf(formatted, sizeof(formatted), "ZOM%04u", static_cast<unsigned>(code));
      FILE* file = std::fopen(tracePath, "a");
      if (file == nullptr) break;
      if (static_cast<unsigned>(code) == 4185 && !importGateEmitted) {
        std::fputs("{\"event\":\"gate:import:pass\"}\n", file);
        importGateEmitted = true;
      }
      std::fprintf(file, "{\"event\":\"diagnostic:%s\",\"code\":\"%s\"}\n", formatted, formatted);
      std::fflush(file);
      std::fclose(file);
    }
  }
  diagnosticsPublished = true;
  context.error(zc::StringPtr());
  return true;
}

bool CompilerMain::reportSessionIncident() {
  basic::BoundedIncidentSet incidents;
  ZC_REQUIRE(incidents.merge(session->getIncidents()) && incidents.merge(commandIncidents),
             "request incidents must fit the registered inventory");
  if (incidents.empty()) { return false; }
  auto record = diagnostics::renderCompilerIncident(VERSION_STRING, incidents);
  context.error(record == zc::none ? "error: internal compiler error"_zc
                                   : zc::StringPtr(ZC_ASSERT_NONNULL(record)));
  return true;
}

}  // namespace zomlang::compiler::utils
