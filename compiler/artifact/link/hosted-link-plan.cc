// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#include "compiler/artifact/link/hosted-link-plan.h"

#include "compiler/artifact/target/host-execution-profile.h"
#include "compiler/basic/crypto/sha256.h"
#include "zc/core/debug.h"
#include "zc/core/exception.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::artifact {
namespace {

int compareRuntimeSymbolNames(zc::StringPtr left, zc::StringPtr right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    const auto leftByte = static_cast<uint8_t>(left[index]);
    const auto rightByte = static_cast<uint8_t>(right[index]);
    if (leftByte != rightByte) return leftByte < rightByte ? -1 : 1;
  }
  if (left.size() == right.size()) return 0;
  return left.size() < right.size() ? -1 : 1;
}

bool validModuleObjectName(zc::StringPtr name) {
  if (name.size() == 0 || name == "."_zc || name == ".."_zc) return false;
  for (const char character : name) {
    const auto byte = static_cast<uint8_t>(character);
    const bool letter = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
    const bool digit = byte >= '0' && byte <= '9';
    if (!letter && !digit && character != '_' && character != '-' && character != '.') return false;
  }
  return true;
}

bool stageArtifact(const zc::Directory& directory, zc::StringPtr outputRoot, zc::StringPtr name,
                   zc::ArrayPtr<const uint8_t> bytes, zc::Vector<LinkInputRecord>& records) {
  if (bytes.size() == 0) return false;
  auto digest = identity::sha256(bytes);
  if (digest == zc::none) return false;
  auto record = LinkInputRecord::make(zc::str(outputRoot, "/", name), LinkInputRole::ObjectArtifact,
                                      ZC_ASSERT_NONNULL(digest), bytes.size());
  if (record == zc::none) return false;
  directory.openFile(zc::Path(name), zc::WriteMode::CREATE | zc::WriteMode::PRIVATE)
      ->writeAll(bytes);
  records.add(zc::mv(ZC_ASSERT_NONNULL(record)));
  return true;
}

}  // namespace

zc::Maybe<ExecutableLinkRequest> makeHostedExecutableLinkRequest(
    ToolchainClosureRecord&& closure, const target::CanonicalTargetSpec& target,
    zc::StringPtr outputRoot, zc::ArrayPtr<const uint8_t> entryObject,
    zc::ArrayPtr<const HostedModuleObject> moduleObjects,
    zc::ArrayPtr<const uint8_t> runtimeArchive,
    zc::ArrayPtr<const zc::String> requiredRuntimeSymbols, const zc::Directory& outputDirectory) {
  if (moduleObjects.size() == 0) return zc::none;
  for (size_t index = 0; index < moduleObjects.size(); ++index) {
    if (!validModuleObjectName(moduleObjects[index].name)) return zc::none;
    if (moduleObjects[index].bytes.size() == 0) return zc::none;
    for (size_t previous = 0; previous < index; ++previous) {
      if (moduleObjects[previous].name.asPtr() == moduleObjects[index].name.asPtr()) {
        return zc::none;
      }
    }
  }
  const auto profile = artifactExecutionProfileFromTargetSpec(target);
  if (profile == zc::none) return zc::none;
  const auto& intended = ZC_ASSERT_NONNULL(profile);
  const auto machine = intended.cpuArchitecture() == "aarch64"_zc ? ExecutableMachine::AArch64
                                                                  : ExecutableMachine::X86_64;
  const bool macho = target.objectFormat() == target::ObjectFormat::MachO;
  zc::Vector<zc::String> runtimeSymbols;
  bool includesRuntimeExit = false;
  for (const auto& symbol : requiredRuntimeSymbols) {
    if (symbol.asPtr() == "__zom_runtime_exit"_zc) includesRuntimeExit = true;
    runtimeSymbols.add(zc::str(macho ? "_" : "", symbol.asPtr()));
  }
  if (!includesRuntimeExit) {
    runtimeSymbols.add(zc::str(macho ? "___zom_runtime_exit" : "__zom_runtime_exit"));
  }
  for (size_t index = 1; index < runtimeSymbols.size(); ++index) {
    size_t position = index;
    while (position > 0 &&
           compareRuntimeSymbolNames(runtimeSymbols[position - 1], runtimeSymbols[position]) > 0) {
      zc::String previous = zc::mv(runtimeSymbols[position - 1]);
      runtimeSymbols[position - 1] = zc::mv(runtimeSymbols[position]);
      runtimeSymbols[position] = zc::mv(previous);
      --position;
    }
  }
  zc::String requiredInterpreter;
  if (!macho) {
    if (closure.dynamicLinker().size() != 1) return zc::none;
    requiredInterpreter = zc::heapString(closure.dynamicLinker()[0].path());
  }
  auto inspection = ExecutableInspectionProfile::make(
      target.objectFormat(), machine, intended.pointerWidthBits(), runtimeSymbols.releaseAsArray(),
      zc::str(macho ? "___zom_" : "__zom_"), zc::mv(requiredInterpreter));
  if (inspection == zc::none) return zc::none;

  zc::Vector<LinkInputRecord> records;
  bool staged = false;
  auto exception = zc::runCatchingExceptions([&]() {
    staged = stageArtifact(outputDirectory, outputRoot, "entry.o"_zc, entryObject, records);
    if (staged) {
      for (size_t index = 0; index < moduleObjects.size() && staged; ++index) {
        const auto& module = moduleObjects[index];
        if (moduleObjects.size() == 1) {
          staged = stageArtifact(outputDirectory, outputRoot, "module.o"_zc, module.bytes, records);
        } else {
          auto stagedName = zc::str("module.", module.name, ".o");
          staged =
              stageArtifact(outputDirectory, outputRoot, stagedName.asPtr(), module.bytes, records);
        }
      }
    }
    if (staged) {
      staged = stageArtifact(outputDirectory, outputRoot, "runtime.a"_zc, runtimeArchive, records);
    }
  });
  if (exception != zc::none || !staged) return zc::none;
  const auto entrySymbol = macho ? "main"_zc : "_start"_zc;
  return ExecutableLinkRequest{zc::mv(closure),
                               zc::mv(ZC_ASSERT_NONNULL(inspection)),
                               zc::heapArray(entrySymbol.asBytes()),
                               records.releaseAsArray(),
                               zc::Array<LinkInputRecord>(),
                               zc::str(outputRoot),
                               zc::str(outputRoot, "/program")};
}

}  // namespace zomlang::compiler::artifact
