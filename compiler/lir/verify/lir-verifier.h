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
#include "zc/core/common.h"

namespace zomlang::compiler::lir {

/// \brief Closed structural fault tags a LIR module can violate in isolation.
///
/// Every tag names a defect constructible through the public `lir::Module`
/// algebra; invariants the closed factories already make unrepresentable
/// (such as over-cap vectors) intentionally have no tag.
enum class LirVerificationFaultKind : uint8_t {
  /// A function symbol is empty, has a character outside the safe symbol
  /// charset, or two module functions share one symbol.
  EmptyOrDuplicateSymbol = 0x01,
  /// A function has no block or no block with ordinal one (its entry).
  MissingEntryBlock = 0x02,
  /// Two blocks of one function carry the same block ordinal.
  DuplicateBlockOrdinal = 0x03,
  /// Block ordinals start at one and are unique but skip an ordinal.
  NonDenseBlockOrdinals = 0x04,
  /// A block is not reachable from the entry block through terminator edges.
  UnreachableBlock = 0x05,
  /// Parameter or body-local ordinals are not the dense split ranges
  /// 1..P and P+1..P+L in declaration order, or the ranges overlap.
  NonDenseLocalSlots = 0x06,
  /// A statement or terminator references a slot ordinal that is neither a
  /// declared parameter nor a declared body local.
  UndeclaredLocalSlot = 0x07,
  /// A Goto, CondBranch, or Call terminator names a block the function does
  /// not declare.
  DanglingBlockTarget = 0x08,
  /// A Call passes a different argument count than the callee declares.
  TerminatorArity = 0x09,
  /// An Assign, Compare, Call, or aggregate return carries an operand,
  /// destination, argument, or result with an inconsistent carrier.
  CarrierMismatch = 0x0a,
  /// A CondBranch condition names a slot whose carrier is not one bit.
  ConditionNotBit1 = 0x0b,
  /// A Call terminator indexes a function outside the module range.
  CalleeIndexOutOfRange = 0x0c,
  /// A Return terminator carrier does not match the function return carrier.
  ReturnCarrierMismatch = 0x0d,
  /// A VtableAddr statement or ancestor slot indexes a vtable outside the module range.
  VtableOrdinalOutOfRange = 0x0e,
  /// A VtableSlotLoad statement indexes a slot outside the vtable's entries.
  VtableSlotOutOfRange = 0x0f,
  /// An IndirectCall terminator names a function-pointer slot whose carrier
  /// is not a pointer.
  IndirectCallTargetNotPointer = 0x10,
  /// A GlobalAddr statement indexes a global outside the module range.
  GlobalOrdinalOutOfRange = 0x11,
  /// A FunctionSymbolAddr statement indexes a function outside the module
  /// range.
  FunctionSymbolOrdinalOutOfRange = 0x12,
  /// A declaration has invalid C spelling or inconsistent runtime ownership.
  ExternSymbolNotInRuntimeDomain = 0x13,
  /// An ExternCall references an undeclared external symbol ordinal.
  ExternSymbolOrdinalOutOfRange = 0x14,
  /// An ancestor slot names its enclosing vtable.
  SelfReferentialSuperVtable = 0x15,
  /// A vtable's ordinal differs from its one-based module position.
  NonDenseVtableOrdinals = 0x16,
  /// A function carries an instance identity whose components are invalid.
  InvalidInstanceId = 0x17,
  /// Two module functions carry the same instance identity.
  DuplicateInstanceId = 0x18,
  /// A `zom.mono.` symbol and an instance identity disagree on presence.
  MonoInstanceSymbolMismatch = 0x19,
  /// An instance identity names a definition other than its function owner.
  InstanceOwnerMismatch = 0x1a,
  /// A runtime panic declaration does not have the RFC 0006
  /// `void(const ZomPanicInfo*)` ABI shape.
  RuntimePanicSignatureMismatch = 0x1b,
  /// A VtableSlotLoad names a role or slot index outside its role's range.
  VtableSlotRoleMismatch = 0x1c,
  /// A vtable, interface layout, or slot load disagrees with the closed layout.
  VtableLayoutMismatch = 0x1d,
  /// A drop thunk does not have the `unit(pointer(0))` signature.
  VtableDropThunkSignatureMismatch = 0x1e,
  /// A drop thunk is not an internal-linkage module function.
  VtableDropThunkLinkageMismatch = 0x1f,
  /// A typed provenance proof is missing for a vtable use.
  VtableProvenanceMissing = 0x20,
  /// A typed provenance proof conflicts with the required vtable shape.
  VtableProvenanceMismatch = 0x21,
  /// An indirect call targets a slot known to be a null method placeholder.
  VtableNullMethodCall = 0x22,
  /// A dynamic drop indirect call has a non-`unit(pointer(0))` signature.
  VtableDropCallSignatureMismatch = 0x23,
  /// An indirect call's callee role disagrees with the call site kind.
  VtableCallRoleMismatch = 0x24,
  /// A drop thunk is not semantically bound to its concrete cleanup recipe.
  VtableDropThunkBindingMismatch = 0x25,
  /// A module-initialization or coordinator function has an invalid signature.
  ModuleInitializerSignatureMismatch = 0x26,
  /// A module-initialization function has invalid linkage or visibility.
  ModuleInitializerLinkageMismatch = 0x27,
  /// Module-initialization metadata disagrees with the defined symbols.
  ModuleInitializerMetadataMismatch = 0x28,
  /// Coordinator initializer calls are incomplete or out of canonical order.
  ModuleInitializerCallOrderMismatch = 0x29,
  /// A module initializer is called more than once or outside the coordinator.
  ModuleInitializerDuplicateCall = 0x2a,
};

/// \brief One immutable structural verification finding.
///
/// Contexts locate the fault deterministically: `functionIndex` is the
/// zero-based module position, `blockOrdinal` the one-based LIR block ordinal
/// (zero for a function-level finding), and `statementIndex` the one-based
/// statement position within the block (zero for a terminator- or
/// function-level finding).
///
/// Every function-, block-, and statement-level finding copies the finding's
/// owning function's instance identity and canonical identity frame into
/// `instance` and `instanceFrame`; module-level findings leave both empty. The
/// frame is a non-owning view into the verified module, which must outlive the
/// finding.
struct LirVerificationFinding final {
  LirVerificationFaultKind fault;
  uint32_t functionIndex = 0;
  uint32_t blockOrdinal = 0;
  uint32_t statementIndex = 0;
  zc::Maybe<ir::InstanceId> instance = zc::none;
  zc::ArrayPtr<const uint8_t> instanceFrame = {};
};

/// \brief Structural verifier for the closed LIR module algebra (RFC 0053).
///
/// Validates a LIR module independently of its producer: dense block and slot
/// ordinals, declared terminator targets, intra-function reachability, slot
/// carrier consistency, and module-level call arity and carrier integrity.
/// The verifier never infers validity from a whole-function shape; each check
/// is local to one construct and runs in a fixed deterministic order.
class LirStructuralVerifier final {
public:
  /// \brief Verifies one LIR module structurally.
  /// \param module The LIR module a lowering produced.
  /// \return None when the module is well-formed, else the first finding in
  /// deterministic visitation order.
  ZC_NODISCARD static zc::Maybe<LirVerificationFinding> verify(const Module& module) noexcept;
};

}  // namespace zomlang::compiler::lir
