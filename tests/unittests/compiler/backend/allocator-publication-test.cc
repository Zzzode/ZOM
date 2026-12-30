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

// Phase G1: a verified LIR allocator probe runs through the production hosted
// link-plan, executable inspection, and publication path (not a direct C
// driver link). The published executable is executed at -O0 and -O2, and a
// missing required runtime symbol is rejected before publication.

#include <cstdlib>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "compiler/artifact/link/hosted-link-plan.h"
#include "compiler/artifact/link/link-plan-codec.h"
#include "compiler/artifact/publication/executable-publication.h"
#include "compiler/artifact/target/toolchain-discovery.h"
#include "compiler/backend/llvm/llvm-translator.h"
#include "compiler/lir/lir-module.h"
#include "compiler/lir/lir-store.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"
#include "zc/core/string.h"
#include "zc/core/subprocess.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::backend::llvm {
namespace {

template <typename Name>
Name targetName(zc::StringPtr text) {
  auto name = Name::fromCanonical(text);
  return zc::mv(ZC_REQUIRE_NONNULL(name));
}

struct TestTarget final {
  zc::StringPtr architecture;
  zc::StringPtr vendor;
  zc::StringPtr os;
  zc::StringPtr environment;
  zc::StringPtr triple;
  zc::StringPtr layout;
  zc::StringPtr cpu;
  target::ObjectFormat format;
};

constexpr TestTarget x86Elf{
    "x86_64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "x86_64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::Elf};

[[maybe_unused]] constexpr TestTarget x86Mach{
    "x86_64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "x86_64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"_zc,
    "x86-64"_zc,
    target::ObjectFormat::MachO};

[[maybe_unused]] constexpr TestTarget armElf{
    "aarch64"_zc,
    "unknown"_zc,
    "linux"_zc,
    "gnu"_zc,
    "aarch64-unknown-linux-gnu"_zc,
    "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "generic"_zc,
    target::ObjectFormat::Elf};

[[maybe_unused]] constexpr TestTarget armMach{
    "aarch64"_zc,
    "apple"_zc,
    "darwin"_zc,
    "unknown"_zc,
    "aarch64-apple-darwin"_zc,
    "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"_zc,
    "apple-m1"_zc,
    target::ObjectFormat::MachO};

const TestTarget& hostTestTarget() {
#if defined(__x86_64__) && defined(__APPLE__)
  return x86Mach;
#elif defined(__x86_64__)
  return x86Elf;
#elif defined(__APPLE__)
  return armMach;
#else
  return armElf;
#endif
}

target::VerifiedTargetSelection verifiedTarget(const TestTarget& target) {
  using identity::TargetComponentName;
  auto semanticFeatures = identity::SortedTargetFeatureSet::from({});
  auto projection = identity::CanonicalTargetSpecificationKey::from(
      targetName<TargetComponentName>(target.architecture),
      targetName<TargetComponentName>(target.vendor), targetName<TargetComponentName>(target.os),
      targetName<TargetComponentName>(target.environment),
      targetName<TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
      zc::mv(ZC_REQUIRE_NONNULL(semanticFeatures)));
  auto spec =
      target::CanonicalTargetSpec::from(target.triple, target.layout, target.cpu, {}, "zom"_zc,
                                        target::BackendPanicStrategy::Abort, target.format);
  zc::Vector<target::CanonicalTargetSpec> specs;
  specs.add(zc::mv(ZC_REQUIRE_NONNULL(spec)));
  auto host = target::RegisteredTargetProfileName::from("host"_zc);
  auto profile = target::RegisteredTargetProfileRecord::from(
      ZC_REQUIRE_NONNULL(host).clone(), zc::mv(ZC_REQUIRE_NONNULL(projection)), {}, zc::mv(specs));
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  profiles.add(zc::mv(ZC_REQUIRE_NONNULL(profile)));
  auto registry =
      target::TargetRegistrySnapshot::from(zc::mv(ZC_REQUIRE_NONNULL(host)), zc::mv(profiles));
  auto service = ZC_REQUIRE_NONNULL(registry).packageTargetService();
  auto selected = ZC_REQUIRE_NONNULL(service).select(zc::none, target::PackagePanicStrategy::Abort);
  auto verified = ZC_REQUIRE_NONNULL(registry).verify(ZC_REQUIRE_NONNULL(selected));
  ZC_REQUIRE(verified.is<target::VerifiedTargetSelection>());
  return zc::mv(verified.get<target::VerifiedTargetSelection>());
}

zc::Maybe<zc::String> canonicalAbsolutePath(zc::StringPtr path) {
  if (path.size() == 0 || path[0] != '/') return zc::none;
  char* resolved = realpath(path.cStr(), nullptr);
  if (resolved == nullptr) return zc::none;
  zc::String result = zc::heapString(resolved);
  free(resolved);
  return result;
}

#if defined(__APPLE__)
zc::String commonDirectory(zc::StringPtr first, zc::StringPtr second) {
  size_t slash = 0;
  for (size_t index = 0; index < first.size() && index < second.size(); ++index) {
    if (first[index] != second[index]) break;
    if (first[index] == '/') slash = index;
  }
  if (slash == 0) return zc::str("/");
  return zc::heapString(first.slice(0, slash));
}
#endif

#if defined(__APPLE__)
zc::Maybe<zc::String> queryAppleToolchain(zc::StringPtr option, zc::StringPtr tool) {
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

zc::Maybe<artifact::ToolchainClosureRecord> discoverHostToolchain(
    const zc::Filesystem& filesystem, const target::CanonicalTargetSpec& target) {
  zc::Maybe<zc::String> linker;
  zc::Maybe<zc::String> systemLibrary;
#if defined(__APPLE__)
  linker = queryAppleToolchain("--find"_zc, "ld"_zc);
  ZC_IF_SOME(sdk, queryAppleToolchain("--show-sdk-path"_zc, ""_zc)) {
    systemLibrary = canonicalAbsolutePath(zc::str(sdk, "/usr/lib/libSystem.tbd"));
  }
  if (systemLibrary == zc::none) return zc::none;
#elif defined(__linux__)
  linker = canonicalAbsolutePath("/usr/bin/ld"_zc);
  if (linker == zc::none) linker = canonicalAbsolutePath("/usr/bin/ld.lld"_zc);
#endif
  if (linker == zc::none) return zc::none;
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
  if (readException != zc::none || linkerBytes == zc::none) return zc::none;
  auto support =
      artifact::machOLinkerSupportFiles(ZC_REQUIRE_NONNULL(linkerBytes).asPtr(), linkerRelative);
  if (support == zc::none) return zc::none;
  for (auto& relative : ZC_ASSERT_NONNULL(support)) {
    inputs.add(
        artifact::ToolchainSearchInput{artifact::LinkInputRole::LinkerSupport, zc::mv(relative)});
  }
  const auto sysroot = artifact::VerifiedSysroot::open(filesystem, root);
  if (sysroot == zc::none) return zc::none;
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
  if (probeException != zc::none || libraryDirectory == zc::none) return zc::none;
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
    if (interpreter != zc::none) break;
  }
  if (interpreter == zc::none) return zc::none;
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
  if (sysroot == zc::none) return zc::none;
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

lir::Module buildAllocatorPublicationProbeModule() {
  const auto i64 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit64));
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i1 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit1));
  const auto pointer = lir::ValueType::pointer(0);
  const auto i64Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i64, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto i32Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i32, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto block = [](uint32_t ordinal) {
    auto id = lir::LirBlockId::fromOrdinal(ordinal);
    ZC_REQUIRE(id != zc::none);
    return ZC_REQUIRE_NONNULL(id);
  };

  const auto block1 = block(1);
  const auto block2 = block(2);
  const auto block3 = block(3);
  const auto block4 = block(4);
  const auto block5 = block(5);
  const auto block6 = block(6);
  const auto block7 = block(7);
  const auto block8 = block(8);
  const auto block9 = block(9);

  zc::Vector<lir::ExternalSymbol> externals;
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_alloc"), pointer,
                                      zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_alloc_zeroed"), pointer,
                                      zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_dealloc"), lir::ValueType::unit(),
                                      zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    parameters.add(i64);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_heap_realloc"), pointer,
                                      zc::mv(parameters)));
  }

  zc::Vector<lir::BasicBlock> blocks;
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(i64Constant(16)));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    auto call = lir::Terminator::externCall(1, /*destinationOrdinal=*/1, zc::mv(arguments), block2);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block1, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::storeField(
        /*basePointerOrdinal=*/1, lir::Operand::constant(i32Constant(0x11223344)), 0));
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(i64Constant(8)));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(2, /*destinationOrdinal=*/3, zc::mv(arguments), block3);
    ZC_REQUIRE(call != zc::none);
    blocks.add(lir::BasicBlock(block2, zc::mv(statements), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/3, 0));
    statements.add(lir::Statement::compare(4, lir::ComparisonOp::Eq, lir::Operand::localUse(2),
                                           lir::Operand::constant(i32Constant(0))));
    blocks.add(lir::BasicBlock(block3, zc::mv(statements),
                               lir::Terminator::condBranch(4, block4, block9)));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(3));
    arguments.add(lir::Operand::constant(i64Constant(8)));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(3, /*destinationOrdinal=*/0, zc::mv(arguments), block5);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block4, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    auto call = lir::Terminator::externCall(4, /*destinationOrdinal=*/5, zc::mv(arguments), block6);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block5, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(
        lir::Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/5, 0));
    statements.add(lir::Statement::compare(4, lir::ComparisonOp::Eq, lir::Operand::localUse(2),
                                           lir::Operand::constant(i32Constant(0x11223344))));
    blocks.add(lir::BasicBlock(block6, zc::mv(statements),
                               lir::Terminator::condBranch(4, block7, block9)));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(5));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    arguments.add(lir::Operand::constant(i64Constant(16)));
    auto call = lir::Terminator::externCall(3, /*destinationOrdinal=*/0, zc::mv(arguments), block8);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block7, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  blocks.add(lir::BasicBlock(block8, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(42))));
  blocks.add(lir::BasicBlock(block9, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(1))));

  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, pointer));
  locals.add(lir::Local(2, i32));
  locals.add(lir::Local(3, pointer));
  locals.add(lir::Local(4, i1));
  locals.add(lir::Local(5, pointer));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("zom.module_init"), i32,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  return lir::Module({}, zc::mv(functions), {}, {}, zc::mv(externals));
}

// Phase G2.1: a verified LIR probe for the RFC 0063 Slice 0 freestanding
// allocator. It allocates 64 bytes, stores and checks a value, and releases
// the block before returning success.
lir::Module buildFreestandingAllocatorPublicationProbeModule() {
  const auto i64 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit64));
  const auto i32 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit32));
  const auto i1 = ZC_REQUIRE_NONNULL(lir::ValueType::integer(lir::IntegerBitWidth::Bit1));
  const auto pointer = lir::ValueType::pointer(0);
  const auto i64Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i64, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto i32Constant = [&](uint64_t bits) {
    auto value = lir::IntegerConstant::from(i32, bits);
    ZC_REQUIRE(value != zc::none);
    return ZC_REQUIRE_NONNULL(value);
  };
  const auto block = [](uint32_t ordinal) {
    auto id = lir::LirBlockId::fromOrdinal(ordinal);
    ZC_REQUIRE(id != zc::none);
    return ZC_REQUIRE_NONNULL(id);
  };

  const auto block1 = block(1);
  const auto block2 = block(2);
  const auto block3 = block(3);
  const auto block4 = block(4);
  const auto block5 = block(5);

  zc::Vector<lir::ExternalSymbol> externals;
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_alloc"), pointer, zc::mv(parameters)));
  }
  {
    zc::Vector<lir::ValueType> parameters;
    parameters.add(pointer);
    parameters.add(i64);
    externals.add(lir::ExternalSymbol(lir::ExternalSymbolKind::Runtime,
                                      zc::heapString("__zom_free"), lir::ValueType::unit(),
                                      zc::mv(parameters)));
  }

  zc::Vector<lir::BasicBlock> blocks;
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(1, /*destinationOrdinal=*/1, zc::mv(arguments), block2);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block1, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  {
    zc::Vector<lir::Statement> statements;
    statements.add(lir::Statement::storeField(
        /*basePointerOrdinal=*/1, lir::Operand::constant(i32Constant(0x11223344)), 0));
    statements.add(
        lir::Statement::loadField(/*destinationOrdinal=*/2, /*basePointerOrdinal=*/1, 0));
    statements.add(lir::Statement::compare(3, lir::ComparisonOp::Eq, lir::Operand::localUse(2),
                                           lir::Operand::constant(i32Constant(0x11223344))));
    blocks.add(lir::BasicBlock(block2, zc::mv(statements),
                               lir::Terminator::condBranch(3, block3, block5)));
  }
  {
    zc::Vector<lir::Operand> arguments;
    arguments.add(lir::Operand::localUse(1));
    arguments.add(lir::Operand::constant(i64Constant(64)));
    auto call = lir::Terminator::externCall(2, /*destinationOrdinal=*/0, zc::mv(arguments), block4);
    ZC_REQUIRE(call != zc::none);
    blocks.add(
        lir::BasicBlock(block3, zc::Vector<lir::Statement>(), ZC_ASSERT_NONNULL(zc::mv(call))));
  }
  blocks.add(lir::BasicBlock(block4, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(42))));
  blocks.add(lir::BasicBlock(block5, zc::Vector<lir::Statement>(),
                             lir::Terminator::returnInteger(i32Constant(1))));

  zc::Vector<lir::Local> locals;
  locals.add(lir::Local(1, pointer));
  locals.add(lir::Local(2, i32));
  locals.add(lir::Local(3, i1));

  zc::Vector<lir::Function> functions;
  functions.add(lir::Function(tests::testDefinition(0), zc::heapString("zom.module_init"), i32,
                              zc::Vector<lir::Local>(), zc::mv(locals), zc::mv(blocks)));
  return lir::Module({}, zc::mv(functions), {}, {}, zc::mv(externals));
}

zc::Array<zc::byte> readHostFile(const zc::Filesystem& filesystem, zc::StringPtr path) {
  ZC_REQUIRE(path.size() > 1 && path[0] == '/');
  return filesystem.getRoot().openFile(zc::Path::parse(path.slice(1)))->readAllBytes();
}

struct HostedPublicationFixture final {
  zc::Own<zc::Filesystem> filesystem = zc::newDiskFilesystem();
  zc::Array<zc::byte> entryObject;
  zc::Array<zc::byte> runtimeArchive;
};

HostedPublicationFixture loadRuntimeAssets() {
  HostedPublicationFixture fixture;
  fixture.entryObject = readHostFile(*fixture.filesystem, ZOM_RUNTIME_ENTRY_PATH);
  fixture.runtimeArchive = readHostFile(*fixture.filesystem, ZOM_RUNTIME_ARCHIVE_PATH);
  return fixture;
}

struct PublicationAttempt final {
  zc::String runRoot;
  artifact::PublicationOutcome outcome;
};

PublicationAttempt publishAllocatorProbe(const HostedPublicationFixture& fixture,
                                         const target::CanonicalTargetSpec& targetSpec,
                                         zc::ArrayPtr<const uint8_t> moduleObject,
                                         zc::ArrayPtr<const zc::String> requiredRuntimeSymbols) {
  char scratch[] = "/tmp/zom-allocator-publication-XXXXXX";
  ZC_REQUIRE(mkdtemp(scratch) != nullptr);
  zc::String runRoot = zc::heapString(scratch);
  auto directory = fixture.filesystem->getRoot().openSubdir(zc::Path::parse(runRoot.slice(1)),
                                                            zc::WriteMode::MODIFY);
  auto closure = discoverHostToolchain(*fixture.filesystem, targetSpec);
  ZC_REQUIRE(closure != zc::none);
  auto moduleObjects = zc::heapArrayBuilder<artifact::HostedModuleObject>(1);
  moduleObjects.add(artifact::HostedModuleObject{zc::str("module"), moduleObject});
  auto hostedModules = moduleObjects.finish();
  auto request = artifact::makeHostedExecutableLinkRequest(
      zc::mv(ZC_ASSERT_NONNULL(closure)), targetSpec, runRoot, fixture.entryObject.asPtr(),
      hostedModules.asPtr(), fixture.runtimeArchive.asPtr(), requiredRuntimeSymbols, *directory);
  ZC_REQUIRE(request != zc::none);
  auto planResult = artifact::LinkPlanVerifier::verify(zc::mv(ZC_ASSERT_NONNULL(request)));
  ZC_REQUIRE(planResult.isVerified());
  auto outcome = artifact::linkAndPublish(zc::mv(planResult).takeVerified(), *fixture.filesystem);
  return PublicationAttempt{zc::mv(runRoot), zc::mv(outcome)};
}

void removeRunRoot(const zc::Filesystem& filesystem, zc::StringPtr runRoot) {
  auto exception = zc::runCatchingExceptions(
      [&]() { filesystem.getRoot().remove(zc::Path::parse(runRoot.slice(1))); });
  (void)exception;
}

ZC_TEST("Verified allocator LIR probe links, publishes, and executes at O0 and O2") {
  auto module = buildAllocatorPublicationProbeModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
  auto fixture = loadRuntimeAssets();
  auto verified = verifiedTarget(hostTestTarget());
  const auto& targetSpec = verified.targetSpec();
  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto translated = LlvmTranslator().translate(module, verified, level);
    ZC_REQUIRE(translated.verified(), translated.diagnostic());
    const auto required = translated.requiredRuntimeSymbols();
    ZC_REQUIRE(required.size() == 4);
    ZC_EXPECT(required[0].asPtr() == "__zom_heap_alloc"_zc);
    ZC_EXPECT(required[1].asPtr() == "__zom_heap_alloc_zeroed"_zc);
    ZC_EXPECT(required[2].asPtr() == "__zom_heap_dealloc"_zc);
    ZC_EXPECT(required[3].asPtr() == "__zom_heap_realloc"_zc);

    auto attempt = publishAllocatorProbe(fixture, targetSpec, translated.objectCode(), required);
    ZC_ASSERT(attempt.outcome.isPublished());
    auto published = zc::mv(attempt.outcome).takePublished();
    zc::SubprocessCommand command(published.finalDestination());
    command.envPolicy(zc::SubprocessEnvPolicy::Inherit);
    auto execution = command.run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().terminationKind == zc::SubprocessTerminationKind::Exited);
    ZC_EXPECT(execution.output().code == 42,
              zc::str("published allocator probe exited with ", execution.output().code, ": ",
                      execution.output().capturedStderr.asChars()));
    removeRunRoot(*fixture.filesystem, attempt.runRoot);
  }
}

ZC_TEST("Verified freestanding allocator LIR probe links, publishes, and executes at O0 and O2") {
  auto module = buildFreestandingAllocatorPublicationProbeModule();
  ZC_EXPECT(lir::LirStructuralVerifier::verify(module) == zc::none);
  auto fixture = loadRuntimeAssets();
  auto verified = verifiedTarget(hostTestTarget());
  const auto& targetSpec = verified.targetSpec();
  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto translated = LlvmTranslator().translate(module, verified, level);
    ZC_REQUIRE(translated.verified(), translated.diagnostic());
    const auto required = translated.requiredRuntimeSymbols();
    ZC_REQUIRE(required.size() == 2);
    ZC_EXPECT(required[0].asPtr() == "__zom_alloc"_zc);
    ZC_EXPECT(required[1].asPtr() == "__zom_free"_zc);

    auto attempt = publishAllocatorProbe(fixture, targetSpec, translated.objectCode(), required);
    ZC_ASSERT(attempt.outcome.isPublished());
    auto published = zc::mv(attempt.outcome).takePublished();
    zc::SubprocessCommand command(published.finalDestination());
    command.envPolicy(zc::SubprocessEnvPolicy::Inherit);
    auto execution = command.run();
    ZC_REQUIRE(execution.spawned(), execution.spawnErrno());
    ZC_EXPECT(execution.output().terminationKind == zc::SubprocessTerminationKind::Exited);
    ZC_EXPECT(execution.output().code == 42,
              zc::str("published freestanding allocator probe exited with ",
                      execution.output().code, ": ", execution.output().capturedStderr.asChars()));
    removeRunRoot(*fixture.filesystem, attempt.runRoot);
  }
}

ZC_TEST("Hosted allocator publication rejects a missing required runtime symbol at O0 and O2") {
  auto module = buildAllocatorPublicationProbeModule();
  auto fixture = loadRuntimeAssets();
  auto verified = verifiedTarget(hostTestTarget());
  const auto& targetSpec = verified.targetSpec();
  for (const auto level : {OptLevel::O0, OptLevel::O2}) {
    auto translated = LlvmTranslator().translate(module, verified, level);
    ZC_REQUIRE(translated.verified(), translated.diagnostic());
    zc::Vector<zc::String> required;
    for (const auto& symbol : translated.requiredRuntimeSymbols()) {
      required.add(zc::str(symbol.asPtr()));
    }
    required.add(zc::str("__zom_heap_missing"));
    auto attempt =
        publishAllocatorProbe(fixture, targetSpec, translated.objectCode(), required.asPtr());
    ZC_ASSERT(attempt.outcome.isRejected());
    auto rejection = zc::mv(attempt.outcome).takeRejected();
    ZC_REQUIRE(rejection.isIrInvariantRejected());
    ZC_REQUIRE(rejection.invariantFailures().facts().size() == 1);
    ZC_EXPECT(rejection.invariantFailures().facts()[0].phase() ==
              ir::IrFailurePhase::ExecutablePublication);
    ZC_EXPECT(rejection.invariantFailures().facts()[0].kind() == ir::IrFailureKind::InvalidFact);
    ZC_EXPECT(fixture.filesystem->getRoot().tryOpenFile(
                  zc::Path::parse(zc::str(attempt.runRoot.slice(1), "/program"))) == zc::none);
    removeRunRoot(*fixture.filesystem, attempt.runRoot);
  }
}

}  // namespace
}  // namespace zomlang::compiler::backend::llvm
