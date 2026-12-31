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

#include "compiler/lir/lir-function-lowerer-internal.h"

namespace zomlang::compiler::lir::detail {
namespace {

// `runtime/panic.h` is a C header that LIR must not include; these tags mirror
// the `ZomPanicKind` discriminants (`ZOM_PANIC_FORCED_UNWRAP` and
// `ZOM_PANIC_FORCED_CAST`). The runtime unit test pins the same values.
constexpr uint64_t kForcedUnwrapPanicKind = 0;
[[maybe_unused]] constexpr uint64_t kForcedCastPanicKind = 8;

// `ZomPanicInfo` field order, matching runtime/panic.h exactly.
constexpr uint32_t kPanicKindField = 0;
constexpr uint32_t kPanicFileField = 1;
constexpr uint32_t kPanicLineField = 2;
constexpr uint32_t kPanicColumnField = 3;
constexpr uint32_t kPanicByteStartField = 4;
constexpr uint32_t kPanicByteEndField = 5;

}  // namespace

zc::Maybe<ValueType> ModuleLowerer::panicInfoCarrier() {
  if (panicInfoValue != zc::none) { return panicInfoValue; }
  auto pointer = ValueType::pointer(0);
  zc::Vector<AggregateField> fields;
  fields.add(AggregateField(zc::str("kind"), integerType(IntegerBitWidth::Bit8)));
  fields.add(AggregateField(zc::str("file"), pointer));
  fields.add(AggregateField(zc::str("line"), integerType(IntegerBitWidth::Bit32)));
  fields.add(AggregateField(zc::str("column"), integerType(IntegerBitWidth::Bit32)));
  fields.add(AggregateField(zc::str("byteStart"), integerType(IntegerBitWidth::Bit32)));
  fields.add(AggregateField(zc::str("byteEnd"), integerType(IntegerBitWidth::Bit32)));
  fields.add(AggregateField(zc::str("message"), pointer));
  fields.add(AggregateField(zc::str("payload"), pointer));
  fields.add(AggregateField(zc::str("backtrace"), pointer));
  fields.add(AggregateField(zc::str("taskId"), integerType(IntegerBitWidth::Bit64)));
  auto carrier = layouts.intern(zc::mv(fields));
  if (carrier == zc::none) { return zc::none; }
  panicInfoValue = carrier;
  return carrier;
}

zc::Maybe<PanicSourceLocation> ModuleLowerer::panicLocation(ir::CompactSpan span) const {
  PanicSourceLocation location;
  location.byteStart = span.byteStart;
  location.byteEnd = span.byteEnd;
  const auto text = metadata.panicSource.text;
  const auto name = metadata.panicSource.name;
  if (name.size() == 0 || span.file != ir::SourceFileId::ModuleSource ||
      span.byteStart >= span.byteEnd || span.byteEnd > text.size()) {
    return zc::none;
  }
  for (const auto byte : name) {
    if (byte == '\0') return zc::none;
  }
  // Match the source manager's byte-oriented line and column convention: line
  // one and column one name the first byte, and a newline advances the line
  // and resets the column to one.
  uint32_t line = 1;
  uint32_t column = 1;
  for (size_t index = 0; index < span.byteStart; ++index) {
    if (text[index] == '\n') {
      ++line;
      column = 1;
    } else {
      ++column;
    }
  }
  location.line = line;
  location.column = column;
  return location;
}

uint32_t ModuleLowerer::declarePanicRuntimeSymbol() {
  if (panicSymbolOrdinal != 0) { return panicSymbolOrdinal; }
  zc::Vector<ValueType> parameters;
  parameters.add(ValueType::pointer(0));
  externalSymbols.add(ExternalSymbol(ExternalSymbolKind::Runtime, zc::str("__zom_panic"),
                                     ValueType::unit(), zc::mv(parameters)));
  panicSymbolOrdinal = static_cast<uint32_t>(externalSymbols.size());
  return panicSymbolOrdinal;
}

uint32_t ModuleLowerer::declareAbortPanicRuntimeSymbol() {
  if (abortPanicSymbolOrdinal != 0) { return abortPanicSymbolOrdinal; }
  zc::Vector<ValueType> parameters;
  parameters.add(ValueType::pointer(0));
  externalSymbols.add(ExternalSymbol(ExternalSymbolKind::Runtime, zc::str("__zom_abort_panic"),
                                     ValueType::unit(), zc::mv(parameters)));
  abortPanicSymbolOrdinal = static_cast<uint32_t>(externalSymbols.size());
  return abortPanicSymbolOrdinal;
}

bool FunctionLowerer::lowerForcedUnwrapPanic(ir::CompactSpan span, LirBlockId current) {
  const auto site = module.panicLocation(span);
  if (site == zc::none) {
    note("forced unwrap requires a valid source file and span");
    return false;
  }
  const auto infoCarrier = module.panicInfoCarrier();
  if (infoCarrier == zc::none) {
    note("panic metadata has no native carrier");
    return false;
  }
  const auto pointer = ValueType::pointer(0);
  const auto infoSlot = temporary(ZC_ASSERT_NONNULL(infoCarrier));
  statements.add(Statement::zeroInitialize(infoSlot));
  statements.add(Statement::insertField(
      infoSlot, infoSlot, kPanicKindField,
      integerOperand(integerType(IntegerBitWidth::Bit8), kForcedUnwrapPanicKind)));
  const auto fileName = module.metadata.panicSource.name;
  {
    zc::Vector<uint8_t> bytes;
    for (const char character : fileName) { bytes.add(static_cast<uint8_t>(character)); }
    auto literal = StringConstant::from(pointer, zc::mv(bytes));
    if (literal == zc::none) {
      note("panic source file name has no native string constant");
      return false;
    }
    statements.add(Statement::insertField(infoSlot, infoSlot, kPanicFileField,
                                          Operand::constant(zc::mv(ZC_ASSERT_NONNULL(literal)))));
  }
  const auto& location = ZC_ASSERT_NONNULL(site);
  const auto field32 = [&](uint32_t index, uint32_t value) {
    statements.add(Statement::insertField(
        infoSlot, infoSlot, index, integerOperand(integerType(IntegerBitWidth::Bit32), value)));
  };
  field32(kPanicLineField, location.line);
  field32(kPanicColumnField, location.column);
  field32(kPanicByteStartField, location.byteStart);
  field32(kPanicByteEndField, location.byteEnd);
  const auto infoPointer = temporary(pointer);
  statements.add(Statement::takeAddress(infoPointer, infoSlot));
  const auto continuation = cleanupTarget(current);
  if (continuation == zc::none) {
    note("panic continuation has no native block target");
    return false;
  }
  zc::Vector<Operand> arguments;
  arguments.add(Operand::localUse(infoPointer));
  auto call = Terminator::externCall(module.declarePanicRuntimeSymbol(), 0, zc::mv(arguments),
                                     ZC_ASSERT_NONNULL(continuation));
  if (call == zc::none) {
    note("the runtime panic call has no native terminator");
    return false;
  }
  finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(call)));
  finishBlock(ZC_ASSERT_NONNULL(continuation), Terminator::unreachable());
  return true;
}

}  // namespace zomlang::compiler::lir::detail
