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

#include "compiler/backend/llvm/llvm-c-abi-internal.h"

namespace zomlang::compiler::backend::llvm {
namespace {

::llvm::Type* scalarIntegerType(::llvm::LLVMContext& context, lir::IntegerBitWidth width) noexcept {
  return ::llvm::Type::getIntNTy(context, static_cast<unsigned>(width));
}

struct SysVAnalysis final {
  uint32_t count = 0;
  EightbyteClass classes[2] = {EightbyteClass::NoClass, EightbyteClass::NoClass};
  uint32_t f32Counts[2] = {0, 0};
  uint32_t f64Counts[2] = {0, 0};
  uint32_t maxEnds[2] = {0, 0};
};

EightbyteClass mergeEightbyteClass(EightbyteClass current, EightbyteClass incoming) noexcept {
  if (current == EightbyteClass::NoClass) return incoming;
  if (current == EightbyteClass::Integer || incoming == EightbyteClass::Integer) {
    return EightbyteClass::Integer;
  }
  return EightbyteClass::Sse;
}

bool validateAggregateLeaves(::llvm::StructType* type) {
  for (unsigned i = 0; i < type->getNumElements(); ++i) {
    auto* fieldType = type->getElementType(i);
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      if (!validateAggregateLeaves(nested)) return false;
      continue;
    }
    if (fieldType->isIntegerTy() || fieldType->isFloatTy() || fieldType->isDoubleTy()) continue;
    if (!fieldType->isPointerTy()) return false;
    if (::llvm::cast<::llvm::PointerType>(fieldType)->getAddressSpace() != 0) return false;
  }
  return true;
}

bool analyzeSysVLeaves(const ::llvm::DataLayout& layout, ::llvm::StructType* type,
                       uint64_t baseOffset, SysVAnalysis& analysis) {
  const auto* structLayout = layout.getStructLayout(type);
  for (unsigned i = 0; i < type->getNumElements(); ++i) {
    auto* fieldType = type->getElementType(i);
    const uint64_t at = baseOffset + structLayout->getElementOffset(i).getFixedValue();
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      if (!analyzeSysVLeaves(layout, nested, at, analysis)) return false;
      continue;
    }
    const uint32_t eightbyte = static_cast<uint32_t>(at / 8);
    if (eightbyte >= 2) return false;
    if (fieldType->isFloatTy()) {
      analysis.classes[eightbyte] =
          mergeEightbyteClass(analysis.classes[eightbyte], EightbyteClass::Sse);
      ++analysis.f32Counts[eightbyte];
      const uint32_t end = static_cast<uint32_t>(at % 8) + 4;
      if (end > analysis.maxEnds[eightbyte]) analysis.maxEnds[eightbyte] = end;
    } else if (fieldType->isDoubleTy()) {
      analysis.classes[eightbyte] =
          mergeEightbyteClass(analysis.classes[eightbyte], EightbyteClass::Sse);
      ++analysis.f64Counts[eightbyte];
      const uint32_t end = static_cast<uint32_t>(at % 8) + 8;
      if (end > analysis.maxEnds[eightbyte]) analysis.maxEnds[eightbyte] = end;
    } else if (fieldType->isPointerTy() || fieldType->isIntegerTy()) {
      analysis.classes[eightbyte] =
          mergeEightbyteClass(analysis.classes[eightbyte], EightbyteClass::Integer);
    }
  }
  return true;
}

::llvm::Type* eightbytePhysicalType(::llvm::LLVMContext& context, const SysVAnalysis& analysis,
                                    unsigned index, uint64_t size) {
  if (analysis.classes[index] == EightbyteClass::Integer) {
    const uint64_t bytes = index + 1 == analysis.count ? size - index * 8 : 8;
    return ::llvm::Type::getIntNTy(context, static_cast<unsigned>(bytes * 8));
  }
  if (analysis.f64Counts[index] != 0) return ::llvm::Type::getDoubleTy(context);
  if (analysis.f32Counts[index] == 1 && analysis.maxEnds[index] <= 4) {
    return ::llvm::Type::getFloatTy(context);
  }
  return ::llvm::VectorType::get(::llvm::Type::getFloatTy(context), 2, false);
}

bool collectHfaLeaves(const ::llvm::DataLayout& layout, ::llvm::StructType* type,
                      uint64_t baseOffset, uint32_t& count, bool& isDouble, bool& hasLeaf) {
  const auto* structLayout = layout.getStructLayout(type);
  for (unsigned i = 0; i < type->getNumElements(); ++i) {
    auto* fieldType = type->getElementType(i);
    const uint64_t at = baseOffset + structLayout->getElementOffset(i).getFixedValue();
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      if (!collectHfaLeaves(layout, nested, at, count, isDouble, hasLeaf)) return false;
      continue;
    }
    bool leafDouble = false;
    if (fieldType->isFloatTy()) {
      leafDouble = false;
    } else if (fieldType->isDoubleTy()) {
      leafDouble = true;
    } else {
      return false;
    }
    if (!hasLeaf) {
      isDouble = leafDouble;
      hasLeaf = true;
    } else if (isDouble != leafDouble) {
      return false;
    }
    const uint64_t elementSize = leafDouble ? 8 : 4;
    if (at != static_cast<uint64_t>(count) * elementSize) return false;
    ++count;
    if (count > 4) return false;
  }
  return true;
}

bool isHfa(const ::llvm::DataLayout& layout, ::llvm::StructType* type, bool& isDouble,
           uint32_t& count) {
  isDouble = false;
  count = 0;
  bool hasLeaf = false;
  if (!collectHfaLeaves(layout, type, 0, count, isDouble, hasLeaf)) return false;
  if (!hasLeaf || count == 0 || count > 4) return false;
  const uint64_t elementSize = isDouble ? 8 : 4;
  return layout.getTypeAllocSize(type).getFixedValue() ==
         static_cast<uint64_t>(count) * elementSize;
}

zc::Maybe<CAbiValue> classifySysVAggregate(::llvm::LLVMContext& context,
                                           const ::llvm::DataLayout& layout,
                                           ::llvm::StructType* logical, bool result,
                                           unsigned& gpRegisters, unsigned& sseRegisters) {
  CAbiValue value;
  value.logical = logical;
  if (!validateAggregateLeaves(logical)) return zc::none;
  const uint64_t size = layout.getTypeAllocSize(logical).getFixedValue();
  if (size == 0) return zc::none;
  if (size > 16) {
    value.pass = result ? CAbiPass::CopyPointer : CAbiPass::ByValue;
    value.physical = ::llvm::PointerType::getUnqual(context);
    if (result) --gpRegisters;
    return value;
  }
  SysVAnalysis analysis;
  analysis.count = static_cast<uint32_t>((size + 7) / 8);
  if (!analyzeSysVLeaves(layout, logical, 0, analysis)) return zc::none;
  ::llvm::Type* eightbyteTypes[2] = {nullptr, nullptr};
  unsigned neededGp = 0;
  unsigned neededSse = 0;
  for (uint32_t i = 0; i < analysis.count; ++i) {
    if (analysis.classes[i] == EightbyteClass::NoClass) return zc::none;
    eightbyteTypes[i] = eightbytePhysicalType(context, analysis, i, size);
    if (analysis.classes[i] == EightbyteClass::Integer) {
      ++neededGp;
    } else {
      ++neededSse;
    }
  }
  value.packing = CAbiAggregatePacking::Eightbyte;
  value.eightbyteCount = analysis.count;
  value.eightbyteClasses[0] = analysis.classes[0];
  value.eightbyteClasses[1] = analysis.classes[1];
  if (analysis.count == 1) {
    value.physical = eightbyteTypes[0];
  } else {
    value.physical = ::llvm::StructType::get(context, {eightbyteTypes[0], eightbyteTypes[1]});
  }
  if (result) {
    value.pass = CAbiPass::Register;
    return value;
  }
  if (gpRegisters < neededGp || sseRegisters < neededSse) {
    value.pass = CAbiPass::ByValue;
    value.physical = ::llvm::PointerType::getUnqual(context);
    return value;
  }
  gpRegisters -= neededGp;
  sseRegisters -= neededSse;
  value.pass = analysis.count == 1 ? CAbiPass::Register : CAbiPass::SplitRegister;
  return value;
}

zc::Maybe<CAbiValue> classifyAapcsAggregate(::llvm::LLVMContext& context,
                                            const ::llvm::DataLayout& layout,
                                            ::llvm::StructType* logical) {
  CAbiValue value;
  value.logical = logical;
  if (!validateAggregateLeaves(logical)) return zc::none;
  bool isDouble = false;
  uint32_t hfaCount = 0;
  if (isHfa(layout, logical, isDouble, hfaCount)) {
    value.pass = CAbiPass::Hfa;
    value.packing = CAbiAggregatePacking::Hfa;
    ::llvm::Type* element =
        isDouble ? ::llvm::Type::getDoubleTy(context) : ::llvm::Type::getFloatTy(context);
    value.physical = ::llvm::ArrayType::get(element, hfaCount);
    return value;
  }
  const uint64_t size = layout.getTypeAllocSize(logical).getFixedValue();
  if (size == 0) return zc::none;
  if (size > 16) {
    value.pass = CAbiPass::CopyPointer;
    value.physical = ::llvm::PointerType::getUnqual(context);
    return value;
  }
  const uint64_t wordCount = (size + 7) / 8;
  auto* i64 = ::llvm::Type::getInt64Ty(context);
  value.pass = CAbiPass::Register;
  value.packing = CAbiAggregatePacking::AapcsWord;
  value.eightbyteCount = static_cast<uint32_t>(wordCount);
  value.physical = wordCount == 1 ? static_cast<::llvm::Type*>(i64)
                                  : static_cast<::llvm::Type*>(::llvm::ArrayType::get(i64, 2));
  return value;
}

zc::Maybe<CAbiValue> classifyValue(bool sysv, const ::llvm::DataLayout& layout,
                                   ::llvm::LLVMContext& context,
                                   const lir::AggregateTypeTable& types, lir::ValueType carrier,
                                   lir::NarrowInteger narrow, bool result, bool extendNarrow,
                                   unsigned& gpRegisters, unsigned& sseRegisters) {
  if (carrier.kind() == lir::ValueTypeKind::Aggregate) {
    auto* logical = ::llvm::cast<::llvm::StructType>(llvmType(context, types, carrier));
    if (sysv) {
      return classifySysVAggregate(context, layout, logical, result, gpRegisters, sseRegisters);
    }
    return classifyAapcsAggregate(context, layout, logical);
  }
  auto* logical = llvmType(context, types, carrier);
  if (logical->isPointerTy() && carrier.pointerAddressSpace() != 0) return zc::none;
  CAbiValue value;
  value.logical = logical;
  value.physical = logical;
  value.pass = CAbiPass::Direct;
  if (extendNarrow && logical->isIntegerTy()) {
    if (logical->isIntegerTy(1) || narrow == lir::NarrowInteger::Unsigned) {
      value.extension = ::llvm::Attribute::ZExt;
    }
    if (narrow == lir::NarrowInteger::Signed) value.extension = ::llvm::Attribute::SExt;
  }
  if (sysv && !result) {
    if (logical->isIntegerTy() || logical->isPointerTy()) {
      if (gpRegisters != 0) --gpRegisters;
    } else if (logical->isFloatingPointTy()) {
      if (sseRegisters != 0) --sseRegisters;
    }
  }
  return value;
}

::llvm::Value* convertWordToEightbyte(::llvm::IRBuilder<>& builder, const CAbiValue& abi,
                                      unsigned index, ::llvm::Value* word) {
  ::llvm::Type* physical =
      abi.eightbyteCount == 1
          ? abi.physical
          : ::llvm::cast<::llvm::StructType>(abi.physical)->getElementType(index);
  if (abi.eightbyteClasses[index] == EightbyteClass::Integer) {
    if (physical->isIntegerTy(64)) return word;
    return builder.CreateTrunc(word, physical);
  }
  if (physical->isFloatTy()) {
    auto* i32 = ::llvm::Type::getInt32Ty(builder.getContext());
    return builder.CreateBitCast(builder.CreateTrunc(word, i32), physical);
  }
  return builder.CreateBitCast(word, physical);
}

::llvm::Value* convertEightbyteToWord(::llvm::IRBuilder<>& builder, ::llvm::Value* piece) {
  auto* type = piece->getType();
  auto* i64 = ::llvm::Type::getInt64Ty(builder.getContext());
  if (type->isIntegerTy()) {
    if (type->isIntegerTy(64)) return piece;
    return builder.CreateZExt(piece, i64);
  }
  if (type->isFloatTy()) {
    auto* i32 = ::llvm::Type::getInt32Ty(builder.getContext());
    return builder.CreateZExt(builder.CreateBitCast(piece, i32), i64);
  }
  return builder.CreateBitCast(piece, i64);
}

// Pack fields one by one so padding contributes zero bits even when LLVM
// aggregate memory stores leave those bytes undefined.
void packLeafWords(::llvm::IRBuilder<>& builder, const ::llvm::DataLayout& layout,
                   ::llvm::Value* aggregate, ::llvm::StructType& type, unsigned baseOffset,
                   ::llvm::MutableArrayRef<::llvm::Value*> words) {
  const auto* fields = layout.getStructLayout(&type);
  auto* i64 = ::llvm::Type::getInt64Ty(builder.getContext());
  auto* i32 = ::llvm::Type::getInt32Ty(builder.getContext());
  for (unsigned i = 0; i < type.getNumElements(); ++i) {
    auto* field = builder.CreateExtractValue(aggregate, i);
    auto* fieldType = type.getElementType(i);
    const unsigned at =
        baseOffset + static_cast<unsigned>(fields->getElementOffset(i).getFixedValue());
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      packLeafWords(builder, layout, field, *nested, at, words);
      continue;
    }
    ::llvm::Value* bits;
    if (fieldType->isIntegerTy()) {
      bits = fieldType->isIntegerTy(64) ? field : builder.CreateZExtOrTrunc(field, i64);
    } else if (fieldType->isFloatTy()) {
      bits = builder.CreateZExt(builder.CreateBitCast(field, i32), i64);
    } else if (fieldType->isDoubleTy()) {
      bits = builder.CreateBitCast(field, i64);
    } else {
      bits = builder.CreatePtrToInt(field, i64);
    }
    const unsigned wordIndex = at / 8;
    const unsigned bitShift = (at % 8) * 8;
    ::llvm::Value* shifted = bitShift == 0 ? bits : builder.CreateShl(bits, bitShift);
    words[wordIndex] = builder.CreateOr(words[wordIndex], shifted);
  }
}

::llvm::Value* buildAggregateFromWords(::llvm::IRBuilder<>& builder,
                                       const ::llvm::DataLayout& layout, ::llvm::StructType* type,
                                       unsigned baseOffset,
                                       ::llvm::ArrayRef<::llvm::Value*> words) {
  const auto* fields = layout.getStructLayout(type);
  auto* i32 = ::llvm::Type::getInt32Ty(builder.getContext());
  ::llvm::Value* aggregate = ::llvm::ConstantAggregateZero::get(type);
  for (unsigned i = 0; i < type->getNumElements(); ++i) {
    auto* fieldType = type->getElementType(i);
    const unsigned at =
        baseOffset + static_cast<unsigned>(fields->getElementOffset(i).getFixedValue());
    ::llvm::Value* value;
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      value = buildAggregateFromWords(builder, layout, nested, at, words);
    } else {
      auto* word = words[at / 8];
      const unsigned bitShift = (at % 8) * 8;
      auto* shifted = bitShift == 0 ? word : builder.CreateLShr(word, bitShift);
      if (fieldType->isFloatTy()) {
        value = builder.CreateBitCast(builder.CreateTrunc(shifted, i32), fieldType);
      } else if (fieldType->isDoubleTy()) {
        value = builder.CreateBitCast(shifted, fieldType);
      } else if (fieldType->isPointerTy()) {
        value = builder.CreateIntToPtr(shifted, fieldType);
      } else if (fieldType->isIntegerTy(64)) {
        value = shifted;
      } else {
        value = builder.CreateTrunc(shifted, fieldType);
      }
    }
    aggregate = builder.CreateInsertValue(aggregate, value, i);
  }
  return aggregate;
}

void collectLeafValues(::llvm::IRBuilder<>& builder, ::llvm::Value* aggregate,
                       ::llvm::StructType* type, zc::Vector<::llvm::Value*>& leaves) {
  for (unsigned i = 0; i < type->getNumElements(); ++i) {
    auto* field = builder.CreateExtractValue(aggregate, i);
    auto* fieldType = type->getElementType(i);
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      collectLeafValues(builder, field, nested, leaves);
    } else {
      leaves.add(field);
    }
  }
}

::llvm::Value* buildAggregateFromArray(::llvm::IRBuilder<>& builder, ::llvm::StructType* type,
                                       ::llvm::Value* array, unsigned& index) {
  ::llvm::Value* aggregate = ::llvm::ConstantAggregateZero::get(type);
  for (unsigned i = 0; i < type->getNumElements(); ++i) {
    auto* fieldType = type->getElementType(i);
    ::llvm::Value* field;
    if (auto* nested = ::llvm::dyn_cast<::llvm::StructType>(fieldType)) {
      field = buildAggregateFromArray(builder, nested, array, index);
    } else {
      field = builder.CreateExtractValue(array, {index});
      ++index;
    }
    aggregate = builder.CreateInsertValue(aggregate, field, i);
  }
  return aggregate;
}

::llvm::Value* packPhysical(::llvm::IRBuilder<>& builder, const ::llvm::DataLayout& layout,
                            const CAbiValue& abi, ::llvm::Value* aggregate) {
  auto* logical = ::llvm::cast<::llvm::StructType>(abi.logical);
  if (abi.packing == CAbiAggregatePacking::Hfa) {
    zc::Vector<::llvm::Value*> leaves;
    collectLeafValues(builder, aggregate, logical, leaves);
    ::llvm::Value* array = ::llvm::ConstantAggregateZero::get(abi.physical);
    for (unsigned i = 0; i < leaves.size(); ++i) {
      array = builder.CreateInsertValue(array, leaves[i], i);
    }
    return array;
  }
  auto* i64 = ::llvm::Type::getInt64Ty(builder.getContext());
  ::llvm::Value* words[2] = {::llvm::ConstantInt::get(i64, 0), ::llvm::ConstantInt::get(i64, 0)};
  packLeafWords(builder, layout, aggregate, *logical, 0,
                ::llvm::MutableArrayRef<::llvm::Value*>(words, 2));
  if (abi.packing == CAbiAggregatePacking::AapcsWord) {
    if (abi.eightbyteCount == 1) return words[0];
    ::llvm::Value* array = ::llvm::ConstantAggregateZero::get(abi.physical);
    array = builder.CreateInsertValue(array, words[0], 0);
    return builder.CreateInsertValue(array, words[1], 1);
  }
  if (abi.eightbyteCount == 1) return convertWordToEightbyte(builder, abi, 0, words[0]);
  ::llvm::Value* packed = ::llvm::ConstantAggregateZero::get(abi.physical);
  packed = builder.CreateInsertValue(packed, convertWordToEightbyte(builder, abi, 0, words[0]), 0);
  return builder.CreateInsertValue(packed, convertWordToEightbyte(builder, abi, 1, words[1]), 1);
}

::llvm::Value* unpackPhysical(::llvm::IRBuilder<>& builder, const ::llvm::DataLayout& layout,
                              const CAbiValue& abi, ::llvm::Value* physical) {
  auto* logical = ::llvm::cast<::llvm::StructType>(abi.logical);
  if (abi.packing == CAbiAggregatePacking::Hfa) {
    unsigned index = 0;
    return buildAggregateFromArray(builder, logical, physical, index);
  }
  auto* i64 = ::llvm::Type::getInt64Ty(builder.getContext());
  ::llvm::Value* words[2] = {::llvm::ConstantInt::get(i64, 0), ::llvm::ConstantInt::get(i64, 0)};
  if (abi.packing == CAbiAggregatePacking::AapcsWord) {
    if (abi.eightbyteCount == 1) {
      words[0] = physical;
    } else {
      words[0] = builder.CreateExtractValue(physical, 0);
      words[1] = builder.CreateExtractValue(physical, 1);
    }
  } else if (abi.eightbyteCount == 1) {
    words[0] = convertEightbyteToWord(builder, physical);
  } else {
    words[0] = convertEightbyteToWord(builder, builder.CreateExtractValue(physical, 0));
    words[1] = convertEightbyteToWord(builder, builder.CreateExtractValue(physical, 1));
  }
  return buildAggregateFromWords(builder, layout, logical, 0,
                                 ::llvm::ArrayRef<::llvm::Value*>(words, 2));
}

}  // namespace

::llvm::Type* llvmType(::llvm::LLVMContext& context, const lir::AggregateTypeTable& types,
                       const lir::ValueType& carrier) noexcept {
  if (carrier.kind() == lir::ValueTypeKind::Pointer) {
    return ::llvm::PointerType::get(context, carrier.pointerAddressSpace());
  }
  if (carrier.kind() == lir::ValueTypeKind::Unit) { return ::llvm::Type::getVoidTy(context); }
  if (carrier.kind() == lir::ValueTypeKind::Float) {
    if (carrier.floatFormat() == lir::FloatFormat::Binary32) {
      return ::llvm::Type::getFloatTy(context);
    }
    return ::llvm::Type::getDoubleTy(context);
  }
  if (carrier.kind() == lir::ValueTypeKind::Aggregate) {
    zc::Vector<::llvm::Type*> fieldTypes;
    for (const auto& field : types.fields(carrier)) {
      fieldTypes.add(llvmType(context, types, field.type));
    }
    ::llvm::ArrayRef<::llvm::Type*> fieldRef(fieldTypes.begin(), fieldTypes.size());
    return ::llvm::StructType::get(context, fieldRef);
  }
  return scalarIntegerType(context, carrier.integerWidth());
}

zc::Maybe<ExternalFunction> declareExternal(::llvm::Module& module,
                                            const lir::AggregateTypeTable& types,
                                            const lir::ExternalSymbol& symbol) {
  const auto& triple = module.getTargetTriple();
  const auto& layout = module.getDataLayout();
  const bool sysv = triple.getArch() == ::llvm::Triple::x86_64;
  const bool aapcs = triple.getArch() == ::llvm::Triple::aarch64;
  if ((!sysv && !aapcs) || !layout.isLittleEndian() || layout.getPointerSize() != 8) {
    return zc::none;
  }
  const bool extendNarrow = sysv || triple.isOSDarwin();
  auto& context = module.getContext();
  auto* pointer = ::llvm::PointerType::getUnqual(context);
  unsigned gpRegisters = sysv ? 6 : 0;
  unsigned sseRegisters = sysv ? 8 : 0;
  auto classifiedResult =
      classifyValue(sysv, layout, context, types, symbol.returnCarrier(), symbol.returnInteger(),
                    true, extendNarrow, gpRegisters, sseRegisters);
  if (classifiedResult == zc::none) return zc::none;
  const CAbiValue result = ZC_ASSERT_NONNULL(classifiedResult);
  const bool resultInMemory = result.pass == CAbiPass::CopyPointer;
  zc::Vector<::llvm::Type*> parameterTypes;
  zc::Vector<CAbiValue> parameters;
  if (resultInMemory) parameterTypes.add(pointer);
  for (size_t index = 0; index < symbol.parameterCarriers().size(); ++index) {
    auto classified = classifyValue(sysv, layout, context, types, symbol.parameterCarriers()[index],
                                    symbol.argumentInteger(index), false, extendNarrow, gpRegisters,
                                    sseRegisters);
    if (classified == zc::none) return zc::none;
    const CAbiValue argument = ZC_ASSERT_NONNULL(classified);
    parameters.add(argument);
    if (argument.pass == CAbiPass::SplitRegister) {
      auto* split = ::llvm::cast<::llvm::StructType>(argument.physical);
      for (auto* element : split->elements()) parameterTypes.add(element);
    } else {
      parameterTypes.add(argument.physical);
    }
  }
  auto* signature = ::llvm::FunctionType::get(
      resultInMemory ? ::llvm::Type::getVoidTy(context) : result.physical,
      ::llvm::ArrayRef<::llvm::Type*>(parameterTypes.begin(), parameterTypes.size()),
      symbol.isVariadic());
  auto* declaration = ::llvm::Function::Create(signature, ::llvm::GlobalValue::ExternalLinkage,
                                               symbol.symbol().cStr(), &module);
  if (symbol.kind() == lir::ExternalSymbolKind::ModuleInitializer) {
    declaration->setVisibility(::llvm::GlobalValue::HiddenVisibility);
  }
  declaration->setCallingConv(::llvm::CallingConv::C);
  // RFC 0006 panic entry points never return. The attribute lets the optimizer
  // remove the verified-unreachable continuation without weakening the trap
  // that guards a genuinely impossible LIR edge.
  if (symbol.symbol() == "__zom_panic"_zc || symbol.symbol() == "__zom_abort_panic"_zc) {
    declaration->addFnAttr(::llvm::Attribute::NoReturn);
  }
  if (result.extension != ::llvm::Attribute::None) declaration->addRetAttr(result.extension);
  unsigned physicalIndex = 0;
  if (resultInMemory) {
    declaration->addParamAttr(physicalIndex,
                              ::llvm::Attribute::getWithStructRetType(context, result.logical));
    declaration->addParamAttr(physicalIndex, ::llvm::Attribute::getWithAlignment(
                                                 context, layout.getABITypeAlign(result.logical)));
    ++physicalIndex;
  }
  for (const auto& argument : parameters) {
    if (argument.pass == CAbiPass::ByValue) {
      declaration->addParamAttr(physicalIndex,
                                ::llvm::Attribute::getWithByValType(context, argument.logical));
      declaration->addParamAttr(physicalIndex,
                                ::llvm::Attribute::getWithAlignment(context, ::llvm::Align(8)));
    }
    if (argument.extension != ::llvm::Attribute::None) {
      declaration->addParamAttr(physicalIndex, argument.extension);
    }
    physicalIndex += argument.pass == CAbiPass::SplitRegister ? 2 : 1;
  }
  ExternalFunction external;
  external.declaration = declaration;
  external.result = result;
  external.parameters = zc::mv(parameters);
  external.sysv = sysv;
  external.extendNarrow = extendNarrow;
  external.gpRegisters = gpRegisters;
  external.sseRegisters = sseRegisters;
  return external;
}

zc::Maybe<::llvm::Value*> emitExternalCall(
    ::llvm::IRBuilder<>& builder, const ::llvm::DataLayout& layout,
    const ExternalFunction& external, zc::ArrayPtr<::llvm::Value* const> arguments,
    zc::ArrayPtr<const lir::NarrowInteger> variadicIntegers) {
  auto& context = builder.getContext();
  const size_t fixedCount = external.parameters.size();
  if (arguments.size() < fixedCount) return zc::none;
  const size_t variadicCount = arguments.size() - fixedCount;
  if (variadicIntegers.size() != 0 && variadicIntegers.size() != variadicCount) return zc::none;
  if (variadicCount != 0 && !external.declaration->isVarArg()) return zc::none;
  auto& entry = builder.GetInsertBlock()->getParent()->getEntryBlock();
  ::llvm::IRBuilder<> entryBuilder(&entry, entry.getFirstInsertionPt());
  zc::Vector<::llvm::Value*> operands;
  ::llvm::AllocaInst* resultSlot = nullptr;
  if (external.result.pass == CAbiPass::CopyPointer) {
    resultSlot = entryBuilder.CreateAlloca(external.result.logical);
    operands.add(resultSlot);
  }
  ::llvm::AttributeList attributes = external.declaration->getAttributes();
  unsigned physicalIndex = static_cast<unsigned>(operands.size());
  for (size_t i = 0; i < fixedCount; ++i) {
    const CAbiValue& abi = external.parameters[i];
    auto* argument = arguments[i];
    switch (abi.pass) {
      case CAbiPass::Direct:
        operands.add(argument);
        ++physicalIndex;
        break;
      case CAbiPass::Register:
      case CAbiPass::Hfa:
        operands.add(packPhysical(builder, layout, abi, argument));
        ++physicalIndex;
        break;
      case CAbiPass::SplitRegister: {
        auto* packed = packPhysical(builder, layout, abi, argument);
        operands.add(builder.CreateExtractValue(packed, 0));
        operands.add(builder.CreateExtractValue(packed, 1));
        physicalIndex += 2;
        break;
      }
      case CAbiPass::CopyPointer:
      case CAbiPass::ByValue: {
        auto* storage = entryBuilder.CreateAlloca(abi.logical);
        if (abi.pass == CAbiPass::ByValue) storage->setAlignment(::llvm::Align(8));
        builder.CreateStore(argument, storage);
        operands.add(storage);
        ++physicalIndex;
        break;
      }
    }
  }
  unsigned gpRegisters = external.gpRegisters;
  unsigned sseRegisters = external.sseRegisters;
  auto* i32 = ::llvm::Type::getInt32Ty(context);
  auto* doubleType = ::llvm::Type::getDoubleTy(context);
  for (size_t i = 0; i < variadicCount; ++i) {
    auto* argument = arguments[fixedCount + i];
    auto* type = argument->getType();
    if (type->isIntegerTy()) {
      const unsigned bits = type->getIntegerBitWidth();
      ::llvm::Value* promoted = argument;
      if (bits < 32) {
        if (type->isIntegerTy(1)) {
          promoted = builder.CreateZExt(argument, i32, "vararg.zext");
        } else {
          const lir::NarrowInteger narrow =
              i < variadicIntegers.size() ? variadicIntegers[i] : lir::NarrowInteger::None;
          promoted = narrow == lir::NarrowInteger::Signed
                         ? builder.CreateSExt(argument, i32, "vararg.sext")
                         : builder.CreateZExt(argument, i32, "vararg.zext");
        }
      }
      operands.add(promoted);
      ++physicalIndex;
      if (external.sysv && gpRegisters != 0) --gpRegisters;
      continue;
    }
    if (type->isFloatingPointTy()) {
      operands.add(type->isFloatTy() ? builder.CreateFPExt(argument, doubleType, "vararg.fpext")
                                     : argument);
      ++physicalIndex;
      if (external.sysv && sseRegisters != 0) --sseRegisters;
      continue;
    }
    if (type->isPointerTy()) {
      if (::llvm::cast<::llvm::PointerType>(type)->getAddressSpace() != 0) return zc::none;
      operands.add(argument);
      ++physicalIndex;
      if (external.sysv && gpRegisters != 0) --gpRegisters;
      continue;
    }
    auto* aggregate = ::llvm::dyn_cast<::llvm::StructType>(type);
    if (aggregate == nullptr) return zc::none;
    auto classified = external.sysv ? classifySysVAggregate(context, layout, aggregate, false,
                                                            gpRegisters, sseRegisters)
                                    : classifyAapcsAggregate(context, layout, aggregate);
    if (classified == zc::none) return zc::none;
    const CAbiValue abi = ZC_ASSERT_NONNULL(classified);
    if (abi.pass == CAbiPass::Register || abi.pass == CAbiPass::Hfa) {
      if (!external.sysv && !external.extendNarrow && abi.packing == CAbiAggregatePacking::Hfa) {
        attributes = attributes.addAttributeAtIndex(
            context, physicalIndex + ::llvm::AttributeList::FirstArgIndex,
            ::llvm::Attribute::getWithStackAlignment(context, ::llvm::Align(8)));
      }
      operands.add(packPhysical(builder, layout, abi, argument));
      ++physicalIndex;
    } else if (abi.pass == CAbiPass::SplitRegister) {
      auto* packed = packPhysical(builder, layout, abi, argument);
      operands.add(builder.CreateExtractValue(packed, 0));
      operands.add(builder.CreateExtractValue(packed, 1));
      physicalIndex += 2;
    } else if (abi.pass == CAbiPass::ByValue) {
      auto* storage = entryBuilder.CreateAlloca(abi.logical);
      storage->setAlignment(::llvm::Align(8));
      builder.CreateStore(argument, storage);
      operands.add(storage);
      attributes = attributes.addAttributeAtIndex(
          context, physicalIndex + ::llvm::AttributeList::FirstArgIndex,
          ::llvm::Attribute::getWithByValType(context, abi.logical));
      attributes = attributes.addAttributeAtIndex(
          context, physicalIndex + ::llvm::AttributeList::FirstArgIndex,
          ::llvm::Attribute::getWithAlignment(context, ::llvm::Align(8)));
      ++physicalIndex;
    } else {
      // Aggregate classification yields only register, by-value, or indirect
      // passing; the indirect pointer copy covers the remaining case.
      auto* storage = entryBuilder.CreateAlloca(abi.logical);
      builder.CreateStore(argument, storage);
      operands.add(storage);
      ++physicalIndex;
    }
  }
  auto* call = builder.CreateCall(
      external.declaration, ::llvm::ArrayRef<::llvm::Value*>(operands.begin(), operands.size()));
  call->setCallingConv(external.declaration->getCallingConv());
  call->setAttributes(attributes);
  if (resultSlot != nullptr) return builder.CreateLoad(external.result.logical, resultSlot);
  if (external.result.pass == CAbiPass::Register || external.result.pass == CAbiPass::Hfa) {
    return unpackPhysical(builder, layout, external.result, call);
  }
  return call;
}

}  // namespace zomlang::compiler::backend::llvm
