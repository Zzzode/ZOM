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

#include <cstdio>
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
#include "compiler/basic/sort.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/checked-facts-repository.h"
#include "compiler/checker/facts/coherence-facts.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/identity/key/source-key.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verification-failure.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-set.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "compiler/type/core-distribution.h"
#include "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
#include "zc/core/array.h"
#include "zc/core/encoding.h"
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

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index] ? -1 : 1;
  }
  if (left.size() == right.size()) return 0;
  return left.size() < right.size() ? -1 : 1;
}

zc::String moduleObjectStem(const identity::ModuleKey& key) {
  zc::Vector<char> stem;
  for (size_t index = 0; index < key.path().size(); ++index) {
    if (index != 0) stem.add('.');
    for (const char character : key.path()[index].text()) {
      const auto byte = static_cast<uint8_t>(character);
      const bool letter = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
      const bool digit = byte >= '0' && byte <= '9';
      stem.add(letter || digit || character == '_' || character == '-' ? character : '_');
    }
  }
  if (stem.size() == 0) return zc::heapString("module"_zc);
  return zc::heapString(stem.releaseAsArray().asPtr());
}

zc::String digestSuffix(zc::ArrayPtr<const uint8_t> bytes) {
  auto digest = identity::sha256(bytes);
  if (digest == zc::none) return zc::str("");
  auto encoded = zc::encodeHex(ZC_ASSERT_NONNULL(digest).bytes());
  if (encoded.size() < 8) return zc::str("");
  return zc::heapString(encoded.asPtr().first(8));
}

bool appendTestInitTraceLine(const char* line) {
  const char* path = getenv("ZOM_TEST_INIT_TRACE");
  if (path == nullptr || path[0] == '\0') return true;
  FILE* file = fopen(path, "a");
  if (file == nullptr) return false;
  const bool written = fputs(line, file) >= 0 && fputc('\n', file) != EOF;
  const bool flushed = fflush(file) == 0;
  const bool closed = fclose(file) == 0;
  return written && flushed && closed;
}

bool parseTestFaultAction(const char* text, uint32_t& value) {
  if (text == nullptr || text[0] == '\0') return false;
  uint64_t accumulated = 0;
  for (const char* cursor = text; *cursor != '\0'; ++cursor) {
    if (*cursor < '0' || *cursor > '9') return false;
    accumulated = accumulated * 10 + static_cast<uint64_t>(*cursor - '0');
    if (accumulated > UINT32_MAX) return false;
  }
  value = static_cast<uint32_t>(accumulated);
  return true;
}

bool moduleSelectorMatches(const identity::ModuleKey& key, zc::StringPtr selector) {
  auto symbol = lir::moduleInitializerSymbol(key);
  if (symbol != zc::none && ZC_ASSERT_NONNULL(symbol).asPtr() == selector) return true;
  zc::Vector<char> joined;
  for (size_t index = 0; index < key.path().size(); ++index) {
    if (index != 0) joined.add('.');
    for (const char character : key.path()[index].text()) joined.add(character);
  }
  if (joined.size() != 0) {
    joined.add('\0');
    if (zc::StringPtr(joined.begin(), joined.size() - 1) == selector) return true;
  }
  return key.path().size() != 0 &&
         zc::StringPtr(key.path()[key.path().size() - 1].text()) == selector;
}

struct OrderedNativeModule final {
  size_t index;
  zc::Array<uint8_t> keyBytes;
  zc::String name;
  bool isRoot;
};

}  // namespace

CompilerMain::NativeObjectResult CompilerMain::buildNativeObject() {
  const auto mirModules = session->getOwnershipCheckedMirModules();
  if (mirModules.size() == 0) {
    return NativeObjectResult(zc::str("Binary emission requires at least one checked module."));
  }
  const auto semanticTypes = session->getSemanticTypeStore();
  const auto verifiedTarget = session->getVerifiedTarget();
  if (semanticTypes == zc::none || verifiedTarget == zc::none) {
    return NativeObjectResult(zc::str("Binary emission requires semantic types and a target."));
  }
  const auto identities = session->materializeCheckerIdentityAuthority();
  zc::Maybe<const checker::CheckerIdentityAuthority&> identityView;
  ZC_IF_SOME(authority, identities) { identityView = authority; }
  if (identityView == zc::none) {
    return NativeObjectResult(zc::str("Binary emission requires verified checker identities."));
  }
  const auto& identityAuthority = ZC_ASSERT_NONNULL(identityView);
  const auto rootCrates = session->getRequestedCompilationRoots();
  const auto isRootCrate = [&](const identity::CrateKey& crate) {
    if (rootCrates.size() == 0) return true;
    const auto crateBytes = crate.encode();
    for (const auto& root : rootCrates) {
      if (root.crateKey().encode().asPtr() == crateBytes.asPtr()) return true;
    }
    return false;
  };
  const auto rootCandidate = [&]() -> zc::Maybe<size_t> {
    zc::Maybe<size_t> selected;
    for (size_t index = 0; index < mirModules.size(); ++index) {
      auto entry = identityAuthority.module(mirModules[index].module());
      if (entry == zc::none) return zc::none;
      const auto& key = ZC_ASSERT_NONNULL(entry).key();
      if (!isRootCrate(key.crate()) || key.path().size() != 1) continue;
      if (key.path()[0].text() != key.crate().targetName()) continue;
      if (selected != zc::none) return zc::none;
      selected = index;
    }
    return selected;
  }();
  if (rootCandidate == zc::none) {
    return NativeObjectResult(
        zc::str("Binary emission could not identify a unique canonical crate root module."));
  }
  const size_t rootIndex = ZC_ASSERT_NONNULL(rootCandidate);

  zc::Vector<OrderedNativeModule> ordered;
  for (size_t index = 0; index < mirModules.size(); ++index) {
    auto entry = identityAuthority.module(mirModules[index].module());
    if (entry == zc::none) {
      return NativeObjectResult(zc::str("A checked module has no verified identity entry."));
    }
    const auto& key = ZC_ASSERT_NONNULL(entry).key();
    auto keyBytes = key.encode();
    auto name = moduleObjectStem(key);
    ordered.add(OrderedNativeModule{index, zc::mv(keyBytes), zc::mv(name), index == rootIndex});
  }
  basic::stableSort(ordered.asPtr(), [](const auto& left, const auto& right) {
    return compareBytes(left.keyBytes.asPtr(), right.keyBytes.asPtr()) < 0;
  });
  for (size_t index = 0; index < ordered.size(); ++index) {
    for (size_t previous = 0; previous < index; ++previous) {
      if (ordered[previous].name.asPtr() == ordered[index].name.asPtr()) {
        ordered[index].name =
            zc::str(ordered[index].name, ".", digestSuffix(ordered[index].keyBytes.asPtr()));
        break;
      }
    }
  }

  const auto& rootModuleEntry =
      ZC_ASSERT_NONNULL(identityAuthority.module(mirModules[rootIndex].module()));
  const auto rootModuleKeyBytes = rootModuleEntry.key().encode();
  const auto rootCrateKeyBytes = rootModuleEntry.key().crate().encode();
  struct DynamicModule final {
    size_t index;
    zc::Array<uint8_t> keyBytes;
    bool dynamic;
    bool matched = false;
  };
  zc::Vector<DynamicModule> dynamicModules;
  for (size_t index = 0; index < mirModules.size(); ++index) {
    auto entry = identityAuthority.module(mirModules[index].module());
    if (entry == zc::none) {
      return NativeObjectResult(zc::str("A checked module has no verified identity entry."));
    }
    bool dynamic = false;
    for (const auto& global : mirModules[index].builtMir().globals()) {
      if (global.mutability == type::semantic::Mutability::Mutable && global.runtimeInitialized &&
          global.constantValue == zc::none) {
        dynamic = true;
        break;
      }
    }
    dynamicModules.add(DynamicModule{index, ZC_ASSERT_NONNULL(entry).key().encode(), dynamic});
  }
  zc::Vector<lir::ModuleInitializationTarget> rootCoordinatorTargets;
  bool anyDynamic = false;
  for (const auto& module : dynamicModules) {
    if (module.dynamic) anyDynamic = true;
  }
  if (anyDynamic) {
    const auto plans = session->getInitializationPlans();
    const identity::InitializationPlan* rootPlan = nullptr;
    for (const auto& plan : plans) {
      if (plan.crate().encode().asPtr() == rootCrateKeyBytes.asPtr()) {
        rootPlan = &plan;
        break;
      }
    }
    if (rootPlan == nullptr) {
      return NativeObjectResult(
          zc::str("A crate with dynamic module initialization has no verified plan."));
    }
    for (const auto& moduleKey : rootPlan->moduleOrder()) {
      const auto encoded = moduleKey.encode();
      bool found = false;
      bool dynamic = false;
      size_t moduleIndex = mirModules.size();
      for (const auto& module : dynamicModules) {
        if (module.keyBytes.asPtr() == encoded.asPtr()) {
          found = true;
          dynamic = module.dynamic;
          moduleIndex = module.index;
          break;
        }
      }
      if (!found || !dynamic) continue;
      for (auto& module : dynamicModules) {
        if (module.index == moduleIndex) {
          if (module.matched) {
            return NativeObjectResult(
                zc::str("Dynamic module appears twice in the verified initialization plan."));
          }
          module.matched = true;
          break;
        }
      }
      auto symbol = lir::moduleInitializerSymbol(moduleKey);
      if (symbol == zc::none) {
        return NativeObjectResult(zc::str("Dynamic module has no valid initializer symbol."));
      }
      lir::ModuleInitializationTarget target;
      target.symbol = zc::mv(ZC_ASSERT_NONNULL(symbol));
      target.currentModule = encoded.asPtr() == rootModuleKeyBytes.asPtr();
      rootCoordinatorTargets.add(zc::mv(target));
    }
    for (const auto& module : dynamicModules) {
      if (module.dynamic && !module.matched) {
        return NativeObjectResult(
            zc::str("A dynamic module is absent from the verified initialization plan."));
      }
    }
  }
  const bool traceEnabled = [] {
    const char* path = getenv("ZOM_TEST_INIT_TRACE");
    return path != nullptr && path[0] != '\0';
  }();
  const char* faultModuleEnv = getenv("ZOM_TEST_INIT_FAULT_MODULE");
  const bool faultRequested = faultModuleEnv != nullptr && faultModuleEnv[0] != '\0';
  uint32_t faultActionOrdinal = 0;
  if (faultRequested &&
      !parseTestFaultAction(getenv("ZOM_TEST_INIT_FAULT_ACTION"), faultActionOrdinal)) {
    return NativeObjectResult(
        zc::str("The initialization panic fault action must be an unsigned 32-bit integer."));
  }
  if (faultRequested) {
    bool matchedDynamicModule = false;
    const zc::StringPtr selector(faultModuleEnv);
    for (const auto& module : dynamicModules) {
      auto entry = identityAuthority.module(mirModules[module.index].module());
      if (entry == zc::none) continue;
      if (!moduleSelectorMatches(ZC_ASSERT_NONNULL(entry).key(), selector)) continue;
      if (!module.dynamic) {
        return NativeObjectResult(
            zc::str("The initialization panic fault module has no dynamic actions."));
      }
      matchedDynamicModule = true;
    }
    if (!matchedDynamicModule) {
      return NativeObjectResult(
          zc::str("The initialization panic fault module selector matched no dynamic module."));
    }
  }
  if (traceEnabled) {
    if (!appendTestInitTraceLine("{\"event\":\"gate:import:pass\"}") ||
        !appendTestInitTraceLine("{\"event\":\"gate:init:pass\"}") ||
        !appendTestInitTraceLine("{\"event\":\"plan:verified\"}")) {
      return NativeObjectResult(zc::str("Failed to append the live initialization trace."));
    }
  }
  const auto executableModules = session->getVerifiedExecutableMirModules();
  const auto monoSets = session->getVerifiedMonoInstanceSets();
  const auto signatureFactSets = session->getVerifiedSignatureFacts();
  const auto importedViews = session->getImportedSignatureViews();
  const auto evidenceLeases = session->getCheckedEvidenceLeases();
  const auto standardMarkers = session->getStandardMarkerAuthority();
  const auto frozenCoherence = session->getFrozenCoherenceView();
  const auto parsedModules = session->materializeParsedModules();
  const auto level =
      static_cast<backend::llvm::OptLevel>(session->getCompilerOptions().optimization.level);
  const bool emitLlvmIr = session->getCompilerOptions().emission.outputType ==
                          basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr;

  zc::Vector<NativeModuleObject> nativeModules;
  zc::Vector<zc::String> requiredRuntimeSymbols;
  bool rootHasModuleInitializer = false;
  bool rootCoordinatorEmitted = false;
  bool rootBlockedInvalidEntry = false;
  zc::String rootInvalidEntryName = zc::str("");
  for (auto& orderedModule : ordered) {
    const auto& mirModule = mirModules[orderedModule.index];
    const auto requester = mirModule.module();

    zc::Vector<lir::InstanceBody> instances;
    for (const auto& monoSet : monoSets) {
      if (monoSet.module() != requester) continue;
      for (const auto& instance : monoSet.instances()) {
        instances.add(
            lir::InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
      }
    }

    zc::Vector<lir::NativeDropAction> drops;
    for (size_t index = 0; index < executableModules.size(); ++index) {
      if (executableModules[index].module() != requester) continue;
      auto moduleDrops = nativeDropActions(executableModules.slice(index, index + 1));
      if (moduleDrops == zc::none) {
        return NativeObjectResult(zc::str("A verified drop has no executable native action."));
      }
      for (auto& drop : ZC_ASSERT_NONNULL(moduleDrops)) { drops.add(zc::mv(drop)); }
    }

    bool hasPanicSite = false;
    for (const auto& function : mirModule.builtMir().functions()) {
      for (const auto& block : function.blocks) {
        if (block.terminator.kind() == mir::MirTerminatorKind::Unreachable &&
            block.terminator.unreachableValue().kind ==
                mir::MirUnreachableKind::ForcedUnwrapPanic) {
          hasPanicSite = true;
        }
      }
    }
    lir::PanicSource panicSource;
    zc::Maybe<zc::String> panicFileName;
    zc::ArrayPtr<const char> panicSourceText;
    if (hasPanicSite) {
      const auto& files = mirModule.builtMir().sourceFiles();
      if (parsedModules != zc::none) {
        ZC_IF_SOME(sourceKey, files.find(ir::SourceFileId::ModuleSource)) {
          for (const auto& record : ZC_ASSERT_NONNULL(parsedModules)) {
            if (!(record.parsedModule().source() == sourceKey)) continue;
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
      panicSource.name = ZC_ASSERT_NONNULL(panicFileName);
      panicSource.text = panicSourceText;
    }

    lir::LoweringAuthority loweringAuthority;
    loweringAuthority.requester = requester;
    loweringAuthority.targetLayoutIdentity =
        ZC_ASSERT_NONNULL(verifiedTarget).targetSpecId().bytes();
    zc::Maybe<SessionMarkerProvider> markerProvider;
    const checker::signature::VerifiedSignatureFacts* selectedFacts = nullptr;
    for (const auto& facts : signatureFactSets) {
      if (facts.module() != requester) continue;
      selectedFacts = &facts;
      break;
    }
    for (const auto& lease : evidenceLeases) {
      if (lease.module() != requester) continue;
      loweringAuthority.checkedFactsRevision = lease.revision().digest().bytes();
      break;
    }
    if (selectedFacts != nullptr) {
      loweringAuthority.signatureFactsRevision = selectedFacts->revision().digest().bytes();
      loweringAuthority.markerPolicyRevision =
          selectedFacts->markerPolicyRegistryRevision().digest().bytes();
    }
    if (frozenCoherence != zc::none) {
      loweringAuthority.coherenceRevision =
          ZC_ASSERT_NONNULL(frozenCoherence).revision().digest().bytes();
    }
    if (identityView != zc::none && standardMarkers != zc::none && frozenCoherence != zc::none &&
        loweringAuthority.signatureFactsRevision.size() != 0 &&
        loweringAuthority.markerPolicyRevision.size() != 0 &&
        loweringAuthority.coherenceRevision.size() != 0 &&
        loweringAuthority.checkedFactsRevision.size() != 0) {
      markerProvider =
          SessionMarkerProvider(*session, requester, ZC_ASSERT_NONNULL(standardMarkers),
                                identityAuthority, ZC_ASSERT_NONNULL(semanticTypes));
      loweringAuthority.markers = &ZC_ASSERT_NONNULL(markerProvider);
    }

    zc::ArrayPtr<const checker::signature::VerifiedSignatureFacts> localSignatures;
    for (size_t index = 0; index < signatureFactSets.size(); ++index) {
      if (signatureFactSets[index].module() != requester) continue;
      localSignatures = signatureFactSets.slice(index, index + 1);
      break;
    }
    zc::ArrayPtr<const checker::cross_module::ImportedSignatureView> moduleImports;
    for (size_t index = 0; index < importedViews.size(); ++index) {
      if (importedViews[index].requester() != requester) continue;
      moduleImports = importedViews.slice(index, index + 1);
      break;
    }
    lir::LoweringMetadata loweringMetadata{localSignatures, identityView,  frozenCoherence,
                                           moduleImports,   drops.asPtr(), panicSource};
    loweringMetadata.authority = loweringAuthority;
    loweringMetadata.synthesizeProcessEntry = orderedModule.isRoot;
    if (orderedModule.isRoot) {
      loweringMetadata.moduleInitializationOrder = rootCoordinatorTargets.asPtr();
    }
    loweringMetadata.emitInitializationTrace = traceEnabled;
    if (faultRequested) {
      auto entry = identityAuthority.module(requester);
      if (entry != zc::none &&
          moduleSelectorMatches(ZC_ASSERT_NONNULL(entry).key(), zc::StringPtr(faultModuleEnv))) {
        loweringMetadata.injectInitializationPanic = true;
        loweringMetadata.initializationPanicSourceOrdinal = faultActionOrdinal;
      }
    }

    auto lowered = lir::MirToLirLowering::lowerModule(
        mirModule.builtMir().functions(), ZC_ASSERT_NONNULL(semanticTypes),
        ZC_ASSERT_NONNULL(verifiedTarget).targetSpec(), instances.asPtr(), loweringMetadata,
        mirModule.builtMir().globals());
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
    if (!orderedModule.isRoot && hasModuleInitializer) {
      return NativeObjectResult(
          zc::str("A dependency module object unexpectedly contains zom.module_init."));
    }
    if (orderedModule.isRoot) {
      rootHasModuleInitializer = hasModuleInitializer;
      const auto& initializationInfo = lirModule.moduleInitialization();
      rootCoordinatorEmitted = initializationInfo.emitsCoordinator;
      rootBlockedInvalidEntry = initializationInfo.blockedInvalidEntry;
      if (initializationInfo.blockedInvalidEntry) {
        rootInvalidEntryName = zc::str(initializationInfo.invalidEntryName.asPtr());
      }
    }

    backend::llvm::LlvmTranslator translator;
    auto structural = lir::LirStructuralVerifier::verify(lirModule);
    if (const char* forced = getenv("ZOM_FORCE_LIR_VERIFICATION_FAULT")) {
      if (forced[0] != '\0') {
        structural = lir::LirVerificationFinding{lir::LirVerificationFaultKind::DanglingBlockTarget,
                                                 1, 1, 0};
      }
    }
    if (const char* forcedInstance = getenv("ZOM_FORCE_LIR_VERIFICATION_INSTANCE_FAULT")) {
      if (forcedInstance[0] != '\0' && structural == zc::none) {
        for (uint32_t index = 0; index < lirModule.functions().size(); ++index) {
          const auto& function = lirModule.functions()[index];
          if (function.instance() == zc::none) continue;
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
    auto result = translator.translate(lirModule, ZC_ASSERT_NONNULL(verifiedTarget), level);
    if (!result.verified()) {
      return NativeObjectResult(zc::str("LLVM translation failed: ", result.diagnostic()));
    }
    for (const auto& symbol : result.requiredRuntimeSymbols()) {
      bool present = false;
      for (const auto& existing : requiredRuntimeSymbols) {
        if (existing.asPtr() == symbol.asPtr()) {
          present = true;
          break;
        }
      }
      if (!present) requiredRuntimeSymbols.add(zc::str(symbol.asPtr()));
    }
    if (emitLlvmIr) {
      auto textualIr = zc::heapString(result.textualIr());
      const auto bytes = textualIr.asBytes();
      auto ownedIr = zc::heapArray<uint8_t>(bytes.size());
      for (size_t index = 0; index < bytes.size(); ++index) ownedIr[index] = bytes[index];
      nativeModules.add(
          NativeModuleObject{zc::mv(orderedModule.name), zc::mv(ownedIr), orderedModule.isRoot});
    } else {
      const auto object = result.objectCode();
      auto owned = zc::heapArray<uint8_t>(object.size());
      for (size_t index = 0; index < object.size(); ++index) owned[index] = object[index];
      nativeModules.add(
          NativeModuleObject{zc::mv(orderedModule.name), zc::mv(owned), orderedModule.isRoot});
    }
  }
  if (traceEnabled) {
    if (rootBlockedInvalidEntry) {
      const auto name =
          rootInvalidEntryName.size() != 0 ? rootInvalidEntryName.asPtr() : "entry"_zc;
      auto line = zc::str("{\"event\":\"entry:invalid:blocked\",\"entry\":\"", name,
                          "\",\"fallbackBlocked\":true,\"coordinatorEmitted\":false}");
      if (!appendTestInitTraceLine(line.cStr())) {
        return NativeObjectResult(zc::str("Failed to append the live initialization trace."));
      }
    } else if (rootCoordinatorEmitted) {
      if (!appendTestInitTraceLine(
              "{\"event\":\"coordinator:emit\",\"coordinator\":\"zom.module_init\"}")) {
        return NativeObjectResult(zc::str("Failed to append the live initialization trace."));
      }
    } else if (!rootHasModuleInitializer) {
      if (!appendTestInitTraceLine("{\"event\":\"object:no-coordinator\",\"dynamicActions\":0,"
                                   "\"coordinatorEmitted\":false}")) {
        return NativeObjectResult(zc::str("Failed to append the live initialization trace."));
      }
    }
  }
  return NativeObjectResult(NativeObject{zc::mv(nativeModules), rootHasModuleInitializer,
                                         zc::mv(requiredRuntimeSymbols)});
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
  auto native = zc::mv(result).get<NativeObject>();
  const auto& options = session->getCompilerOptions();
  const bool emitLlvmIr =
      options.emission.outputType == basic::CompilerOptions::EmissionOptions::OutputType::LlvmIr;
  if (emitLlvmIr && options.emission.outputPath == zc::none) {
    if (native.modules.size() != 1) {
      return zc::str("Multi-module LLVM IR emission requires an output directory (-o <dir>).");
    }
    zc::FdOutputStream output(STDOUT_FILENO);
    output.write(native.modules[0].bytes.asPtr());
    return true;
  }
  if (options.emission.outputPath == zc::none) {
    return zc::str("Binary emission requires an output path (-o <file>).");
  }
  ZC_IF_SOME(path, options.emission.outputPath) {
    if (native.modules.size() == 1) {
      if (!writeObjectFile(path, native.modules[0].bytes.asPtr())) {
        if (emitLlvmIr) { return zc::str("Failed to write the LLVM IR to ", path, "."); }
        return zc::str("Failed to write the object file to ", path, ".");
      }
      return true;
    }
    bool directoryTarget = path.size() != 0 && path[path.size() - 1] == '/';
    if (!directoryTarget) {
      auto filesystem = zc::newDiskFilesystem();
      auto exception = zc::runCatchingExceptions([&]() {
        const bool absolute = path.size() != 0 && path[0] == '/';
        const zc::Directory& base = absolute ? filesystem->getRoot() : filesystem->getCurrent();
        const zc::StringPtr pathText = absolute ? path.slice(1) : path;
        directoryTarget = base.tryOpenSubdir(zc::Path::parse(pathText)) != zc::none;
      });
      if (exception != zc::none) directoryTarget = false;
    }
    if (!directoryTarget) {
      return zc::str("Multi-module emission requires an output directory (-o <dir>).");
    }
    const bool slashTerminated = path.size() != 0 && path[path.size() - 1] == '/';
    zc::String directoryPrefix = slashTerminated ? zc::str(path) : zc::str(path, "/");
    for (const auto& module : native.modules) {
      const auto outputPath =
          zc::str(directoryPrefix, module.name, emitLlvmIr ? ".ll"_zc : ".o"_zc);
      if (!writeObjectFile(outputPath.asPtr(), module.bytes.asPtr())) {
        if (emitLlvmIr) { return zc::str("Failed to write the LLVM IR to ", outputPath, "."); }
        return zc::str("Failed to write the object file to ", outputPath, ".");
      }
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

#if defined(__APPLE__)
zc::String CompilerMain::commonDirectory(zc::StringPtr first, zc::StringPtr second) {
  size_t slash = 0;
  for (size_t index = 0; index < first.size() && index < second.size(); ++index) {
    if (first[index] != second[index]) break;
    if (first[index] == '/') slash = index;
  }
  if (slash == 0) { return zc::str("/"); }
  return zc::heapString(first.slice(0, slash));
}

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
  zc::Vector<artifact::HostedModuleObject> moduleObjects;
  for (const auto& module : native.modules) {
    moduleObjects.add(
        artifact::HostedModuleObject{zc::heapString(module.name.asPtr()), module.bytes.asPtr()});
  }
  auto request = artifact::makeHostedExecutableLinkRequest(
      zc::mv(ZC_ASSERT_NONNULL(closure)), target, runRoot, entryBytes.asPtr(),
      moduleObjects.asPtr(), archiveBytes.asPtr(), native.requiredRuntimeSymbols.asPtr(),
      *runDirectory);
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
