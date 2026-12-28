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

#include "tools/zomc/zomc-internal.h"

namespace zomlang::compiler::utils {

CompilerMain::CompilerMain(zc::ProcessContext& context) : context(context) {
  session = sessionSpace.construct(contextFactory, langOpts, compilerOpts);
}

zc::MainFunc CompilerMain::getMain() {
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

zc::MainFunc CompilerMain::getCompileMain() {
  action = CompilationAction::Emit;
  zc::MainBuilder builder(context, VERSION_STRING,
                          "Compiles Zomlang sources and generates one or more targets.");
  addCompileOptions(builder);
  return builder.build();
}

zc::MainFunc CompilerMain::getBuildMain() {
  action = CompilationAction::FrontendOnly;
  zc::MainBuilder builder(context, VERSION_STRING,
                          "Build one selected package target through verified Built MIR.");
  addBuildOptions(builder);
  return builder.build();
}

zc::MainFunc CompilerMain::getRunMain() {
  action = CompilationAction::Run;
  zc::MainBuilder builder(context, VERSION_STRING,
                          "Compile, link, and execute one selected package target.");
  addCompileOptions(builder);
  return builder.build();
}

// =====================================================================================
void CompilerMain::addPackageSelectionOptions(zc::MainBuilder& builder) {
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

void CompilerMain::addCompilationPolicyOptions(zc::MainBuilder& builder) {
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
                 "Accepted for compatibility. Closure captures are enabled by default")
      .addOption({"no-regex-literals"}, ZC_BIND_METHOD(*this, disableRegexLiterals),
                 "Disable regex literal syntax")
      .expectZeroOrMoreArgs(action == CompilationAction::Run ? "<program-arg>"_zc : "<source>"_zc,
                            ZC_BIND_METHOD(*this, addPositionalArgument))
      .callAfterParsing(ZC_BIND_METHOD(*this, emitOutput));
}

void CompilerMain::addCompileOptions(zc::MainBuilder& builder) {
  addPackageSelectionOptions(builder);
  builder
      .addOptionWithArg({'o', "output"}, ZC_BIND_METHOD(*this, addOutput), "<dir>",
                        "Specify the output directory or file path.")
      .addOptionWithArg({"emit"}, ZC_BIND_METHOD(*this, setEmitType), "<type>",
                        "Set output type: ast, dispatch, hir, mir, binary, llvm-ir "
                        "(default: binary)")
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

void CompilerMain::addBuildOptions(zc::MainBuilder& builder) {
  addPackageSelectionOptions(builder);
  addCompilationPolicyOptions(builder);
}

// =====================================================================================
// "compile" command

zc::MainBuilder::Validity CompilerMain::addPositionalArgument(zc::StringPtr value) {
  if (action == CompilationAction::Run) {
    programArguments.add(zc::str(value));
    return true;
  }
  packageRequest.positionalArguments.add(zc::str(value));
  return true;
}

zc::MainBuilder::Validity CompilerMain::setManifestPath(zc::StringPtr value) {
  manifestPaths.add(zc::str(value));
  return true;
}

zc::MainBuilder::Validity CompilerMain::addPackageSelection(zc::StringPtr value) {
  packageRequest.packageSelections.add(zc::str(value));
  return true;
}

zc::MainBuilder::Validity CompilerMain::addLibraryTarget() {
  zc::Maybe<identity::TargetName> noName;
  packageRequest.targetSelections.add(
      package::RequestedTargetSelection(identity::CrateTargetKind::Library, zc::mv(noName)));
  return true;
}

zc::MainBuilder::Validity CompilerMain::addNamedTarget(identity::CrateTargetKind kind,
                                                       zc::StringPtr value) {
  auto name = identity::TargetName::fromSource(value);
  if (name == zc::none) { return zc::str("Invalid target name."); }
  ZC_IF_SOME(admitted, name) {
    zc::Maybe<identity::TargetName> selected = zc::mv(admitted);
    packageRequest.targetSelections.add(package::RequestedTargetSelection(kind, zc::mv(selected)));
  }
  return true;
}

zc::MainBuilder::Validity CompilerMain::addBinaryTarget(zc::StringPtr value) {
  return addNamedTarget(identity::CrateTargetKind::Binary, value);
}
zc::MainBuilder::Validity CompilerMain::addTestTarget(zc::StringPtr value) {
  return addNamedTarget(identity::CrateTargetKind::Test, value);
}
zc::MainBuilder::Validity CompilerMain::addBenchmarkTarget(zc::StringPtr value) {
  return addNamedTarget(identity::CrateTargetKind::Benchmark, value);
}
zc::MainBuilder::Validity CompilerMain::addExampleTarget(zc::StringPtr value) {
  return addNamedTarget(identity::CrateTargetKind::Example, value);
}

zc::MainBuilder::Validity CompilerMain::addFeatureList(zc::StringPtr value) {
  packageRequest.featureLists.add(zc::str(value));
  return true;
}
zc::MainBuilder::Validity CompilerMain::disableDefaultFeatures() {
  packageRequest.useDefaultFeatures = false;
  return true;
}
zc::MainBuilder::Validity CompilerMain::addTargetProfile(zc::StringPtr value) {
  packageRequest.targetProfiles.add(zc::str(value));
  return true;
}
zc::MainBuilder::Validity CompilerMain::enableLockedMode() {
  ++packageRequest.lockedCount;
  return true;
}
zc::MainBuilder::Validity CompilerMain::enableUpdateLockMode() {
  ++packageRequest.updateLockCount;
  return true;
}

zc::MainBuilder::Validity CompilerMain::addOutput(zc::StringPtr spec) {
  if (action == CompilationAction::FrontendOnly) {
    return "Cannot combine --check with an output selector.";
  }
  outputActionRequested = true;
  compilerOpts.emission.outputPath = zc::str(spec);
  return true;
}

zc::MainBuilder::Validity CompilerMain::setEmitType(zc::StringPtr type) {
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
    compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Binary;
  } else if (type == "llvm-ir") {
    compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr;
  } else {
    return zc::str("Invalid output type: ", type,
                   ". Valid types are: ast, dispatch, hir, mir, binary, llvm-ir");
  }
  return true;
}

zc::MainBuilder::Validity CompilerMain::setASTDumpFormat(zc::StringPtr format) {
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

zc::MainBuilder::Validity CompilerMain::enableASTDump() {
  if (action == CompilationAction::FrontendOnly) {
    return "Cannot combine --check with an output selector.";
  }
  outputActionRequested = true;
  compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::AST;
  return true;
}

zc::MainBuilder::Validity CompilerMain::enableDispatchDump() {
  if (action == CompilationAction::FrontendOnly) {
    return "Cannot combine --check with an output selector.";
  }
  outputActionRequested = true;
  compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Dispatch;
  return true;
}

zc::MainBuilder::Validity CompilerMain::enableHirDump() {
  if (action == CompilationAction::FrontendOnly) {
    return "Cannot combine --check with an output selector.";
  }
  outputActionRequested = true;
  compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Hir;
  return true;
}

zc::MainBuilder::Validity CompilerMain::enableMirDump() {
  if (action == CompilationAction::FrontendOnly) {
    return "Cannot combine --check with an output selector.";
  }
  outputActionRequested = true;
  compilerOpts.emission.outputType = basic::CompilerOptions::EmissionOptions::OutputType::Mir;
  return true;
}

zc::MainBuilder::Validity CompilerMain::enableCheck() {
  if (outputActionRequested) { return "Cannot combine --check with an output selector."; }
  action = CompilationAction::FrontendOnly;
  return true;
}

zc::MainBuilder::Validity CompilerMain::setOptimizationLevel(zc::StringPtr level) {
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

zc::MainBuilder::Validity CompilerMain::setPanicStrategy(zc::StringPtr strategy) {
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

zc::MainBuilder::Validity CompilerMain::disableUnicode() {
  langOpts.useUnicode = false;
  packageRequest.languageOptions.useUnicode = false;
  return true;
}

zc::MainBuilder::Validity CompilerMain::enableDollarIdentifiers() {
  langOpts.allowDollarIdentifiers = true;
  packageRequest.languageOptions.allowDollarIdentifiers = true;
  return true;
}

zc::MainBuilder::Validity CompilerMain::enableExperimentalCaptures() { return true; }

zc::MainBuilder::Validity CompilerMain::disableRegexLiterals() {
  langOpts.supportRegexLiterals = false;
  packageRequest.languageOptions.supportRegexLiterals = false;
  return true;
}

}  // namespace zomlang::compiler::utils

ZC_MAIN(zomlang::compiler::utils::CompilerMain)
