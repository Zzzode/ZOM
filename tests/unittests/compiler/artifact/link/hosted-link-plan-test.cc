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
// See the License for the specific language governing permissions and
// limitations under the License.

// Phase G1: exercise the non-LLVM hosted link-plan builder. The builder stages
// the hosted entry object, module object, and runtime archive, projects the
// required runtime symbols to ELF or Mach-O spelling, ensures the runtime exit
// symbol is required, and sorts the symbol set deterministically.

#include "compiler/artifact/link/hosted-link-plan.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <cstdlib>

#include "compiler/artifact/link/link-plan-codec.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/target/target-registry.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::artifact {
namespace {

identity::Sha256Digest digestOf(zc::StringPtr seed) {
  auto digest = identity::sha256(seed.asBytes());
  ZC_REQUIRE(digest != zc::none);
  return ZC_REQUIRE_NONNULL(digest);
}

identity::Sha256Digest digestOfBytes(zc::ArrayPtr<const uint8_t> bytes) {
  auto digest = identity::sha256(bytes);
  ZC_REQUIRE(digest != zc::none);
  return ZC_REQUIRE_NONNULL(digest);
}

zc::Array<uint8_t> bytesOf(zc::StringPtr text) {
  auto bytes = zc::heapArray<uint8_t>(text.size());
  for (size_t index = 0; index < text.size(); ++index) {
    bytes[index] = static_cast<uint8_t>(text[index]);
  }
  return bytes;
}

bool sameBytes(zc::ArrayPtr<const zc::byte> left, zc::ArrayPtr<const uint8_t> right) {
  if (left.size() != right.size()) { return false; }
  for (size_t index = 0; index < left.size(); ++index) {
    if (static_cast<uint8_t>(left[index]) != right[index]) { return false; }
  }
  return true;
}

LinkInputRecord inputRecord(zc::StringPtr path, LinkInputRole role, zc::StringPtr digestSeed,
                            uint64_t byteCount) {
  auto record = LinkInputRecord::make(path, role, digestOf(digestSeed), byteCount);
  ZC_REQUIRE(record != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(record));
}

zc::Array<LinkInputRecord> oneInput(LinkInputRecord&& record) {
  auto builder = zc::heapArrayBuilder<LinkInputRecord>(1);
  builder.add(zc::mv(record));
  return builder.finish();
}

zc::Array<LinkInputRecord> noInputs() { return zc::Array<LinkInputRecord>(); }

ToolchainClosureRecord elfClosure() {
  const uint8_t targetIdentity[] = {0x74, 0x67, 0x74};  // "tgt"
  auto dynamicLinker =
      oneInput(inputRecord("/sysroot/lib/ld.so", LinkInputRole::DynamicLinker, "ld", 4096));
  auto closure = ToolchainClosureRecord::make(zc::arrayPtr(targetIdentity, 3), "/sysroot"_zc,
                                              LinkerDriverKind::ElfDriver, "/sysroot/bin/cc"_zc,
                                              digestOf("cc"), 4096, noInputs(), noInputs(),
                                              noInputs(), zc::mv(dynamicLinker));
  ZC_REQUIRE(closure != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(closure));
}

ToolchainClosureRecord machoClosure() {
  const uint8_t targetIdentity[] = {0x74, 0x67, 0x74};  // "tgt"
  auto closure = ToolchainClosureRecord::make(
      zc::arrayPtr(targetIdentity, 3), "/sysroot"_zc, LinkerDriverKind::MachODriver,
      "/sysroot/bin/ld"_zc, digestOf("ld"), 4096, noInputs(), noInputs(), noInputs(), noInputs());
  ZC_REQUIRE(closure != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(closure));
}

target::CanonicalTargetSpec targetSpec(zc::StringPtr triple, target::ObjectFormat format) {
  auto spec =
      target::CanonicalTargetSpec::from(triple, "e-m:e-p64:64"_zc, "generic"_zc, {}, "zom"_zc,
                                        target::BackendPanicStrategy::Abort, format);
  ZC_REQUIRE(spec != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(spec));
}

struct TempOutputDirectory final {
  zc::Own<zc::Filesystem> filesystem = zc::newDiskFilesystem();
  zc::String path;
  zc::Own<const zc::Directory> directory;

  TempOutputDirectory() {
    char scratch[] = "/tmp/zom-hosted-link-plan-XXXXXX";
    ZC_REQUIRE(mkdtemp(scratch) != nullptr);
    path = zc::heapString(scratch);
    directory =
        filesystem->getRoot().openSubdir(zc::Path::parse(path.slice(1)), zc::WriteMode::MODIFY);
  }

  ~TempOutputDirectory() {
    auto exception = zc::runCatchingExceptions(
        [&]() { (void)filesystem->getRoot().tryRemove(zc::Path::parse(path.slice(1))); });
    (void)exception;
  }

  ZC_DISALLOW_COPY_AND_MOVE(TempOutputDirectory);
};

zc::Array<HostedModuleObject> singleModuleObject(zc::ArrayPtr<const uint8_t> bytes) {
  auto builder = zc::heapArrayBuilder<HostedModuleObject>(1);
  builder.add(HostedModuleObject{zc::str("module"), bytes});
  return builder.finish();
}

zc::Array<HostedModuleObject> emptyModuleObjects() {
  return singleModuleObject(zc::ArrayPtr<const uint8_t>());
}

}  // namespace

ZC_TEST("Hosted link plan stages ELF x86_64 assets and sorts runtime symbols") {
  TempOutputDirectory output;
  auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf);
  auto entryBytes = bytesOf("entry-object"_zc);
  auto moduleBytes = bytesOf("module-object"_zc);
  auto archiveBytes = bytesOf("runtime-archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_task_join"));
  required.add(zc::str("__zom_task"));
  required.add(zc::str("__zom_heap_realloc"));
  required.add(zc::str("__zom_heap_alloc"));

  auto request =
      makeHostedExecutableLinkRequest(elfClosure(), target, output.path, entryBytes.asPtr(),
                                      singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                      archiveBytes.asPtr(), required.asPtr(), *output.directory);
  ZC_REQUIRE(request != zc::none);
  auto value = zc::mv(ZC_REQUIRE_NONNULL(request));
  ZC_EXPECT(value.outputRoot == output.path);
  ZC_EXPECT(value.outputPath == zc::str(output.path, "/program"));
  ZC_EXPECT(value.entrySymbol.asPtr() == "_start"_zc.asBytes());

  const auto& profile = value.inspectionProfile;
  ZC_EXPECT(profile.objectFormat() == target::ObjectFormat::Elf);
  ZC_EXPECT(profile.machine() == ExecutableMachine::X86_64);
  ZC_EXPECT(profile.pointerWidthBits() == 64);
  ZC_EXPECT(profile.runtimeReferenceDomain() == "__zom_"_zc);
  ZC_EXPECT(profile.requiredInterpreterPath() == "/sysroot/lib/ld.so"_zc);
  const auto symbols = profile.requiredRuntimeSymbols();
  ZC_REQUIRE(symbols.size() == 5);
  ZC_EXPECT(symbols[0] == "__zom_heap_alloc"_zc);
  ZC_EXPECT(symbols[1] == "__zom_heap_realloc"_zc);
  ZC_EXPECT(symbols[2] == "__zom_runtime_exit"_zc);
  ZC_EXPECT(symbols[3] == "__zom_task"_zc);
  ZC_EXPECT(symbols[4] == "__zom_task_join"_zc);

  ZC_EXPECT(value.closure.sysroot() == "/sysroot"_zc);
  ZC_EXPECT(value.closure.linkerPath() == "/sysroot/bin/cc"_zc);
  ZC_REQUIRE(value.closure.dynamicLinker().size() == 1);
  ZC_EXPECT(value.closure.dynamicLinker()[0].path() == "/sysroot/lib/ld.so"_zc);
  ZC_EXPECT(value.runtimeRecords.size() == 0);

  const auto records = value.objectRecords.asPtr();
  ZC_REQUIRE(records.size() == 3);
  ZC_EXPECT(records[0].path() == zc::str(output.path, "/entry.o"));
  ZC_EXPECT(records[1].path() == zc::str(output.path, "/module.o"));
  ZC_EXPECT(records[2].path() == zc::str(output.path, "/runtime.a"));
  for (const auto& record : records) { ZC_EXPECT(record.role() == LinkInputRole::ObjectArtifact); }
  ZC_EXPECT(records[0].byteCount() == entryBytes.size());
  ZC_EXPECT(records[1].byteCount() == moduleBytes.size());
  ZC_EXPECT(records[2].byteCount() == archiveBytes.size());
  ZC_EXPECT(records[0].digest() == digestOfBytes(entryBytes.asPtr()));
  ZC_EXPECT(records[1].digest() == digestOfBytes(moduleBytes.asPtr()));
  ZC_EXPECT(records[2].digest() == digestOfBytes(archiveBytes.asPtr()));

  auto stagedEntry = output.directory->openFile(zc::Path("entry.o"_zc))->readAllBytes();
  auto stagedModule = output.directory->openFile(zc::Path("module.o"_zc))->readAllBytes();
  auto stagedArchive = output.directory->openFile(zc::Path("runtime.a"_zc))->readAllBytes();
  ZC_EXPECT(sameBytes(stagedEntry.asPtr(), entryBytes.asPtr()));
  ZC_EXPECT(sameBytes(stagedModule.asPtr(), moduleBytes.asPtr()));
  ZC_EXPECT(sameBytes(stagedArchive.asPtr(), archiveBytes.asPtr()));

  auto plan = LinkPlanVerifier::verify(zc::mv(value));
  ZC_EXPECT(plan.isVerified());
}

ZC_TEST("Hosted link plan projects Mach-O aarch64 symbols and keeps runtime exit") {
  TempOutputDirectory output;
  auto target = targetSpec("aarch64-apple-darwin"_zc, target::ObjectFormat::MachO);
  auto entryBytes = bytesOf("entry"_zc);
  auto moduleBytes = bytesOf("module"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_task"));
  required.add(zc::str("__zom_runtime_exit"));
  required.add(zc::str("__zom_heap_alloc"));

  auto request =
      makeHostedExecutableLinkRequest(machoClosure(), target, output.path, entryBytes.asPtr(),
                                      singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                      archiveBytes.asPtr(), required.asPtr(), *output.directory);
  ZC_REQUIRE(request != zc::none);
  auto value = zc::mv(ZC_REQUIRE_NONNULL(request));
  ZC_EXPECT(value.entrySymbol.asPtr() == "main"_zc.asBytes());
  ZC_EXPECT(value.outputPath == zc::str(output.path, "/program"));

  const auto& profile = value.inspectionProfile;
  ZC_EXPECT(profile.objectFormat() == target::ObjectFormat::MachO);
  ZC_EXPECT(profile.machine() == ExecutableMachine::AArch64);
  ZC_EXPECT(profile.pointerWidthBits() == 64);
  ZC_EXPECT(profile.runtimeReferenceDomain() == "___zom_"_zc);
  ZC_EXPECT(profile.requiredInterpreterPath().size() == 0);
  const auto symbols = profile.requiredRuntimeSymbols();
  ZC_REQUIRE(symbols.size() == 3);
  ZC_EXPECT(symbols[0] == "___zom_heap_alloc"_zc);
  ZC_EXPECT(symbols[1] == "___zom_runtime_exit"_zc);
  ZC_EXPECT(symbols[2] == "___zom_task"_zc);

  ZC_EXPECT(value.closure.linkerKind() == LinkerDriverKind::MachODriver);
  ZC_EXPECT(value.closure.dynamicLinker().size() == 0);
  ZC_EXPECT(value.objectRecords.size() == 3);
  ZC_EXPECT(value.runtimeRecords.size() == 0);

  auto plan = LinkPlanVerifier::verify(zc::mv(value));
  ZC_EXPECT(plan.isVerified());
}

ZC_TEST("Hosted link plan adds Mach-O runtime exit for x86_64") {
  TempOutputDirectory output;
  auto target = targetSpec("x86_64-apple-darwin"_zc, target::ObjectFormat::MachO);
  auto entryBytes = bytesOf("entry"_zc);
  auto moduleBytes = bytesOf("module"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_task"));

  auto request =
      makeHostedExecutableLinkRequest(machoClosure(), target, output.path, entryBytes.asPtr(),
                                      singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                      archiveBytes.asPtr(), required.asPtr(), *output.directory);
  ZC_REQUIRE(request != zc::none);
  auto value = zc::mv(ZC_REQUIRE_NONNULL(request));
  ZC_EXPECT(value.entrySymbol.asPtr() == "main"_zc.asBytes());
  const auto& profile = value.inspectionProfile;
  ZC_EXPECT(profile.machine() == ExecutableMachine::X86_64);
  const auto symbols = profile.requiredRuntimeSymbols();
  ZC_REQUIRE(symbols.size() == 2);
  ZC_EXPECT(symbols[0] == "___zom_runtime_exit"_zc);
  ZC_EXPECT(symbols[1] == "___zom_task"_zc);
}

ZC_TEST("Hosted link plan rejects unavailable target execution profiles") {
  auto entryBytes = bytesOf("entry"_zc);
  auto moduleBytes = bytesOf("module"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_heap_alloc"));
  const zc::StringPtr triples[] = {"x86_64"_zc, "x86_64--linux-gnu"_zc,
                                   "riscv64-unknown-linux-gnu"_zc, "x86_64-unknown-freebsd-gnu"_zc};
  for (const auto triple : triples) {
    TempOutputDirectory output;
    auto target = targetSpec(triple, target::ObjectFormat::Elf);
    auto request =
        makeHostedExecutableLinkRequest(elfClosure(), target, output.path, entryBytes.asPtr(),
                                        singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
}

ZC_TEST("Hosted link plan rejects incompatible closure, format, and duplicate symbols") {
  auto entryBytes = bytesOf("entry"_zc);
  auto moduleBytes = bytesOf("module"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> oneSymbol;
  oneSymbol.add(zc::str("__zom_heap_alloc"));
  {
    TempOutputDirectory output;
    auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf);
    auto request =
        makeHostedExecutableLinkRequest(machoClosure(), target, output.path, entryBytes.asPtr(),
                                        singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                        archiveBytes.asPtr(), oneSymbol.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Coff);
    auto request =
        makeHostedExecutableLinkRequest(elfClosure(), target, output.path, entryBytes.asPtr(),
                                        singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                        archiveBytes.asPtr(), oneSymbol.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf);
    zc::Vector<zc::String> duplicates;
    duplicates.add(zc::str("__zom_heap_alloc"));
    duplicates.add(zc::str("__zom_heap_alloc"));
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, entryBytes.asPtr(),
        singleModuleObject(moduleBytes.asPtr()).asPtr(), archiveBytes.asPtr(), duplicates.asPtr(),
        *output.directory);
    ZC_EXPECT(request == zc::none);
  }
}

ZC_TEST("Hosted link plan rejects empty and invalid staging inputs") {
  auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf);
  auto entryBytes = bytesOf("entry"_zc);
  auto moduleBytes = bytesOf("module"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_heap_alloc"));
  {
    TempOutputDirectory output;
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, zc::ArrayPtr<const uint8_t>(),
        singleModuleObject(moduleBytes.asPtr()).asPtr(), archiveBytes.asPtr(), required.asPtr(),
        *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, entryBytes.asPtr(), emptyModuleObjects().asPtr(),
        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, entryBytes.asPtr(),
        singleModuleObject(moduleBytes.asPtr()).asPtr(), zc::ArrayPtr<const uint8_t>(),
        required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto request =
        makeHostedExecutableLinkRequest(elfClosure(), target, "relative/out"_zc, entryBytes.asPtr(),
                                        singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto request =
        makeHostedExecutableLinkRequest(elfClosure(), target, "/out/"_zc, entryBytes.asPtr(),
                                        singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
}

ZC_TEST("Hosted link plan stages multiple module objects in order and rejects duplicates") {
  auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf);
  auto entryBytes = bytesOf("entry"_zc);
  auto leftBytes = bytesOf("left-object"_zc);
  auto rightBytes = bytesOf("right-object"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_heap_alloc"));
  {
    TempOutputDirectory output;
    auto builder = zc::heapArrayBuilder<HostedModuleObject>(2);
    builder.add(HostedModuleObject{zc::str("alpha"), leftBytes.asPtr()});
    builder.add(HostedModuleObject{zc::str("beta"), rightBytes.asPtr()});
    auto modules = builder.finish();
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, entryBytes.asPtr(), modules.asPtr(),
        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_REQUIRE(request != zc::none);
    auto value = zc::mv(ZC_REQUIRE_NONNULL(request));
    const auto records = value.objectRecords.asPtr();
    ZC_REQUIRE(records.size() == 4);
    ZC_EXPECT(records[0].path() == zc::str(output.path, "/entry.o"));
    ZC_EXPECT(records[1].path() == zc::str(output.path, "/module.alpha.o"));
    ZC_EXPECT(records[2].path() == zc::str(output.path, "/module.beta.o"));
    ZC_EXPECT(records[3].path() == zc::str(output.path, "/runtime.a"));
    ZC_EXPECT(records[1].byteCount() == leftBytes.size());
    ZC_EXPECT(records[2].byteCount() == rightBytes.size());
    ZC_EXPECT(records[1].digest() == digestOfBytes(leftBytes.asPtr()));
    ZC_EXPECT(records[2].digest() == digestOfBytes(rightBytes.asPtr()));
    auto stagedLeft = output.directory->openFile(zc::Path("module.alpha.o"_zc))->readAllBytes();
    auto stagedRight = output.directory->openFile(zc::Path("module.beta.o"_zc))->readAllBytes();
    ZC_EXPECT(sameBytes(stagedLeft.asPtr(), leftBytes.asPtr()));
    ZC_EXPECT(sameBytes(stagedRight.asPtr(), rightBytes.asPtr()));
    auto plan = LinkPlanVerifier::verify(zc::mv(value));
    ZC_EXPECT(plan.isVerified());
  }
  {
    TempOutputDirectory output;
    auto builder = zc::heapArrayBuilder<HostedModuleObject>(2);
    builder.add(HostedModuleObject{zc::str("alpha"), leftBytes.asPtr()});
    builder.add(HostedModuleObject{zc::str("alpha"), rightBytes.asPtr()});
    auto modules = builder.finish();
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, entryBytes.asPtr(), modules.asPtr(),
        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
  {
    TempOutputDirectory output;
    auto builder = zc::heapArrayBuilder<HostedModuleObject>(1);
    builder.add(HostedModuleObject{zc::str("../escape"), leftBytes.asPtr()});
    auto modules = builder.finish();
    auto request = makeHostedExecutableLinkRequest(
        elfClosure(), target, output.path, entryBytes.asPtr(), modules.asPtr(),
        archiveBytes.asPtr(), required.asPtr(), *output.directory);
    ZC_EXPECT(request == zc::none);
  }
}

ZC_TEST("Hosted link plan returns none when staging fails on an existing file") {
  TempOutputDirectory output;
  auto target = targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf);
  auto entryBytes = bytesOf("entry"_zc);
  auto moduleBytes = bytesOf("module"_zc);
  auto archiveBytes = bytesOf("archive"_zc);
  zc::Vector<zc::String> required;
  required.add(zc::str("__zom_heap_alloc"));
  output.directory->openFile(zc::Path("entry.o"_zc), zc::WriteMode::CREATE | zc::WriteMode::PRIVATE)
      ->writeAll(entryBytes.asPtr());
  auto request =
      makeHostedExecutableLinkRequest(elfClosure(), target, output.path, entryBytes.asPtr(),
                                      singleModuleObject(moduleBytes.asPtr()).asPtr(),
                                      archiveBytes.asPtr(), required.asPtr(), *output.directory);
  ZC_EXPECT(request == zc::none);
}

}  // namespace zomlang::compiler::artifact
