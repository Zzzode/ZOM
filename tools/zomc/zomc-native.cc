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

#include <cstdlib>

#include "compiler/artifact/link/hosted-link-plan.h"
#include "compiler/artifact/link/link-plan-codec.h"
#include "compiler/artifact/publication/executable-publication.h"
#include "compiler/artifact/target/host-execution-profile.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/identity/diagnostics/identity-diagnostic-projector.h"
#include "compiler/ir/diagnostics/ir-capability-failure-projector.h"
#include "compiler/ir/diagnostics/ir-diagnostic-projector.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/subprocess.h"
#include "zc/core/time.h"
#if ZOM_ENABLE_LLVM_BACKEND
// RFC 0021 O5/KR5.1: the object-emission path is compiled only when the LLVM
// backend is built. These headers stay behind the flag so the frontend-only
// build never references the isolation-wall shim or LIR lowering.
#include "compiler/artifact/target/toolchain-discovery.h"
#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verification-failure.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-set.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "compiler/type/core-distribution.h"
#endif

#include "tools/zomc/zomc-internal.h"

namespace zomlang::compiler::utils {

zc::MainBuilder::Validity CompilerMain::emitBinary() {
#if ZOM_ENABLE_LLVM_BACKEND
  return emitNativeObject();
#else
  if (session->getCompilerOptions().emission.outputType ==
      basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr) {
    return operationalFailure("backend"_zc, "llvm-ir-emission-unavailable"_zc);
  }
  return operationalFailure("backend"_zc, "binary-emission-unavailable"_zc);
#endif
}

#if ZOM_ENABLE_LLVM_BACKEND
namespace {

class SessionMarkerProvider final : public lir::MarkerDecisionProvider {
public:
  SessionMarkerProvider(driver::CompilerSession& session, identity::ModuleId requester,
                        const checker::core::VerifiedCoreStandardMarkerAuthority& authority,
                        const checker::CheckerIdentityAuthority& identities,
                        const type::SemanticTypeStore& semanticTypes)
      : session(session),
        requester(requester),
        authority(authority),
        identities(identities),
        semanticTypes(semanticTypes) {}

  zc::Maybe<lir::CoreMarkerResult> prove(lir::CoreMarkerRole role,
                                         identity::SemanticTypeId subject) const override {
    source::core::CoreSemanticRole coreRole;
    switch (role) {
      case lir::CoreMarkerRole::Copy:
        coreRole = source::core::CoreSemanticRole::Copy;
        break;
      case lir::CoreMarkerRole::Linear:
        coreRole = source::core::CoreSemanticRole::Linear;
        break;
      case lir::CoreMarkerRole::Send:
        coreRole = source::core::CoreSemanticRole::Send;
        break;
      case lir::CoreMarkerRole::Sync:
        coreRole = source::core::CoreSemanticRole::Sync;
        break;
      default:
        return zc::none;
    }
    const auto marker = authority.definition(coreRole);
    if (!marker.isValid()) return zc::none;
    auto result = session.proveMarker(requester, marker, subject);
    if (result == zc::none) return zc::none;
    auto& value = ZC_ASSERT_NONNULL(result);
    lir::CoreMarkerResult output;
    output.marker = marker;
    auto& keyBytes = markerKeys.add(authority.key(coreRole).encode());
    output.markerKey = keyBytes.asPtr();
    if (value.is<checker::marker::MarkerProofPositive>()) {
      const auto& fact = value.get<checker::marker::MarkerProofPositive>().proof;
      auto encoded = checker::signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
          fact, identities, semanticTypes);
      if (encoded == zc::none) return zc::none;
      auto& stored = digests.add(zc::mv(ZC_ASSERT_NONNULL(encoded)));
      output.decision = lir::CoreMarkerDecision::Positive;
      output.factDigest = stored.asPtr();
      return output;
    }
    if (value.is<checker::marker::MarkerProofNegative>()) {
      const auto& fact = value.get<checker::marker::MarkerProofNegative>().explicitFact;
      auto encoded = checker::signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
          fact, identities, semanticTypes);
      if (encoded == zc::none) return zc::none;
      auto& stored = digests.add(zc::mv(ZC_ASSERT_NONNULL(encoded)));
      output.decision = lir::CoreMarkerDecision::Negative;
      output.factDigest = stored.asPtr();
      return output;
    }
    if (value.is<checker::marker::MarkerProofUnsatisfied>()) {
      output.decision = lir::CoreMarkerDecision::Unsatisfied;
      return output;
    }
    return zc::none;
  }

private:
  driver::CompilerSession& session;
  identity::ModuleId requester;
  const checker::core::VerifiedCoreStandardMarkerAuthority& authority;
  const checker::CheckerIdentityAuthority& identities;
  const type::SemanticTypeStore& semanticTypes;
  mutable zc::Vector<zc::Array<uint8_t>> digests;
  mutable zc::Vector<zc::Array<uint8_t>> markerKeys;
};

zc::Maybe<zc::Vector<lir::NativeDropAction>> nativeDropActions(
    zc::ArrayPtr<const ownership::VerifiedExecutableMir> modules) {
  using ownership::DropDischargeKind;
  using ownership::LogicalDropBuiltinAction;
  using ownership::LogicalDropDeclaredAction;
  using ownership::LogicalDropDynamicAction;
  using ownership::MirPointKind;
  zc::Vector<lir::NativeDropAction> drops;
  for (const auto& module : modules) {
    for (const auto& drop : module.discharges()) {
      if (!drop.nativeDrop) continue;
      const bool overwrite = drop.kind == DropDischargeKind::OverwriteDrop;
      if (!overwrite && drop.kind != DropDischargeKind::LogicalDrop) return zc::none;
      const auto kind = overwrite ? lir::NativeDropKind::Overwrite : lir::NativeDropKind::Logical;
      const auto& point = drop.event.location.point;
      auto block = mir::MirBlockId{};
      zc::Maybe<uint32_t> statement;
      if (point.kind() == MirPointKind::BeforeStatement) {
        block = point.beforeStatementValue().block;
        statement = point.beforeStatementValue().ordinal;
      } else if (overwrite && point.kind() == MirPointKind::BeforeTerminator) {
        block = point.beforeTerminatorValue().block;
      } else if (!overwrite && point.kind() == MirPointKind::Exit) {
        block = point.exitValue().block;
      } else {
        return zc::none;
      }
      for (const auto& component : drop.components) {
        ZC_IF_SOME(action, component.action) {
          lir::NativeDropTarget target;
          if (action.is<LogicalDropDeclaredAction>()) {
            target = lir::NativeDeclaredDrop{action.get<LogicalDropDeclaredAction>().deinitializer};
          } else if (action.is<LogicalDropBuiltinAction>()) {
            target = lir::NativeBuiltinDrop{action.get<LogicalDropBuiltinAction>().ownerType};
          } else if (action.is<LogicalDropDynamicAction>()) {
            target = lir::NativeDynamicDrop{action.get<LogicalDropDynamicAction>().existentialType};
          } else {
            return zc::none;
          }
          drops.add(lir::NativeDropAction{kind, drop.event.location.owner, block, statement,
                                          component.place.place, zc::mv(target),
                                          drop.mode == ownership::facts::DropPlanMode::Open});
        }
      }
    }
  }
  return drops;
}

}  // namespace

CompilerMain::NativeObjectResult CompilerMain::buildNativeObject() {
  const auto mirModules = session->getOwnershipCheckedMirModules();
  if (mirModules.size() != 1) {
    return NativeObjectResult(zc::str("Binary emission currently supports exactly one module; got ",
                                      mirModules.size(), "."));
  }
  const auto semanticTypes = session->getSemanticTypeStore();
  const auto verifiedTarget = session->getVerifiedTarget();
  if (semanticTypes == zc::none || verifiedTarget == zc::none) {
    return NativeObjectResult(zc::str("Binary emission requires semantic types and a target."));
  }

  zc::Vector<lir::InstanceBody> instances;
  for (const auto& monoSet : session->getVerifiedMonoInstanceSets()) {
    for (const auto& instance : monoSet.instances()) {
      instances.add(
          lir::InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  const auto identities = session->materializeCheckerIdentityAuthority();
  zc::Maybe<const checker::CheckerIdentityAuthority&> identityView;
  ZC_IF_SOME(authority, identities) { identityView = authority; }
  const auto drops = nativeDropActions(session->getVerifiedExecutableMirModules());
  if (drops == zc::none) {
    return NativeObjectResult(zc::str("A verified drop has no executable native action."));
  }
  // RFC 0006 panic metadata needs the verified logical file name and source
  // text of this module; a panic site without that provenance fails closed
  // instead of publishing a zero location.
  zc::Maybe<zc::String> panicFileName;
  zc::ArrayPtr<const char> panicSourceText;
  bool hasPanicSite = false;
  for (const auto& function : mirModules[0].builtMir().functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::Unreachable &&
          block.terminator.unreachableValue().kind == mir::MirUnreachableKind::ForcedUnwrapPanic) {
        hasPanicSite = true;
      }
    }
  }
  if (hasPanicSite) {
    const auto& files = mirModules[0].builtMir().sourceFiles();
    auto parsedModules = session->materializeParsedModules();
    if (parsedModules != zc::none) {
      ZC_IF_SOME(sourceKey, files.find(ir::SourceFileId::ModuleSource)) {
        for (const auto& record : ZC_ASSERT_NONNULL(parsedModules)) {
          if (!(record.parsedModule().source() == sourceKey)) { continue; }
          const auto text = session->getSourceManager().getEntireTextForBuffer(record.buffer());
          if (!files.matches(sourceKey, text.size())) continue;
          ZC_IF_SOME(name, sourceKey.logicalFileName()) { panicFileName = zc::mv(name); }
          panicSourceText = text.asChars();
          break;
        }
      }
    }
    if (panicFileName == zc::none) {
      return NativeObjectResult(
          zc::str("A forced-unwrap panic site has no verified source provenance."));
    }
  }
  lir::PanicSource panicSource;
  ZC_IF_SOME(name, panicFileName) { panicSource.name = name; }
  panicSource.text = panicSourceText;
  const auto requester = mirModules[0].module();
  lir::LoweringAuthority loweringAuthority;
  loweringAuthority.requester = requester;
  loweringAuthority.targetLayoutIdentity = ZC_ASSERT_NONNULL(verifiedTarget).targetSpecId().bytes();
  zc::Maybe<SessionMarkerProvider> markerProvider;
  const auto standardMarkers = session->getStandardMarkerAuthority();
  const auto frozenCoherence = session->getFrozenCoherenceView();
  if (identityView != zc::none && standardMarkers != zc::none && frozenCoherence != zc::none) {
    const auto& signatureFacts = session->getVerifiedSignatureFacts();
    const checker::signature::VerifiedSignatureFacts* selectedFacts = nullptr;
    for (const auto& facts : signatureFacts) {
      if (facts.module() != requester) continue;
      selectedFacts = &facts;
      break;
    }
    for (const auto& lease : session->getCheckedEvidenceLeases()) {
      if (lease.module() != requester) continue;
      loweringAuthority.checkedFactsRevision = lease.revision().digest().bytes();
      break;
    }
    if (selectedFacts != nullptr) {
      loweringAuthority.signatureFactsRevision = selectedFacts->revision().digest().bytes();
      loweringAuthority.markerPolicyRevision =
          selectedFacts->markerPolicyRegistryRevision().digest().bytes();
    }
    loweringAuthority.coherenceRevision =
        ZC_ASSERT_NONNULL(frozenCoherence).revision().digest().bytes();
    if (loweringAuthority.signatureFactsRevision.size() != 0 &&
        loweringAuthority.markerPolicyRevision.size() != 0 &&
        loweringAuthority.coherenceRevision.size() != 0 &&
        loweringAuthority.checkedFactsRevision.size() != 0) {
      markerProvider =
          SessionMarkerProvider(*session, requester, ZC_ASSERT_NONNULL(standardMarkers),
                                ZC_ASSERT_NONNULL(identityView), ZC_ASSERT_NONNULL(semanticTypes));
      loweringAuthority.markers = &ZC_ASSERT_NONNULL(markerProvider);
    }
  }
  lir::LoweringMetadata loweringMetadata{
      session->getVerifiedSignatureFacts(), identityView,
      session->getFrozenCoherenceView(),    session->getImportedSignatureViews(),
      ZC_ASSERT_NONNULL(drops).asPtr(),     panicSource};
  loweringMetadata.authority = loweringAuthority;
  auto lowered = lir::MirToLirLowering::lowerModule(
      mirModules[0].builtMir().functions(), ZC_ASSERT_NONNULL(semanticTypes),
      ZC_ASSERT_NONNULL(verifiedTarget).targetSpec(), instances.asPtr(), loweringMetadata,
      mirModules[0].builtMir().globals());
  if (lowered.is<lir::UnsupportedFeature>()) {
    return NativeObjectResult(zc::str("MIR to LIR lowering is unavailable for ",
                                      lowered.get<lir::UnsupportedFeature>().reason, "."));
  }
  if (lowered.is<lir::InvalidMir>()) {
    return NativeObjectResult(zc::str("Internal compiler error during MIR to LIR lowering: ",
                                      lowered.get<lir::InvalidMir>().reason));
  }
  const auto& lirModule = lowered.get<lir::Module>();
  bool hasModuleInitializer = false;
  for (const auto& function : lirModule.functions()) {
    if (function.symbolName() == "zom.module_init"_zc) {
      hasModuleInitializer = true;
      break;
    }
  }
  backend::llvm::LlvmTranslator translator;
  // RFC 0053: check LIR structure before handing the module to LLVM.
  auto structural = lir::LirStructuralVerifier::verify(lirModule);
  // Use the same projection path for structural findings and the CLI test.
  if (const char* forced = getenv("ZOM_FORCE_LIR_VERIFICATION_FAULT")) {
    if (forced[0] != '\0') {
      structural =
          lir::LirVerificationFinding{lir::LirVerificationFaultKind::DanglingBlockTarget, 1, 1, 0};
    }
  }
  // Per-instance rail probe: only fires for a module that actually contains a
  // monomorphized instance function, and never masks a real structural fault.
  if (const char* forcedInstance = getenv("ZOM_FORCE_LIR_VERIFICATION_INSTANCE_FAULT")) {
    if (forcedInstance[0] != '\0' && structural == zc::none) {
      for (uint32_t index = 0; index < lirModule.functions().size(); ++index) {
        const auto& function = lirModule.functions()[index];
        if (function.instance() == zc::none) { continue; }
        structural = lir::LirVerificationFinding{lir::LirVerificationFaultKind::CarrierMismatch,
                                                 index,
                                                 1,
                                                 0,
                                                 function.instance(),
                                                 function.instanceIdentityFrame()};
        break;
      }
    }
  }
  if (structural != zc::none) {
    // Project the finding through the internal incident rail and abort
    // before the emitter writes any object bytes.
    auto rejected = lir::projectLirVerificationIncident(ZC_ASSERT_NONNULL(structural));
    if (rejected == zc::none) {
      return NativeObjectResult(
          zc::str("Internal compiler error: LIR structural verification failed (fault ",
                  static_cast<unsigned>(ZC_ASSERT_NONNULL(structural).fault), ")."));
    }
    ZC_REQUIRE(commandIncidents.merge(zc::mv(ZC_ASSERT_NONNULL(rejected).incidents)),
               "LIR verification incident must fit the registered inventory");
    return NativeObjectResult(ReportedLirIncident{});
  }
  const auto level =
      static_cast<backend::llvm::OptLevel>(session->getCompilerOptions().optimization.level);
  auto result = translator.translate(lirModule, ZC_ASSERT_NONNULL(verifiedTarget), level);
  if (!result.verified()) {
    return NativeObjectResult(zc::str("LLVM translation failed: ", result.diagnostic()));
  }
  zc::Vector<zc::String> requiredRuntimeSymbols;
  for (const auto& symbol : result.requiredRuntimeSymbols()) {
    requiredRuntimeSymbols.add(zc::str(symbol.asPtr()));
  }
  if (session->getCompilerOptions().emission.outputType ==
      basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr) {
    auto textualIr = zc::heapString(result.textualIr());
    const auto bytes = textualIr.asBytes();
    auto ownedIr = zc::heapArray<uint8_t>(bytes.size());
    for (size_t index = 0; index < bytes.size(); ++index) ownedIr[index] = bytes[index];
    return NativeObjectResult(
        NativeObject{zc::mv(ownedIr), hasModuleInitializer, zc::mv(requiredRuntimeSymbols)});
  }
  const auto object = result.objectCode();
  auto owned = zc::heapArray<uint8_t>(object.size());
  for (size_t index = 0; index < object.size(); ++index) owned[index] = object[index];
  return NativeObjectResult(
      NativeObject{zc::mv(owned), hasModuleInitializer, zc::mv(requiredRuntimeSymbols)});
}

// An execution request needs both an admitted target and a known host profile.
zc::Maybe<zc::String> CompilerMain::crossTargetRejection(
    const target::CanonicalTargetSpec& target) {
  const auto hostProfile = artifact::currentHostExecutionProfile();
  if (hostProfile == zc::none) return zc::str("The native execution host is unsupported.");
  const auto artifactProfile = artifact::artifactExecutionProfileFromTargetSpec(target);
  if (artifactProfile == zc::none) {
    return zc::str("Cannot execute target '", target.triple(), "': execution profile unavailable.");
  }
  auto compatibility = artifact::runCompatibility(ZC_REQUIRE_NONNULL(artifactProfile),
                                                  ZC_REQUIRE_NONNULL(hostProfile));
  if (compatibility.isCompatible()) { return zc::none; }
  zc::StringPtr dimension;
  switch (compatibility.reason()) {
    case artifact::HostMismatchReason::OperatingSystem:
      dimension = "operating system"_zc;
      break;
    case artifact::HostMismatchReason::CpuArchitecture:
      dimension = "CPU architecture"_zc;
      break;
    case artifact::HostMismatchReason::ObjectFormatKind:
      dimension = "object format"_zc;
      break;
    case artifact::HostMismatchReason::PointerWidth:
      dimension = "pointer width"_zc;
      break;
    case artifact::HostMismatchReason::AbiCapability:
      dimension = "ABI capability"_zc;
      break;
  }
  return zc::str("Cannot execute target '", target.triple(), "': ", dimension,
                 " mismatch with this host.");
}

zc::MainBuilder::Validity CompilerMain::emitNativeObject() {
  NativeObjectResult result = buildNativeObject();
  if (result.is<ReportedLirIncident>()) return true;
  if (result.is<zc::String>()) { return zc::mv(result).get<zc::String>(); }
  const auto& options = session->getCompilerOptions();
  const bool emitLlvmIr =
      options.emission.outputType == basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr;
  if (emitLlvmIr && options.emission.outputPath == zc::none) {
    zc::FdOutputStream output(STDOUT_FILENO);
    output.write(result.get<NativeObject>().bytes.asPtr());
    return true;
  }
  if (options.emission.outputPath == zc::none) {
    return zc::str("Binary emission requires an output path (-o <file>).");
  }
  ZC_IF_SOME(path, options.emission.outputPath) {
    if (!writeObjectFile(path, result.get<NativeObject>().bytes.asPtr())) {
      if (emitLlvmIr) { return zc::str("Failed to write the LLVM IR to ", path, "."); }
      return zc::str("Failed to write the object file to ", path, ".");
    }
  }
  return true;
}

zc::Maybe<zc::String> CompilerMain::canonicalAbsolutePath(zc::StringPtr path) {
  if (path.size() == 0 || path[0] != '/') return zc::none;
  char* resolved = realpath(path.cStr(), nullptr);
  if (resolved == nullptr) return zc::none;
  ZC_DEFER(free(resolved));
  return zc::str(resolved);
}

zc::String CompilerMain::commonDirectory(zc::StringPtr first, zc::StringPtr second) {
  size_t slash = 0;
  for (size_t index = 0; index < first.size() && index < second.size(); ++index) {
    if (first[index] != second[index]) break;
    if (first[index] == '/') slash = index;
  }
  if (slash == 0) { return zc::str("/"); }
  return zc::heapString(first.slice(0, slash));
}

#if defined(__APPLE__)
zc::Maybe<zc::String> CompilerMain::queryAppleToolchain(zc::StringPtr option, zc::StringPtr tool) {
  auto command = zc::SubprocessCommand("/usr/bin/xcrun"_zc);
  command.envPolicy(zc::SubprocessEnvPolicy::Empty).arg("--sdk"_zc).arg("macosx"_zc).arg(option);
  if (tool.size() != 0) command.arg(tool);
  const auto result = command.run();
  if (!result.spawned() || !result.output().succeeded() || result.output().stdoutTruncated) {
    return zc::none;
  }
  const auto bytes = result.output().capturedStdout.asPtr();
  if (bytes.size() <= 1 || bytes.back() != '\n') return zc::none;
  for (const auto byte : bytes.first(bytes.size() - 1)) {
    if (byte == '\0' || byte == '\n') return zc::none;
  }
  return canonicalAbsolutePath(zc::heapString(bytes.first(bytes.size() - 1).asChars()));
}
#endif

zc::Maybe<artifact::ToolchainClosureRecord> CompilerMain::discoverNativeToolchain(
    const zc::Filesystem& filesystem, const target::CanonicalTargetSpec& target) {
  zc::Maybe<zc::String> linker;
  zc::Maybe<zc::String> systemLibrary;
#if defined(__APPLE__)
  linker = queryAppleToolchain("--find"_zc, "ld"_zc);
  ZC_IF_SOME(sdk, queryAppleToolchain("--show-sdk-path"_zc, ""_zc)) {
    systemLibrary = canonicalAbsolutePath(zc::str(sdk, "/usr/lib/libSystem.tbd"));
  }
  if (systemLibrary == zc::none) { return zc::none; }
#elif defined(__linux__)
  linker = canonicalAbsolutePath("/usr/bin/ld"_zc);
  if (linker == zc::none) { linker = canonicalAbsolutePath("/usr/bin/ld.lld"_zc); }
#endif
  if (linker == zc::none) { return zc::none; }
  const zc::StringPtr linkerPath = ZC_ASSERT_NONNULL(linker);
  const auto kind = target.objectFormat() == target::ObjectFormat::MachO
                        ? artifact::LinkerDriverKind::MachODriver
                        : artifact::LinkerDriverKind::ElfDriver;
  zc::Vector<artifact::ToolchainSearchInput> inputs;
#if defined(__APPLE__)
  auto root = commonDirectory(linkerPath, ZC_ASSERT_NONNULL(systemLibrary));
  const bool rootIsSlash = root == "/"_zc;
  if (!rootIsSlash && (linkerPath.size() <= root.size() || linkerPath[root.size()] != '/')) {
    return zc::none;
  }
  const auto linkerRelative = rootIsSlash ? linkerPath.slice(1) : linkerPath.slice(root.size() + 1);
  const auto systemLibraryRelative = rootIsSlash
                                         ? ZC_ASSERT_NONNULL(systemLibrary).slice(1)
                                         : ZC_ASSERT_NONNULL(systemLibrary).slice(root.size() + 1);
  inputs.add(artifact::ToolchainSearchInput{artifact::LinkInputRole::DefaultLibrary,
                                            zc::heapString(systemLibraryRelative)});
  zc::Maybe<zc::Array<zc::byte>> linkerBytes;
  auto readException = zc::runCatchingExceptions([&]() {
    ZC_IF_SOME(file, filesystem.getRoot().tryOpenFile(zc::Path::parse(linkerPath.slice(1)))) {
      linkerBytes = file->readAllBytes();
    }
  });
  if (readException != zc::none || linkerBytes == zc::none) { return zc::none; }
  auto support =
      artifact::machOLinkerSupportFiles(ZC_REQUIRE_NONNULL(linkerBytes).asPtr(), linkerRelative);
  if (support == zc::none) { return zc::none; }
  for (auto& relative : ZC_ASSERT_NONNULL(support)) {
    inputs.add(
        artifact::ToolchainSearchInput{artifact::LinkInputRole::LinkerSupport, zc::mv(relative)});
  }
  const auto sysroot = artifact::VerifiedSysroot::open(filesystem, root);
  if (sysroot == zc::none) { return zc::none; }
  const artifact::ToolchainSearchSpec spec{zc::heapArray(target.targetSpecId().bytes()), kind,
                                           zc::heapString(linkerRelative), inputs.releaseAsArray()};
  auto discovered = artifact::discoverToolchain(ZC_ASSERT_NONNULL(sysroot), spec);
  if (!discovered.ok() ||
      !artifact::verifyClosureMatchesHostFormat(discovered.closure(), target.objectFormat())) {
    return zc::none;
  }
  return zc::mv(discovered).takeClosure();
#elif defined(__linux__)
  const zc::StringPtr root = "/"_zc;
  const bool arm = target.triple().startsWith("aarch64"_zc);
  const auto arch = arm ? "aarch64"_zc : "x86_64"_zc;
  const zc::String dirs[] = {
      zc::str("usr/lib/", arch, "-linux-gnu"), zc::str("usr/lib64"), zc::str("usr/lib"),
      zc::str("lib/", arch, "-linux-gnu"),     zc::str("lib64"),     zc::str("lib")};
  zc::Maybe<zc::String> libraryDirectory;
  auto probeException = zc::runCatchingExceptions([&]() {
    for (const auto& dir : dirs) {
      bool complete = true;
      for (const auto file : {"Scrt1.o"_zc, "crti.o"_zc, "crtn.o"_zc, "libc.so.6"_zc}) {
        const auto relative = zc::str(dir, "/", file);
        if (filesystem.getRoot().tryOpenFile(zc::Path::parse(relative)) == zc::none) {
          complete = false;
          break;
        }
      }
      if (complete) {
        libraryDirectory = zc::heapString(dir);
        break;
      }
    }
  });
  if (probeException != zc::none || libraryDirectory == zc::none) { return zc::none; }
  const zc::StringPtr interpreterCandidates[] = {
      arm ? "lib/ld-linux-aarch64.so.1"_zc : "lib64/ld-linux-x86-64.so.2"_zc,
      arm ? "lib64/ld-linux-aarch64.so.1"_zc : "lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"_zc,
      arm ? "lib/aarch64-linux-gnu/ld-linux-aarch64.so.1"_zc : "lib/ld-linux-x86-64.so.2"_zc,
      arm ? "usr/lib64/ld-linux-aarch64.so.1"_zc : "usr/lib64/ld-linux-x86-64.so.2"_zc,
      arm ? "usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1"_zc
          : "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"_zc,
      arm ? "usr/lib/ld-linux-aarch64.so.1"_zc : "usr/lib/ld-linux-x86-64.so.2"_zc};
  zc::Maybe<zc::String> interpreter;
  for (const auto candidate : interpreterCandidates) {
    interpreter = canonicalAbsolutePath(zc::str("/", candidate));
    if (interpreter != zc::none) { break; }
  }
  if (interpreter == zc::none) { return zc::none; }
  const auto& dir = ZC_ASSERT_NONNULL(libraryDirectory);
  inputs.add(
      artifact::ToolchainSearchInput{artifact::LinkInputRole::CrtObject, zc::str(dir, "/Scrt1.o")});
  inputs.add(
      artifact::ToolchainSearchInput{artifact::LinkInputRole::CrtObject, zc::str(dir, "/crti.o")});
  inputs.add(artifact::ToolchainSearchInput{artifact::LinkInputRole::CrtFinalization,
                                            zc::str(dir, "/crtn.o")});
  inputs.add(artifact::ToolchainSearchInput{artifact::LinkInputRole::DefaultLibrary,
                                            zc::str(dir, "/libc.so.6")});
  inputs.add(
      artifact::ToolchainSearchInput{artifact::LinkInputRole::DynamicLinker,
                                     zc::heapString(ZC_ASSERT_NONNULL(interpreter).slice(1))});
  const auto sysroot = artifact::VerifiedSysroot::open(filesystem, root);
  if (sysroot == zc::none) { return zc::none; }
  const artifact::ToolchainSearchSpec spec{zc::heapArray(target.targetSpecId().bytes()), kind,
                                           zc::heapString(linkerPath.slice(1)),
                                           inputs.releaseAsArray()};
  auto discovered = artifact::discoverToolchain(ZC_ASSERT_NONNULL(sysroot), spec);
  if (!discovered.ok() ||
      !artifact::verifyClosureMatchesHostFormat(discovered.closure(), target.objectFormat())) {
    return zc::none;
  }
  return zc::mv(discovered).takeClosure();
#else
  (void)filesystem;
  (void)target;
  (void)kind;
  (void)inputs;
  return zc::none;
#endif
}

// Routes an RFC 0010 operation rejection to its public capability or internal incident rail.
template <typename VerifiedValue>
void CompilerMain::materializeIrRejection(const ir::IrOperationResult<VerifiedValue>& result) {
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

zc::MainBuilder::Validity CompilerMain::runNativeExecutable() {
#ifndef ZOM_RUNTIME_ASSET_DIRECTORY
  return "This compiler build has no native runtime for its host.";
#else
  const auto target = session->getVerifiedTarget();
  if (target == zc::none) return "Native execution requires a verified target.";
  const auto& specification = ZC_ASSERT_NONNULL(target).targetSpec();
  ZC_IF_SOME(rejection, crossTargetRejection(specification)) { return zc::mv(rejection); }
  NativeObjectResult objectResult = buildNativeObject();
  if (objectResult.is<ReportedLirIncident>()) return true;
  if (objectResult.is<zc::String>()) { return zc::mv(objectResult).get<zc::String>(); }
  auto native = zc::mv(objectResult).get<NativeObject>();
  if (!native.hasModuleInitializer) {
    return "This program cannot be run: no supported entry function lowers to the "
           "reserved `zom.module_init` entry the runtime starts. Object emission "
           "(`zomc compile --emit=binary`) still supports this module.";
  }

  auto filesystem = zc::newDiskFilesystem();
  const char* temporary = getenv("TMPDIR");
  auto parent = canonicalAbsolutePath(
      temporary == nullptr || temporary[0] == '\0' ? "/tmp"_zc : zc::StringPtr(temporary));
  if (parent == zc::none) return "The native temporary directory is unavailable.";
  const auto& directory = ZC_ASSERT_NONNULL(parent);
  auto runRoot = zc::str(directory, directory == "/"_zc ? "" : "/", "zom-run-XXXXXX");
  if (mkdtemp(runRoot.begin()) == nullptr) return "Native temporary directory creation failed.";
  zc::Maybe<int> status;
  bool cleaned = false;
  auto run = [&]() {
    ZC_DEFER(cleaned = filesystem->getRoot().tryRemove(zc::Path::parse(runRoot.slice(1))));
    return linkAndRunNative(*filesystem, runRoot, specification, native, status);
  };
  auto result = run();
  if (!cleaned) return "Native temporary directory cleanup failed.";
  nativeExitStatus = status;
  return result;
#endif
}

#ifdef ZOM_RUNTIME_ASSET_DIRECTORY
zc::MainBuilder::Validity CompilerMain::linkAndRunNative(const zc::Filesystem& filesystem,
                                                         zc::StringPtr runRoot,
                                                         const target::CanonicalTargetSpec& target,
                                                         const NativeObject& native,
                                                         zc::Maybe<int>& exitStatus) {
  auto executable = currentExecutablePath(filesystem);
  if (executable == zc::none) return "The compiler executable path is unavailable.";
  const auto assetPath =
      ZC_ASSERT_NONNULL(executable).parent().eval(ZOM_RUNTIME_ASSET_DIRECTORY ""_zc);
  auto assets = filesystem.getRoot().tryOpenSubdir(assetPath);
  if (assets == zc::none) return "Native runtime assets are unavailable.";
  const auto& assetDirectory = *ZC_ASSERT_NONNULL(assets);
  auto entry = assetDirectory.tryOpenFile(zc::Path("entry.o"_zc));
  auto archive = assetDirectory.tryOpenFile(zc::Path("libruntime.a"_zc));
  if (entry == zc::none || archive == zc::none) return "Native runtime assets are unavailable.";
  const auto entryBytes = ZC_ASSERT_NONNULL(entry)->readAllBytes();
  const auto archiveBytes = ZC_ASSERT_NONNULL(archive)->readAllBytes();

  auto closure = discoverNativeToolchain(filesystem, target);
  if (closure == zc::none) return "Native toolchain discovery failed.";

  auto runDirectory =
      filesystem.getRoot().openSubdir(zc::Path::parse(runRoot.slice(1)), zc::WriteMode::MODIFY);
  auto request = artifact::makeHostedExecutableLinkRequest(
      zc::mv(ZC_ASSERT_NONNULL(closure)), target, runRoot, entryBytes.asPtr(), native.bytes.asPtr(),
      archiveBytes.asPtr(), native.requiredRuntimeSymbols.asPtr(), *runDirectory);
  if (request == zc::none) return "Native link inputs could not be staged.";
  auto artifactProfile = artifact::artifactExecutionProfileFromInspection(
      target.triple(), ZC_ASSERT_NONNULL(request).inspectionProfile);
  auto plan = artifact::LinkPlanVerifier::verify(zc::mv(ZC_ASSERT_NONNULL(request)));
  if (!plan.isVerified()) {
    materializeIrRejection(plan);
    if (reportSessionIncident()) { return true; }
    return zc::str("Native link plan verification failed.");
  }

  artifact::PublicationOutcome publication =
      artifact::linkAndPublish(zc::mv(plan).takeVerified(), filesystem);
  if (publication.isRecoveryRequired()) {
    // A recovery-required outcome still carries the failure algebra that forced
    // recovery: the snapshot arm always carries a primary rejection, and the
    // publication arm carries one when a primary cause was recorded. Route it
    // through the request failure rails before returning the neutral recovery
    // message, so the RFC 0010 facts are not discarded.
    artifact::LinkRecoveryRequired recovery = zc::mv(publication).takeRecoveryRequired();
    if (recovery.isSnapshotRecoveryRequired()) {
      artifact::SnapshotRecoveryRequired snapshot = zc::mv(recovery).takeSnapshot();
      materializeIrRejection(snapshot.primary);
    } else {
      artifact::PublicationRecoveryRequired pub = zc::mv(recovery).takePublication();
      ZC_IF_SOME(primary, pub.primary) { materializeIrRejection(primary); }
    }
    if (reportSessionIncident()) { return true; }
    return zc::str("Native run publication could not be committed.");
  }
  if (publication.isRejected()) {
    artifact::PublicationRejection rejection = zc::mv(publication).takeRejected();
    materializeIrRejection(rejection);
    if (reportSessionIncident()) { return true; }
    return zc::str("Native linking or publication failed.");
  }
  artifact::PublishedExecutableArtifact artifact = zc::mv(publication).takePublished();

  // The host side describes the running compiler host. A genuine cross-target
  // artifact (a differing OS, CPU architecture, object format, or pointer
  // width) is rejected before any process spawn.
  auto hostProfile = artifact::currentHostExecutionProfile();
  if (artifactProfile == zc::none || hostProfile == zc::none ||
      !artifact::runCompatibility(ZC_REQUIRE_NONNULL(artifactProfile),
                                  ZC_REQUIRE_NONNULL(hostProfile))
           .isCompatible()) {
    return zc::str("Published executable is not compatible with this host.");
  }

  // The published program runs with the compiler's inherited environment and
  // the forwarded program arguments; only compile/link subprocesses use the
  // empty environment policy. Its stdout/stderr go directly to the compiler's
  // descriptors so normal program output is never truncated by a capture cap.
  zc::SubprocessCommand command(artifact.finalDestination());
  command.envPolicy(zc::SubprocessEnvPolicy::Inherit);
  command.inheritOutput();
  for (const auto& argument : programArguments) { command.arg(argument); }
  zc::SubprocessResult executed = command.run();
  // A spawn failure or a signal termination is a run error: the program never
  // produced an exit status to propagate.
  if (!executed.spawned()) { return zc::str("Published executable failed to start."); }
  const zc::SubprocessOutput& output = executed.output();
  if (output.terminationKind != zc::SubprocessTerminationKind::Exited) {
    return zc::str("Published executable was terminated by signal ", output.signal, ".");
  }
  exitStatus = output.code;
  return true;
}
#endif

// Writes raw object bytes to `outputPath`, honoring the same absolute/relative
// base-directory resolution as the text dump writer but without formatting.
bool CompilerMain::writeObjectFile(zc::StringPtr outputPath, zc::ArrayPtr<const uint8_t> bytes) {
  bool ok = false;
  auto exception = zc::runCatchingExceptions([&]() {
    auto filesystem = zc::newDiskFilesystem();
    const bool isAbsolute = outputPath.size() > 0 && outputPath[0] == '/';
    const zc::Directory& baseDir = isAbsolute ? filesystem->getRoot() : filesystem->getCurrent();
    const zc::StringPtr pathText = isAbsolute ? outputPath.slice(1) : outputPath;
    auto file =
        baseDir.openFile(zc::Path::parse(pathText), zc::WriteMode::CREATE | zc::WriteMode::MODIFY |
                                                        zc::WriteMode::CREATE_PARENT);
    file->writeAll(bytes);
    ok = true;
  });
  if (exception != zc::none) return false;
  return ok;
}
#endif

}  // namespace zomlang::compiler::utils
