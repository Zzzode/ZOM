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
#include "compiler/mir/built-mir.h"
#include "zc/core/memory.h"

namespace zomlang::compiler::mir {
struct MirFunction;
class MirCallableIdentity;
}  // namespace zomlang::compiler::mir

namespace zomlang::compiler::ir {
class InstanceId;
}  // namespace zomlang::compiler::ir

namespace zomlang::compiler::type {
class SemanticTypeStore;
}  // namespace zomlang::compiler::type

namespace zomlang::compiler::lir {

/// \brief One caller/instance pair in a joined monomorphized emission.
///
/// `caller` is a concrete (non-parametric) source function whose entry block
/// terminator is a Call whose edge names `calleeIdentity`; `callee` is the
/// verified substituted instance body for that Instance edge. `calleeFrame`
/// carries the length-framed identity used to derive the instance symbol.
/// `calleeIdentity` must be an Instance identity; a Source unit fails the
/// whole joined lowering.
struct MonoCallUnit {
  const mir::MirFunction* caller;
  const mir::MirFunction* callee;
  mir::MirCallableIdentity calleeIdentity;
  zc::ArrayPtr<const uint8_t> calleeFrame;
};

/// \brief Minimal fail-closed MIR -> LIR lowering for one scalar module initializer.
///
/// This is the first vertical slice of RFC 0021 lowering. It admits a
/// verified Built MIR `ModuleInitializer` function with one source scope, one
/// result local, one block of `StorageLive` + `Assign(integer constant)` and a
/// `Return` of that local. It resolves the integer carrier width from the
/// function result type's primitive kind through the semantic type store, and
/// materializes the constant bit pattern from the canonical integer magnitude.
///
/// Every shape outside this slice (non-initializer functions, non-integer
/// results, multi-block bodies, non-constant returns, out-of-width constants)
/// returns `none`. No partial or best-effort LIR is ever produced.
class MirToLirLowering final {
public:
  /// \brief Lowers one scalar module initializer to a single-function LIR module.
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns `function.resultType`.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerScalarInitializer(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one scalar string-return function to a single-function LIR module.
  ///
  /// Admits a verified Built MIR standalone function with no locals, one block
  /// with no statements, and a `Return` of a constant. The constant is either a
  /// string (string literal return) or an
  /// integer (scalar literal return, including compile-time-folded
  /// float-to-int casts). For strings, it resolves the opaque-pointer carrier
  /// from the `Str` result type through the semantic type store, copies the
  /// canonical UTF-8 bytes into a `StringConstant`, and emits a `ReturnString`
  /// terminator. For integers, it resolves the integer carrier and emits a
  /// `ReturnInteger` terminator. The function folds to the reserved
  /// no-argument `zom.module_init` entry so the runtime `_start` runs it.
  /// Every shape outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns `function.resultType`.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerScalarReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one unsafe-block raw-pointer dereference return to a
  /// single-function LIR module.
  ///
  /// Admits a verified Built MIR `Function` with one raw-pointer `Parameter`
  /// local, two source scopes (root plus one unsafe
  /// child), and a single block whose two statements are the Enter/Exit
  /// unsafe-scope boundary markers and whose terminator returns a place-use of
  /// the parameter through a single `[Dereference]` projection. The raw-pointer
  /// parameter lowers to a pointer carrier local; the dereference is an
  /// offset-zero `LoadField` through that pointer slot into an integer carrier
  /// destination, and the block returns that destination. Every shape outside
  /// this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerRawDereferenceReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one raw-pointer write-read function to a single-function LIR module.
  ///
  /// Admits a verified Built MIR `Function` with one raw-pointer `Parameter`
  /// local, three source scopes (root plus two unsafe
  /// children), and a single block whose five statements are the Enter/Exit
  /// unsafe-scope boundary pairs for the write and return regions and an
  /// `Assign(Overwrite, [Dereference], constant)` between them, and whose
  /// terminator returns a place-use of the parameter through a single
  /// `[Dereference]` projection. The raw-pointer parameter lowers to a pointer
  /// carrier local; the write is an offset-zero `StoreField` of the constant
  /// through that pointer slot, and the read is an offset-zero `LoadField` into
  /// an integer carrier destination that the block returns. Every shape outside
  /// this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerRawPointerWriteReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one empty-body void function to a single-function LIR module.
  ///
  /// Admits exactly the verified Built MIR shape of a `Function` with no
  /// locals, one source scope, one block with no statements, and a
  /// `ReturnVoid` terminator. This is the destructor `deinit() { }` body
  /// shape: the callable result is Unit and no value is materialized. The
  /// function folds to the `zom.destructor` symbol. Every shape outside this
  /// slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns `function.resultType`.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerEmptyBodyVoidFunction(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one scalar constant-return function to a single-function LIR module.
  ///
  /// Admits the verified Built MIR shape of a `Function` with one `UserLocal`
  /// brought to life by `StorageLive` plus an initializing `Assign` of a
  /// `Use(constant)` rvalue, and a place-copy `Return` of that local. The
  /// constant is folded at lowering time into a `ReturnInteger` terminator, so
  /// the source local is not declared in LIR. This is the regular-function
  /// counterpart to `lowerScalarInitializer` (which handles the
  /// `ModuleInitializer` kind). The function folds to the reserved no-argument
  /// `zom.module_init` entry when it has no parameters. Every shape outside
  /// this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns `function.resultType`.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerScalarConstantReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one array-literal constant-index fold function to a scalar
  /// LIR module.
  ///
  /// Admits a verified Built MIR `Function` with one `UserLocal` of an array
  /// type and a single block whose sole statement is
  /// `StorageLive(local)` and whose terminator returns a constant. The array
  /// index was folded to a scalar literal at body-checker level, so the array
  /// local is never read and the LIR emits only the folded constant return.
  /// The function folds to the reserved no-argument `zom.module_init` entry.
  /// Every shape outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns `function.resultType`.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerArrayIndexFoldReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one struct-local field-return function to a scalar LIR module.
  ///
  /// Admits a verified Built MIR `Function` with one `UserLocal` of a struct
  /// type and a single block
  /// (`StorageLive(local); local = NominalAggregate{constant fields};
  /// return copy local.field`) whose result is one field's integer value. Because
  /// every aggregate element is a constant, the returned field is resolved at
  /// lowering time and emitted as the existing single-block integer-constant
  /// return; no struct is materialized in LIR. Every shape outside this slice
  /// returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns `function.resultType`.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerAggregateFieldInitializer(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one whole-struct constant return function to LIR.
  ///
  /// Admits a verified Built MIR `Function` with one `UserLocal` of a struct
  /// type and a single block
  /// (`StorageLive(local); local = NominalAggregate{constant fields};
  /// return copy local`) whose result is the whole struct (the return place has
  /// zero projections). Each aggregate element must be a constant of an integer
  /// carrier; the elements lower in MIR element order to the slots of a
  /// `ReturnAggregate` terminator (RFC 0021 carrier bundle). That MIR element
  /// order is the source struct-literal property order, NOT the nominal type's
  /// declared field order (which the signature facts discard by a digest sort),
  /// and it makes no claim about the target ABI struct layout. Every shape
  /// outside this slice, and any non-constant or non-integer element, returns
  /// `none`.
  ///
  /// The lowered function's return carrier is the first slot's integer carrier as
  /// a transitional placeholder to satisfy the translator entry check; it is not
  /// the real return type, which the translator builds as a literal struct from
  /// the slot carriers themselves.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the element types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerAggregateReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one multi-field struct-literal local summed over two fields.
  ///
  /// Admits a verified Built MIR `Function` with four dense locals (the
  /// aggregate `UserLocal`, two `Temporary` field slots, and the `Temporary`
  /// result), one block, and the statement sequence
  /// `StorageLive(aggregate); aggregate = NominalAggregate{constants};
  /// StorageLive(a); a = ExtractField(aggregate, i); StorageLive(b);
  /// b = ExtractField(aggregate, j); StorageLive(r);
  /// r = Arithmetic|Comparison(a, b); Return(copy r)`. The aggregate carrier's
  /// field order is the MIR NominalAggregate element order, so each extraction
  /// index addresses the field it read in source. Every shape outside this
  /// slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the field types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerLocalFieldBinaryReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one four-block boolean-conditional return function to LIR.
  ///
  /// Admits a verified Built MIR `Function` with one boolean parameter and an
  /// integer result, a four-block diamond
  /// (`entry: StorageLive(result); SwitchInt(bool param) -> then/else`;
  /// `then/else: Assign(result = arm); Goto(join)`; `join: Return(result)`)
  /// whose arms assign either an integer constant or a place-use of a parameter
  /// local. It lowers the `SwitchInt` to a `CondBranch` on the boolean parameter,
  /// the arm assigns to LIR `Assign` statements, and the place-use return to
  /// `ReturnLocal`. Every shape outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerConditionalReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one reducible four-block while-loop body return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with a boolean condition parameter
  /// and an integer user local, a reducible four-block loop
  /// (`entry: StorageLive(local); Assign(local = constant, Initialize);
  /// Goto(header)`; `header: SwitchInt(bool param) -> body (true), exit
  /// (default)`; `body: N Overwrite assigns of the local; Goto(exit)` when a
  /// trailing break is present or `Goto(header)` back-edge otherwise; `exit:
  /// Return(place-use local)`). Each body assign lowers a constant, parameter,
  /// or local place-use to a LIR `Assign`, and an Arithmetic or Comparison
  /// rvalue to a LIR `Arithmetic` or `Compare` statement. The header
  /// `SwitchInt` lowers to a `CondBranch`; the place-use return lowers to
  /// `ReturnLocal`. Every shape outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerLoopBodyReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one reducible four-block do-while loop-body return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with zero or more integer
  /// parameters, an integer user local (the accumulator), and
  /// a boolean temporary (the comparison result); a reducible four-block
  /// body-before-condition loop (`entry: StorageLive(local); Assign(local =
  /// constant, Initialize); Goto(body)`; `body: Assign(local = rvalue,
  /// Overwrite)...; Goto(condition)`; `condition: Assign(temp = Comparison(op,
  /// copy(local), constant), Initialize); SwitchInt(copy(temp)) [true -> body],
  /// default = exit`; `exit: Return(place-use local)`). The entry init assign
  /// lowers to a LIR `Assign`, the body writes to LIR `Assign`/`Arithmetic`/
  /// `Compare` statements, the condition comparison to a LIR `Compare`
  /// statement, the condition `SwitchInt` to a `CondBranch`, the
  /// entry/body `Goto`s to LIR `Goto`, and the place-use return to
  /// `ReturnLocal`. Every shape outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerDoWhileLoopBodyReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one reducible four-block while-loop comparison-condition
  /// body return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with zero or more integer
  /// parameters, an integer user local (the
  /// accumulator), and a boolean temporary (the comparison result); a
  /// reducible four-block condition-before-body loop (`entry:
  /// StorageLive(local); StorageLive(temp); Assign(local = constant,
  /// Initialize); Goto(condition)`; `condition: Assign(temp = Comparison(op,
  /// copy(local), constant), Overwrite); SwitchInt(copy(temp)) [true -> body],
  /// default = exit`; `body: Assign(local = rvalue, Overwrite)...;
  /// Goto(condition)`; `exit: Return(place-use local)`). The entry init assign
  /// lowers to a LIR `Assign`, the condition comparison to a LIR `Compare`
  /// statement, the condition `SwitchInt` to a `CondBranch`, the body writes
  /// to LIR `Assign`/`Arithmetic`/`Compare` statements, the entry/body `Goto`s
  /// to LIR `Goto`, and the place-use return to `ReturnLocal`. Every shape
  /// outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerWhileLoopBodyComparisonReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one reducible four-block for-loop return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with zero or more integer
  /// parameters, an integer user local (the loop variable), a boolean
  /// temporary (the comparison
  /// result), and an integer function-result local; a reducible four-block
  /// loop (`entry: StorageLive(result); StorageLive(local); Assign(local =
  /// constant, Initialize); Goto(header)`; `header: Assign(temp = Comparison(op,
  /// copy(local), constant), Initialize); SwitchInt(copy(temp)) [true -> body],
  /// default = exit`; `body: Assign(local = Arithmetic(op, copy(local),
  /// constant), Overwrite); Goto(header)`; `exit: Assign(result = constant,
  /// Initialize); Return(place-use result)`). The entry init assign lowers to a
  /// LIR `Assign`, the header comparison to a LIR `Compare` statement, the
  /// header `SwitchInt` to a `CondBranch`, the body arithmetic to a LIR
  /// `Arithmetic` statement, the entry/body `Goto`s to LIR `Goto`, the exit
  /// assign to a LIR `Assign`, and the place-use return to `ReturnLocal`.
  /// Every shape outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerForLoopReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one reducible four-block for-loop accumulator return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with zero or more integer
  /// parameters, an integer accumulator user local, an
  /// integer loop-variable user local, a boolean temporary (the comparison
  /// result), and an integer function-result local; a reducible four-block loop
  /// (`entry: StorageLive(result); StorageLive(acc); StorageLive(i);
  /// StorageLive(temp); Assign(acc = constant, Initialize); Assign(i = constant,
  /// Initialize); Assign(temp = Comparison(op, copy(i), constant), Initialize);
  /// Goto(header)`; `header: SwitchInt(copy(temp)) [true -> body], default =
  /// exit`; `body: Assign(acc = Arithmetic(op, copy(acc), copy(i)), Overwrite);
  /// Assign(i = Arithmetic(op, copy(i), constant), Overwrite); Assign(temp =
  /// Comparison(op, copy(i), constant), Overwrite); Goto(header)`; `exit:
  /// Assign(result = copy(acc), Initialize); Return(place-use result)`). The
  /// entry init assigns lower to LIR `Assign`s, the entry/body comparisons to
  /// LIR `Compare` statements, the header `SwitchInt` to a `CondBranch`, the
  /// body arithmetics to LIR `Arithmetic` statements, the entry/body `Goto`s to
  /// LIR `Goto`, the exit copy-assign to a LIR `Assign` of a local use, and the
  /// place-use return to `ReturnLocal`. Every shape outside this slice returns
  /// `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerForLoopAccumulatorReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one reducible seven-block nested for-loop accumulator return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with zero or more integer
  /// parameters, N integer accumulator user locals,
  /// an integer outer loop-variable user local, a boolean outer comparison
  /// temporary, an integer inner loop-variable user local, a boolean inner
  /// comparison temporary, and an integer function-result local; a reducible
  /// seven-block nested loop. The outer entry initializes the accumulators and
  /// outer loop variable and computes the first outer comparison; the outer
  /// header switches on the outer temp; the inner entry initializes the inner
  /// loop variable and computes the first inner comparison; the inner header
  /// switches on the inner temp; the inner body accumulates into the
  /// accumulators, updates the inner loop variable, and re-computes the inner
  /// comparison; the inner exit (outer continuation) updates the outer loop
  /// variable and re-computes the outer comparison; the outer exit copies the
  /// first accumulator into the result and returns it. Every shape outside
  /// this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerNestedForLoopAccumulatorReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one four-block comparison-driven conditional return to LIR.
  ///
  /// Admits a verified Built MIR `Function` with N integer parameters, an
  /// integer result local, and a boolean temporary; a
  /// four-block diamond whose entry computes `temp = (a CMP b)` with a
  /// `Comparison` rvalue over parameter/constant operands and switches on the
  /// temp, whose arms assign integer constants, and whose join returns the
  /// result. It lowers the comparison to a LIR `Compare` statement, the
  /// `SwitchInt` on the temp to a `CondBranch` on the temp local, and the
  /// place-use return to `ReturnLocal`. Non-constant arms and every shape outside
  /// this slice return `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerEqualityConditionalReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers K leading scalar locals followed by a comparison conditional
  /// to a single-function LIR module.
  ///
  /// Admits the verified shape of `let a: i32 = <lit/param/local>; ...; if (x
  /// CMP y) { return lt; } else { return le; }`: a parameter-local prefix, K
  /// integer `UserLocal` body locals each brought to life by one `StorageLive`
  /// plus an initializing `Assign` of a constant or zero-projection place, then
  /// a function-result local and a bool comparison temporary. The entry block
  /// holds the K preamble pairs before the comparison temp assignment and
  /// `SwitchInt`; lowering otherwise matches `lowerEqualityConditionalReturn`.
  /// The leading locals, result, parameters, and arm constants share one
  /// non-one-bit integer carrier; the comparison temporary is Bit1.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerLeadingLocalConditionalReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a four-block ternary-initialized local return to a
  /// single-function LIR module.
  ///
  /// Admits the verified Built MIR shape of `let a: T = ...; ...; let r: T =
  /// cond ? lt : le; return r;`: a parameter-local prefix, K leading integer
  /// `UserLocal` body locals each brought to life by one `StorageLive` plus an
  /// initializing `Assign` of a constant or zero-projection place, then one
  /// `UserLocal` holding the ternary result. The entry block holds the K
  /// preamble pairs plus one `StorageLive` for the ternary local before a
  /// `SwitchInt` on a bool parameter or earlier local; the two arm blocks each
  /// assign the ternary local a constant and jump to the join; the join returns
  /// the ternary local. Every carrier is an integer width; the condition is
  /// Bit1. The function folds to the reserved no-argument `zom.module_init`
  /// entry when it has no parameters, and keeps the parameterized
  /// `zom.ternary` symbol otherwise. Every other shape returns `none`.
  ///
  /// The same matcher lowers the RFC 0055 conditional-local-write diamond
  /// `let v: T; if (COND) { v = a; } else { v = b; } return v;`: its MIR is the
  /// same four-block UserLocal diamond with each arm a per-path `Initialize`
  /// (a missing arm is an empty block that leaves the join uninitialized for
  /// the ownership rail). The condition temporary is initialized either by a
  /// bool-literal `Use` or by a foldable scalar `Comparison` (`1 < 2`), the
  /// latter emitting one entry `Compare` statement.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerTernaryLocalReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a one-block sequential integer arithmetic body to a
  /// single-function LIR module.
  ///
  /// Admits the verified Built MIR shape of `let z: T = a OP b; ... return z;`
  /// and the direct `return a OP b;` form: one `Function` scope, a prefix of
  /// integer parameter locals followed by one or more body locals
  /// (`UserLocal`, `Temporary`, or `FunctionResult`), one block whose
  /// statements are one `StorageLive` plus one initializing `Assign` per body
  /// local in order, and a place-copy return of the last local. Each assigned
  /// rvalue is a `Use` (an integer constant or a zero-projection parameter or
  /// earlier-body-local place) or an `Arithmetic` rvalue whose operands have the
  /// same shape; exponentiation (`Pow`) stays outside the slice. Every assigned
  /// and returned carrier is one equal integer width (Bit1 admitted for bool
  /// carriers). The function
  /// folds to the reserved no-argument `zom.module_init` entry when it has no
  /// parameters, and keeps the parameterized `zom.arithmetic` symbol otherwise.
  /// Every other shape returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerArithmeticReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one scalar-local binary-overwrite-return function to LIR.
  ///
  /// Admits a verified Built MIR shape: one block with one user local brought
  /// to life by StorageLive plus an initializing Assign of a
  /// constant, then overwritten by one or more Arithmetic, Comparison, or Use
  /// rvalues whose operands are constants or place-uses of the parameter locals
  /// or the user local itself (`x = x + 1`), and a place-copy return of that
  /// local. Every carrier is one equal non-one-bit integer width. Every shape
  /// outside this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerScalarLocalOverwriteReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one sequential-local-return function to LIR.
  ///
  /// Admits a verified Built MIR shape where every binding is initialized by a
  /// constant literal: one block with N >= 2 user locals,
  /// each brought to life by StorageLive plus an initializing Assign of a
  /// constant, and a place-copy return of one of the user locals. Every
  /// carrier is one equal integer width. The function folds to the reserved
  /// no-argument `zom.module_init` entry when it has no parameters, and keeps
  /// the parameterized `zom.sequential` symbol otherwise. Every shape outside
  /// this slice returns `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerSequentialLocalReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one same-module zero-argument direct call to a two-function
  /// LIR module (caller plus its defined callee).
  ///
  /// Admits a caller `Function` with one integer result local and a two-block
  /// `Call` + `Return` body whose call takes zero arguments, together with a
  /// scalar constant-return callee (no locals, one block returning an integer
  /// constant). Both functions are *defined* in the emitted module, so
  /// the caller's call targets a real module-local function (a module-local
  /// index-derived symbol, the same documented boundary as the reserved
  /// module-initializer symbol); no external/synthetic callee symbol is invented.
  /// Every shape outside this slice returns `none`.
  ///
  /// \param caller Verified caller MIR function (the two-block Call+Return shape).
  /// \param callee Verified callee MIR function (the scalar constant-return shape).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one same-module direct call passing a single integer-constant
  /// argument to a one-parameter callee that returns that parameter.
  ///
  /// Admits a caller that is the two-block Call+Return shape whose call carries
  /// exactly one integer-constant argument (destination is the caller's result
  /// local), together with a callee that is a single-parameter function (one
  /// Parameter local, one block returning a place-use of that parameter). Both
  /// functions are defined in the emitted module; the
  /// caller's `Call` targets the module-local callee and threads the argument.
  /// Every shape outside this slice returns `none`. This is the first
  /// argument-carrying call lowering (RFC 0021 KR5.2); wider argument vectors and
  /// non-constant arguments are later steps.
  ///
  /// \param caller Verified caller MIR function (two-block Call+Return, one arg).
  /// \param callee Verified callee MIR function (single-parameter return shape).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithArgument(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a joined module of multiple caller/instance units.
  ///
  /// Generalizes the single-argument instance slice to several concrete source
  /// callers, each naming one verified instance. Callers are emitted first, in
  /// `units` order; the first parameter-free caller folds to the reserved
  /// `zom.module_init` entry and every additional root is emitted under a unique
  /// `zom.standalone_<N>` symbol (the first parameterized caller alone keeps
  /// `zom.caller`). Distinct instance bodies are appended once, in first
  /// reference order, each under its derived `zom.mono` symbol; each unit's
  /// call edge uses the positional index of its instance in the joined module.
  /// Two units naming the same instance share one emitted function. Every unit
  /// must satisfy the single-argument scalar caller/callee shape; otherwise the
  /// whole module returns `none`.
  ZC_NODISCARD static zc::Maybe<Module> lowerMonomorphicCallModule(
      zc::ArrayPtr<const MonoCallUnit> units, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a same-module direct call whose callee computes its result.
  ///
  /// The sibling call lowerings all require a callee that returns a constant or
  /// its own parameter. This one admits a callee that performs one scalar
  /// arithmetic operation before returning: a single block of
  /// `StorageLive(result)`, `Assign(result = <leaf> <op> <leaf>)`, and a
  /// place-copy `Return` of that result, where a leaf is one of the callee's
  /// parameters or a scalar constant. The callee may declare one or two
  /// parameters (`kMaxCallArguments` caps any call). The caller is the two-block
  /// shape the call lowerings already produce: entry `StorageLive` plus `Call`
  /// with the matching argument list, continuation `Return`.
  ///
  /// The carrier may be any scalar (integer, bool, or float). Every other
  /// construct — more than one arithmetic statement, a non-leaf operand, an
  /// aggregate, a call inside the callee — returns `none`.
  ///
  /// \param caller Verified two-block caller MIR function.
  /// \param callee Verified single-block arithmetic-return callee.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithArithmeticCallee(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a same-module direct call passing one integer-constant
  /// argument to a two-function LIR module where the callee is a four-block
  /// boolean-conditional return.
  ///
  /// Admits the caller shape lowered by `lowerCallModuleWithArgument` (two
  /// blocks: entry Call, continuation Return; one result local) and a callee
  /// with one boolean parameter, one result local, and four blocks (entry
  /// SwitchInt, then/else Assign+Goto, join Return) matching the verified
  /// boolean-conditional diamond. The call argument must be an integer
  /// constant of the callee parameter type, and the call must target the
  /// identified callee.
  ///
  /// \param caller Verified caller MIR function (two-block Call+Return, one arg).
  /// \param callee Verified callee MIR function (four-block conditional return).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithConditionalCallee(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a same-module direct call to a leading-local conditional
  /// callee to a two-function LIR module.
  ///
  /// Admits the caller shape of `lowerCallModuleWithConditionalCallee` (two
  /// blocks: entry Call with one constant argument, continuation Return) and a
  /// callee that the single-function `lowerLeadingLocalConditionalReturn` slice
  /// admits. The callee is lowered by that slice and re-emitted under
  /// `zom.callee`.
  ///
  /// \param caller Verified caller MIR function.
  /// \param callee Verified callee MIR function (four-block leading-local diamond).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithLeadingLocalCallee(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a same-module direct call to a chained-conditional callee
  /// to a two-function LIR module.
  ///
  /// Admits the caller shape lowered by `lowerCallModuleWithArgument` (two
  /// blocks: entry Call, continuation Return; one result local) and a callee
  /// with 2N+2 blocks (N >= 2) matching the verified chained-conditional
  /// return shape: N comparison/switch entry blocks, N then-arm blocks, one
  /// else-arm block, and one join block that returns the result. Each entry
  /// block lowers one equality comparison (parameter == literal) into a LIR
  /// Compare + CondBranch; each arm block assigns a literal and branches to
  /// the join. The call argument must be an integer constant of the callee
  /// parameter type, and the call must target the identified callee.
  ///
  /// \param caller Verified caller MIR function (two-block Call+Return, one arg).
  /// \param callee Verified callee MIR function (2N+2-block chained conditional).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithChainedConditionalCallee(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a same-module direct call passing two integer-constant
  /// arguments to a two-function LIR module.
  ///
  /// Admits the two-argument extension of the `lowerCallModuleWithArgument`
  /// shapes: the caller is either the trailing-one-local initializer shape
  /// (one UserLocal destination, empty continuation return) or the
  /// trailing-two-local Temporary/FunctionResult return shape (entry
  /// StorageLive(temporary) plus Call, continuation StorageLive(result),
  /// move temporary into result, StorageDead, return), both with a
  /// two-argument call, and a callee with exactly two parameter locals and a
  /// single block that returns its first parameter. Both call arguments must
  /// be integer constants of the matching callee parameter types, and the call
  /// must target the identified callee. Capped at two arguments; every other
  /// shape and argument count returns none.
  ///
  /// \param caller Verified caller MIR function (two-block two-arg call shape).
  /// \param callee Verified callee MIR function (two-parameter return shape).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithArguments(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a non-capturing closure call through a stored function
  /// address to a two-function LIR module (RFC 0057 slice 1b).
  ///
  /// Admits the verified pair: a callee with P integer parameter locals
  /// (1 <= P <= kMaxCallArguments) and one block returning one parameter, and
  /// a caller with two trailing locals (one pointer slot, one scalar result),
  /// whose entry block is `StorageLive(ptr); ptr = FunctionAddress(callee);
  /// StorageLive(result)` followed by a CodePointerCall through the pointer
  /// slot with P integer constant arguments, and whose continuation block
  /// returns the result. The address lowers to a FunctionSymbolAddr statement
  /// and the call to the generic LIR IndirectCall terminator. Every other
  /// shape returns `none`.
  ///
  /// \param caller Verified code-pointer-call caller MIR function.
  /// \param callee Verified non-capturing closure callee MIR function.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCodePointerCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers an RFC 0066 task-spawn caller and its entry thunk to a
  /// two-function LIR module.
  ///
  /// The caller's `TaskSpawn` names `thunk` by source identity. Because no MIR
  /// local holds the thunk address, the caller gains one synthesized LIR
  /// pointer slot (the highest ordinal) initialized by a `FunctionSymbolAddr`
  /// statement resolving the thunk's module-local function ordinal. The
  /// runtime call lowers to an `ExternCall` to `__zom_task_spawn` with the
  /// thunk pointer and the spawn's constant argument; the i64 handle lands in
  /// the spawn destination slot. The thunk is lowered as the second module
  /// function through the general scalar translator.
  /// \return The two-function module, or none when outside the admitted shape.
  ZC_NODISCARD static zc::Maybe<Module> lowerTaskSpawnModule(
      const mir::MirFunction& caller, const mir::MirFunction& thunk,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers an RFC 0060 combined spawn-join caller and its entry thunk
  /// to a two-function LIR module.
  ///
  /// The caller is the three-block shape `let seed; let handle = spawn
  /// thunk(seed); let answer = handle.join(); return answer`. Block one
  /// materializes the thunk address in the synthesized pointer slot and calls
  /// `__zom_task_spawn`; block two calls `__zom_task_join` on the moved handle
  /// and lands the i64 answer in its destination slot; block three returns that
  /// slot. The thunk lowers as the second module function through the general
  /// scalar translator. A parameter-free caller folds to `zom.module_init`, so
  /// the module is natively runnable.
  /// \return The two-function module, or none when outside the admitted shape.
  ZC_NODISCARD static zc::Maybe<Module> lowerCombinedTaskSpawnJoinModule(
      const mir::MirFunction& caller, const mir::MirFunction& thunk,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a by-value aggregate call to a two-function LIR module.
  ///
  /// Admits the verified pair: a caller
  /// `fn entry() -> T { let p: P = P { ..integer constants.. }; return f(p); }`
  /// (one aggregate-initialized `UserLocal`, one result `Temporary`, entry
  /// `StorageLive; p = NominalAggregate; StorageLive; Call(f, copy p) -> result`,
  /// continuation `return result`) and a callee
  /// `fn f(p: P) -> T { return p.<field>; }` (one struct `Parameter` local,
  /// single block returning a one-field projection of it). The nominal by-value
  /// argument is flattened in the admitted scalar pipeline: the caller aggregate
  /// elements (in source struct-literal order, the only field ordering this slice
  /// observes) lower to one integer call argument per field, and the callee's
  /// projected field selects the matching parameter slot. No struct is
  /// materialized; every non-integer element and every other shape returns
  /// `none`.
  ///
  /// \param caller Verified aggregate-caller MIR function.
  /// \param callee Verified by-value parameter-field callee MIR function.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerByValueAggregateCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a scalar-local direct call to a two-function LIR module.
  ///
  /// Admits the verified pair: a caller with one or two scalar `UserLocal`s
  /// initialized from constants (`let a: i32 = <constant>; ...; return f(a,
  /// b);`), one result `Temporary`, an entry of per-local
  /// `StorageLive; local = Use(constant)` followed by
  /// `StorageLive; Call(f, copy locals...) -> result`, and a continuation
  /// `return result`. The callee has one or two matching parameters and either
  /// returns one parameter directly (the RFC 0058 B1 identity capture) or
  /// computes one admitted arithmetic/use body over them (the B2 two-capture
  /// arithmetic closure). The by-value scalar arguments lower to integer call
  /// arguments and the caller folds to the reserved no-argument
  /// `zom.module_init` entry. Every other shape returns `none`.
  ///
  /// \param caller Verified scalar-local-caller MIR function.
  /// \param callee Verified one- or two-parameter callee MIR function.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerScalarLocalCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a zero-argument call followed by a local arithmetic to a
  /// two-function LIR module.
  ///
  /// Admits the verified pair produced by the `CallThenLocalArithmetic` MIR
  /// strategy: a caller `fn entry() -> T { let x = g(); let a: T = <const>;
  /// let y: T = a <op> <const>; return y; }` and a callee that is the scalar
  /// constant-return shape. The caller is a `Function` with one source scope,
  /// three integer `UserLocal`s at ordinals 1..3, and two blocks: the entry
  /// block storage-lives local 1 and calls the callee into it, continuing to
  /// the second block, which assigns the constant into local 2, computes the
  /// arithmetic into local 3, and returns local 3. Both arithmetic operands are
  /// an integer constant or a bare place-use of local 1 (the call local) or
  /// local 2 (the constant local). A parameter-free
  /// caller folds to the reserved `zom.module_init` entry symbol so the runtime
  /// `_start` runs it; the callee emits as `zom.callee`. Every other shape
  /// returns `none`.
  ///
  /// \param caller Verified caller MIR function (two-block call-then-arith).
  /// \param callee Verified callee MIR function (scalar constant-return shape).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallThenLocalArithmeticModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a three-function module (a zero-argument direct call plus one
  /// standalone leaf) to a three-function LIR module.
  ///
  /// Admits the caller shape lowered by `lowerCallModule` (two blocks: entry
  /// zero-argument Call, continuation Return; one result local) targeting the
  /// identified callee, the scalar constant-return callee, and a third scalar
  /// constant-return `leaf` that is referenced by no call. Both `callee` and
  /// `leaf` share the scalar constant-return shape; the caller's `Call` targets
  /// the callee by owner match, never the leaf. The three functions emit in the
  /// fixed order `[caller, callee, leaf]`, so the caller's call index is the
  /// callee's emission-order position (1), independent of the MIR array order.
  /// This is the first three-function object-emission slice, strictly capped at a
  /// single caller, its one callee, and one standalone leaf; every other shape
  /// returns none.
  ///
  /// \param caller Verified caller MIR function (two-block zero-argument call).
  /// \param callee Verified callee MIR function (scalar constant-return shape).
  /// \param leaf Verified standalone MIR function (scalar constant-return shape).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered three-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithLeaf(
      const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers an N-deep same-module call chain to a three-function LIR
  /// module.
  ///
  /// Admits the chain `entry -> middle -> leaf` where every link returns a
  /// scalar and takes no arguments: the entry and the middle each have the
  /// two-block zero-argument call shape `lowerCallModule` accepts (entry
  /// `StorageLive` plus `Call`, continuation `Return`), and the leaf is the
  /// scalar constant-return shape. The entry's `Call` targets the middle and
  /// the middle's `Call` targets the leaf, both by owner match. The three
  /// functions emit in the fixed order `[entry, middle, leaf]`, so the entry's
  /// call index is 1 and the middle's is 2. This is the chained counterpart of
  /// `lowerCallModuleWithLeaf`, whose third function is referenced by no call.
  /// A link may declare up to `kMaxCallArguments` leading parameters and forward
  /// each callee argument as a scalar constant or one of those parameters; the
  /// leaf then returns its own parameter, or the result of one scalar arithmetic
  /// operation over its parameters and scalar constants, instead of a constant.
  ///
  /// \param entry Verified outermost caller MIR function.
  /// \param middle Verified forwarding caller MIR function.
  /// \param leaf Verified scalar constant-return MIR function.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered three-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallChainModule(
      const mir::MirFunction& entry, const mir::MirFunction& middle, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one shared-receiver inherent method call module to LIR.
  ///
  /// Admits a two-function pair: a caller with one aggregate-initialized owner
  /// local, a shared borrow temporary, and a call result temporary (entry
  /// initializes the one-field owner slot, takes its address, calls the method
  /// with that pointer, and returns the result), and a Method-sourced callee
  /// with one shared-reference receiver parameter whose single block returns a
  /// scalar constant. The caller folds to the reserved `zom.module_init` entry
  /// symbol so the runtime `_start` runs it; the method emits as `zom.callee`.
  /// Mutable receivers, projected fields, non-scalar or multi-field owners, and
  /// every other shape return none.
  ///
  /// \param caller Verified caller MIR function (two-block shared receiver call).
  /// \param callee Verified method MIR function (constant return, receiver param).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerReceiverCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one shared-receiver devirtualized call module with one
  /// standalone leaf to a three-function LIR module.
  ///
  /// Admits a three-function module: a Function-sourced caller with one
  /// aggregate-initialized owner local, a shared borrow temporary, and a call
  /// result temporary (folding to `zom.module_init`) that devirtualizes one
  /// interface method call onto a concrete impl; a Method-sourced callee with
  /// one shared receiver-parameter local whose single block returns a scalar
  /// constant (`zom.callee`); and a second Method-sourced leaf of the identical
  /// constant-return shape that no call references (`zom.leaf`). The caller
  /// calls index 1 and the leaf is emitted but never targeted. This is the
  /// two-impl devirtualization slice: one interface with two impls where the
  /// erased call statically resolves to one impl method, leaving the other as
  /// a standalone leaf. Every other shape returns none.
  ///
  /// \param caller Verified caller MIR function (two-block shared receiver call).
  /// \param callee Verified method MIR function (constant return, receiver param).
  /// \param leaf Verified standalone method MIR function (constant return shape).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered three-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerReceiverCallModuleWithLeaf(
      const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// Lowers the verified caller-plus-method pair when the method is the
  /// four-block conditional shape: one shared receiver pointer parameter, one
  /// bool ordinary parameter, one FunctionResult local, and literal arms. The
  /// caller folds to the reserved module initializer and the callee lowers as a
  /// four-block `zom.callee`. Every other shape return none.
  ZC_NODISCARD static zc::Maybe<Module> lowerReceiverConditionalCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one shared-receiver self-call module to LIR.
  ///
  /// Admits a three-function chain: a module caller with one aggregate-
  /// initialized owner local, a shared borrow temporary, and a call result
  /// temporary (folding to `zom.module_init`); a forwarding Method whose leading
  /// receiver parameter is passed straight through to a zero-argument method
  /// (`return this.method();`, lowering to `zom.forwarder` with one call); and
  /// the leaf Method returning a scalar constant (`zom.leaf`). The caller calls
  /// index 1 and the forwarder calls index 2. Every other shape returns none.
  ZC_NODISCARD static zc::Maybe<Module> lowerReceiverSelfCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& forwarder,
      const mir::MirFunction& leaf, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers the discarded-mutating-call-then-shared-read receiver module.
  ///
  /// Admits a three-function module: a Function-sourced caller with one
  /// aggregate-initialized owner local, a mutable borrow temporary, an unread
  /// unit call-destination temporary, a shared borrow temporary, and a call
  /// result temporary across three blocks (a mutating unit call, then a shared
  /// value call, then the value return); a mutating Method (`voidCallee`) whose
  /// sole statement writes one ordinary parameter into the receiver field and
  /// whose terminator is a value-less unit Return; and a shared Method
  /// (`valueCallee`) returning the receiver field. The caller folds to
  /// `zom.module_init`, the unit method to `zom.setter`, and the read method to
  /// `zom.getter`. The MIR unit destination temporary is dropped by dense
  /// renumbering. Every other shape returns none.
  ZC_NODISCARD static zc::Maybe<Module> lowerReceiverVoidThenValueCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& voidCallee,
      const mir::MirFunction& valueCallee, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers the shared-value-call-twice receiver module.
  ///
  /// Admits a two-function module: a Function-sourced caller with one
  /// aggregate-initialized owner local, two shared borrow temporaries, a dead
  /// call-result temporary, and a live call-result temporary across three
  /// blocks (a shared zero-argument value call whose result is discarded, then
  /// a second shared zero-argument value call, then the value return); and a
  /// shared Method (`callee`) returning a scalar constant. Both calls target
  /// the same callee. The caller folds to `zom.module_init` and the method to
  /// `zom.leaf`. Every other shape returns none.
  ZC_NODISCARD static zc::Maybe<Module> lowerReceiverCallTwiceModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers an error-operator (`?!` / `!!`) call module to a
  /// two-function LIR module.
  ///
  /// Admits a two-function module: a Function-sourced caller with a 4-block
  /// CFG (entry Call, test ExtractField+Compare+CondBranch, trap Unreachable,
  /// success ExtractField+Return) and a callee whose single block returns
  /// either a scalar constant or its own single parameter. The call carries an
  /// argument exactly when the callee declares that parameter, and the argument
  /// is a scalar constant or a use of one of the caller's leading parameters.
  /// The caller folds to `zom.module_init` when parameter-free. Every other
  /// shape returns none.
  ZC_NODISCARD static zc::Maybe<Module> lowerErrorUnwrapCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a dyn live-erase indirect-call module with one standalone
  /// leaf to a three-function LIR module with one vtable.
  ///
  /// Admits a three-function module: a Function-sourced caller with one
  /// aggregate-initialized user local and a result temporary (entry
  /// `StorageLive; aggregate = NominalAggregate; StorageLive;
  /// Call(callee, copy aggregate) -> result`, continuation `return result`)
  /// that erases a concrete value to a dyn-trait parameter; a Function-sourced
  /// callee with one dyn-trait parameter and a result temporary whose entry
  /// block carries an `IndirectCall` terminator through the existential
  /// carrier's vtable; and a Method-sourced leaf returning a scalar constant.
  ///
  /// The caller erases the aggregate to a split fat pointer: it takes the
  /// aggregate's address (data pointer) and the vtable address, then passes
  /// both as two pointer call arguments. The callee receives the data and
  /// vtable pointers as two pointer parameters, loads the method function
  /// pointer from the vtable slot, and indirect-calls it with the data
  /// pointer. The vtable is emitted as a private global constant array
  /// containing the leaf function's pointer. Every other shape returns none.
  ///
  /// \param caller Verified caller MIR function (two-block aggregate call).
  /// \param callee Verified callee MIR function (two-block indirect call).
  /// \param leaf Verified standalone method MIR function (constant return).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered three-function LIR module with one vtable, or none.
  ZC_NODISCARD static zc::Maybe<Module> lowerIndirectCallModuleWithLeaf(
      const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a stored-erase indirect-call module with one standalone
  /// leaf to a three-function LIR module with one vtable.
  ///
  /// Admits a three-function module: a Function-sourced caller with one
  /// existential UserLocal erased from a concrete aggregate Temporary and a
  /// result Temporary (entry `StorageLive; aggregate = NominalAggregate;
  /// StorageLive; existential = Erase(move aggregate); StorageLive;
  /// Call(callee, copy existential) -> result`, continuation `return result`)
  /// that erases a concrete value to a stored dyn-trait local read by a
  /// dyn-parameter call; a Function-sourced callee with one dyn-trait
  /// parameter and a result temporary whose entry block carries an
  /// `IndirectCall` terminator through the existential carrier's vtable; and
  /// a Method-sourced leaf returning a scalar constant.
  ///
  /// The caller erases the aggregate to a split fat pointer: it takes the
  /// aggregate's address (data pointer) and the vtable address, inserts both
  /// into the existential aggregate carrier, then extracts them as two
  /// pointer call arguments. The callee receives the data and vtable pointers
  /// as two pointer parameters, loads the method function pointer from the
  /// vtable slot, and indirect-calls it with the data pointer. The vtable is
  /// emitted as a private global constant array containing the leaf
  /// function's pointer. Every other shape returns none.
  ///
  /// \param caller Verified caller MIR function (two-block erased aggregate call).
  /// \param callee Verified callee MIR function (two-block indirect call).
  /// \param leaf Verified standalone method MIR function (constant return).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered three-function LIR module with one vtable, or none.
  ZC_NODISCARD static zc::Maybe<Module> lowerErasedAggregateCallModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one existential-call-result module to a four-function LIR
  /// module with one vtable and one global data constant.
  ///
  /// Admits a verified Built MIR caller with three blocks, combined with an
  /// existential-return callee, an indirect-call callee, and a leaf method. The
  /// caller has three blocks: the first calls the existential
  /// callee into an existential user local, the second passes that local by
  /// value to the indirect callee and stores the result in a temporary, and the
  /// third returns the temporary. The existential callee constructs a concrete
  /// aggregate, erases it, and returns the fat pointer. The indirect callee
  /// invokes a method through the vtable. The leaf returns a constant.
  ///
  /// \param caller Verified caller MIR function (three-block existential call).
  /// \param existentialCallee Verified existential-return MIR function.
  /// \param indirectCallee Verified indirect-call MIR function.
  /// \param leaf Verified standalone method MIR function (constant return).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered four-function LIR module with one vtable, or none.
  ZC_NODISCARD static zc::Maybe<Module> lowerExistentialCallResultModule(
      const mir::MirFunction& caller, const mir::MirFunction& existentialCallee,
      const mir::MirFunction& indirectCallee, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one existential-return function to a single-function LIR
  /// module with one vtable and one global data constant.
  ///
  /// Admits a verified Built MIR `Function` with two `Temporary` locals (a
  /// concrete aggregate and an existential result) and a
  /// single block (`StorageLive(concrete); concrete = NominalAggregate{constant
  /// fields}; StorageLive(result); result = Erase(move concrete)`) whose
  /// terminator returns the existential result. The concrete aggregate is
  /// promoted to a module-level private global constant so the returned data
  /// pointer outlives the function call. The existential is materialized as a
  /// fat pointer aggregate `{dataPtr, vtablePtr}`: a `GlobalAddr` produces the
  /// data pointer, a `VtableAddr` the vtable pointer, and two `InsertField`
  /// statements build the fat pointer. A `ReturnLocal` returns it. The vtable
  /// has no function indices because the method is not in this single-function
  /// module; the LLVM translator emits it as an empty private constant array.
  /// Every shape outside this slice returns `none`.
  ///
  /// \param function Verified existential-return MIR function.
  /// \param semanticTypes Session-owned type store that owns the element types.
  /// \return The lowered LIR module with one vtable and one global, or none.
  ZC_NODISCARD static zc::Maybe<Module> lowerExistentialReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one dyn-field aggregate construction return function to LIR.
  ///
  /// Admits a verified Built MIR `Function` with one block and 2N+1 locals (N
  /// concrete/existential pairs plus the result),
  /// where at least one field of the returned aggregate is erased from a
  /// concrete type to an existential field type. For each erased field, the
  /// concrete aggregate is promoted to a module-level private global constant
  /// and the existential is materialized as a fat pointer aggregate
  /// `{dataPtr, vtablePtr}`. The outer aggregate is constructed by inserting
  /// each fat pointer (or constant, for non-erased fields) into the result
  /// local. A `ReturnLocal` returns it. Every shape outside this slice returns
  /// `none`.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the element types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerDynFieldAggregateReturn(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a dyn-field-access-return module: an entry function that
  /// constructs a struct with a per-field erased dyn-typed field, reads the
  /// field into a dyn-typed local, and dispatches a method call through the
  /// vtable, plus the method leaf that returns a constant.
  ///
  /// The entry function has five locals (concrete temporary, existential
  /// temporary, aggregate user local, field-read user local, result temporary)
  /// and two blocks (entry with aggregate construction, field extraction, and
  /// IndirectCall; continuation Return). The leaf is a Method-sourced
  /// one-block constant-return function with one receiver parameter.
  ///
  /// \param entry Verified Built MIR entry function.
  /// \param leaf Verified Built MIR method leaf.
  /// \param semanticTypes Session-owned type store that owns the element types.
  /// \return The lowered LIR module, or none when the module is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerDynFieldAccessReturnModule(
      const mir::MirFunction& entry, const mir::MirFunction& leaf,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers a call-in-condition conditional-return module: a caller
  /// whose `if (f(args))` condition is a direct call to a bool-returning
  /// free function, plus the callee itself.
  ///
  /// Admits a two-function module: a Function-sourced caller with five
  /// blocks (entry StorageLive+Call, switch SwitchInt, then/else Assign+Goto,
  /// join Return) and two locals (a bool call-result temporary and an i32
  /// function result), and a Function-sourced callee with one block
  /// (StorageLive+Assign(BitAnd)+Return) and three locals (two bool
  /// parameters and a bool result). The caller folds to `zom.module_init`
  /// when parameter-free. Every other shape returns none.
  ///
  /// \param caller Verified caller MIR function (five-block call-in-condition).
  /// \param callee Verified callee MIR function (one-block BitAnd return).
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered two-function LIR module, or none when outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallInConditionModule(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const type::SemanticTypeStore& semanticTypes);

  /// \brief Lowers one scalar function by general construct-level translation.
  ///
  /// Every other lowering in this class is a shape template: it re-derives a
  /// whole-function syntax pattern from the MIR and bails on anything else.
  /// This one translates construct by construct instead, so it serves every
  /// scalar integer body those templates do not enumerate — a leading
  /// initialized user local, a derived bool temporary, a two-way diamond that
  /// overwrites a local already holding a value, and any nesting of those.
  ///
  /// Admission is decided from the MIR alone: a `Function` whose one source
  /// scope and dense block/local ordinals match the translation validator's
  /// bijection, and whose result type, every local, and every operand resolve
  /// to an integer or one-bit boolean carrier. Blocks map
  /// one-to-one under the dense block bijection the translation validator
  /// requires. `StorageLive`/`StorageDead`/unsafe boundaries emit nothing
  /// (slots are always-live), `Assign` of a `Use`, `Arithmetic`, or
  /// `Comparison` rvalue emits the corresponding statement, and `Return`,
  /// `Goto`, and two-arm boolean `SwitchInt` emit the corresponding terminator.
  ///
  /// Every other construct — float, aggregate, pointer, existential, erasure,
  /// call, loop, projection, non-boolean discriminant — returns `none`, and the
  /// caller falls through to its remaining shape templates.
  ///
  /// \param function Verified Built MIR function to lower.
  /// \param semanticTypes Session-owned type store that owns the function types.
  /// \return The lowered LIR module, or none when the function is outside the slice.
  ZC_NODISCARD static zc::Maybe<Module> lowerGeneralScalarFunction(
      const mir::MirFunction& function, const type::SemanticTypeStore& semanticTypes);

private:
  /// Shared implementation of the Source and monomorphic single-argument call
  /// slices; only the expected callee identity and the callee symbol differ.
  ZC_NODISCARD static zc::Maybe<Module> lowerCallModuleWithArgumentIdentity(
      const mir::MirFunction& caller, const mir::MirFunction& callee,
      const mir::MirCallableIdentity& expectedCallee, zc::StringPtr calleeSymbol,
      const type::SemanticTypeStore& semanticTypes);
};

}  // namespace zomlang::compiler::lir
