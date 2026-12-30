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

#include "compiler/ast/dump.h"
#include "compiler/basic/compiler-opts.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/package/package-compilation-request.h"
#include "compiler/package/workspace-package-resolver.h"
#include "compiler/target/target-registry.h"
#include "zc/core/filesystem.h"
#include "zc/core/io.h"
#include "zc/core/main.h"
#include "zc/core/one-of.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

#ifndef VERSION
#define VERSION "(unknown)"
#endif

#if ZOM_ENABLE_LLVM_BACKEND
namespace zomlang::compiler::artifact {
class ToolchainClosureRecord;
}
#endif

namespace zomlang::compiler::utils {

namespace package = ::zomlang::compiler::package;

inline constexpr char VERSION_STRING[] = "ZomLang Version " VERSION;

zc::Maybe<zc::Path> currentExecutablePath(const zc::Filesystem& filesystem);

class CompilerMain final {
public:
  explicit CompilerMain(zc::ProcessContext& context);
  zc::MainFunc getMain();

private:
  enum class CompilationAction : uint8_t { Emit, FrontendOnly, Run };

  using ASTDumpFormat = basic::CompilerOptions::EmissionOptions::ASTDumpFormat;

  enum class DumpOutputKind {
    Ast,
    Dispatch,
    Hir,
    Mir,
  };

  struct FormattedSource final {
    zc::String text;
    bool changed;
  };

  zc::MainFunc getCompileMain();
  ZC_NODISCARD zc::MainFunc getBuildMain();
  ZC_NODISCARD zc::MainFunc getRunMain();
  void addPackageSelectionOptions(zc::MainBuilder& builder);
  void addCompilationPolicyOptions(zc::MainBuilder& builder);
  void addCompileOptions(zc::MainBuilder& builder);
  void addBuildOptions(zc::MainBuilder& builder);
  zc::MainBuilder::Validity addPositionalArgument(zc::StringPtr value);
  zc::MainBuilder::Validity setManifestPath(zc::StringPtr value);
  zc::MainBuilder::Validity addPackageSelection(zc::StringPtr value);
  zc::MainBuilder::Validity addLibraryTarget();
  zc::MainBuilder::Validity addNamedTarget(identity::CrateTargetKind kind, zc::StringPtr value);
  zc::MainBuilder::Validity addBinaryTarget(zc::StringPtr value);
  zc::MainBuilder::Validity addTestTarget(zc::StringPtr value);
  zc::MainBuilder::Validity addBenchmarkTarget(zc::StringPtr value);
  zc::MainBuilder::Validity addExampleTarget(zc::StringPtr value);
  zc::MainBuilder::Validity addFeatureList(zc::StringPtr value);
  zc::MainBuilder::Validity disableDefaultFeatures();
  zc::MainBuilder::Validity addTargetProfile(zc::StringPtr value);
  zc::MainBuilder::Validity enableLockedMode();
  zc::MainBuilder::Validity enableUpdateLockMode();
  zc::MainBuilder::Validity addOutput(zc::StringPtr spec);
  zc::MainBuilder::Validity setEmitType(zc::StringPtr type);
  zc::MainBuilder::Validity setASTDumpFormat(zc::StringPtr format);
  zc::MainBuilder::Validity enableASTDump();
  zc::MainBuilder::Validity enableDispatchDump();
  zc::MainBuilder::Validity enableHirDump();
  zc::MainBuilder::Validity enableMirDump();
  zc::MainBuilder::Validity enableCheck();
  zc::MainBuilder::Validity setOptimizationLevel(zc::StringPtr level);
  zc::MainBuilder::Validity setPanicStrategy(zc::StringPtr strategy);
  zc::MainBuilder::Validity disableUnicode();
  zc::MainBuilder::Validity enableDollarIdentifiers();
  zc::MainBuilder::Validity enableExperimentalCaptures();
  zc::MainBuilder::Validity disableRegexLiterals();

  ZC_NODISCARD zc::MainFunc getFmtMain();
  zc::MainBuilder::Validity enableFmtCheck();
  zc::MainBuilder::Validity addFmtSource(zc::StringPtr value);
  zc::MainBuilder::Validity runFmt();
  ZC_NODISCARD zc::MainFunc getLspMain();
  zc::MainBuilder::Validity runLsp();
  ZC_NODISCARD zc::Maybe<FormattedSource> formatSourceFile(zc::StringPtr sourcePath);
  ZC_NODISCARD zc::Maybe<zc::String> readSourceFile(zc::StringPtr sourcePath);
  ZC_NODISCARD bool writeSourceFile(zc::StringPtr sourcePath, zc::StringPtr text);

  static target::TargetRegistrySnapshot targetRegistry();
  static target::RegisteredTargetService packageTargetService(
      const target::TargetRegistrySnapshot& registry);
  zc::MainBuilder::Validity diagnoseTargetSelectionIssue(
      target::TargetSelectionVerificationIssue issue,
      target::PackagePanicStrategy requestedPanicStrategy);
  zc::Maybe<zc::Vector<driver::CoreSourceInput>> readCoreSources(
      const zc::Filesystem& filesystem) const;
  void collectCoreSources(const zc::ReadableDirectory& directory, zc::StringPtr prefix,
                          zc::Vector<driver::CoreSourceInput>& sources) const;
  zc::Maybe<package::InstalledPackageInputs> resolvePackageInput(
      const zc::Filesystem& filesystem, zc::PathPtr workspaceRoot,
      const package::NormalizedPackageCompilationRequest& normalizedRequest,
      package::VerifiedPackageCompilationRequest&& request,
      target::VerifiedTargetSelection&& verifiedHostTarget,
      target::VerifiedTargetSelection&& verifiedTarget,
      const package::NormalizedWorkspace& workspace);
  void emitResolveFailure(const package::ResolveFailure& failure);

  zc::MainBuilder::Validity emitOutput();
  zc::MainBuilder::Validity emitOutputImpl();
  zc::MainBuilder::Validity emitAST();
  zc::MainBuilder::Validity emitDispatch();
  zc::MainBuilder::Validity emitHir();
  zc::MainBuilder::Validity emitMir();
  static ast::AstDumpFormat toAstDumpFormat(ASTDumpFormat format);
  zc::Maybe<zc::Own<zc::OutputStream>> createOutputStream(
      const zc::Maybe<zc::StringPtr>& outputPath, ASTDumpFormat format, DumpOutputKind kind);
  zc::Maybe<zc::Own<zc::OutputStream>> createFileOutputStream(zc::StringPtr outputPath,
                                                              ASTDumpFormat format,
                                                              DumpOutputKind kind);
  zc::Path resolveOutputPath(zc::StringPtr outputPath, ASTDumpFormat format, DumpOutputKind kind,
                             const zc::Directory& currentDir);
  zc::String generateDefaultFilename(ASTDumpFormat format, DumpOutputKind kind);
  zc::Maybe<zc::String> extractSourceBaseName();
  zc::MainBuilder::Validity dumpASTsToStream(zc::OutputStream& outputStream,
                                             zc::ArrayPtr<const driver::ParsedModuleRecord> modules,
                                             ASTDumpFormat format);
  zc::MainBuilder::Validity dumpDispatchToStream(zc::OutputStream&);
  void reportOperationalFailure(zc::StringPtr domain, zc::StringPtr reason);
  zc::MainBuilder::Validity operationalFailure(zc::StringPtr domain, zc::StringPtr reason);
  bool reportIrOperationalFailures();
  zc::MainBuilder::Validity publishDiagnostics();
  bool reportSessionIncident();

  zc::MainBuilder::Validity emitBinary();

#if ZOM_ENABLE_LLVM_BACKEND
  zc::Maybe<int> nativeExitStatus;

  struct ReportedLirIncident final {};
  struct NativeModuleObject final {
    zc::String name;
    zc::Array<uint8_t> bytes;
    bool isRoot;
  };
  struct NativeObject final {
    zc::Vector<NativeModuleObject> modules;
    bool hasModuleInitializer;
    zc::Vector<zc::String> requiredRuntimeSymbols;
  };
  using NativeObjectResult = zc::OneOf<NativeObject, zc::String, ReportedLirIncident>;
  NativeObjectResult buildNativeObject();
  zc::Maybe<zc::String> crossTargetRejection(const target::CanonicalTargetSpec& target);
  zc::MainBuilder::Validity emitNativeObject();
  static zc::Maybe<zc::String> canonicalAbsolutePath(zc::StringPtr path);
  static zc::String commonDirectory(zc::StringPtr first, zc::StringPtr second);
#if defined(__APPLE__)
  static zc::Maybe<zc::String> queryAppleToolchain(zc::StringPtr option, zc::StringPtr tool);
#endif
  static zc::Maybe<artifact::ToolchainClosureRecord> discoverNativeToolchain(
      const zc::Filesystem& filesystem, const target::CanonicalTargetSpec& target);
  zc::MainBuilder::Validity runNativeExecutable();
#ifdef ZOM_RUNTIME_ASSET_DIRECTORY
  zc::MainBuilder::Validity linkAndRunNative(const zc::Filesystem& filesystem,
                                             zc::StringPtr runRoot,
                                             const target::CanonicalTargetSpec& target,
                                             const NativeObject& native,
                                             zc::Maybe<int>& exitStatus);
#endif
  ZC_NODISCARD bool writeObjectFile(zc::StringPtr outputPath, zc::ArrayPtr<const uint8_t> bytes);
  template <typename VerifiedValue>
  void materializeIrRejection(const ir::IrOperationResult<VerifiedValue>& result);
#endif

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
  zc::Vector<zc::String> programArguments;
  basic::BoundedIncidentSet commandIncidents;
  bool diagnosticsPublished = false;
  bool fmtCheckOnly = false;
  zc::Vector<zc::String> fmtSources;
};

}  // namespace zomlang::compiler::utils
