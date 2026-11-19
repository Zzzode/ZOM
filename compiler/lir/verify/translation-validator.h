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
// See the License for the specific language governing permissions and limitations
// under the License.

#pragma once

#include <cstdint>

#include "compiler/lir/lir-module.h"
#include "zc/core/array.h"
#include "zc/core/common.h"

namespace zomlang::compiler::mir {
struct MirFunction;
class MirCallableIdentity;
}  // namespace zomlang::compiler::mir

namespace zomlang::compiler::type {
class SemanticTypeStore;
}  // namespace zomlang::compiler::type

namespace zomlang::compiler::lir {

/// \brief Closed translation-validation fault tags (RFC 0053 slice 2).
///
/// Each tag names one way a structurally well-formed LIR module can fail to
/// preserve the semantics of the verified Built MIR functions it was lowered
/// from. Slice 2 covers single-function modules; multi-function call integrity
/// arrives in slice 3.
enum class TranslationFaultKind : uint8_t {
  /// The presented MIR function set and LIR function set differ in count.
  FunctionSetMismatch = 0x01,
  /// A matched function has a different MIR and LIR block count or order.
  BlockBijectionMismatch = 0x02,
  /// An expected MIR effect has no matching LIR effect, or an LIR instruction
  /// is unaccounted for.
  EffectMismatch = 0x03,
  /// A constant bit pattern or carrier differs across the hop.
  ConstantMismatch = 0x04,
  /// A place does not map to the slot the MIR local ordinal requires.
  PlaceMappingMismatch = 0x05,
  /// A comparison operator, or an rvalue operation kind, is not preserved.
  OperatorMismatch = 0x06,
  /// A terminator branch edge (including polarity) is not preserved under the
  /// block bijection.
  EdgeTargetMismatch = 0x07,
  /// The declared slot set or a slot carrier differs from the MIR locals.
  SlotSetMismatch = 0x08,
  /// A LIR call index does not resolve to the LIR function whose MIR owner is
  /// the MIR call's callee owner.
  CallCalleeMismatch = 0x09,
  /// A MIR TaskSpawn/TaskJoin terminator and its LIR ExternCall counterpart
  /// disagree on the runtime contract: the LIR terminator kind, the runtime
  /// symbol, an argument/result slot mapping, or the normal edge.
  ExternCallContractMismatch = 0x0a,
};

/// \brief One immutable translation-validation finding.
///
/// `mirBlockOrdinal` and `lirBlockOrdinal` locate the divergent block pair
/// (one-based; zero for a function-level finding). `statementIndex` is the
/// one-based LIR statement position in the block (zero for a terminator- or
/// function-level finding).
struct TranslationFinding final {
  TranslationFaultKind fault;
  uint32_t functionIndex = 0;
  uint32_t mirBlockOrdinal = 0;
  uint32_t lirBlockOrdinal = 0;
  uint32_t statementIndex = 0;
};

/// \brief Construct-level MIR-to-LIR translation validator (RFC 0053).
///
/// Proves that a LIR module preserves the semantics of the verified Built MIR
/// functions presented for lowering. The correspondence is derived by walking
/// MIR constructs, never by classifying whole-function shapes: every MIR
/// statement and terminator maps to zero or more LIR effects, block
/// terminators map under a dense block bijection, and the two sequences are
/// consumed in lockstep with no unaccounted LIR instruction.
///
/// The validator implements its own carrier derivation, integer bit
/// materialization, and place mapping; it shares no helper code with
/// `mir-to-lir.cc`. Slice 2 validates single-function modules in both lowering
/// modes the producer emits: the folded mode (a constant-only local whose only
/// use is the return is resolved to a direct `ReturnInteger` or
/// `ReturnAggregate` with no declared slot) and the materialized mode (MIR
/// locals map one-to-one to LIR parameter/local slots).
class TranslationValidator final {
public:
  /// \brief Validates one single-function lowering.
  /// \param mirFunction The verified Built MIR function handed to lowering.
  /// \param lirModule The LIR module the lowering produced.
  /// \param semanticTypes Session-owned store for the MIR semantic types.
  /// \return None when the LIR preserves the MIR, else the first finding.
  ZC_NODISCARD static zc::Maybe<TranslationFinding> validate(
      const mir::MirFunction& mirFunction, const Module& lirModule,
      const type::SemanticTypeStore& semanticTypes) noexcept;

  /// \brief Validates a multi-function lowering by owner correspondence.
  ///
  /// Every presented MIR function must match exactly one LIR function by
  /// definition owner and vice versa; each matched pair passes the
  /// single-function correspondence, and every LIR `Call` index must resolve
  /// to the LIR function whose MIR owner is the MIR call's callee owner.
  ///
  /// \param mirFunctions The verified MIR functions handed to lowering, in any
  /// order (matching is by owner, never array position).
  /// \param lirModule The LIR module the lowering produced.
  /// \param semanticTypes Session-owned store for the MIR semantic types.
  /// \return None when the module preserves every MIR function, else the first
  /// finding in deterministic order.
  ZC_NODISCARD static zc::Maybe<TranslationFinding> validate(
      zc::ArrayPtr<const mir::MirFunction* const> mirFunctions, const Module& lirModule,
      const type::SemanticTypeStore& semanticTypes) noexcept;

  /// \brief Validates a multi-function lowering with explicit callee identities.
  ///
  /// Behaves as the owner-correspondence overload, except that every presented
  /// MIR function carries the full callable identity it was lowered as. A LIR
  /// `Call` index must resolve to the presented function whose identity equals
  /// the MIR call edge: a Source edge matches a Source identity naming the same
  /// definition, and an Instance edge matches the same monomorphized instance.
  /// This lets a source caller with an Instance call edge be validated against
  /// its substituted instance body (RFC 0056 Stage 4) and lets two instances of
  /// one template coexist: instance bodies keep the template DefId owner, so
  /// they are distinguished by their derived `zom.mono.<defkey>.<digest>`
  /// symbol rather than by owner.
  ///
  /// \param mirFunctions The verified MIR functions handed to lowering, in any
  /// order (matching is by full identity and the derived object symbol, never
  /// array position).
  /// \param presentedIdentities Identity of each `mirFunctions` entry at the
  /// same index; size must equal `mirFunctions.size()`.
  /// \param presentedIdentityFrames Length-framed instance identity of each
  /// entry (empty slice for a Source entry, the verified MonoInstance
  /// `identityFrame` bytes for an Instance entry); size must equal
  /// `mirFunctions.size()`. The bytes must outlive the call.
  /// \param lirModule The LIR module the lowering produced.
  /// \param semanticTypes Session-owned store for the MIR semantic types.
  /// \return None when the module preserves every MIR function, else the first
  /// finding in deterministic order.
  ZC_NODISCARD static zc::Maybe<TranslationFinding> validate(
      zc::ArrayPtr<const mir::MirFunction* const> mirFunctions,
      zc::ArrayPtr<const mir::MirCallableIdentity> presentedIdentities,
      zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> presentedIdentityFrames,
      const Module& lirModule, const type::SemanticTypeStore& semanticTypes) noexcept;
};

}  // namespace zomlang::compiler::lir
