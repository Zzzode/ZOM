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

#include "compiler/artifact/publication/executable-inspector.h"

#include "zc/core/debug.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::artifact {
namespace {

bool rangeFits(size_t offset, size_t size, size_t total) {
  return offset <= total && size <= total - offset;
}

zc::Maybe<uint16_t> u16le(zc::ArrayPtr<const uint8_t> bytes, size_t offset) {
  if (!rangeFits(offset, 2, bytes.size())) return zc::none;
  return static_cast<uint16_t>(bytes[offset]) |
         static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

zc::Maybe<uint32_t> u32le(zc::ArrayPtr<const uint8_t> bytes, size_t offset) {
  if (!rangeFits(offset, 4, bytes.size())) return zc::none;
  uint32_t result = 0;
  for (size_t index = 0; index < 4; ++index) {
    result |= static_cast<uint32_t>(bytes[offset + index]) << static_cast<uint32_t>(index * 8);
  }
  return result;
}

zc::Maybe<uint64_t> u64le(zc::ArrayPtr<const uint8_t> bytes, size_t offset) {
  if (!rangeFits(offset, 8, bytes.size())) return zc::none;
  uint64_t result = 0;
  for (size_t index = 0; index < 8; ++index) {
    result |= static_cast<uint64_t>(bytes[offset + index]) << static_cast<uint32_t>(index * 8);
  }
  return result;
}

// Extracts the NUL-terminated symbol name at `offset` within the string table.
// Returns none when the offset is out of range or the name is not NUL-terminated
// inside the table, which the caller must treat as a malformed image rather than
// silently skipping the symbol. A zero offset into a table whose first byte is
// NUL is a valid empty name, not a malformed record.
zc::Maybe<zc::ArrayPtr<const uint8_t>> symbolName(zc::ArrayPtr<const uint8_t> strings,
                                                  uint32_t offset) {
  if (offset >= strings.size()) return zc::none;
  for (size_t index = offset; index < strings.size(); ++index) {
    if (strings[index] == 0) return strings.slice(offset, index);
  }
  return zc::none;
}

bool bytesEqual(zc::ArrayPtr<const uint8_t> a, zc::ArrayPtr<const uint8_t> b) {
  if (a.size() != b.size()) return false;
  for (size_t index = 0; index < a.size(); ++index) {
    if (a[index] != b[index]) return false;
  }
  return true;
}

bool bytesStartWith(zc::ArrayPtr<const uint8_t> value, zc::ArrayPtr<const uint8_t> prefix) {
  if (value.size() < prefix.size()) return false;
  for (size_t index = 0; index < prefix.size(); ++index) {
    if (value[index] != prefix[index]) return false;
  }
  return true;
}

struct SymbolRequirements final {
  zc::ArrayPtr<const uint8_t> entry;
  zc::ArrayPtr<const zc::String> runtime;
  uint32_t entryCount = 0;
  zc::Vector<uint32_t> runtimeCount;

  SymbolRequirements(zc::ArrayPtr<const uint8_t> entry, zc::ArrayPtr<const zc::String> runtime)
      : entry(entry), runtime(runtime) {
    for (size_t index = 0; index < runtime.size(); ++index) runtimeCount.add(0);
  }

  bool isTracked(zc::ArrayPtr<const uint8_t> name) const {
    if (bytesEqual(name, entry)) return true;
    for (size_t index = 0; index < runtime.size(); ++index) {
      if (bytesEqual(name, runtime[index].asBytes())) return true;
    }
    return false;
  }

  void observe(zc::ArrayPtr<const uint8_t> name) {
    if (bytesEqual(name, entry)) ++entryCount;
    for (size_t index = 0; index < runtime.size(); ++index) {
      if (bytesEqual(name, runtime[index].asBytes())) ++runtimeCount[index];
    }
  }

  // A required symbol must be defined exactly once. Absent fails
  // MissingRequiredSymbol; a second defining occurrence (same table, or across
  // SYMTAB and DYNSYM, or a duplicate Mach-O definition) fails
  // DuplicateRequiredSymbol per RFC 0043's duplicate-required-symbol contract.
  zc::Maybe<ExecutableInspectionFailure> resolve() const {
    if (entryCount == 0) return ExecutableInspectionFailure::MissingRequiredSymbol;
    if (entryCount > 1) return ExecutableInspectionFailure::DuplicateRequiredSymbol;
    for (const uint32_t count : runtimeCount) {
      if (count == 0) return ExecutableInspectionFailure::MissingRequiredSymbol;
      if (count > 1) return ExecutableInspectionFailure::DuplicateRequiredSymbol;
    }
    return zc::none;
  }
};

/// \brief A leading magic recognised as one of the supported object formats.
enum class RecognizedFormat : uint8_t { Elf, MachO, Unknown };

RecognizedFormat recognizeFormat(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() >= 4 && bytes[0] == 0x7f && bytes[1] == 'E' && bytes[2] == 'L' &&
      bytes[3] == 'F') {
    return RecognizedFormat::Elf;
  }
  const auto magic = u32le(bytes, 0);
  if (magic != zc::none) {
    switch (ZC_REQUIRE_NONNULL(magic)) {
      case 0xfeedfacf:  // Mach-O 64-bit little-endian
      case 0xfeedface:  // Mach-O 32-bit little-endian
      case 0xcffaedfe:  // Mach-O 64-bit big-endian
      case 0xcefaedfe:  // Mach-O 32-bit big-endian
      case 0xcafebabe:  // Mach-O fat big-endian
      case 0xbebafeca:  // Mach-O fat little-endian
        return RecognizedFormat::MachO;
      default:
        break;
    }
  }
  return RecognizedFormat::Unknown;
}

// A leading magic that identifies a different supported object format is a
// format mismatch (InvalidAbi); unrecognisable or structurally broken bytes
// remain a malformed image (InvalidFact).
ExecutableInspectionFailure formatFailure(zc::ArrayPtr<const uint8_t> bytes,
                                          RecognizedFormat expected) {
  return recognizeFormat(bytes) == RecognizedFormat::Unknown || recognizeFormat(bytes) == expected
             ? ExecutableInspectionFailure::MalformedImage
             : ExecutableInspectionFailure::AbiMismatch;
}

struct ElfSection final {
  uint32_t type = 0;
  uint64_t flags = 0;
  uint64_t address = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
};

struct ElfProgramSegment final {
  uint32_t type = 0;
  uint32_t flags = 0;
  uint64_t offset = 0;
  uint64_t virtualAddress = 0;
  uint64_t fileSize = 0;
  uint64_t memorySize = 0;
};

struct MachOSection final {
  uint64_t address = 0;
  uint64_t size = 0;
  uint32_t flags = 0;
  uint32_t fileOffset = 0;
  uint64_t segmentVirtualAddress = 0;
  uint64_t segmentVirtualSize = 0;
  uint64_t segmentFileOffset = 0;
  uint64_t segmentFileSize = 0;
  bool segmentExecutable = false;
};

bool coversVirtualRange(uint64_t segmentAddress, uint64_t segmentSize, uint64_t address,
                        uint64_t size) {
  if (address < segmentAddress) return false;
  const uint64_t offset = address - segmentAddress;
  return offset < segmentSize && size <= segmentSize - offset;
}

bool coversFileRange(uint64_t segmentOffset, uint64_t segmentSize, uint64_t offset, uint64_t size) {
  if (offset < segmentOffset) return false;
  const uint64_t delta = offset - segmentOffset;
  return delta <= segmentSize && size <= segmentSize - delta;
}

zc::Maybe<ExecutableInspectionFailure> inspectElf(zc::ArrayPtr<const uint8_t> bytes,
                                                  const ExecutableInspectionProfile& profile,
                                                  zc::ArrayPtr<const uint8_t> entrySymbol) {
  constexpr size_t headerSize = 64;
  if (bytes.size() < 4 || bytes[0] != 0x7f || bytes[1] != 'E' || bytes[2] != 'L' ||
      bytes[3] != 'F') {
    return formatFailure(bytes, RecognizedFormat::Elf);
  }
  // A recognised ELF image: EI_CLASS (bitness) and EI_DATA (endianness) are ABI
  // shape, not structural corruption. The initial matrix is ELF64 little-endian,
  // so an ELF32 or big-endian ident is an ABI mismatch even when the rest of the
  // header cannot be parsed. EI_VERSION and a truncated 64-bit header remain
  // malformed.
  if (bytes.size() < 7) return ExecutableInspectionFailure::MalformedImage;
  if (bytes[4] != 2 || bytes[5] != 1) return ExecutableInspectionFailure::AbiMismatch;
  if (bytes.size() < headerSize || bytes[6] != 1) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  const auto type = u16le(bytes, 16);
  const auto machine = u16le(bytes, 18);
  const auto sectionOffset = u64le(bytes, 40);
  const auto encodedHeaderSize = u16le(bytes, 52);
  const auto sectionEntrySize = u16le(bytes, 58);
  const auto sectionCount = u16le(bytes, 60);
  if (type == zc::none || machine == zc::none || sectionOffset == zc::none ||
      encodedHeaderSize == zc::none || sectionEntrySize == zc::none || sectionCount == zc::none ||
      (ZC_REQUIRE_NONNULL(type) != 2 && ZC_REQUIRE_NONNULL(type) != 3) ||
      ZC_REQUIRE_NONNULL(encodedHeaderSize) != headerSize ||
      ZC_REQUIRE_NONNULL(sectionEntrySize) < 64 || ZC_REQUIRE_NONNULL(sectionCount) == 0) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  const uint16_t expectedMachine =
      profile.machine() == ExecutableMachine::X86_64 ? uint16_t{62} : uint16_t{183};
  if (ZC_REQUIRE_NONNULL(machine) != expectedMachine || profile.pointerWidthBits() != 64) {
    return ExecutableInspectionFailure::AbiMismatch;
  }
  const uint64_t tableSize = static_cast<uint64_t>(ZC_REQUIRE_NONNULL(sectionEntrySize)) *
                             ZC_REQUIRE_NONNULL(sectionCount);
  if (ZC_REQUIRE_NONNULL(sectionOffset) > SIZE_MAX || tableSize > SIZE_MAX ||
      !rangeFits(static_cast<size_t>(ZC_REQUIRE_NONNULL(sectionOffset)),
                 static_cast<size_t>(tableSize), bytes.size())) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  const size_t sectionTableOffset = static_cast<size_t>(ZC_REQUIRE_NONNULL(sectionOffset));
  const uint16_t sectionEntrySizeValue = ZC_REQUIRE_NONNULL(sectionEntrySize);
  const uint16_t sectionCountValue = ZC_REQUIRE_NONNULL(sectionCount);
  zc::Vector<ElfSection> sections;
  for (uint16_t sectionIndex = 0; sectionIndex < sectionCountValue; ++sectionIndex) {
    const size_t section =
        sectionTableOffset + static_cast<size_t>(sectionIndex) * sectionEntrySizeValue;
    const auto sectionType = u32le(bytes, section + 4);
    const auto sectionFlags = u64le(bytes, section + 8);
    const auto sectionAddress = u64le(bytes, section + 16);
    const auto sectionDataOffset = u64le(bytes, section + 24);
    const auto sectionSize = u64le(bytes, section + 32);
    if (sectionType == zc::none || sectionFlags == zc::none || sectionAddress == zc::none ||
        sectionDataOffset == zc::none || sectionSize == zc::none) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const uint32_t typeValue = ZC_REQUIRE_NONNULL(sectionType);
    const uint64_t flagsValue = ZC_REQUIRE_NONNULL(sectionFlags);
    const uint64_t addressValue = ZC_REQUIRE_NONNULL(sectionAddress);
    const uint64_t dataOffsetValue = ZC_REQUIRE_NONNULL(sectionDataOffset);
    const uint64_t sizeValue = ZC_REQUIRE_NONNULL(sectionSize);
    // SHT_PROGBITS with SHF_EXECINSTR is executable code; its bytes must be
    // present in the image because the inspector proves symbol definitions
    // against this section's address range.
    if (typeValue == 1 && (flagsValue & 0x4) != 0) {
      if (addressValue > UINT64_MAX - sizeValue || dataOffsetValue > SIZE_MAX ||
          sizeValue > SIZE_MAX ||
          !rangeFits(static_cast<size_t>(dataOffsetValue), static_cast<size_t>(sizeValue),
                     bytes.size())) {
        return ExecutableInspectionFailure::MalformedImage;
      }
    }
    sections.add(ElfSection{typeValue, flagsValue, addressValue, dataOffsetValue, sizeValue});
  }

  // Program headers are needed both for executable-segment coverage of tracked
  // code symbols and for the PT_INTERP check below.
  const auto programOffset = u64le(bytes, 32);
  const auto programEntrySize = u16le(bytes, 54);
  const auto programCount = u16le(bytes, 56);
  if (programOffset == zc::none || programEntrySize == zc::none || programCount == zc::none) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  if (ZC_REQUIRE_NONNULL(programCount) == 0) {
    return ExecutableInspectionFailure::InterpreterMismatch;
  }
  if (ZC_REQUIRE_NONNULL(programEntrySize) < 56 || ZC_REQUIRE_NONNULL(programOffset) > SIZE_MAX) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  const size_t programOffsetValue = static_cast<size_t>(ZC_REQUIRE_NONNULL(programOffset));
  const size_t programEntrySizeValue = ZC_REQUIRE_NONNULL(programEntrySize);
  const uint16_t programCountValue = ZC_REQUIRE_NONNULL(programCount);
  const uint64_t programTableSize =
      static_cast<uint64_t>(programEntrySizeValue) * programCountValue;
  if (programTableSize > SIZE_MAX ||
      !rangeFits(programOffsetValue, static_cast<size_t>(programTableSize), bytes.size())) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  zc::Vector<ElfProgramSegment> segments;
  for (uint16_t index = 0; index < programCountValue; ++index) {
    const size_t entry = programOffsetValue + static_cast<size_t>(index) * programEntrySizeValue;
    const auto segmentType = u32le(bytes, entry);
    const auto segmentFlags = u32le(bytes, entry + 4);
    const auto segmentOffset = u64le(bytes, entry + 8);
    const auto segmentAddress = u64le(bytes, entry + 16);
    const auto segmentFileSize = u64le(bytes, entry + 32);
    const auto segmentMemorySize = u64le(bytes, entry + 40);
    if (segmentType == zc::none || segmentFlags == zc::none || segmentOffset == zc::none ||
        segmentAddress == zc::none || segmentFileSize == zc::none ||
        segmentMemorySize == zc::none) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const uint32_t typeValue = ZC_REQUIRE_NONNULL(segmentType);
    const uint32_t flagsValue = ZC_REQUIRE_NONNULL(segmentFlags);
    const uint64_t offsetValue = ZC_REQUIRE_NONNULL(segmentOffset);
    const uint64_t addressValue = ZC_REQUIRE_NONNULL(segmentAddress);
    const uint64_t fileSizeValue = ZC_REQUIRE_NONNULL(segmentFileSize);
    const uint64_t memorySizeValue = ZC_REQUIRE_NONNULL(segmentMemorySize);
    if (typeValue == 1 /* PT_LOAD */) {
      if (fileSizeValue > memorySizeValue || offsetValue > SIZE_MAX || fileSizeValue > SIZE_MAX ||
          !rangeFits(static_cast<size_t>(offsetValue), static_cast<size_t>(fileSizeValue),
                     bytes.size()) ||
          addressValue > UINT64_MAX - memorySizeValue) {
        return ExecutableInspectionFailure::MalformedImage;
      }
    }
    segments.add(ElfProgramSegment{typeValue, flagsValue, offsetValue, addressValue, fileSizeValue,
                                   memorySizeValue});
  }

  SymbolRequirements requirements(entrySymbol, profile.requiredRuntimeSymbols());
  for (uint16_t sectionIndex = 0; sectionIndex < sectionCountValue; ++sectionIndex) {
    const auto& symbolSection = sections[sectionIndex];
    if (symbolSection.type != 2 && symbolSection.type != 11) { continue; }
    const size_t headerOffset =
        sectionTableOffset + static_cast<size_t>(sectionIndex) * sectionEntrySizeValue;
    const auto stringIndex = u32le(bytes, headerOffset + 40);
    const auto symbolEntrySize = u64le(bytes, headerOffset + 56);
    if (stringIndex == zc::none || symbolEntrySize == zc::none ||
        ZC_REQUIRE_NONNULL(symbolEntrySize) < 24 ||
        symbolSection.size % ZC_REQUIRE_NONNULL(symbolEntrySize) != 0 ||
        ZC_REQUIRE_NONNULL(stringIndex) >= sectionCountValue || symbolSection.offset > SIZE_MAX ||
        symbolSection.size > SIZE_MAX ||
        !rangeFits(static_cast<size_t>(symbolSection.offset),
                   static_cast<size_t>(symbolSection.size), bytes.size())) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const auto& stringSection = sections[ZC_REQUIRE_NONNULL(stringIndex)];
    if (stringSection.type != 3 || stringSection.offset > SIZE_MAX ||
        stringSection.size > SIZE_MAX ||
        !rangeFits(static_cast<size_t>(stringSection.offset),
                   static_cast<size_t>(stringSection.size), bytes.size())) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const auto strings =
        bytes.slice(static_cast<size_t>(stringSection.offset),
                    static_cast<size_t>(stringSection.offset + stringSection.size));
    const uint64_t entrySize = ZC_REQUIRE_NONNULL(symbolEntrySize);
    const uint64_t count = symbolSection.size / entrySize;
    for (uint64_t index = 0; index < count; ++index) {
      const size_t symbol = static_cast<size_t>(symbolSection.offset + index * entrySize);
      const auto name = u32le(bytes, symbol);
      const auto sectionNumber = u16le(bytes, symbol + 6);
      const auto symbolValue = u64le(bytes, symbol + 8);
      const auto symbolSize = u64le(bytes, symbol + 16);
      if (name == zc::none || sectionNumber == zc::none || symbolValue == zc::none ||
          symbolSize == zc::none) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      // Every symbol table record's name offset is bounded and NUL-terminated
      // inside the string table before any binding/section classification; an
      // out-of-range or unterminated name is a malformed image regardless of
      // whether the symbol is a match candidate (offset 0 is a valid empty name).
      zc::Maybe<zc::ArrayPtr<const uint8_t>> resolvedName =
          symbolName(strings, ZC_REQUIRE_NONNULL(name));
      if (resolvedName == zc::none) return ExecutableInspectionFailure::MalformedImage;
      const zc::ArrayPtr<const uint8_t> symbolBytes = ZC_REQUIRE_NONNULL(resolvedName);
      const uint8_t binding = bytes[symbol + 4] >> 4;
      const uint8_t symbolType = bytes[symbol + 4] & 0x0f;
      const bool globalOrWeak = binding == 1 || binding == 2;
      if (ZC_REQUIRE_NONNULL(sectionNumber) == 0) {
        // An undefined (SHN_UNDEF) global/weak symbol whose name is in the ZOM
        // runtime ABI domain is an unresolved runtime reference; a plain external
        // import (a C library symbol) is allowed.
        if (globalOrWeak &&
            bytesStartWith(symbolBytes, profile.runtimeReferenceDomain().asBytes())) {
          return ExecutableInspectionFailure::UnresolvedRuntimeReference;
        }
        continue;
      }
      if (!globalOrWeak) continue;
      if (!requirements.isTracked(symbolBytes)) continue;
      const uint16_t sectionNumberValue = ZC_REQUIRE_NONNULL(sectionNumber);
      if (sectionNumberValue >= sectionCountValue) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      const auto& targetSection = sections[sectionNumberValue];
      if (targetSection.type != 1 || (targetSection.flags & 0x6) != 0x6 ||
          symbolType != 2 /* STT_FUNC */) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      const uint64_t value = ZC_REQUIRE_NONNULL(symbolValue);
      const uint64_t symbolSizeValue = ZC_REQUIRE_NONNULL(symbolSize);
      if (value < targetSection.address) { return ExecutableInspectionFailure::MalformedImage; }
      const uint64_t offsetInSection = value - targetSection.address;
      if (offsetInSection >= targetSection.size ||
          symbolSizeValue > targetSection.size - offsetInSection) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      bool mapped = false;
      for (const auto& segment : segments) {
        if (segment.type != 1 || (segment.flags & 0x1) == 0) continue;
        if (!coversVirtualRange(segment.virtualAddress, segment.memorySize, targetSection.address,
                                targetSection.size) ||
            !coversFileRange(segment.offset, segment.fileSize, targetSection.offset,
                             targetSection.size)) {
          continue;
        }
        const uint64_t sectionVirtualDelta = targetSection.address - segment.virtualAddress;
        const uint64_t sectionFileDelta = targetSection.offset - segment.offset;
        if (sectionVirtualDelta != sectionFileDelta) continue;
        if (!coversVirtualRange(segment.virtualAddress, segment.memorySize, value,
                                symbolSizeValue) ||
            value < segment.virtualAddress) {
          continue;
        }
        const uint64_t symbolVirtualDelta = value - segment.virtualAddress;
        if (symbolVirtualDelta > segment.fileSize ||
            symbolSizeValue > segment.fileSize - symbolVirtualDelta) {
          continue;
        }
        const uint64_t symbolFileOffset = segment.offset + symbolVirtualDelta;
        if (!coversFileRange(segment.offset, segment.fileSize, symbolFileOffset, symbolSizeValue)) {
          continue;
        }
        mapped = true;
        break;
      }
      if (!mapped) { return ExecutableInspectionFailure::MalformedImage; }
      requirements.observe(symbolBytes);
    }
  }
  if (auto failure = requirements.resolve(); failure != zc::none) { return failure; }
  // Verify the ELF program interpreter (PT_INTERP) names the exact verified
  // dynamic linker path recorded by the link plan.
  bool foundInterpreter = false;
  for (const auto& segment : segments) {
    if (segment.type != 3) continue;  // PT_INTERP
    if (foundInterpreter) { return ExecutableInspectionFailure::InterpreterMismatch; }
    foundInterpreter = true;
    if (segment.offset > SIZE_MAX || segment.fileSize > SIZE_MAX ||
        !rangeFits(static_cast<size_t>(segment.offset), static_cast<size_t>(segment.fileSize),
                   bytes.size())) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const auto expected = profile.requiredInterpreterPath();
    if (segment.fileSize != expected.size() + 1) {
      return ExecutableInspectionFailure::InterpreterMismatch;
    }
    const auto interpreter = bytes.slice(static_cast<size_t>(segment.offset),
                                         static_cast<size_t>(segment.offset + segment.fileSize));
    if (interpreter[expected.size()] != 0 ||
        !bytesEqual(interpreter.first(expected.size()), expected.asBytes())) {
      return ExecutableInspectionFailure::InterpreterMismatch;
    }
  }
  if (!foundInterpreter) { return ExecutableInspectionFailure::InterpreterMismatch; }
  return zc::none;
}

zc::Maybe<ExecutableInspectionFailure> inspectMachO(zc::ArrayPtr<const uint8_t> bytes,
                                                    const ExecutableInspectionProfile& profile,
                                                    zc::ArrayPtr<const uint8_t> entrySymbol) {
  constexpr uint32_t magic64 = 0xfeedfacf;
  constexpr uint32_t executableType = 2;
  constexpr uint32_t symbolTableCommand = 2;
  constexpr uint32_t segmentCommand = 0x19;
  const auto magic = u32le(bytes, 0);
  if (bytes.size() >= 4 && magic != zc::none) {
    switch (ZC_REQUIRE_NONNULL(magic)) {
      case 0xfeedface:  // 32-bit Mach-O little-endian: recognised format, wrong bitness
      case 0xcefaedfe:  // 32-bit Mach-O big-endian
      case 0xcffaedfe:  // 64-bit Mach-O big-endian: recognised format, wrong endianness
        return ExecutableInspectionFailure::AbiMismatch;
      default:
        break;
    }
  }
  if (bytes.size() < 32 || u32le(bytes, 0) != magic64) {
    return formatFailure(bytes, RecognizedFormat::MachO);
  }
  const auto cpu = u32le(bytes, 4);
  const auto fileType = u32le(bytes, 12);
  const auto commandCount = u32le(bytes, 16);
  const auto commandBytes = u32le(bytes, 20);
  if (cpu == zc::none || fileType == zc::none || commandCount == zc::none ||
      commandBytes == zc::none || ZC_REQUIRE_NONNULL(fileType) != executableType ||
      !rangeFits(32, ZC_REQUIRE_NONNULL(commandBytes), bytes.size())) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  const uint32_t expectedCpu =
      profile.machine() == ExecutableMachine::X86_64 ? 0x01000007u : 0x0100000cu;
  if (ZC_REQUIRE_NONNULL(cpu) != expectedCpu || profile.pointerWidthBits() != 64) {
    return ExecutableInspectionFailure::AbiMismatch;
  }

  // The inspector owns the target-format entry projection: the link plan records
  // the entry point as its raw logical name (for example `zom` or `_start`), and
  // Mach-O prepends a single leading underscore to C-level symbols in the symbol
  // table (`zom` -> `_zom`). Project the raw entry into the Mach-O spelling once,
  // here, before matching. Required runtime symbols are NOT projected: the plan
  // already records them in the target's raw table spelling (ELF `__zom_...`,
  // Mach-O `___zom_...`), so a second prefix would double the underscore.
  auto projectedEntry = zc::heapArray<uint8_t>(entrySymbol.size() + 1);
  projectedEntry[0] = static_cast<uint8_t>('_');
  for (size_t index = 0; index < entrySymbol.size(); ++index) {
    projectedEntry[index + 1] = entrySymbol[index];
  }
  SymbolRequirements requirements(projectedEntry.asPtr(), profile.requiredRuntimeSymbols());
  zc::Vector<MachOSection> sections;
  bool foundSymbolTable = false;
  uint32_t symbolOffsetValue = 0;
  uint32_t symbolCountValue = 0;
  uint32_t stringOffsetValue = 0;
  uint32_t stringSizeValue = 0;
  size_t commandOffset = 32;
  for (uint32_t index = 0; index < ZC_REQUIRE_NONNULL(commandCount); ++index) {
    const auto command = u32le(bytes, commandOffset);
    const auto commandSize = u32le(bytes, commandOffset + 4);
    if (command == zc::none || commandSize == zc::none || ZC_REQUIRE_NONNULL(commandSize) < 8 ||
        !rangeFits(commandOffset, ZC_REQUIRE_NONNULL(commandSize), bytes.size())) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    if (ZC_REQUIRE_NONNULL(command) == segmentCommand) {
      const uint32_t sizeValue = ZC_REQUIRE_NONNULL(commandSize);
      if (sizeValue < 72) return ExecutableInspectionFailure::MalformedImage;
      const auto sectionCount = u32le(bytes, commandOffset + 64);
      const auto segmentAddress = u64le(bytes, commandOffset + 24);
      const auto segmentMemorySize = u64le(bytes, commandOffset + 32);
      const auto segmentFileOffset = u64le(bytes, commandOffset + 40);
      const auto segmentFileSize = u64le(bytes, commandOffset + 48);
      const auto initialProtection = u32le(bytes, commandOffset + 60);
      if (sectionCount == zc::none || segmentAddress == zc::none || segmentMemorySize == zc::none ||
          segmentFileOffset == zc::none || segmentFileSize == zc::none ||
          initialProtection == zc::none ||
          ZC_REQUIRE_NONNULL(segmentAddress) > UINT64_MAX - ZC_REQUIRE_NONNULL(segmentMemorySize) ||
          ZC_REQUIRE_NONNULL(segmentFileOffset) > SIZE_MAX ||
          ZC_REQUIRE_NONNULL(segmentFileSize) > SIZE_MAX ||
          !rangeFits(static_cast<size_t>(ZC_REQUIRE_NONNULL(segmentFileOffset)),
                     static_cast<size_t>(ZC_REQUIRE_NONNULL(segmentFileSize)), bytes.size())) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      const uint64_t sectionTableBytes = 80ULL * ZC_REQUIRE_NONNULL(sectionCount);
      if (static_cast<uint64_t>(sizeValue) < 72 + sectionTableBytes) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      const bool segmentExecutable = (ZC_REQUIRE_NONNULL(initialProtection) & 0x4) != 0;
      for (uint32_t sectionIndex = 0; sectionIndex < ZC_REQUIRE_NONNULL(sectionCount);
           ++sectionIndex) {
        const size_t section = commandOffset + 72 + static_cast<size_t>(sectionIndex) * 80;
        const auto address = u64le(bytes, section + 32);
        const auto size = u64le(bytes, section + 40);
        const auto fileOffset = u32le(bytes, section + 48);
        const auto flags = u32le(bytes, section + 64);
        if (address == zc::none || size == zc::none || fileOffset == zc::none ||
            flags == zc::none ||
            ZC_REQUIRE_NONNULL(address) > UINT64_MAX - ZC_REQUIRE_NONNULL(size)) {
          return ExecutableInspectionFailure::MalformedImage;
        }
        sections.add(MachOSection{
            ZC_REQUIRE_NONNULL(address), ZC_REQUIRE_NONNULL(size), ZC_REQUIRE_NONNULL(flags),
            ZC_REQUIRE_NONNULL(fileOffset), ZC_REQUIRE_NONNULL(segmentAddress),
            ZC_REQUIRE_NONNULL(segmentMemorySize), ZC_REQUIRE_NONNULL(segmentFileOffset),
            ZC_REQUIRE_NONNULL(segmentFileSize), segmentExecutable});
      }
    } else if (ZC_REQUIRE_NONNULL(command) == symbolTableCommand) {
      if (foundSymbolTable || ZC_REQUIRE_NONNULL(commandSize) < 24) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      foundSymbolTable = true;
      const auto symbolOffset = u32le(bytes, commandOffset + 8);
      const auto symbolCount = u32le(bytes, commandOffset + 12);
      const auto stringOffset = u32le(bytes, commandOffset + 16);
      const auto stringSize = u32le(bytes, commandOffset + 20);
      if (symbolOffset == zc::none || symbolCount == zc::none || stringOffset == zc::none ||
          stringSize == zc::none ||
          !rangeFits(ZC_REQUIRE_NONNULL(symbolOffset),
                     static_cast<size_t>(ZC_REQUIRE_NONNULL(symbolCount)) * 16, bytes.size()) ||
          !rangeFits(ZC_REQUIRE_NONNULL(stringOffset), ZC_REQUIRE_NONNULL(stringSize),
                     bytes.size())) {
        return ExecutableInspectionFailure::MalformedImage;
      }
      symbolOffsetValue = ZC_REQUIRE_NONNULL(symbolOffset);
      symbolCountValue = ZC_REQUIRE_NONNULL(symbolCount);
      stringOffsetValue = ZC_REQUIRE_NONNULL(stringOffset);
      stringSizeValue = ZC_REQUIRE_NONNULL(stringSize);
    }
    commandOffset += ZC_REQUIRE_NONNULL(commandSize);
  }
  if (commandOffset != 32 + ZC_REQUIRE_NONNULL(commandBytes) || !foundSymbolTable) {
    return ExecutableInspectionFailure::MalformedImage;
  }
  const auto strings =
      bytes.slice(stringOffsetValue, static_cast<size_t>(stringOffsetValue) + stringSizeValue);
  for (uint32_t symbolIndex = 0; symbolIndex < symbolCountValue; ++symbolIndex) {
    const size_t symbol = static_cast<size_t>(symbolOffsetValue) + symbolIndex * 16;
    const auto name = u32le(bytes, symbol);
    const auto symbolValue = u64le(bytes, symbol + 8);
    if (name == zc::none || symbolValue == zc::none) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const uint8_t type = bytes[symbol + 4];
    const uint8_t section = bytes[symbol + 5];
    // Every nlist record's name offset is bounded and NUL-terminated inside
    // the string table before any type classification; an out-of-range or
    // unterminated n_strx is a malformed image regardless of the symbol's
    // role (offset 0 is a valid empty name).
    zc::Maybe<zc::ArrayPtr<const uint8_t>> resolvedName =
        symbolName(strings, ZC_REQUIRE_NONNULL(name));
    if (resolvedName == zc::none) return ExecutableInspectionFailure::MalformedImage;
    const zc::ArrayPtr<const uint8_t> symbolBytes = ZC_REQUIRE_NONNULL(resolvedName);
    if ((type & 0xe0) != 0) continue;          // STAB debug entry
    const bool external = (type & 0x01) != 0;  // N_EXT
    const uint8_t symbolType = type & 0x0e;    // N_TYPE
    if (symbolType == 0) {
      // N_UNDF: an undefined external symbol in the ZOM runtime ABI domain is
      // an unresolved runtime reference; a plain external import is allowed.
      if (external && bytesStartWith(symbolBytes, profile.runtimeReferenceDomain().asBytes())) {
        return ExecutableInspectionFailure::UnresolvedRuntimeReference;
      }
      continue;
    }
    if (!external || section == 0) continue;
    if (!requirements.isTracked(symbolBytes)) continue;
    if (symbolType != 0x0e || static_cast<size_t>(section) > sections.size()) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const auto& targetSection = sections[section - 1];
    // S_ATTR_PURE_INSTRUCTIONS (0x80000000) and S_ATTR_SOME_INSTRUCTIONS
    // (0x00000400) mark executable code; section type zero is S_REGULAR.
    if ((targetSection.flags & 0x80000400u) == 0 || (targetSection.flags & 0xffu) != 0) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const uint64_t value = ZC_REQUIRE_NONNULL(symbolValue);
    if (value < targetSection.address || value - targetSection.address >= targetSection.size) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    if (!targetSection.segmentExecutable) { return ExecutableInspectionFailure::MalformedImage; }
    if (!coversVirtualRange(targetSection.segmentVirtualAddress, targetSection.segmentVirtualSize,
                            targetSection.address, targetSection.size) ||
        !coversFileRange(targetSection.segmentFileOffset, targetSection.segmentFileSize,
                         targetSection.fileOffset, targetSection.size)) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const uint64_t sectionVirtualDelta =
        targetSection.address - targetSection.segmentVirtualAddress;
    const uint64_t sectionFileDelta = targetSection.fileOffset - targetSection.segmentFileOffset;
    if (sectionVirtualDelta != sectionFileDelta) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    const uint64_t sectionFileOffset = targetSection.fileOffset;
    if (targetSection.size > SIZE_MAX ||
        !rangeFits(static_cast<size_t>(sectionFileOffset), static_cast<size_t>(targetSection.size),
                   bytes.size())) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    if (value < targetSection.segmentVirtualAddress ||
        value - targetSection.segmentVirtualAddress > targetSection.segmentFileSize) {
      return ExecutableInspectionFailure::MalformedImage;
    }
    requirements.observe(symbolBytes);
  }
  return requirements.resolve();
}

}  // namespace

zc::Maybe<ExecutableInspectionFailure> ExecutableImageInspector::inspect(
    zc::ArrayPtr<const uint8_t> bytes, const ExecutableInspectionProfile& profile,
    zc::ArrayPtr<const uint8_t> entrySymbol) {
  switch (profile.objectFormat()) {
    case target::ObjectFormat::Elf:
      return inspectElf(bytes, profile, entrySymbol);
    case target::ObjectFormat::MachO:
      return inspectMachO(bytes, profile, entrySymbol);
    case target::ObjectFormat::Coff:
    case target::ObjectFormat::Wasm:
      return ExecutableInspectionFailure::AbiMismatch;
  }
  return ExecutableInspectionFailure::MalformedImage;
}

}  // namespace zomlang::compiler::artifact
