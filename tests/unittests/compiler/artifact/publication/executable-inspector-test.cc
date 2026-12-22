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

#include "zc/ztest/test.h"

namespace zomlang::compiler::artifact {
namespace {

void put16(zc::ArrayPtr<uint8_t> bytes, size_t offset, uint16_t value) {
  bytes[offset] = static_cast<uint8_t>(value);
  bytes[offset + 1] = static_cast<uint8_t>(value >> 8);
}

void put32(zc::ArrayPtr<uint8_t> bytes, size_t offset, uint32_t value) {
  for (size_t index = 0; index < 4; ++index) {
    bytes[offset + index] = static_cast<uint8_t>(value >> static_cast<uint32_t>(index * 8));
  }
}

void put64(zc::ArrayPtr<uint8_t> bytes, size_t offset, uint64_t value) {
  for (size_t index = 0; index < 8; ++index) {
    bytes[offset + index] = static_cast<uint8_t>(value >> static_cast<uint32_t>(index * 8));
  }
}

zc::Array<zc::String> runtimeSymbols(target::ObjectFormat format) {
  auto result = zc::heapArrayBuilder<zc::String>(1);
  // The required runtime symbol is recorded in the target's raw symbol-table
  // spelling: ELF `__zom_runtime`, Mach-O's leading-underscore `___zom_runtime`.
  result.add(format == target::ObjectFormat::Elf ? zc::str("__zom_runtime")
                                                 : zc::str("___zom_runtime"));
  return result.finish();
}

zc::StringPtr runtimeDomain(target::ObjectFormat format) {
  return format == target::ObjectFormat::Elf ? "__zom_"_zc : "___zom_"_zc;
}

zc::String requiredInterpreter(target::ObjectFormat format) {
  return format == target::ObjectFormat::Elf ? zc::heapString("/lib/ld.so") : zc::String();
}

ExecutableInspectionProfile profile(target::ObjectFormat format, ExecutableMachine machine) {
  return ZC_REQUIRE_NONNULL(ExecutableInspectionProfile::make(
      format, machine, 64, runtimeSymbols(format), zc::str(runtimeDomain(format)),
      requiredInterpreter(format)));
}

constexpr size_t kElfSectionTable = 64;
constexpr size_t kElfTextHeader = kElfSectionTable + 64;
constexpr size_t kElfSymtabHeader = kElfSectionTable + 128;
constexpr size_t kElfStrtabHeader = kElfSectionTable + 192;
constexpr size_t kElfSymtabData = 320;
constexpr size_t kElfStrtabData = 392;
constexpr size_t kElfStrtabSize = 32;
constexpr size_t kElfTextData = 432;
constexpr size_t kElfProgramHeader = 464;
constexpr size_t kElfInterpreter = 576;
constexpr uint64_t kElfTextAddress = 0x1000;
constexpr size_t kElfSymbolEntrySize = 24;

void writeElfHeader(zc::ArrayPtr<uint8_t> bytes, size_t sectionCount, size_t programHeaderOffset) {
  bytes[0] = 0x7f;
  bytes[1] = 'E';
  bytes[2] = 'L';
  bytes[3] = 'F';
  bytes[4] = 2;
  bytes[5] = 1;
  bytes[6] = 1;
  put16(bytes, 16, 2);
  put16(bytes, 18, 62);
  put64(bytes, 32, programHeaderOffset);
  put64(bytes, 40, kElfSectionTable);
  put16(bytes, 52, 64);
  put16(bytes, 54, 56);
  put16(bytes, 56, 2);
  put16(bytes, 58, 64);
  put16(bytes, 60, static_cast<uint16_t>(sectionCount));
}

void writeElfTextSection(zc::ArrayPtr<uint8_t> bytes) {
  put32(bytes, kElfTextHeader + 4, 1);    // SHT_PROGBITS
  put64(bytes, kElfTextHeader + 8, 0x6);  // SHF_ALLOC | SHF_EXECINSTR
  put64(bytes, kElfTextHeader + 16, kElfTextAddress);
  put64(bytes, kElfTextHeader + 24, kElfTextData);
  put64(bytes, kElfTextHeader + 32, 32);
  put64(bytes, kElfTextHeader + 48, 16);
}

void writeElfProgramHeader(zc::ArrayPtr<uint8_t> bytes, size_t offset, uint32_t type,
                           uint32_t flags, uint64_t fileOffset, uint64_t virtualAddress,
                           uint64_t fileSize, uint64_t memorySize) {
  put32(bytes, offset, type);
  put32(bytes, offset + 4, flags);
  put64(bytes, offset + 8, fileOffset);
  put64(bytes, offset + 16, virtualAddress);
  put64(bytes, offset + 24, virtualAddress);
  put64(bytes, offset + 32, fileSize);
  put64(bytes, offset + 40, memorySize);
  put64(bytes, offset + 48, 16);
}

void writeElfSymbol(zc::ArrayPtr<uint8_t> bytes, size_t symbolOffset, uint32_t name, uint8_t info,
                    uint16_t section, uint64_t value, uint64_t size) {
  put32(bytes, symbolOffset, name);
  bytes[symbolOffset + 4] = info;
  put16(bytes, symbolOffset + 6, section);
  put64(bytes, symbolOffset + 8, value);
  put64(bytes, symbolOffset + 16, size);
}

zc::Array<uint8_t> elfFixture() {
  auto bytes = zc::heapArray<uint8_t>(608, uint8_t{0});
  writeElfHeader(bytes, 4, kElfProgramHeader);
  writeElfProgramHeader(bytes, kElfProgramHeader, 3, 4, kElfInterpreter, 0, 11, 11);
  writeElfProgramHeader(bytes, kElfProgramHeader + 56, 1, 5, kElfTextData, kElfTextAddress, 32, 32);
  constexpr char interpreter[] = "/lib/ld.so";
  for (size_t index = 0; index < sizeof(interpreter); ++index) {
    bytes[kElfInterpreter + index] = static_cast<uint8_t>(interpreter[index]);
  }
  writeElfTextSection(bytes);

  put32(bytes, kElfSymtabHeader + 4, 2);
  put64(bytes, kElfSymtabHeader + 24, kElfSymtabData);
  put64(bytes, kElfSymtabHeader + 32, 72);
  put32(bytes, kElfSymtabHeader + 40, 3);
  put64(bytes, kElfSymtabHeader + 56, kElfSymbolEntrySize);

  put32(bytes, kElfStrtabHeader + 4, 3);
  put64(bytes, kElfStrtabHeader + 24, kElfStrtabData);
  put64(bytes, kElfStrtabHeader + 32, kElfStrtabSize);

  // Entry `zom` at name offset 1 and runtime `__zom_runtime` at offset 5, both
  // defined STT_FUNC symbols in the executable .text section.
  writeElfSymbol(bytes, kElfSymtabData + kElfSymbolEntrySize, 1, 0x12, 1, kElfTextAddress, 16);
  writeElfSymbol(bytes, kElfSymtabData + 2 * kElfSymbolEntrySize, 5, 0x12, 1, kElfTextAddress + 16,
                 16);

  constexpr char strings[] = "\0zom\0__zom_runtime\0";
  for (size_t index = 0; index < sizeof(strings) - 1; ++index) {
    bytes[kElfStrtabData + index] = static_cast<uint8_t>(strings[index]);
  }
  return bytes;
}

constexpr size_t kMachOSegmentCommand = 32;
constexpr size_t kMachOSymtabCommand = 32 + 152;
constexpr size_t kMachOSymbols = 208;
constexpr size_t kMachOStrings = 240;
constexpr size_t kMachOCodeOffset = 272;
constexpr size_t kMachOStringTableSize = 32;
constexpr uint64_t kMachOTextAddress = 0x1000;
constexpr uint64_t kMachOTextSize = 0x40;
constexpr size_t kMachOImageSize = 384;

void writeMachOSegment(zc::ArrayPtr<uint8_t> bytes, uint64_t sectionAddress, uint64_t sectionSize,
                       size_t sectionOffset) {
  put32(bytes, kMachOSegmentCommand, 0x19);  // LC_SEGMENT_64
  put32(bytes, kMachOSegmentCommand + 4, 152);
  constexpr char segmentName[] = "__TEXT";
  for (size_t index = 0; index < sizeof(segmentName) - 1; ++index) {
    bytes[kMachOSegmentCommand + 8 + index] = static_cast<uint8_t>(segmentName[index]);
  }
  put64(bytes, kMachOSegmentCommand + 24, sectionAddress - sectionOffset);
  put64(bytes, kMachOSegmentCommand + 32, 0x1000);
  put64(bytes, kMachOSegmentCommand + 40, 0);
  put64(bytes, kMachOSegmentCommand + 48, bytes.size());
  put32(bytes, kMachOSegmentCommand + 56, 5);
  put32(bytes, kMachOSegmentCommand + 60, 5);
  put32(bytes, kMachOSegmentCommand + 64, 1);
  put32(bytes, kMachOSegmentCommand + 68, 0);
  constexpr size_t section = kMachOSegmentCommand + 72;
  constexpr char sectionName[] = "__text";
  for (size_t index = 0; index < sizeof(sectionName) - 1; ++index) {
    bytes[section + index] = static_cast<uint8_t>(sectionName[index]);
  }
  for (size_t index = 0; index < sizeof(segmentName) - 1; ++index) {
    bytes[section + 16 + index] = static_cast<uint8_t>(segmentName[index]);
  }
  put64(bytes, section + 32, sectionAddress);
  put64(bytes, section + 40, sectionSize);
  put32(bytes, section + 48, static_cast<uint32_t>(sectionOffset));
  put32(bytes, section + 52, 4);
  put32(bytes, section + 64, 0x80000400u);  // S_ATTR_PURE_INSTRUCTIONS
}

void writeMachOHeader(zc::ArrayPtr<uint8_t> bytes, uint32_t symbolCount, size_t stringOffset,
                      uint32_t stringSize, size_t codeOffset) {
  put32(bytes, 0, 0xfeedfacf);
  put32(bytes, 4, 0x01000007);
  put32(bytes, 12, 2);
  put32(bytes, 16, 2);
  put32(bytes, 20, 176);
  writeMachOSegment(bytes, kMachOTextAddress, kMachOTextSize, codeOffset);
  put32(bytes, kMachOSymtabCommand, 2);
  put32(bytes, kMachOSymtabCommand + 4, 24);
  put32(bytes, kMachOSymtabCommand + 8, static_cast<uint32_t>(kMachOSymbols));
  put32(bytes, kMachOSymtabCommand + 12, symbolCount);
  put32(bytes, kMachOSymtabCommand + 16, static_cast<uint32_t>(stringOffset));
  put32(bytes, kMachOSymtabCommand + 20, stringSize);
}

void writeMachOSymbol(zc::ArrayPtr<uint8_t> bytes, size_t symbolOffset, uint32_t name, uint8_t type,
                      uint8_t section, uint64_t value) {
  put32(bytes, symbolOffset, name);
  bytes[symbolOffset + 4] = type;
  bytes[symbolOffset + 5] = section;
  put64(bytes, symbolOffset + 8, value);
}

zc::Array<uint8_t> machOFixture() {
  auto bytes = zc::heapArray<uint8_t>(kMachOImageSize, uint8_t{0});
  writeMachOHeader(bytes, 2, kMachOStrings, kMachOStringTableSize, kMachOCodeOffset);
  // Entry `_zom` at string offset 1; runtime `___zom_runtime` at offset 6, both
  // in the Mach-O raw (leading-underscore) spelling and defined in __text.
  writeMachOSymbol(bytes, kMachOSymbols, 1, 0x0f, 1, kMachOTextAddress);
  writeMachOSymbol(bytes, kMachOSymbols + 16, 6, 0x0f, 1, kMachOTextAddress + 16);

  constexpr char strings[] = "\0_zom\0___zom_runtime\0";
  for (size_t index = 0; index < sizeof(strings) - 1; ++index) {
    bytes[kMachOStrings + index] = static_cast<uint8_t>(strings[index]);
  }
  return bytes;
}

zc::Array<uint8_t> machOThreeSymbolFixture(const char* strings, size_t stringLength,
                                           uint32_t thirdName, uint8_t thirdType,
                                           uint8_t thirdSection, uint64_t thirdValue) {
  constexpr size_t kStringOffset = kMachOSymbols + 3 * 16;
  constexpr size_t kCodeOffset = 320;
  auto bytes = zc::heapArray<uint8_t>(512, uint8_t{0});
  writeMachOHeader(bytes, 3, kStringOffset, static_cast<uint32_t>(stringLength), kCodeOffset);
  writeMachOSymbol(bytes, kMachOSymbols, 1, 0x0f, 1, kMachOTextAddress);
  writeMachOSymbol(bytes, kMachOSymbols + 16, 6, 0x0f, 1, kMachOTextAddress + 16);
  writeMachOSymbol(bytes, kMachOSymbols + 32, thirdName, thirdType, thirdSection, thirdValue);
  for (size_t index = 0; index < stringLength; ++index) {
    bytes[kStringOffset + index] = static_cast<uint8_t>(strings[index]);
  }
  return bytes;
}

constexpr uint8_t entryBytes[] = {'z', 'o', 'm'};
// The caller passes the raw logical entry name for every target; the inspector
// projects it into the Mach-O leading-underscore spelling (`zom` -> `_zom`)
// before matching the fixture's `_zom` nlist entry.
constexpr uint8_t machOEntryBytes[] = {'z', 'o', 'm'};
constexpr uint8_t machOPreMangledEntryBytes[] = {'_', 'z', 'o', 'm'};

}  // namespace

ZC_TEST("Executable inspector accepts a bounded ELF64 image with required symbols") {
  auto bytes = elfFixture();
  auto result = ExecutableImageInspector::inspect(
      bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
      zc::arrayPtr(entryBytes, 3));
  ZC_EXPECT(result == zc::none);
}

ZC_TEST("Native inspection requires a defined managed allocator entry on ELF and Mach-O") {
  for (const auto format : {target::ObjectFormat::Elf, target::ObjectFormat::MachO}) {
    const bool elf = format == target::ObjectFormat::Elf;
    auto bytes = elf ? elfFixture() : machOFixture();
    const auto symbol = elf ? "__zom_heap_alloc"_zc : "___zom_heap_alloc"_zc;
    auto required = zc::heapArrayBuilder<zc::String>(1);
    required.add(zc::str(symbol));
    auto inspection = ExecutableInspectionProfile::make(
        format, ExecutableMachine::X86_64, 64, required.finish(), zc::str(runtimeDomain(format)),
        requiredInterpreter(format));
    const auto inspect = [&]() {
      return ExecutableImageInspector::inspect(bytes.asPtr(), ZC_REQUIRE_NONNULL(inspection),
                                               zc::arrayPtr(entryBytes, 3));
    };
    ZC_EXPECT(inspect() == ExecutableInspectionFailure::MissingRequiredSymbol);
    const size_t name = elf ? kElfStrtabData + 5 : kMachOStrings + 6;
    for (size_t i = 0; i < symbol.size(); ++i) bytes[name + i] = static_cast<uint8_t>(symbol[i]);
    bytes[name + symbol.size()] = 0;
    ZC_EXPECT(inspect() == zc::none);
    if (elf) {
      put16(bytes, kElfSymtabData + 48 + 6, 0);
    } else {
      bytes[kMachOSymbols + 16 + 4] = 0x01;
      bytes[kMachOSymbols + 16 + 5] = 0;
    }
    ZC_EXPECT(inspect() == ExecutableInspectionFailure::UnresolvedRuntimeReference);
  }
}

ZC_TEST("Executable inspector rejects an ELF PT_INTERP mismatch") {
  auto bytes = elfFixture();
  bytes[kElfInterpreter + 1] = 'X';
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::InterpreterMismatch);

  bytes = elfFixture();
  put16(bytes, 56, 0);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::InterpreterMismatch);

  bytes = elfFixture();
  put64(bytes, kElfProgramHeader + 32, 10);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::InterpreterMismatch);

  bytes = elfFixture();
  put64(bytes, kElfProgramHeader + 8, 1000);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);

  bytes = elfFixture();
  put16(bytes, 54, 40);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Native inspection requires a defined forced-unwrap panic entry on ELF and Mach-O") {
  for (const auto format : {target::ObjectFormat::Elf, target::ObjectFormat::MachO}) {
    const bool elf = format == target::ObjectFormat::Elf;
    auto bytes = elf ? elfFixture() : machOFixture();
    const auto symbol = elf ? "__zom_panic"_zc : "___zom_panic"_zc;
    auto required = zc::heapArrayBuilder<zc::String>(1);
    required.add(zc::str(symbol));
    auto inspection = ExecutableInspectionProfile::make(
        format, ExecutableMachine::X86_64, 64, required.finish(), zc::str(runtimeDomain(format)),
        requiredInterpreter(format));
    const auto inspect = [&]() {
      return ExecutableImageInspector::inspect(bytes.asPtr(), ZC_REQUIRE_NONNULL(inspection),
                                               zc::arrayPtr(entryBytes, 3));
    };
    ZC_EXPECT(inspect() == ExecutableInspectionFailure::MissingRequiredSymbol);
    const size_t name = elf ? kElfStrtabData + 5 : kMachOStrings + 6;
    for (size_t i = 0; i < symbol.size(); ++i) bytes[name + i] = static_cast<uint8_t>(symbol[i]);
    bytes[name + symbol.size()] = 0;
    ZC_EXPECT(inspect() == zc::none);
    if (elf) {
      put16(bytes, kElfSymtabData + 48 + 6, 0);
    } else {
      bytes[kMachOSymbols + 16 + 4] = 0x01;
      bytes[kMachOSymbols + 16 + 5] = 0;
    }
    ZC_EXPECT(inspect() == ExecutableInspectionFailure::UnresolvedRuntimeReference);
  }
}

ZC_TEST("Executable inspector rejects ELF ABI symbol and range mismatches") {
  auto bytes = elfFixture();
  put16(bytes, 18, 183);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);

  bytes = elfFixture();
  bytes[kElfStrtabData + 5] = 'x';
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MissingRequiredSymbol);

  bytes = elfFixture();
  put64(bytes, kElfSymtabHeader + 24, 1000);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector accepts a bounded Mach-O64 image with required symbols") {
  auto bytes = machOFixture();
  auto result = ExecutableImageInspector::inspect(
      bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
      zc::arrayPtr(machOEntryBytes, 3));
  ZC_EXPECT(result == zc::none);
}

ZC_TEST("Executable inspector rejects a pre-mangled Mach-O entry name") {
  // The inspector owns the Mach-O leading-underscore projection, so callers must
  // pass the raw logical entry name. A caller that pre-mangles to `_zom` would
  // have it projected to `__zom`, which no longer matches the fixture's `_zom`
  // nlist entry: the contract rejects a double-underscore rather than silently
  // accepting a pre-mangled input.
  auto bytes = machOFixture();
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOPreMangledEntryBytes, 4)) ==
            ExecutableInspectionFailure::MissingRequiredSymbol);
}

ZC_TEST("Executable inspector rejects Mach-O ABI symbol and command mismatches") {
  auto bytes = machOFixture();
  put32(bytes, 4, 0x0100000c);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);

  bytes = machOFixture();
  bytes[kMachOStrings + 6] = 'x';
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) ==
            ExecutableInspectionFailure::MissingRequiredSymbol);

  bytes = machOFixture();
  put32(bytes, 36, 0xffff);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector rejects a duplicated required symbol in ELF") {
  // A self-contained ELF64 image whose symbol table defines the entry once and
  // the runtime symbol twice in the executable .text section.
  constexpr size_t kSymtabData = 320;
  constexpr size_t kTextData = 432;
  constexpr size_t kStrtabData = 464;
  constexpr size_t kProgramHeader = 512;
  constexpr size_t kInterpreter = 624;
  auto bytes = zc::heapArray<uint8_t>(656, uint8_t{0});
  writeElfHeader(bytes, 4, kProgramHeader);
  writeElfProgramHeader(bytes, kProgramHeader, 3, 4, kInterpreter, 0, 11, 11);
  writeElfProgramHeader(bytes, kProgramHeader + 56, 1, 5, kTextData, kElfTextAddress, 32, 32);
  constexpr char interpreter[] = "/lib/ld.so";
  for (size_t index = 0; index < sizeof(interpreter); ++index) {
    bytes[kInterpreter + index] = static_cast<uint8_t>(interpreter[index]);
  }
  put32(bytes, kElfTextHeader + 4, 1);
  put64(bytes, kElfTextHeader + 8, 0x6);
  put64(bytes, kElfTextHeader + 16, kElfTextAddress);
  put64(bytes, kElfTextHeader + 24, kTextData);
  put64(bytes, kElfTextHeader + 32, 32);
  put64(bytes, kElfTextHeader + 48, 16);

  put32(bytes, kElfSymtabHeader + 4, 2);
  put64(bytes, kElfSymtabHeader + 24, kSymtabData);
  put64(bytes, kElfSymtabHeader + 32, 96);
  put32(bytes, kElfSymtabHeader + 40, 3);
  put64(bytes, kElfSymtabHeader + 56, kElfSymbolEntrySize);

  put32(bytes, kElfStrtabHeader + 4, 3);
  put64(bytes, kElfStrtabHeader + 24, kStrtabData);
  put64(bytes, kElfStrtabHeader + 32, kElfStrtabSize);

  // symbol[1] = entry "zom" (name 1); symbol[2] and symbol[3] = "__zom_runtime"
  // (name 5), a defined duplicate.
  writeElfSymbol(bytes, kSymtabData + kElfSymbolEntrySize, 1, 0x12, 1, kElfTextAddress, 16);
  writeElfSymbol(bytes, kSymtabData + 2 * kElfSymbolEntrySize, 5, 0x12, 1, kElfTextAddress + 16,
                 16);
  writeElfSymbol(bytes, kSymtabData + 3 * kElfSymbolEntrySize, 5, 0x12, 1, kElfTextAddress + 16,
                 16);

  constexpr char strings[] = "\0zom\0__zom_runtime\0";
  for (size_t index = 0; index < sizeof(strings) - 1; ++index) {
    bytes[kStrtabData + index] = static_cast<uint8_t>(strings[index]);
  }
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) ==
            ExecutableInspectionFailure::DuplicateRequiredSymbol);
}

ZC_TEST("Executable inspector rejects a duplicated required symbol in Mach-O") {
  constexpr char strings[] = "\0_zom\0___zom_runtime\0";
  auto bytes =
      machOThreeSymbolFixture(strings, sizeof(strings) - 1, 6, 0x0f, 1, kMachOTextAddress + 16);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) ==
            ExecutableInspectionFailure::DuplicateRequiredSymbol);
}

ZC_TEST("Executable inspector maps a recognized wrong-format magic to AbiMismatch") {
  // (a) ELF profile, Mach-O magic: a recognizable other supported format is a
  // format mismatch (InvalidAbi), not a malformed image.
  auto bytes = elfFixture();
  put32(bytes, 0, 0xfeedfacf);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);

  // (a) Mach-O profile, ELF magic: symmetric.
  bytes = machOFixture();
  bytes[0] = 0x7f;
  bytes[1] = 'E';
  bytes[2] = 'L';
  bytes[3] = 'F';
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);
}

ZC_TEST("Executable inspector maps same-format wrong bitness or endianness to AbiMismatch") {
  // (b) ELF profile, ELF32 ident (EI_CLASS=1): correct format, wrong ABI shape.
  auto bytes = elfFixture();
  bytes[4] = 1;
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);

  // (b) ELF profile, big-endian ident (EI_DATA=2): the initial matrix is
  // little-endian only, so a big-endian ELF is an ABI shape mismatch.
  bytes = elfFixture();
  bytes[5] = 2;
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);

  // (b) Mach-O profile, 32-bit Mach-O magic: correct format, wrong bitness.
  bytes = machOFixture();
  put32(bytes, 0, 0xfeedface);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::AbiMismatch);
}

ZC_TEST("Executable inspector keeps unrecognizable bytes as MalformedImage") {
  // (c) Neither ELF nor Mach-O magic: still a malformed image (InvalidFact),
  // never misclassified as an ABI mismatch.
  auto bytes = elfFixture();
  bytes[0] = 0xde;
  bytes[1] = 0xad;
  bytes[2] = 0xbe;
  bytes[3] = 0xef;
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);

  // (c) A recognizable ELF64 little-endian ident but a truncated header remains
  // malformed, not an ABI mismatch.
  bytes = elfFixture();
  auto truncated = zc::heapArray<uint8_t>(bytes.slice(0, 32));
  ZC_EXPECT(ExecutableImageInspector::inspect(
                truncated.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector rejects an out-of-range ELF symbol name offset") {
  // The required symbols are all present, but a defined symbol carries a name
  // offset past the string table. It must fail malformed, not be silently
  // skipped. Symbol[1] (entry "zom") gets an out-of-range st_name.
  auto bytes = elfFixture();
  put32(bytes, kElfSymtabData + 24, 4096);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector rejects an out-of-range Mach-O symbol name offset") {
  auto bytes = machOFixture();
  put32(bytes, kMachOSymbols, 4096);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector rejects an undefined ELF ZOM runtime reference") {
  // All required symbols are defined, but symbol[0] is an undefined (SHN_UNDEF)
  // global whose name is in the runtime ABI domain (__zom_runtime at offset 5):
  // an unresolved runtime reference.
  auto bytes = elfFixture();
  put32(bytes, kElfSymtabData, 5);
  bytes[kElfSymtabData + 4] = 0x10;     // global binding
  put16(bytes, kElfSymtabData + 6, 0);  // SHN_UNDEF
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) ==
            ExecutableInspectionFailure::UnresolvedRuntimeReference);
}

ZC_TEST("Executable inspector allows an undefined non-domain ELF import") {
  // An undefined global whose name (the entry "zom" at offset 1) is not in the
  // runtime ABI domain models an ordinary C library import and is allowed; the
  // defined required symbols still resolve.
  auto bytes = elfFixture();
  put32(bytes, kElfSymtabData, 1);
  bytes[kElfSymtabData + 4] = 0x10;
  put16(bytes, kElfSymtabData + 6, 0);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == zc::none);
}

ZC_TEST("Executable inspector rejects an undefined Mach-O ZOM runtime reference") {
  // A three-nlist image: defined entry `_zom` and runtime `___zom_runtime`, plus
  // an extra undefined external `___zom_missing` (offset 21) in the runtime ABI
  // domain - an unresolved runtime reference, with the required defs intact.
  constexpr char strings[] = "\0_zom\0___zom_runtime\0___zom_missing\0";
  auto bytes = machOThreeSymbolFixture(strings, sizeof(strings) - 1, 21, 0x01, 0, 0);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) ==
            ExecutableInspectionFailure::UnresolvedRuntimeReference);
}

ZC_TEST("Executable inspector allows an undefined non-domain Mach-O import") {
  // A three-nlist image: defined entry `_zom` and runtime `___zom_runtime`, plus
  // an extra undefined external `_printf` (offset 21) that is not in the runtime
  // ABI domain - an ordinary C library import, allowed.
  constexpr char strings[] = "\0_zom\0___zom_runtime\0_printf\0";
  auto bytes = machOThreeSymbolFixture(strings, sizeof(strings) - 1, 21, 0x01, 0, 0);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) == zc::none);
}

ZC_TEST("Executable inspector rejects required symbols outside executable code sections") {
  // ELF: a required symbol defined in a non-executable section, or whose value
  // or size falls outside the executable section bounds, is rejected.
  {
    auto bytes = elfFixture();
    put64(bytes, kElfTextHeader + 8, 0x2);  // SHF_ALLOC without SHF_EXECINSTR
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    writeElfSymbol(bytes, kElfSymtabData + kElfSymbolEntrySize, 1, 0x12, 1, kElfTextAddress + 0x100,
                   16);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    writeElfSymbol(bytes, kElfSymtabData + kElfSymbolEntrySize, 1, 0x12, 1, kElfTextAddress, 0x100);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    writeElfSymbol(bytes, kElfSymtabData + kElfSymbolEntrySize, 1, 0x10, 1, kElfTextAddress, 16);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  // Mach-O: a required symbol whose section lacks instruction attributes, or
  // whose address is outside the section range, is rejected.
  {
    auto bytes = machOFixture();
    put32(bytes, kMachOSegmentCommand + 72 + 64, 0);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    writeMachOSymbol(bytes, kMachOSymbols, 1, 0x0f, 1, kMachOTextAddress + 0x100);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    writeMachOSymbol(bytes, kMachOSymbols, 1, 0x0f, 2, kMachOTextAddress);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
}

ZC_TEST("Executable inspector rejects a bad name offset on an irrelevant ELF symbol") {
  // Symbol[0] is a LOCAL (non-candidate) symbol with an out-of-range st_name.
  // Every record's name must be bounded and NUL-terminated regardless of role,
  // so this is a malformed image, not a skippable record.
  auto bytes = elfFixture();
  put32(bytes, kElfSymtabData, 4096);
  bytes[kElfSymtabData + 4] = 0x00;  // local binding, not a match candidate
  put16(bytes, kElfSymtabData + 6, 1);
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector rejects a bad name offset on an irrelevant Mach-O symbol") {
  auto bytes = machOFixture();
  put32(bytes, kMachOSymbols, 4096);
  bytes[kMachOSymbols + 4] = 0x0e;  // not external, N_SECT: a non-candidate record
  bytes[kMachOSymbols + 5] = 1;
  ZC_EXPECT(ExecutableImageInspector::inspect(
                bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
}

ZC_TEST("Executable inspector rejects ELF symbols not mapped by an executable PT_LOAD") {
  {
    auto bytes = elfFixture();
    put64(bytes, kElfTextHeader + 8, 0x4);  // SHF_EXECINSTR without SHF_ALLOC
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put32(bytes, kElfProgramHeader + 56 + 4, 0x4);  // PT_LOAD without PF_X
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put32(bytes, kElfProgramHeader + 56, 4);  // PT_NOTE replaces PT_LOAD
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put64(bytes, kElfProgramHeader + 56 + 40, 8);  // p_memsz excludes symbol[1]
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put64(bytes, kElfProgramHeader + 56 + 16, kElfTextAddress + 16);  // p_vaddr starts late
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put64(bytes, kElfProgramHeader + 56 + 8, 600);  // p_offset beyond image
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put64(bytes, kElfProgramHeader + 56 + 16, UINT64_MAX - 8);
    put64(bytes, kElfProgramHeader + 56 + 40, 16);  // p_vaddr + p_memsz overflow
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
}

ZC_TEST("Executable inspector rejects section address and file offset mapping mismatches") {
  {
    auto bytes = elfFixture();
    put64(bytes, kElfProgramHeader + 56 + 16, kElfTextAddress - 8);
    put64(bytes, kElfProgramHeader + 56 + 32, 64);
    put64(bytes, kElfProgramHeader + 56 + 40, 64);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = elfFixture();
    put64(bytes, kElfProgramHeader + 56 + 8, kElfTextData - 8);
    put64(bytes, kElfProgramHeader + 56 + 32, 64);
    put64(bytes, kElfProgramHeader + 56 + 40, 64);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::Elf, ExecutableMachine::X86_64),
                  zc::arrayPtr(entryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put64(bytes, kMachOSegmentCommand + 24, kMachOTextAddress - kMachOCodeOffset + 8);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put32(bytes, kMachOSegmentCommand + 72 + 48, kMachOCodeOffset + 8);
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
}

ZC_TEST("Executable inspector rejects Mach-O symbols without executable segment and file bounds") {
  {
    auto bytes = machOFixture();
    put32(bytes, kMachOSegmentCommand + 60, 1);  // initprot without VM_PROT_EXECUTE
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put32(bytes, kMachOSegmentCommand + 72 + 48, 0x1000);  // section file offset beyond image
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put64(bytes, kMachOSegmentCommand + 72 + 40, 0x1000);  // section file size beyond image
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put64(bytes, kMachOSegmentCommand + 72 + 40, UINT64_MAX);  // section size overflow
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put64(bytes, kMachOSegmentCommand + 48, 0x1000);  // segment file size beyond image
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
  {
    auto bytes = machOFixture();
    put64(bytes, kMachOSegmentCommand + 32, UINT64_MAX);  // vmaddr + vmsize overflow
    ZC_EXPECT(ExecutableImageInspector::inspect(
                  bytes.asPtr(), profile(target::ObjectFormat::MachO, ExecutableMachine::X86_64),
                  zc::arrayPtr(machOEntryBytes, 3)) == ExecutableInspectionFailure::MalformedImage);
  }
}

}  // namespace zomlang::compiler::artifact
