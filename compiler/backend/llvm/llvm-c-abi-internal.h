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

#pragma once

#include "compiler/backend/llvm/llvm-abi-support.hpp"
#include "compiler/lir/lir-module.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::backend::llvm {

/// \brief Physical C ABI passing mode selected for one LIR value.
enum class CAbiPass : uint8_t {
  /// A scalar whose logical LLVM type is already the physical parameter type.
  Direct,
  /// An aggregate packed into one physical register carrier value.
  Register,
  /// A SysV aggregate split across two physical register parameters.
  SplitRegister,
  /// An indirect argument or sret result passed through a pointer.
  CopyPointer,
  /// A SysV memory argument passed with an 8-byte aligned byval attribute.
  ByValue,
  /// An AAPCS64 homogeneous floating-point aggregate passed as an array.
  Hfa,
};

/// \brief Aggregate packing strategy attached to one classified ABI value.
enum class CAbiAggregatePacking : uint8_t {
  None,
  /// SysV AMD64 eightbyte classification into one or two register words.
  Eightbyte,
  /// AAPCS64 non-HFA packing into one or two integer register words.
  AapcsWord,
  /// AAPCS64 homogeneous floating-point array packing.
  Hfa,
};

/// \brief One classified SysV AMD64 eightbyte register class.
enum class EightbyteClass : uint8_t { NoClass, Sse, Integer };

/// \brief Target C ABI classification of one logical LIR carrier.
struct CAbiValue final {
  ::llvm::Type* logical = nullptr;
  ::llvm::Type* physical = nullptr;
  CAbiPass pass = CAbiPass::Direct;
  CAbiAggregatePacking packing = CAbiAggregatePacking::None;
  ::llvm::Attribute::AttrKind extension = ::llvm::Attribute::None;
  uint32_t eightbyteCount = 0;
  EightbyteClass eightbyteClasses[2] = {EightbyteClass::NoClass, EightbyteClass::NoClass};
};

/// \brief One declared external function and its fixed-prefix C ABI state.
struct ExternalFunction final {
  ::llvm::Function* declaration = nullptr;
  CAbiValue result;
  zc::Vector<CAbiValue> parameters;
  bool sysv = false;
  bool extendNarrow = false;
  unsigned gpRegisters = 0;
  unsigned sseRegisters = 0;
};

/// \brief Maps one LIR SSA carrier to its LLVM representation.
ZC_NODISCARD ::llvm::Type* llvmType(::llvm::LLVMContext& context,
                                    const lir::AggregateTypeTable& types,
                                    const lir::ValueType& carrier) noexcept;

/// \brief Declares one external function using the selected target C ABI.
ZC_NODISCARD zc::Maybe<ExternalFunction> declareExternal(::llvm::Module& module,
                                                         const lir::AggregateTypeTable& types,
                                                         const lir::ExternalSymbol& symbol);

/// \brief Emits one external call with per-position C ABI packing and attributes.
ZC_NODISCARD zc::Maybe<::llvm::Value*> emitExternalCall(
    ::llvm::IRBuilder<>& builder, const ::llvm::DataLayout& layout,
    const ExternalFunction& external, zc::ArrayPtr<::llvm::Value* const> arguments,
    zc::ArrayPtr<const lir::NarrowInteger> variadicIntegers = {});

}  // namespace zomlang::compiler::backend::llvm
