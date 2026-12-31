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

#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/handle.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::lir::detail {

using type::semantic::PrimitiveKind;

namespace {

bool isModuleInitializerSymbolName(zc::StringPtr symbol) noexcept {
  constexpr auto prefix = "zom.module.init."_zc;
  if (!symbol.startsWith(prefix) || symbol.size() != prefix.size() + 64) return false;
  for (size_t index = prefix.size(); index < symbol.size(); ++index) {
    const char character = symbol[index];
    const bool digit = character >= '0' && character <= '9';
    const bool lower = character >= 'a' && character <= 'f';
    if (!digit && !lower) return false;
  }
  return true;
}

bool isUnsignedPrimitiveKind(const type::semantic::TypeData& data) noexcept {
  ZC_IF_SOME(primitive, data.primitiveKind()) {
    using type::semantic::PrimitiveKind;
    return primitive == PrimitiveKind::U8 || primitive == PrimitiveKind::U16 ||
           primitive == PrimitiveKind::U32 || primitive == PrimitiveKind::U64 ||
           primitive == PrimitiveKind::Usize;
  }
  return false;
}

zc::Maybe<ArithmeticOp> binaryArithmeticOp(checker::PrimitiveOperation operation,
                                           bool unsignedOperands) {
  using checker::PrimitiveOperation;
  switch (operation) {
    case PrimitiveOperation::Add:
      return ArithmeticOp::Add;
    case PrimitiveOperation::Sub:
      return ArithmeticOp::Sub;
    case PrimitiveOperation::Mul:
      return ArithmeticOp::Mul;
    case PrimitiveOperation::Div:
      return unsignedOperands ? ArithmeticOp::UDiv : ArithmeticOp::Div;
    case PrimitiveOperation::Rem:
      return unsignedOperands ? ArithmeticOp::URem : ArithmeticOp::Rem;
    case PrimitiveOperation::Shl:
      return ArithmeticOp::Shl;
    case PrimitiveOperation::Shr:
      return unsignedOperands ? ArithmeticOp::UShr : ArithmeticOp::Shr;
    case PrimitiveOperation::UShr:
      return ArithmeticOp::UShr;
    case PrimitiveOperation::BitAnd:
    case PrimitiveOperation::LogicalAnd:
      return ArithmeticOp::BitAnd;
    case PrimitiveOperation::BitOr:
    case PrimitiveOperation::LogicalOr:
      return ArithmeticOp::BitOr;
    case PrimitiveOperation::BitXor:
      return ArithmeticOp::BitXor;
    default:
      return zc::none;
  }
}

zc::Maybe<ComparisonOp> binaryComparisonOp(checker::PrimitiveOperation operation,
                                           bool unsignedOperands) {
  using checker::PrimitiveOperation;
  switch (operation) {
    case PrimitiveOperation::Eq:
    case PrimitiveOperation::StrictEq:
      return ComparisonOp::Eq;
    case PrimitiveOperation::Ne:
    case PrimitiveOperation::StrictNe:
      return ComparisonOp::Ne;
    case PrimitiveOperation::Lt:
      return unsignedOperands ? ComparisonOp::ULt : ComparisonOp::Lt;
    case PrimitiveOperation::Le:
      return unsignedOperands ? ComparisonOp::ULe : ComparisonOp::Le;
    case PrimitiveOperation::Gt:
      return unsignedOperands ? ComparisonOp::UGt : ComparisonOp::Gt;
    case PrimitiveOperation::Ge:
      return unsignedOperands ? ComparisonOp::UGe : ComparisonOp::Ge;
    default:
      return zc::none;
  }
}

}  // namespace

ModuleLowerer::EntrySelection ModuleLowerer::selectEntry() {
  EntrySelection selection;
  for (uint32_t i = 0; i < callables.size(); ++i) {
    const auto& candidate = callables[i];
    if (candidate.instance != zc::none) { continue; }
    const bool isFunction =
        candidate.body.sourceDefinitionKind == identity::DefinitionKind::Function;
    zc::StringPtr name = ""_zc;
    if (isFunction) {
      ZC_IF_SOME(identities, metadata.identities) {
        ZC_IF_SOME(definition, identities.definition(candidate.body.owner)) {
          name = definition.record().name();
        }
      }
    }
    const bool namedProcessEntry = isFunction &&
                                   candidate.body.kind == mir::MirFunctionKind::Function &&
                                   (name == "entry"_zc || name == "main"_zc);
    const auto result = candidate.resultCarrier;
    const auto semantic = typeData(candidate.result);
    const bool stringResult =
        semantic != zc::none && ZC_ASSERT_NONNULL(semantic).primitiveKind() == PrimitiveKind::Str;
    const auto resultKind =
        result == zc::none ? ValueTypeKind::Unit : ZC_ASSERT_NONNULL(result).kind();
    const bool raisingResult =
        result != zc::none && resultKind == ValueTypeKind::Aggregate && isRaisingEntry(candidate);
    const bool unitResult = result != zc::none && resultKind == ValueTypeKind::Unit;
    const auto markInvalidNamed = [&]() {
      selection.invalidNamed = true;
      if (selection.invalidEntryName.size() == 0 && name.size() != 0) {
        selection.invalidEntryName = zc::str(name);
      }
    };
    if (result == zc::none ||
        (resultKind != ValueTypeKind::Integer && !stringResult && !raisingResult && !unitResult)) {
      if (namedProcessEntry) { markInvalidNamed(); }
      continue;
    }
    const uint32_t parameters = entryParameterCount(candidate);
    if (parameters != 0) {
      if (parameters != 3 || !isMainArgumentEntry(candidate) || !isFunction) {
        if (namedProcessEntry) { markInvalidNamed(); }
        continue;
      }
      if (namedProcessEntry) {
        if (name == "entry"_zc || (selection.named == zc::none && name == "main"_zc)) {
          selection.named = i;
        }
      }
      continue;
    }
    if (isFunction && namedProcessEntry) {
      if (name == "entry"_zc || (selection.named == zc::none && name == "main"_zc)) {
        selection.named = i;
      }
    }
    if (candidate.referenced) { continue; }
    if (isFunction) {
      if (selection.freeFunction == zc::none) { selection.freeFunction = i; }
    } else if (candidate.body.sourceDefinitionKind == identity::DefinitionKind::Method &&
               selection.staticMethod == zc::none) {
      selection.staticMethod = i;
    }
  }
  return selection;
}

zc::Maybe<zc::String> ModuleLowerer::ownModuleInitializerSymbol() const {
  ZC_IF_SOME(identities, metadata.identities) {
    auto entry = identities.module(metadata.authority.requester);
    if (entry == zc::none) return zc::none;
    return moduleInitializerSymbol(ZC_ASSERT_NONNULL(entry).key());
  }
  return zc::none;
}

uint32_t ModuleLowerer::declareTestTraceSymbol(zc::StringPtr name,
                                               zc::Vector<ValueType>&& parameters) {
  for (size_t index = 0; index < externalSymbols.size(); ++index) {
    const auto& existing = externalSymbols[index];
    if (existing.symbol() == name && existing.kind() == ExternalSymbolKind::C) {
      return static_cast<uint32_t>(index + 1);
    }
  }
  externalSymbols.add(
      ExternalSymbol(ExternalSymbolKind::C, zc::str(name), ValueType::unit(), zc::mv(parameters)));
  return static_cast<uint32_t>(externalSymbols.size());
}

zc::Maybe<Operand> ModuleLowerer::testTraceStringOperand(zc::StringPtr text) {
  zc::Vector<uint8_t> bytes;
  for (const char character : text) { bytes.add(static_cast<uint8_t>(character)); }
  auto literal = StringConstant::from(ValueType::pointer(0), zc::mv(bytes));
  if (literal == zc::none) return zc::none;
  return Operand::constant(zc::mv(ZC_ASSERT_NONNULL(literal)));
}

zc::Maybe<uint32_t> ModuleLowerer::declareModuleInitializerSymbol(zc::StringPtr symbol) {
  if (!isModuleInitializerSymbolName(symbol)) return zc::none;
  for (size_t index = 0; index < externalSymbols.size(); ++index) {
    const auto& existing = externalSymbols[index];
    if (existing.symbol() == symbol) {
      if (existing.kind() != ExternalSymbolKind::ModuleInitializer) return zc::none;
      return static_cast<uint32_t>(index + 1);
    }
  }
  const auto i32 = integerType(IntegerBitWidth::Bit32);
  externalSymbols.add(ExternalSymbol(ExternalSymbolKind::ModuleInitializer, zc::str(symbol), i32,
                                     zc::Vector<ValueType>()));
  return static_cast<uint32_t>(externalSymbols.size());
}

zc::OneOf<Function, UnsupportedFeature, InvalidMir> ModuleLowerer::buildModuleInitializer(
    zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations, zc::String&& symbol) {
  if (!isModuleInitializerSymbolName(symbol.asPtr())) {
    return InvalidMir{zc::str("module initializer has an invalid symbol name")};
  }
  const bool trace = metadata.emitInitializationTrace;
  const auto pointer = ValueType::pointer(0);
  const auto status = integerType(IntegerBitWidth::Bit32);
  zc::Maybe<uint32_t> traceActionOrdinal;
  if (trace) {
    zc::Vector<ValueType> parameters;
    parameters.add(pointer);
    parameters.add(status);
    traceActionOrdinal =
        declareTestTraceSymbol("zom_test_init_trace_action_complete"_zc, zc::mv(parameters));
  }
  zc::Vector<Local> locals;
  zc::Vector<BasicBlock> blocks;
  zc::Vector<Statement> pending;
  bool panicked = false;
  const auto appendBlock = [&](zc::Vector<Statement>&& statements, Terminator&& terminator) {
    const auto id = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(blocks.size() + 1));
    blocks.add(BasicBlock(id, zc::mv(statements), zc::mv(terminator)));
  };
  const auto nextBlockOrdinal = [&]() -> uint32_t {
    return static_cast<uint32_t>(blocks.size() + 2);
  };
  const auto localOperand = [&](size_t base, uint32_t operationIndex) -> Operand {
    return Operand::localUse(static_cast<uint32_t>(base + operationIndex + 1));
  };
  for (const auto dynamicIndex : dynamicGlobals) {
    if (dynamicIndex >= declarations.size()) {
      return InvalidMir{zc::str("dynamic module binding index is out of range")};
    }
    const auto& global = declarations[dynamicIndex];
    const auto& operations = global.runtimeOperations;
    if (!global.runtimeInitialized || operations.size() < 2 ||
        global.runtimeRoot >= operations.size() - 1 ||
        operations[operations.size() - 1].kind != mir::MirRuntimeInitializerOpKind::GlobalStore ||
        operations[operations.size() - 1].definition != global.definition ||
        operations[operations.size() - 1].operandA != global.runtimeRoot) {
      return InvalidMir{zc::str("module initializer actions are not canonical")};
    }
    const bool panicHere = metadata.injectInitializationPanic &&
                           metadata.initializationPanicSourceOrdinal == global.sourceOrdinal;
    if (panicHere) {
      auto infoCarrier = panicInfoCarrier();
      if (infoCarrier == zc::none) {
        return UnsupportedFeature{zc::str("module-initialization panic has no native carrier")};
      }
      const uint32_t infoSlot = static_cast<uint32_t>(locals.size() + 1);
      locals.add(Local(infoSlot, ZC_ASSERT_NONNULL(infoCarrier)));
      const uint32_t infoPointer = static_cast<uint32_t>(locals.size() + 1);
      locals.add(Local(infoPointer, pointer));
      pending.add(Statement::zeroInitialize(infoSlot));
      pending.add(Statement::insertField(infoSlot, infoSlot, 0,
                                         integerOperand(integerType(IntegerBitWidth::Bit8), 1)));
      auto fileOperand = testTraceStringOperand("zom.module.init"_zc);
      if (fileOperand == zc::none) {
        return InvalidMir{zc::str("module-initialization panic file has no string constant")};
      }
      pending.add(
          Statement::insertField(infoSlot, infoSlot, 1, zc::mv(ZC_ASSERT_NONNULL(fileOperand))));
      const auto field32 = [&](uint32_t index, uint32_t value) {
        pending.add(Statement::insertField(
            infoSlot, infoSlot, index, integerOperand(integerType(IntegerBitWidth::Bit32), value)));
      };
      field32(2, 1);
      field32(3, 1);
      field32(4, 1);
      field32(5, 2);
      pending.add(Statement::takeAddress(infoPointer, infoSlot));
      zc::Vector<Operand> arguments;
      arguments.add(Operand::localUse(infoPointer));
      const uint32_t continuation = nextBlockOrdinal();
      auto call = Terminator::externCall(declareAbortPanicRuntimeSymbol(), 0, zc::mv(arguments),
                                         ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
      if (call == zc::none) {
        return InvalidMir{zc::str("module-initialization panic call cannot be constructed")};
      }
      appendBlock(zc::mv(pending), zc::mv(ZC_ASSERT_NONNULL(call)));
      appendBlock(zc::Vector<Statement>(), Terminator::unreachable());
      panicked = true;
      break;
    }
    const size_t base = locals.size();
    for (size_t index = 0; index < operations.size(); ++index) {
      auto carrierOpt = carrier(operations[index].type);
      if (carrierOpt == zc::none) {
        return UnsupportedFeature{zc::str("module initializer operation has no native carrier")};
      }
      const auto semanticCarrier = ZC_ASSERT_NONNULL(carrierOpt);
      const auto slot = semanticCarrier.kind() == ValueTypeKind::Unit
                            ? integerType(IntegerBitWidth::Bit1)
                            : semanticCarrier;
      locals.add(Local(static_cast<uint32_t>(locals.size() + 1), slot));
    }
    const auto localCarrier = [&](uint32_t operationIndex) -> const ValueType& {
      return locals[base + operationIndex].carrier();
    };
    for (size_t index = 0; index < operations.size(); ++index) {
      const auto& operation = operations[index];
      const auto destination = static_cast<uint32_t>(base + index + 1);
      const auto& destinationCarrier = locals[base + index].carrier();
      switch (operation.kind) {
        case mir::MirRuntimeInitializerOpKind::Literal: {
          if (operation.constant == zc::none) {
            return InvalidMir{zc::str("runtime literal lacks a constant value")};
          }
          auto value = constant(ZC_ASSERT_NONNULL(operation.constant), operation.type);
          if (value == zc::none) {
            return UnsupportedFeature{
                zc::str("runtime literal has no native representation for its type")};
          }
          if (ZC_ASSERT_NONNULL(value).constantCarrier() != destinationCarrier) {
            return InvalidMir{zc::str("runtime literal carrier disagrees with its type")};
          }
          pending.add(Statement::assign(destination, zc::mv(ZC_ASSERT_NONNULL(value))));
          break;
        }
        case mir::MirRuntimeInitializerOpKind::GlobalLoad: {
          auto source = sourceGlobal(operation.definition);
          if (source == zc::none || !ZC_ASSERT_NONNULL(source).writable ||
              ZC_ASSERT_NONNULL(source).storageOrdinal == 0 ||
              ZC_ASSERT_NONNULL(source).carrier != destinationCarrier) {
            return InvalidMir{
                zc::str("runtime global-load target is not an initialized writable binding")};
          }
          pending.add(Statement::globalLoad(destination, ZC_ASSERT_NONNULL(source).storageOrdinal));
          break;
        }
        case mir::MirRuntimeInitializerOpKind::Unary: {
          if (operation.operandA >= index) {
            return InvalidMir{zc::str("runtime unary operand does not precede its node")};
          }
          const auto& sourceCarrier = localCarrier(operation.operandA);
          using checker::PrimitiveOperation;
          switch (operation.operation) {
            case PrimitiveOperation::UnaryPlus:
              if (sourceCarrier != destinationCarrier) {
                return InvalidMir{zc::str("runtime unary-plus carrier mismatch")};
              }
              pending.add(Statement::assign(destination, localOperand(base, operation.operandA)));
              break;
            case PrimitiveOperation::Neg: {
              if (!(destinationCarrier.kind() == ValueTypeKind::Integer ||
                    destinationCarrier.kind() == ValueTypeKind::Float) ||
                  destinationCarrier != sourceCarrier) {
                return UnsupportedFeature{zc::str("runtime negation requires a numeric carrier")};
              }
              zc::Maybe<Operand> left;
              if (destinationCarrier.kind() == ValueTypeKind::Float) {
                // Subtracting from negative zero preserves the IEEE 754 sign
                // when the operand is zero, matching HIR negation desugaring.
                const uint64_t bits = destinationCarrier.floatFormat() == FloatFormat::Binary32
                                          ? 0x80000000ULL
                                          : 0x8000000000000000ULL;
                auto negativeZero = FloatConstant::from(sourceCarrier, bits);
                if (negativeZero == zc::none) {
                  return InvalidMir{zc::str("runtime negation has no negative-zero literal")};
                }
                left = Operand::constant(zc::mv(ZC_ASSERT_NONNULL(negativeZero)));
              } else {
                left = zeroConstant(sourceCarrier);
                if (left == zc::none) {
                  return InvalidMir{zc::str("runtime negation has no zero literal")};
                }
              }
              pending.add(Statement::arithmetic(destination, ArithmeticOp::Sub,
                                                zc::mv(ZC_ASSERT_NONNULL(left)),
                                                localOperand(base, operation.operandA)));
              break;
            }
            case PrimitiveOperation::LogicalNot: {
              if (destinationCarrier != integerType(IntegerBitWidth::Bit1) ||
                  sourceCarrier != integerType(IntegerBitWidth::Bit1)) {
                return UnsupportedFeature{zc::str("runtime logical negation requires bool")};
              }
              auto zero = zeroConstant(sourceCarrier);
              if (zero == zc::none) {
                return InvalidMir{zc::str("runtime logical negation has no zero literal")};
              }
              pending.add(Statement::compare(destination, ComparisonOp::Eq,
                                             localOperand(base, operation.operandA),
                                             zc::mv(ZC_ASSERT_NONNULL(zero))));
              break;
            }
            case PrimitiveOperation::BitNot: {
              if (destinationCarrier.kind() != ValueTypeKind::Integer ||
                  sourceCarrier != destinationCarrier) {
                return UnsupportedFeature{zc::str("runtime bitwise negation requires an integer")};
              }
              const unsigned width = static_cast<unsigned>(destinationCarrier.integerWidth());
              const uint64_t mask = width >= 64 ? UINT64_MAX : (uint64_t{1} << width) - 1;
              pending.add(Statement::arithmetic(destination, ArithmeticOp::BitXor,
                                                localOperand(base, operation.operandA),
                                                integerOperand(destinationCarrier, mask)));
              break;
            }
            default:
              return UnsupportedFeature{zc::str("unsupported runtime unary operation")};
          }
          break;
        }
        case mir::MirRuntimeInitializerOpKind::Binary: {
          if (operation.operandA >= index || operation.operandB >= index) {
            return InvalidMir{zc::str("runtime binary operand does not precede its node")};
          }
          const auto& leftCarrier = localCarrier(operation.operandA);
          const auto& rightCarrier = localCarrier(operation.operandB);
          if (leftCarrier != rightCarrier) {
            return InvalidMir{zc::str("runtime binary operands disagree on carrier")};
          }
          bool unsignedOperands = false;
          ZC_IF_SOME(operandData, typeData(operations[operation.operandA].type)) {
            unsignedOperands = isUnsignedPrimitiveKind(operandData);
          }
          if (auto comparison = binaryComparisonOp(operation.operation, unsignedOperands);
              comparison != zc::none) {
            if (destinationCarrier != integerType(IntegerBitWidth::Bit1)) {
              return InvalidMir{zc::str("runtime comparison result is not bool")};
            }
            if (leftCarrier.kind() != ValueTypeKind::Integer &&
                leftCarrier.kind() != ValueTypeKind::Float) {
              return UnsupportedFeature{
                  zc::str("runtime comparison requires an integer or float carrier")};
            }
            if (leftCarrier.kind() == ValueTypeKind::Integer &&
                leftCarrier.integerWidth() == IntegerBitWidth::Bit1 &&
                operation.operation != checker::PrimitiveOperation::Eq &&
                operation.operation != checker::PrimitiveOperation::Ne &&
                operation.operation != checker::PrimitiveOperation::StrictEq &&
                operation.operation != checker::PrimitiveOperation::StrictNe) {
              return UnsupportedFeature{zc::str("runtime ordered comparison requires a number")};
            }
            pending.add(Statement::compare(destination, ZC_ASSERT_NONNULL(comparison),
                                           localOperand(base, operation.operandA),
                                           localOperand(base, operation.operandB)));
            break;
          }
          auto arithmetic = binaryArithmeticOp(operation.operation, unsignedOperands);
          if (arithmetic == zc::none) {
            return UnsupportedFeature{zc::str("unsupported runtime binary operation")};
          }
          if (destinationCarrier != leftCarrier) {
            return InvalidMir{zc::str("runtime binary result carrier disagrees with operands")};
          }
          const auto op = ZC_ASSERT_NONNULL(arithmetic);
          if (leftCarrier.kind() == ValueTypeKind::Float) {
            const bool floatAllowed = op == ArithmeticOp::Add || op == ArithmeticOp::Sub ||
                                      op == ArithmeticOp::Mul || op == ArithmeticOp::Div ||
                                      op == ArithmeticOp::Rem;
            if (!floatAllowed) {
              return UnsupportedFeature{zc::str("unsupported float runtime binary operation")};
            }
          } else if (leftCarrier.kind() == ValueTypeKind::Integer &&
                     leftCarrier.integerWidth() == IntegerBitWidth::Bit1) {
            const bool boolAllowed = op == ArithmeticOp::BitAnd || op == ArithmeticOp::BitOr ||
                                     op == ArithmeticOp::BitXor;
            if (!boolAllowed) {
              return UnsupportedFeature{zc::str("unsupported bool runtime binary operation")};
            }
          } else if (leftCarrier.kind() != ValueTypeKind::Integer) {
            return UnsupportedFeature{zc::str("runtime binary operation requires a scalar")};
          }
          pending.add(Statement::arithmetic(destination, op, localOperand(base, operation.operandA),
                                            localOperand(base, operation.operandB)));
          break;
        }
        case mir::MirRuntimeInitializerOpKind::ArrayAggregate: {
          const auto count = orderedFieldCount(operation.type);
          if (count == zc::none || ZC_ASSERT_NONNULL(count) != operation.operands.size()) {
            return InvalidMir{zc::str("runtime array aggregate arity disagrees with its type")};
          }
          auto semanticCarrier = carrier(operation.type);
          if (semanticCarrier == zc::none) {
            return UnsupportedFeature{zc::str("runtime array aggregate has no carrier")};
          }
          if (ZC_ASSERT_NONNULL(semanticCarrier).kind() == ValueTypeKind::Unit) {
            if (destinationCarrier != integerType(IntegerBitWidth::Bit1)) {
              return InvalidMir{zc::str("unit aggregate has no bit carrier slot")};
            }
            pending.add(Statement::assign(destination, integerOperand(destinationCarrier, 0)));
            break;
          }
          if (destinationCarrier.kind() != ValueTypeKind::Aggregate ||
              destinationCarrier != ZC_ASSERT_NONNULL(semanticCarrier)) {
            return InvalidMir{zc::str("runtime array aggregate has no aggregate carrier")};
          }
          pending.add(Statement::zeroInitialize(destination));
          for (uint32_t element = 0; element < operation.operands.size(); ++element) {
            const auto operandIndex = operation.operands[element];
            if (operandIndex >= index) {
              return InvalidMir{zc::str("runtime aggregate operand does not precede its node")};
            }
            const auto field = orderedFieldIndex(operation.type, element);
            if (field == zc::none) {
              return InvalidMir{zc::str("runtime array aggregate field cannot be resolved")};
            }
            if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) continue;
            pending.add(Statement::insertField(destination, destination, ZC_ASSERT_NONNULL(field),
                                               localOperand(base, operandIndex)));
          }
          break;
        }
        case mir::MirRuntimeInitializerOpKind::StructAggregate: {
          if (operation.fields.size() != operation.operands.size() ||
              operation.operands.size() == 0) {
            return InvalidMir{zc::str("runtime struct aggregate field and operand counts differ")};
          }
          auto semanticCarrier = carrier(operation.type);
          if (semanticCarrier == zc::none) {
            return UnsupportedFeature{zc::str("runtime struct aggregate has no carrier")};
          }
          if (ZC_ASSERT_NONNULL(semanticCarrier).kind() == ValueTypeKind::Unit) {
            if (destinationCarrier != integerType(IntegerBitWidth::Bit1)) {
              return InvalidMir{zc::str("unit struct aggregate has no bit carrier slot")};
            }
            pending.add(Statement::assign(destination, integerOperand(destinationCarrier, 0)));
            break;
          }
          if (destinationCarrier.kind() != ValueTypeKind::Aggregate ||
              destinationCarrier != ZC_ASSERT_NONNULL(semanticCarrier)) {
            return InvalidMir{zc::str("runtime struct aggregate has no aggregate carrier")};
          }
          pending.add(Statement::zeroInitialize(destination));
          for (size_t element = 0; element < operation.operands.size(); ++element) {
            const auto operandIndex = operation.operands[element];
            if (operandIndex >= index) {
              return InvalidMir{zc::str("runtime aggregate operand does not precede its node")};
            }
            const auto field = fieldIndex(operation.type, operation.fields[element]);
            if (field == zc::none) {
              return InvalidMir{zc::str("runtime struct aggregate field cannot be resolved")};
            }
            if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) continue;
            pending.add(Statement::insertField(destination, destination, ZC_ASSERT_NONNULL(field),
                                               localOperand(base, operandIndex)));
          }
          break;
        }
        case mir::MirRuntimeInitializerOpKind::EnumVariant: {
          if (!isTagged(operation.type) || operation.operands.size() == 0) {
            return InvalidMir{zc::str("runtime enum variant lacks a tagged layout")};
          }
          const auto tag = discriminant(operation.definition);
          if (tag == zc::none) {
            return InvalidMir{zc::str("runtime enum variant has no discriminant")};
          }
          if (destinationCarrier.kind() == ValueTypeKind::Integer) {
            if (destinationCarrier.integerWidth() != IntegerBitWidth::Bit32) {
              return InvalidMir{zc::str("tagged enum integer carrier is not i32")};
            }
            pending.add(Statement::assign(
                destination, integerOperand(destinationCarrier, ZC_ASSERT_NONNULL(tag))));
            break;
          }
          if (destinationCarrier.kind() != ValueTypeKind::Aggregate) {
            return InvalidMir{zc::str("runtime enum variant has no aggregate carrier")};
          }
          pending.add(Statement::zeroInitialize(destination));
          pending.add(Statement::insertField(
              destination, destination, 0,
              integerOperand(integerType(IntegerBitWidth::Bit32), ZC_ASSERT_NONNULL(tag))));
          for (uint32_t element = 0; element < operation.operands.size(); ++element) {
            const auto operandIndex = operation.operands[element];
            if (operandIndex >= index) {
              return InvalidMir{zc::str("runtime aggregate operand does not precede its node")};
            }
            const auto field = extractionIndex(operation.type, {}, element + 1,
                                               operations[operandIndex].type, operation.definition);
            if (field == zc::none) {
              return InvalidMir{zc::str("runtime enum payload field cannot be resolved")};
            }
            if (ZC_ASSERT_NONNULL(field) == kZeroSizedFieldIndex) continue;
            pending.add(Statement::insertField(destination, destination, ZC_ASSERT_NONNULL(field),
                                               localOperand(base, operandIndex)));
          }
          break;
        }
        case mir::MirRuntimeInitializerOpKind::GlobalStore: {
          if (index + 1 != operations.size() || operation.operandA >= index ||
              operation.operandA != global.runtimeRoot) {
            return InvalidMir{zc::str("runtime global store must close its action body")};
          }
          auto target = sourceGlobal(operation.definition);
          if (operation.definition != global.definition || target == zc::none ||
              !ZC_ASSERT_NONNULL(target).writable ||
              ZC_ASSERT_NONNULL(target).storageOrdinal == 0 ||
              ZC_ASSERT_NONNULL(target).carrier != localCarrier(operation.operandA) ||
              ZC_ASSERT_NONNULL(target).carrier != destinationCarrier) {
            return InvalidMir{zc::str("runtime global store target is not a writable binding")};
          }
          pending.add(Statement::globalStore(ZC_ASSERT_NONNULL(target).storageOrdinal,
                                             localOperand(base, operation.operandA)));
          break;
        }
        default:
          return InvalidMir{zc::str("unknown runtime initializer operation kind")};
      }
    }
    if (trace) {
      auto symbolOperand = testTraceStringOperand(symbol.asPtr());
      if (symbolOperand == zc::none) {
        return InvalidMir{zc::str("module initializer trace symbol has no string constant")};
      }
      zc::Vector<Operand> arguments;
      arguments.add(zc::mv(ZC_ASSERT_NONNULL(symbolOperand)));
      arguments.add(integerOperand(status, global.sourceOrdinal));
      const uint32_t continuation = nextBlockOrdinal();
      auto call =
          Terminator::externCall(ZC_ASSERT_NONNULL(traceActionOrdinal), 0, zc::mv(arguments),
                                 ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
      if (call == zc::none) {
        return InvalidMir{zc::str("module initializer trace call cannot be constructed")};
      }
      appendBlock(zc::mv(pending), zc::mv(ZC_ASSERT_NONNULL(call)));
    }
  }
  if (metadata.injectInitializationPanic && !panicked) {
    return InvalidMir{zc::str("injected module-initialization panic target was not found")};
  }
  if (!panicked) {
    appendBlock(zc::mv(pending),
                Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0))));
  }
  auto function = Function(identity::DefId{}, zc::mv(symbol), status, zc::Vector<Local>(),
                           zc::mv(locals), zc::mv(blocks));
  return zc::mv(function).withVisibility(FunctionVisibility::Hidden);
}

zc::OneOf<Function, UnsupportedFeature, InvalidMir> ModuleLowerer::buildModuleCoordinator(
    zc::ArrayPtr<const ModuleInitializationTarget> targets, bool hasLocalInit,
    zc::StringPtr ownInitSymbol, zc::Maybe<uint32_t> localInitFunctionIndex,
    zc::Maybe<uint32_t> entryFunctionIndex, zc::ArrayPtr<const Function> lowered,
    zc::Vector<zc::String>& coordinatorOrder, zc::StringPtr entryTraceName,
    uint32_t fallbackTraceKind) {
  if (targets.size() == 0) {
    return InvalidMir{zc::str("module initialization coordinator has no targets")};
  }
  const bool trace = metadata.emitInitializationTrace;
  const auto status = integerType(IntegerBitWidth::Bit32);
  const auto pointer = ValueType::pointer(0);
  zc::Vector<Local> parameters;
  zc::Vector<Operand> entryArguments;
  if (entryFunctionIndex != zc::none) {
    if (ZC_ASSERT_NONNULL(entryFunctionIndex) >= lowered.size()) {
      return InvalidMir{zc::str("coordinator entry index is out of range")};
    }
    const auto& entry = lowered[ZC_ASSERT_NONNULL(entryFunctionIndex)];
    if (entry.returnCarrier().kind() != ValueTypeKind::Integer) {
      return InvalidMir{zc::str("coordinator entry does not return an integer status")};
    }
    const auto entryParameters = entry.parameters();
    if (entryParameters.size() != 0 && entryParameters.size() != 3) {
      return UnsupportedFeature{zc::str("coordinator entry has an unsupported arity")};
    }
    for (size_t index = 0; index < entryParameters.size(); ++index) {
      const auto& parameter = entryParameters[index];
      if (parameter.ordinal() != index + 1) {
        return InvalidMir{zc::str("coordinator entry parameter ordinals are not dense")};
      }
      if ((index == 0 && parameter.carrier() != status) ||
          (index > 0 && parameter.carrier() != pointer)) {
        return InvalidMir{zc::str("coordinator entry parameter carrier disagrees with ABI")};
      }
      parameters.add(Local(parameter.ordinal(), parameter.carrier()));
      entryArguments.add(Operand::localUse(parameter.ordinal()));
    }
  }
  const uint32_t firstLocalOrdinal = static_cast<uint32_t>(parameters.size() + 1);
  zc::Vector<Local> locals;
  locals.add(Local(firstLocalOrdinal, status));
  zc::Maybe<uint32_t> resultOrdinal;
  ValueType returnCarrier = status;
  if (entryFunctionIndex != zc::none) {
    const auto& entry = lowered[ZC_ASSERT_NONNULL(entryFunctionIndex)];
    returnCarrier = entry.returnCarrier();
    resultOrdinal = firstLocalOrdinal + 1;
    locals.add(Local(ZC_ASSERT_NONNULL(resultOrdinal), returnCarrier));
  }
  zc::Vector<BasicBlock> blocks;
  const auto appendBlock = [&](Terminator&& terminator) {
    const auto id = ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(blocks.size() + 1));
    blocks.add(BasicBlock(id, zc::mv(terminator)));
  };
  const auto targetBlockOrdinal = [&]() -> uint32_t {
    return static_cast<uint32_t>(blocks.size() + 2);
  };
  zc::Maybe<uint32_t> traceModuleCall;
  zc::Maybe<uint32_t> traceModuleComplete;
  zc::Maybe<uint32_t> traceEntry;
  zc::Maybe<uint32_t> traceFallback;
  zc::Maybe<uint32_t> traceCoordinatorReturn;
  if (trace) {
    zc::Vector<ValueType> stringParam;
    stringParam.add(pointer);
    traceModuleCall =
        declareTestTraceSymbol("zom_test_init_trace_module_call"_zc, zc::mv(stringParam));
    zc::Vector<ValueType> stringParam2;
    stringParam2.add(pointer);
    traceModuleComplete =
        declareTestTraceSymbol("zom_test_init_trace_module_complete"_zc, zc::mv(stringParam2));
    zc::Vector<ValueType> entryParam;
    entryParam.add(pointer);
    traceEntry = declareTestTraceSymbol("zom_test_init_trace_entry"_zc, zc::mv(entryParam));
    zc::Vector<ValueType> intParam;
    intParam.add(status);
    traceFallback = declareTestTraceSymbol("zom_test_init_trace_fallback"_zc, zc::mv(intParam));
    zc::Vector<ValueType> intParam2;
    intParam2.add(status);
    traceCoordinatorReturn =
        declareTestTraceSymbol("zom_test_init_trace_coordinator_return"_zc, zc::mv(intParam2));
  }
  const auto appendTraceStringCall = [&](zc::Maybe<uint32_t> helperOrdinal,
                                         zc::StringPtr text) -> zc::Maybe<InvalidMir> {
    auto symbolOperand = testTraceStringOperand(text);
    if (symbolOperand == zc::none) {
      return InvalidMir{zc::str("coordinator trace string has no constant operand")};
    }
    zc::Vector<Operand> arguments;
    arguments.add(zc::mv(ZC_ASSERT_NONNULL(symbolOperand)));
    const uint32_t continuation = targetBlockOrdinal();
    auto call = Terminator::externCall(ZC_ASSERT_NONNULL(helperOrdinal), 0, zc::mv(arguments),
                                       ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
    if (call == zc::none) {
      return InvalidMir{zc::str("coordinator trace call cannot be constructed")};
    }
    appendBlock(zc::mv(ZC_ASSERT_NONNULL(call)));
    return zc::none;
  };
  const auto appendTraceIntCall = [&](uint32_t helperOrdinal,
                                      uint32_t value) -> zc::Maybe<InvalidMir> {
    zc::Vector<Operand> arguments;
    arguments.add(integerOperand(status, value));
    const uint32_t continuation = targetBlockOrdinal();
    auto call = Terminator::externCall(helperOrdinal, 0, zc::mv(arguments),
                                       ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
    if (call == zc::none) {
      return InvalidMir{zc::str("coordinator trace call cannot be constructed")};
    }
    appendBlock(zc::mv(ZC_ASSERT_NONNULL(call)));
    return zc::none;
  };
  for (const auto& target : targets) {
    if (!isModuleInitializerSymbolName(target.symbol.asPtr())) {
      return InvalidMir{zc::str("coordinator target is not a module initializer symbol")};
    }
    zc::Maybe<uint32_t> externalOrdinal;
    if (target.currentModule) {
      if (!hasLocalInit || localInitFunctionIndex == zc::none) {
        return InvalidMir{zc::str("coordinator current-module target has no local initializer")};
      }
      if (target.symbol != ownInitSymbol) {
        return InvalidMir{zc::str("coordinator current-module target symbol disagrees")};
      }
    } else {
      if (target.symbol == ownInitSymbol) {
        return InvalidMir{zc::str("coordinator own initializer target is not current-module")};
      }
      auto symbolOrdinal = declareModuleInitializerSymbol(target.symbol);
      if (symbolOrdinal == zc::none) {
        return InvalidMir{zc::str("coordinator external target cannot be declared")};
      }
      externalOrdinal = ZC_ASSERT_NONNULL(symbolOrdinal);
    }
    if (trace) {
      zc::Maybe<InvalidMir> traceFault =
          appendTraceStringCall(traceModuleCall, target.symbol.asPtr());
      if (traceFault != zc::none) return zc::mv(ZC_ASSERT_NONNULL(traceFault));
    }
    {
      const uint32_t continuation = targetBlockOrdinal();
      zc::Maybe<Terminator> call;
      if (target.currentModule) {
        call =
            Terminator::callFunction(ZC_ASSERT_NONNULL(localInitFunctionIndex), firstLocalOrdinal,
                                     {}, ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
      } else {
        call = Terminator::externCall(ZC_ASSERT_NONNULL(externalOrdinal), firstLocalOrdinal, {},
                                      ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
      }
      if (call == zc::none) {
        return InvalidMir{zc::str("coordinator target call cannot be constructed")};
      }
      appendBlock(zc::mv(ZC_ASSERT_NONNULL(call)));
    }
    if (trace) {
      zc::Maybe<InvalidMir> traceFault =
          appendTraceStringCall(traceModuleComplete, target.symbol.asPtr());
      if (traceFault != zc::none) return zc::mv(ZC_ASSERT_NONNULL(traceFault));
    }
    coordinatorOrder.add(zc::str(target.symbol.asPtr()));
  }
  if (entryFunctionIndex != zc::none) {
    if (trace) {
      if (fallbackTraceKind != 0) {
        zc::Maybe<InvalidMir> traceFault =
            appendTraceIntCall(ZC_ASSERT_NONNULL(traceFallback), fallbackTraceKind);
        if (traceFault != zc::none) return zc::mv(ZC_ASSERT_NONNULL(traceFault));
      } else {
        zc::Maybe<InvalidMir> traceFault = appendTraceStringCall(traceEntry, entryTraceName);
        if (traceFault != zc::none) return zc::mv(ZC_ASSERT_NONNULL(traceFault));
      }
    }
    const uint32_t continuation = targetBlockOrdinal();
    auto call = Terminator::callFunction(ZC_ASSERT_NONNULL(entryFunctionIndex),
                                         ZC_ASSERT_NONNULL(resultOrdinal), zc::mv(entryArguments),
                                         ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(continuation)));
    if (call == zc::none) {
      return InvalidMir{zc::str("coordinator entry call cannot be constructed")};
    }
    appendBlock(zc::mv(ZC_ASSERT_NONNULL(call)));
    appendBlock(Terminator::returnLocal(ZC_ASSERT_NONNULL(resultOrdinal)));
  } else {
    if (trace) {
      zc::Maybe<InvalidMir> traceFault =
          appendTraceIntCall(ZC_ASSERT_NONNULL(traceCoordinatorReturn), 0);
      if (traceFault != zc::none) return zc::mv(ZC_ASSERT_NONNULL(traceFault));
    }
    appendBlock(Terminator::returnInteger(ZC_ASSERT_NONNULL(IntegerConstant::from(status, 0))));
  }
  auto function = Function(identity::DefId{}, zc::str("zom.module_init"), returnCarrier,
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks));
  return zc::mv(function);
}

bool ModuleLowerer::planModuleInitialization(
    bool hasLocalDynamicInit, bool invalidNamed, zc::Maybe<zc::String>& ownInitSymbolMaybe,
    zc::Vector<ModuleInitializationTarget>& coordinatorTargets, bool& emitModuleCoordinator,
    zc::String& reason) {
  bool localDynamicInit = hasLocalDynamicInit;
  if (localDynamicInit) {
    auto symbol = ownModuleInitializerSymbol();
    if (symbol == zc::none || !isModuleInitializerSymbolName(ZC_ASSERT_NONNULL(symbol).asPtr())) {
      reason = zc::str("module has dynamic actions without a verified identity");
      return false;
    }
    ownInitSymbolMaybe = zc::mv(symbol);
  }
  emitModuleCoordinator = metadata.synthesizeProcessEntry && !invalidNamed &&
                          (localDynamicInit || metadata.moduleInitializationOrder.size() > 0);
  bool ownTargetSeen = false;
  if (emitModuleCoordinator) {
    if (metadata.moduleInitializationOrder.size() > 0) {
      for (const auto& target : metadata.moduleInitializationOrder) {
        if (!isModuleInitializerSymbolName(target.symbol.asPtr())) {
          reason = zc::str("coordinator target is not a module initializer symbol");
          return false;
        }
        const bool isOwnSymbol =
            localDynamicInit &&
            target.symbol.asPtr() == ZC_ASSERT_NONNULL(ownInitSymbolMaybe).asPtr();
        if (target.currentModule) {
          if (!isOwnSymbol) {
            reason = zc::str("coordinator current-module target is not this module");
            return false;
          }
          if (ownTargetSeen) {
            reason = zc::str("coordinator repeats this module initializer");
            return false;
          }
          ownTargetSeen = true;
        } else if (isOwnSymbol) {
          reason = zc::str("coordinator local initializer is not marked current-module");
          return false;
        }
        for (const auto& existing : coordinatorTargets) {
          if (existing.symbol.asPtr() == target.symbol.asPtr()) {
            reason = zc::str("coordinator repeats a module initializer target");
            return false;
          }
        }
        coordinatorTargets.add(
            ModuleInitializationTarget{zc::str(target.symbol.asPtr()), target.currentModule});
      }
      if (localDynamicInit && !ownTargetSeen) {
        reason = zc::str("coordinator omits this module's dynamic initializer");
        return false;
      }
    } else {
      if (!localDynamicInit) {
        reason = zc::str("coordinator has no dynamic initialization targets");
        return false;
      }
      coordinatorTargets.add(
          ModuleInitializationTarget{zc::str(ZC_ASSERT_NONNULL(ownInitSymbolMaybe).asPtr()), true});
    }
  }
  return true;
}

ModuleLowerer::EntryTraceInfo ModuleLowerer::computeEntryTrace(
    zc::Maybe<size_t> globalFallbackIndex, zc::Maybe<uint32_t> entryIndex,
    zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations) {
  uint32_t fallbackTraceKind = 0;
  zc::String entryTraceName = zc::str("main");
  if (globalFallbackIndex != zc::none) {
    const auto& fallbackGlobal = declarations[ZC_ASSERT_NONNULL(globalFallbackIndex)];
    if (fallbackGlobal.definitionKind == identity::DefinitionKind::Constant) {
      fallbackTraceKind = 3;
    } else if (fallbackGlobal.mutability == type::semantic::Mutability::Mutable) {
      fallbackTraceKind = 2;
    } else {
      fallbackTraceKind = 1;
    }
  } else if (entryIndex != zc::none) {
    ZC_IF_SOME(identities, metadata.identities) {
      ZC_IF_SOME(definition,
                 identities.definition(callables[ZC_ASSERT_NONNULL(entryIndex)].body.owner)) {
        if (definition.record().name().size() != 0) {
          entryTraceName = zc::str(definition.record().name());
        }
      }
    }
  }
  return EntryTraceInfo{fallbackTraceKind, zc::mv(entryTraceName)};
}

zc::OneOf<ModuleInitializationInfo, UnsupportedFeature, InvalidMir>
ModuleLowerer::appendModuleInitialization(
    zc::ArrayPtr<const mir::MirGlobalDeclaration> declarations,
    zc::ArrayPtr<const ModuleInitializationTarget> coordinatorTargets, bool hasLocalDynamicInit,
    bool emitModuleCoordinator, zc::StringPtr ownInitSymbol, EntryTraceInfo&& entryTrace,
    bool invalidNamed, zc::StringPtr invalidEntryName, zc::Vector<Function>& lowered) {
  ModuleInitializationInfo initializationInfo;
  zc::Maybe<uint32_t> localInitFunctionIndex;
  if (invalidNamed) {
    initializationInfo.blockedInvalidEntry = true;
    initializationInfo.invalidEntryName =
        invalidEntryName.size() != 0 ? zc::str(invalidEntryName) : zc::str("entry");
  }
  if (hasLocalDynamicInit) {
    auto built = buildModuleInitializer(declarations, zc::str(ownInitSymbol));
    if (built.is<UnsupportedFeature>()) {
      return UnsupportedFeature{zc::mv(built.get<UnsupportedFeature>())};
    }
    if (built.is<InvalidMir>()) { return InvalidMir{zc::mv(built.get<InvalidMir>())}; }
    localInitFunctionIndex = static_cast<uint32_t>(lowered.size());
    lowered.add(zc::mv(built.get<Function>()));
    initializationInfo.definesModuleInit = true;
    initializationInfo.moduleInitSymbol = zc::str(ownInitSymbol);
  }
  if (emitModuleCoordinator) {
    zc::Maybe<uint32_t> entryFunctionIndex;
    for (uint32_t index = 0; index < lowered.size(); ++index) {
      if (lowered[index].symbolName() != "zom.module_init"_zc) continue;
      if (entryFunctionIndex != zc::none) {
        return InvalidMir{zc::str("module has more than one process entry body")};
      }
      lowered[index] = zc::mv(lowered[index])
                           .withSymbolAndLinkage(zc::str("zom.entry"), FunctionLinkage::Internal);
      entryFunctionIndex = index;
    }
    auto built = buildModuleCoordinator(coordinatorTargets, hasLocalDynamicInit,
                                        hasLocalDynamicInit ? ownInitSymbol : zc::StringPtr{},
                                        localInitFunctionIndex, entryFunctionIndex, lowered.asPtr(),
                                        initializationInfo.coordinatorOrder,
                                        entryTrace.entryName.asPtr(), entryTrace.fallbackTraceKind);
    if (built.is<UnsupportedFeature>()) {
      return UnsupportedFeature{zc::mv(built.get<UnsupportedFeature>())};
    }
    if (built.is<InvalidMir>()) { return InvalidMir{zc::mv(built.get<InvalidMir>())}; }
    lowered.add(zc::mv(built.get<Function>()));
    initializationInfo.emitsCoordinator = true;
  }
  return zc::mv(initializationInfo);
}

}  // namespace zomlang::compiler::lir::detail
