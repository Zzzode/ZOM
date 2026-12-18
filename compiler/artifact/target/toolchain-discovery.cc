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

#include "compiler/artifact/target/toolchain-discovery.h"

#include "compiler/basic/crypto/sha256.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::artifact {

namespace {

// A normalized absolute POSIX path: non-empty, begins with '/', and has no
// empty, "." or ".." segment. Mirrors the link-plan path contract.
bool isNormalizedAbsolutePath(zc::StringPtr path) {
  if (path.size() == 0 || path[0] != '/') { return false; }
  size_t segmentStart = 1;
  for (size_t index = 1; index <= path.size(); ++index) {
    const bool atEnd = index == path.size();
    if (!atEnd && path[index] != '/') { continue; }
    const size_t length = index - segmentStart;
    if (length == 0) { return false; }
    if (length == 1 && path[segmentStart] == '.') { return false; }
    if (length == 2 && path[segmentStart] == '.' && path[segmentStart + 1] == '.') { return false; }
    segmentStart = index + 1;
  }
  return true;
}

}  // namespace

// =======================================================================================
// VerifiedSysroot

zc::Maybe<VerifiedSysroot> VerifiedSysroot::open(const zc::Filesystem& filesystem,
                                                 zc::StringPtr canonicalAbsolutePath) {
  if (canonicalAbsolutePath == "/"_zc) {
    try {
      return VerifiedSysroot(zc::str("/"), filesystem.getRoot().clone());
    } catch (const zc::Exception&) { return zc::none; }
  }
  // The identity must be a normalized absolute path with at least one segment.
  if (!isNormalizedAbsolutePath(canonicalAbsolutePath)) { return zc::none; }
  // Root the capability at the filesystem's TRUE root, never a caller-supplied
  // subdirectory, so the recorded canonical identity cannot be a lie relative to
  // an arbitrary directory posing as the root. Every open error (missing, not a
  // directory, permission, type) maps to none, never a thrown exception.
  try {
    ZC_IF_SOME(directory, filesystem.getRoot().tryOpenSubdir(
                              zc::Path::parse(canonicalAbsolutePath.slice(1)))) {
      return VerifiedSysroot(zc::heapString(canonicalAbsolutePath), zc::mv(directory));
    }
    return zc::none;
  } catch (const zc::Exception&) { return zc::none; }
}

// =======================================================================================
// ToolchainDiscoveryResult

ToolchainDiscoveryResult ToolchainDiscoveryResult::forClosure(ToolchainClosureRecord&& closure) {
  return ToolchainDiscoveryResult(zc::mv(closure));
}

ToolchainDiscoveryResult ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure reason) {
  return ToolchainDiscoveryResult(reason);
}

const ToolchainClosureRecord& ToolchainDiscoveryResult::closure() const {
  ZC_IREQUIRE(closureValue != zc::none, "ToolchainDiscoveryResult::closure() on a failure");
  return ZC_REQUIRE_NONNULL(closureValue);
}

ToolchainClosureRecord ToolchainDiscoveryResult::takeClosure() && {
  ZC_IREQUIRE(closureValue != zc::none, "ToolchainDiscoveryResult::takeClosure() on a failure");
  return ZC_REQUIRE_NONNULL(zc::mv(closureValue));
}

// =======================================================================================
// discoverToolchain

namespace {

// A valid sysroot-relative path: non-empty, not absolute, and with no empty,
// "." or ".." segment and no interior NUL. This is checked BEFORE any filesystem
// read, so a traversal or malformed path never reaches zc::Path::parse (which
// would throw or canonicalize) and the bytes read always match the recorded
// path.
bool isValidSysrootRelativePath(zc::StringPtr path) {
  if (path.size() == 0 || path[0] == '/') { return false; }
  size_t segmentStart = 0;
  for (size_t index = 0; index <= path.size(); ++index) {
    const bool atEnd = index == path.size();
    if (!atEnd) {
      if (path[index] == '\0') { return false; }
      if (path[index] != '/') { continue; }
    }
    const size_t length = index - segmentStart;
    if (length == 0) { return false; }  // empty segment: leading/trailing/'//'
    if (length == 1 && path[segmentStart] == '.') { return false; }
    if (length == 2 && path[segmentStart] == '.' && path[segmentStart + 1] == '.') { return false; }
    segmentStart = index + 1;
  }
  return true;
}

// Reads a file's bytes under the search root, or none if it does not exist. The
// relative path must already have passed isValidSysrootRelativePath. A
// present-but-empty file returns an empty array (distinguished from a missing
// file, which returns none).
zc::Maybe<zc::Array<zc::byte>> tryReadFile(const zc::ReadableDirectory& root,
                                           zc::StringPtr relativePath) {
  ZC_IF_SOME(file, root.tryOpenFile(zc::Path::parse(relativePath))) { return file->readAllBytes(); }
  return zc::none;
}

// Digests `bytes` into a validated input record with `role` and `recordedPath`,
// or none if the digest cannot be computed or the record is rejected.
zc::Maybe<LinkInputRecord> makeInputRecord(zc::StringPtr recordedPath, LinkInputRole role,
                                           zc::ArrayPtr<const zc::byte> bytes) {
  ZC_IF_SOME(digest, identity::sha256(bytes.asBytes())) {
    return LinkInputRecord::make(recordedPath, role, digest, bytes.size());
  }
  return zc::none;
}

// Derives the normalized absolute recorded path from the sysroot identity and a
// sysroot-relative path that has ALREADY passed isValidSysrootRelativePath, so
// the recorded/executed path names the same object that was read and digested.
zc::String deriveRecordedPath(zc::StringPtr sysroot, zc::StringPtr relativePath) {
  if (sysroot == "/"_zc) { return zc::str("/", relativePath); }
  return zc::str(sysroot, "/", relativePath);
}

}  // namespace

ToolchainDiscoveryResult discoverToolchain(const VerifiedSysroot& sysroot,
                                           const ToolchainSearchSpec& spec) {
  // Fail-closed spec validation: the target identity and linker relative path
  // must be present before we touch the filesystem. The sysroot identity is
  // guaranteed normalized-absolute by the VerifiedSysroot capability.
  if (spec.targetSpecificationIdentity.size() == 0 || spec.linkerRelativePath.size() == 0) {
    return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::MalformedSpec);
  }
  const zc::ReadableDirectory& searchRoot = sysroot.directory();

  // The linker's relative path must be a valid sysroot-relative path BEFORE any
  // read, so a traversal/NUL/non-normalized path never reaches the filesystem
  // and the recorded absolute path (derived from the bound sysroot identity)
  // names the same object that is read and digested.
  if (!isValidSysrootRelativePath(spec.linkerRelativePath)) {
    return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::MalformedSpec);
  }
  zc::String linkerRecorded = deriveRecordedPath(sysroot.identity(), spec.linkerRelativePath);

  // Resolve and digest the linker driver program from the same relative path.
  zc::Maybe<zc::Array<zc::byte>> linkerBytes = tryReadFile(searchRoot, spec.linkerRelativePath);
  if (linkerBytes == zc::none) {
    return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::LinkerNotFound);
  }
  zc::Array<zc::byte> linkerContent = ZC_REQUIRE_NONNULL(zc::mv(linkerBytes));
  if (linkerContent.size() == 0) {
    return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::EmptyInput);
  }
  zc::Maybe<identity::Sha256Digest> linkerDigest = identity::sha256(linkerContent.asBytes());
  if (linkerDigest == zc::none) {
    return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::DigestFailed);
  }

  // Resolve and digest every CRT object, default library, and linker support
  // file, sorting each into its role bucket. Each recorded path is derived from
  // the same relative path that was read.
  zc::Vector<LinkInputRecord> crtObjects;
  zc::Vector<LinkInputRecord> defaultLibraries;
  zc::Vector<LinkInputRecord> linkerSupport;
  zc::Vector<LinkInputRecord> dynamicLinker;
  for (const ToolchainSearchInput& input : spec.inputs) {
    if (input.role != LinkInputRole::CrtObject && input.role != LinkInputRole::CrtFinalization &&
        input.role != LinkInputRole::DefaultLibrary && input.role != LinkInputRole::LinkerSupport &&
        input.role != LinkInputRole::DynamicLinker) {
      return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::InvalidInputRole);
    }

    if (!isValidSysrootRelativePath(input.relativePath)) {
      return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::MalformedSpec);
    }
    zc::String recordedPath = deriveRecordedPath(sysroot.identity(), input.relativePath);

    zc::Maybe<zc::Array<zc::byte>> bytes = tryReadFile(searchRoot, input.relativePath);
    if (bytes == zc::none) {
      return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::InputNotFound);
    }
    zc::Array<zc::byte> content = ZC_REQUIRE_NONNULL(zc::mv(bytes));
    if (content.size() == 0) {
      return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::EmptyInput);
    }

    zc::Maybe<LinkInputRecord> record = makeInputRecord(recordedPath, input.role, content);
    if (record == zc::none) {
      return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::DigestFailed);
    }
    if (input.role == LinkInputRole::CrtObject || input.role == LinkInputRole::CrtFinalization) {
      crtObjects.add(ZC_REQUIRE_NONNULL(zc::mv(record)));
    } else if (input.role == LinkInputRole::LinkerSupport) {
      linkerSupport.add(ZC_REQUIRE_NONNULL(zc::mv(record)));
    } else if (input.role == LinkInputRole::DynamicLinker) {
      dynamicLinker.add(ZC_REQUIRE_NONNULL(zc::mv(record)));
    } else {
      defaultLibraries.add(ZC_REQUIRE_NONNULL(zc::mv(record)));
    }
  }

  // Final closed check: assemble the validated closure. `make` enforces the
  // absolute-path, non-empty, and role-consistency invariants once more.
  zc::Maybe<ToolchainClosureRecord> closure = ToolchainClosureRecord::make(
      spec.targetSpecificationIdentity.asPtr(), sysroot.identity(), spec.linkerKind, linkerRecorded,
      ZC_REQUIRE_NONNULL(zc::mv(linkerDigest)), linkerContent.size(), crtObjects.releaseAsArray(),
      defaultLibraries.releaseAsArray(), linkerSupport.releaseAsArray(),
      dynamicLinker.releaseAsArray());
  if (closure == zc::none) {
    return ToolchainDiscoveryResult::forFailure(ToolchainDiscoveryFailure::ClosureRejected);
  }
  return ToolchainDiscoveryResult::forClosure(ZC_REQUIRE_NONNULL(zc::mv(closure)));
}

// =======================================================================================
// verifyClosureMatchesHostFormat

bool verifyClosureMatchesHostFormat(const ToolchainClosureRecord& closure,
                                    target::ObjectFormat hostObjectFormat) {
  switch (hostObjectFormat) {
    case target::ObjectFormat::Elf:
      return closure.linkerKind() == LinkerDriverKind::ElfDriver;
    case target::ObjectFormat::MachO:
      return closure.linkerKind() == LinkerDriverKind::MachODriver;
    case target::ObjectFormat::Coff:
    case target::ObjectFormat::Wasm:
      // No driver family is defined for these formats yet; fail closed.
      return false;
  }
  return false;
}

// =======================================================================================
// machOLinkerSupportFiles

namespace {

bool readU32le(zc::ArrayPtr<const uint8_t> bytes, size_t offset, uint32_t& result) {
  if (offset > bytes.size() || bytes.size() - offset < 4) { return false; }
  result = static_cast<uint32_t>(bytes[offset]) | (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<uint32_t>(bytes[offset + 3]) << 24);
  return true;
}

zc::Maybe<zc::String> commandString(zc::ArrayPtr<const uint8_t> bytes, size_t commandOffset,
                                    uint32_t commandSize, uint32_t stringOffset) {
  if (stringOffset >= commandSize) { return zc::none; }
  const size_t begin = commandOffset + stringOffset;
  const size_t end = commandOffset + commandSize;
  for (size_t index = begin; index < end; ++index) {
    if (bytes[index] == 0) {
      return zc::heapString(reinterpret_cast<const char*>(bytes.begin() + begin), index - begin);
    }
  }
  return zc::none;
}

zc::Maybe<zc::String> normalizeRelativePath(zc::StringPtr path) {
  zc::Vector<zc::String> segments;
  size_t start = 0;
  for (size_t index = 0; index <= path.size(); ++index) {
    const bool atEnd = index == path.size();
    if (!atEnd && path[index] != '/') { continue; }
    const auto segment = path.slice(start, index);
    start = index + 1;
    if (segment.size() == 0 || (segment.size() == 1 && segment[0] == '.')) { continue; }
    if (segment.size() == 2 && segment[0] == '.' && segment[1] == '.') {
      if (segments.empty()) { return zc::none; }
      segments.removeLast();
      continue;
    }
    segments.add(zc::heapString(segment));
  }
  if (segments.empty()) { return zc::none; }
  zc::String result;
  for (size_t index = 0; index < segments.size(); ++index) {
    if (index != 0) { result = zc::str(result, "/"); }
    result = zc::str(result, zc::StringPtr(segments[index]));
  }
  return result;
}

}  // namespace

zc::Maybe<zc::Array<zc::String>> machOLinkerSupportFiles(zc::ArrayPtr<const uint8_t> driverBytes,
                                                         zc::StringPtr driverRelativePath) {
  if (!isValidSysrootRelativePath(driverRelativePath)) { return zc::none; }
  size_t lastSlash = 0;
  bool hasSlash = false;
  for (size_t index = 0; index < driverRelativePath.size(); ++index) {
    if (driverRelativePath[index] == '/') {
      lastSlash = index;
      hasSlash = true;
    }
  }
  if (!hasSlash) { return zc::none; }
  const auto driverDirectory = driverRelativePath.slice(0, lastSlash);

  uint32_t magic = 0;
  uint32_t commandCount = 0;
  uint32_t commandBytes = 0;
  if (!readU32le(driverBytes, 0, magic) || magic != 0xfeedfacf ||
      !readU32le(driverBytes, 16, commandCount) || !readU32le(driverBytes, 20, commandBytes) ||
      driverBytes.size() < 32 || commandBytes > driverBytes.size() - 32) {
    return zc::none;
  }
  zc::Vector<zc::String> rpaths;
  zc::Vector<zc::String> dependencies;
  const size_t commandLimit = 32 + static_cast<size_t>(commandBytes);
  size_t offset = 32;
  for (uint32_t index = 0; index < commandCount; ++index) {
    uint32_t command = 0;
    uint32_t commandSize = 0;
    if (!readU32le(driverBytes, offset, command) ||
        !readU32le(driverBytes, offset + 4, commandSize) || commandSize < 8 ||
        offset + commandSize > commandLimit) {
      return zc::none;
    }
    switch (command) {
      case 0x8000001cu: {  // LC_RPATH
        if (commandSize < 12) { return zc::none; }
        uint32_t pathOffset = 0;
        if (!readU32le(driverBytes, offset + 8, pathOffset) || pathOffset < 12) { return zc::none; }
        auto path = commandString(driverBytes, offset, commandSize, pathOffset);
        if (path == zc::none) { return zc::none; }
        rpaths.add(zc::mv(ZC_ASSERT_NONNULL(path)));
        break;
      }
      case 0x0000000cu:    // LC_LOAD_DYLIB
      case 0x80000018u:    // LC_LOAD_WEAK_DYLIB
      case 0x8000001fu:    // LC_REEXPORT_DYLIB
      case 0x00000020u:    // LC_LAZY_LOAD_DYLIB
      case 0x80000023u: {  // LC_LOAD_UPWARD_DYLIB
        if (commandSize < 24) { return zc::none; }
        uint32_t nameOffset = 0;
        if (!readU32le(driverBytes, offset + 8, nameOffset) || nameOffset < 24) { return zc::none; }
        auto name = commandString(driverBytes, offset, commandSize, nameOffset);
        if (name == zc::none) { return zc::none; }
        dependencies.add(zc::mv(ZC_ASSERT_NONNULL(name)));
        break;
      }
      default:
        break;
    }
    offset += commandSize;
  }
  if (offset != commandLimit) { return zc::none; }

  zc::Vector<zc::String> resolved;
  for (const auto& dependency : dependencies) {
    if (dependency.startsWith("/"_zc)) { continue; }
    zc::Maybe<zc::String> candidate;
    if (dependency.startsWith("@rpath/"_zc)) {
      const auto suffix = dependency.slice(7);
      for (const auto& rpath : rpaths) {
        zc::String expanded;
        if (rpath.startsWith("@executable_path"_zc)) {
          expanded = zc::str(driverDirectory, rpath.slice(16));
        } else if (rpath.startsWith("@loader_path"_zc)) {
          expanded = zc::str(driverDirectory, rpath.slice(12));
        } else {
          continue;
        }
        candidate = normalizeRelativePath(zc::str(expanded, "/", suffix));
        if (candidate != zc::none) { break; }
      }
      if (candidate == zc::none) { return zc::none; }
    } else if (dependency.startsWith("@executable_path/"_zc) ||
               dependency.startsWith("@loader_path/"_zc)) {
      const size_t prefix = dependency.startsWith("@executable_path/"_zc) ? 16 : 12;
      candidate = normalizeRelativePath(zc::str(driverDirectory, dependency.slice(prefix)));
      if (candidate == zc::none) { return zc::none; }
    } else {
      return zc::none;
    }
    bool duplicate = false;
    for (const auto& existing : resolved) {
      if (existing == ZC_ASSERT_NONNULL(candidate)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) { resolved.add(zc::mv(ZC_ASSERT_NONNULL(candidate))); }
  }
  // Deterministic order independent of load-command ordering.
  const auto lessPath = [](zc::StringPtr left, zc::StringPtr right) {
    const auto leftBytes = left.asBytes();
    const auto rightBytes = right.asBytes();
    const size_t shared =
        leftBytes.size() < rightBytes.size() ? leftBytes.size() : rightBytes.size();
    for (size_t index = 0; index < shared; ++index) {
      if (leftBytes[index] != rightBytes[index]) { return leftBytes[index] < rightBytes[index]; }
    }
    return leftBytes.size() < rightBytes.size();
  };
  for (size_t i = 1; i < resolved.size(); ++i) {
    auto value = zc::mv(resolved[i]);
    size_t j = i;
    while (j > 0 && lessPath(zc::StringPtr(value), zc::StringPtr(resolved[j - 1]))) {
      resolved[j] = zc::mv(resolved[j - 1]);
      --j;
    }
    resolved[j] = zc::mv(value);
  }
  auto result = zc::heapArrayBuilder<zc::String>(resolved.size());
  for (auto& value : resolved) { result.add(zc::mv(value)); }
  return result.finish();
}

}  // namespace zomlang::compiler::artifact
