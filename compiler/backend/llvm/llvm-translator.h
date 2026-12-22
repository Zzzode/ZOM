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

#pragma once

#include "compiler/lir/lir-module.h"
#include "zc/core/array.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::target {
class VerifiedTargetSelection;
}

// This header is the RFC 0021 LLVM isolation wall. It exposes a ZOM-native
// interface only: no `llvm/...` header is included here or reachable from any
// frontend header. Every LLVM type lives behind the Pimpl in the matching .cc,
// which is compiled and linked ONLY when ZOM_ENABLE_LLVM_BACKEND is ON.

namespace zomlang::compiler::backend::llvm {

enum class OptLevel : uint8_t { O0 = 0, O1 = 1, O2 = 2, O3 = 3 };

/// \brief Outcome of translating one LIR module to a verified LLVM module.
///
/// A translation succeeds only when `llvm::verifyModule` reports no broken
/// module. On success it retains the textual IR for inspection and testing and
/// the emitted native object-file bytes (RFC 0021 ObjectEmission phase); on
/// failure it carries the diagnostic text produced by the translator or the
/// verifier. No LLVM module, IR, or object is published on failure.
class LlvmTranslationResult final {
public:
  LlvmTranslationResult(LlvmTranslationResult&&) noexcept = default;
  LlvmTranslationResult& operator=(LlvmTranslationResult&&) noexcept = default;
  ZC_DISALLOW_COPY(LlvmTranslationResult);

  /// \brief Builds a success result carrying the verified IR and object bytes.
  ZC_NODISCARD static LlvmTranslationResult success(
      zc::String&& textualIr, zc::Array<uint8_t>&& objectCode,
      zc::Vector<zc::String>&& requiredRuntimeSymbols) noexcept {
    return LlvmTranslationResult(true, zc::mv(textualIr), zc::mv(objectCode), zc::heapString(""),
                                 zc::mv(requiredRuntimeSymbols));
  }
  /// \brief Builds a failure result carrying the diagnostic text.
  ZC_NODISCARD static LlvmTranslationResult failure(zc::String&& diagnostic) noexcept {
    return LlvmTranslationResult(false, zc::heapString(""), zc::heapArray<uint8_t>(0),
                                 zc::mv(diagnostic), zc::Vector<zc::String>());
  }

  /// \brief Runtime ABI symbols referenced by the optimized module, sorted
  ///        ascending in target-independent spelling.
  ZC_NODISCARD zc::ArrayPtr<const zc::String> requiredRuntimeSymbols() const noexcept {
    return requiredRuntimeSymbolsValue.asPtr();
  }
  ZC_NODISCARD bool verified() const noexcept { return verifiedValue; }
  ZC_NODISCARD zc::StringPtr textualIr() const noexcept { return textualIrValue; }
  /// \brief The emitted native object-file bytes; empty on failure.
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> objectCode() const noexcept {
    return objectCodeValue.asPtr();
  }
  ZC_NODISCARD zc::StringPtr diagnostic() const noexcept { return diagnosticValue; }

private:
  LlvmTranslationResult(bool verified, zc::String&& textualIr, zc::Array<uint8_t>&& objectCode,
                        zc::String&& diagnostic,
                        zc::Vector<zc::String>&& requiredRuntimeSymbols) noexcept
      : verifiedValue(verified),
        textualIrValue(zc::mv(textualIr)),
        objectCodeValue(zc::mv(objectCode)),
        diagnosticValue(zc::mv(diagnostic)),
        requiredRuntimeSymbolsValue(zc::mv(requiredRuntimeSymbols)) {}

  bool verifiedValue = false;
  zc::String textualIrValue;
  zc::Array<uint8_t> objectCodeValue;
  zc::String diagnosticValue;
  zc::Vector<zc::String> requiredRuntimeSymbolsValue;
};

/// \brief Deterministic RFC 0021 LIR -> LLVM translator behind the isolation wall.
class LlvmTranslator final {
public:
  LlvmTranslator();
  ~LlvmTranslator() noexcept;
  LlvmTranslator(LlvmTranslator&&) noexcept;
  LlvmTranslator& operator=(LlvmTranslator&&) noexcept;
  ZC_DISALLOW_COPY(LlvmTranslator);

  /// \brief Emits verified LLVM IR and object code for the selected target.
  ///
  /// Every optimization level promotes non-escaping slots into SSA. O1 through
  /// O3 also run the corresponding LLVM default per-module pipeline. LLVM
  /// verification must succeed before optimization and before object emission.
  ZC_NODISCARD LlvmTranslationResult
  translate(const lir::Module& module, const target::VerifiedTargetSelection& targetSelection,
            OptLevel optLevel);

private:
  struct Impl;
  zc::Own<Impl> impl;
};

}  // namespace zomlang::compiler::backend::llvm
