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

#include <cstdint>

#include "compiler/identity/handle.h"
#include "compiler/ir/ir-identity.h"
#include "compiler/lir/lir-store.h"
#include "zc/core/debug.h"
#include "zc/core/one-of.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::lir {

// Minimal RFC 0021 in-memory LIR function model for the first end-to-end
// MIR -> LIR -> LLVM vertical slice. It carries exactly the shape one scalar
// module initializer needs: a named function with an integer return carrier and
// a single entry block whose terminator returns an integer constant. Richer
// block parameters, instructions, PHI nodes, calls, and the interned carrier
// store are the next RFC 0021 steps and are deliberately absent here.
//
// `LirBlockId` is the branded block identity already defined in ir-identity.h.
// The value-type record (`ValueType`) is reused directly from the landed LIR
// foundation. Carrier interning through `ValueTypeStore` is not performed for
// a single function; embedding the carrier is the minimal faithful choice and is
// the documented boundary of this slice.

/// \brief One immutable integer constant carried by a LIR integer type.
///
/// The bit pattern is the zero-extended unsigned value of the constant in its
/// carrier width. Signedness is not part of the LIR integer carrier (RFC 0021
/// integers are unsigned-agnostic), so the pattern alone is the value.
class IntegerConstant final {
public:
  /// \brief Builds an integer constant for an integer carrier.
  /// \param carrier Integer SSA carrier occupying the value.
  /// \param bits Zero-extended value in the carrier width.
  /// \return The constant, or none when the carrier is not an integer.
  ZC_NODISCARD static zc::Maybe<IntegerConstant> from(ValueType carrier, uint64_t bits) noexcept;

  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }
  ZC_NODISCARD uint64_t bits() const noexcept { return bitsValue; }

private:
  IntegerConstant(ValueType carrier, uint64_t bits) noexcept
      : carrierValue(carrier), bitsValue(bits) {}

  ValueType carrierValue;
  uint64_t bitsValue = 0;
};

/// \brief One immutable floating-point constant carried by a LIR float type.
///
/// The bit pattern is the IEEE-754 encoding of the constant in its carrier
/// format (Binary32 or Binary64). The carrier records the format; the pattern
/// alone is the value.
class FloatConstant final {
public:
  /// \brief Builds a float constant for a floating-point carrier.
  /// \param carrier Float SSA carrier occupying the value.
  /// \param bits IEEE-754 bit pattern of the constant.
  /// \return The constant, or none when the carrier is not a float.
  ZC_NODISCARD static zc::Maybe<FloatConstant> from(ValueType carrier, uint64_t bits) noexcept;

  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }
  ZC_NODISCARD uint64_t bits() const noexcept { return bitsValue; }

private:
  FloatConstant(ValueType carrier, uint64_t bits) noexcept
      : carrierValue(carrier), bitsValue(bits) {}

  ValueType carrierValue;
  uint64_t bitsValue = 0;
};

/// \brief One immutable string constant carried by a LIR opaque pointer type.
///
/// The bytes are the UTF-8 content of the string literal. The carrier is an
/// opaque pointer in address space zero; the translator materializes the bytes
/// as a null-terminated global constant and returns a pointer to it. The null
/// terminator is appended at materialization, not stored in the bytes.
class StringConstant final {
public:
  /// \brief Builds a string constant for an opaque pointer carrier.
  /// \param carrier Pointer SSA carrier occupying the value.
  /// \param bytes UTF-8 content of the string (without a null terminator).
  /// \return The constant, or none when the carrier is not a pointer.
  ZC_NODISCARD static zc::Maybe<StringConstant> from(ValueType carrier,
                                                     zc::Vector<uint8_t>&& bytes) noexcept;

  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> bytes() const noexcept { return bytesValue.asPtr(); }

private:
  StringConstant(ValueType carrier, zc::Vector<uint8_t>&& bytes) noexcept
      : carrierValue(carrier), bytesValue(zc::mv(bytes)) {}

  ValueType carrierValue;
  zc::Vector<uint8_t> bytesValue;
};

/// \brief Closed terminator kind for the currently supported LIR subset.
enum class TerminatorKind : uint8_t {
  ReturnInteger = 0x01,
  Goto = 0x02,
  CondBranch = 0x03,
  ReturnLocal = 0x04,
  Call = 0x05,
  ReturnAggregate = 0x06,
  ReturnVoid = 0x07,
  ReturnString = 0x08,
  Unreachable = 0x09,
  IndirectCall = 0x0a,
  ReturnFloat = 0x0b,
  ExternCall = 0x0c,
};

/// \brief The linkage of one LIR function.
///
/// Every function is external by construction in the current slice. The field
/// exists so the LLVM emission can read whether a function is a defined
/// external symbol or an internal-only symbol; no producer sets Internal until
/// the G4-4 entry-thunk slice.
enum class FunctionLinkage : uint8_t {
  External = 0x01,
  Internal = 0x02,
};

/// \brief Upper bound on the slot count of a multi-slot aggregate return.
///
/// RFC 0021 packs a direct return of more than one value into an ordered carrier
/// bundle rendered as a literal struct. This first slice caps the bundle so the
/// terminator cannot describe an unbounded struct; a wider bound is a later step.
inline constexpr uint32_t kMaxAggregateReturnSlots = 64;

/// \brief Upper bound on the argument vector a call terminator may carry. It
/// covers the admitted multi-argument call and closure scalar ladder (RFC
/// 0059 raised the scalar width from two to three) and the admitted by-value
/// aggregate, whose nominal argument flattens to one integer call argument
/// per field. The terminator cannot describe an unbounded argument list; a
/// wider bound remains an explicit later constant change, and stack-argument
/// lowering is intentionally not enabled.
inline constexpr uint32_t kMaxCallArguments = 3;

/// \brief Closed relational comparison operator for a LIR compare statement.
///
/// The result is a one-bit integer. Eq and Ne are independent of integer
/// signedness. Lt, Le, Gt, and Ge are signed for integers and ordered for
/// floats. ULt, ULe, UGt, and UGe require integer operands.
enum class ComparisonOp : uint8_t {
  Eq = 0x01,
  Ne = 0x02,
  Lt = 0x03,
  Le = 0x04,
  Gt = 0x05,
  Ge = 0x06,
  ULt = 0x07,
  ULe = 0x08,
  UGt = 0x09,
  UGe = 0x0a,
};

/// \brief Closed arithmetic operator for a LIR arithmetic statement.
///
/// The result shares the carrier of both operands. Div and Rem are signed for
/// integers and use floating-point arithmetic for floats. UDiv and URem are
/// unsigned integer operations. Shr is arithmetic and UShr is logical.
/// Pow has no direct machine operation in the admitted lowering subset.
enum class ArithmeticOp : uint8_t {
  Add = 0x01,
  Sub = 0x02,
  Mul = 0x03,
  Div = 0x04,
  Rem = 0x05,
  Pow = 0x06,
  Shl = 0x07,
  Shr = 0x08,
  UShr = 0x09,
  BitAnd = 0x0a,
  BitOr = 0x0b,
  BitXor = 0x0c,
  UDiv = 0x0d,
  URem = 0x0e,
};

class Operand;

/// \brief One immutable aggregate constant carried by a LIR aggregate type.
///
/// The fields are ordered constant operands whose carriers match the
/// aggregate type's field types one-to-one. This is the literal aggregate
/// value that an aggregate-construction operation materializes; the
/// translator lowers it to a literal LLVM struct. A field may itself be an
/// aggregate constant, which the translator lowers recursively.
///
/// The field vector makes this type move-only. The destructor and move
/// operations are defined out-of-line so the incomplete `Operand` type is
/// complete when the vector's owning operations are instantiated, mirroring
/// the `ValueType` / `AggregateField` recursion in `lir-store.h`.
class AggregateConstant final {
public:
  /// \brief Builds an aggregate constant for an aggregate carrier.
  /// \param carrier Aggregate SSA carrier occupying the value.
  /// \param fields Ordered constant field values; each must be a constant
  ///        (never a local use) whose carrier matches the corresponding
  ///        aggregate field type.
  /// \return The constant, or none when the carrier is not an aggregate,
  ///         the field count differs, a field is a local use, or a field
  ///         carrier does not match.
  ZC_NODISCARD static zc::Maybe<AggregateConstant> from(ValueType carrier,
                                                        zc::Vector<Operand>&& fields) noexcept;

  AggregateConstant(AggregateConstant&&) noexcept;
  AggregateConstant& operator=(AggregateConstant&&) noexcept;
  ZC_DISALLOW_COPY(AggregateConstant);
  ~AggregateConstant();

  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }
  ZC_NODISCARD zc::ArrayPtr<const Operand> fields() const noexcept { return fieldsValue.asPtr(); }

private:
  AggregateConstant(ValueType carrier, zc::Vector<Operand>&& fields) noexcept;

  ValueType carrierValue;
  zc::Vector<Operand> fieldsValue;
};

/// \brief A LIR operand: an integer, float, or aggregate constant, or a use
/// of a local slot.
///
/// A `localUse` names a one-based local ordinal (a parameter or body local); the
/// renderer loads that local's storage slot. This is the minimal operand model
/// the conditional and comparison shapes need.
///
/// The aggregate-constant variant makes this type move-only: the variant's
/// field vector cannot be copied, so the copy constructor is deleted and the
/// move operations move the variant slot.
class Operand final {
public:
  /// \brief An integer-constant operand.
  ZC_NODISCARD static Operand constant(IntegerConstant value) noexcept;
  /// \brief A floating-point constant operand.
  ZC_NODISCARD static Operand constant(FloatConstant value) noexcept;
  /// \brief An aggregate-constant operand.
  ZC_NODISCARD static Operand constant(AggregateConstant value) noexcept;
  /// \brief A use of the local slot with the given one-based ordinal.
  ZC_NODISCARD static Operand localUse(uint32_t localOrdinal) noexcept;

  /// \brief Deep-copies this operand.
  ///
  /// Constants are re-created from their carriers and values; a local use is
  /// duplicated with the same ordinal. The aggregate-constant variant makes
  /// Operand move-only, so a value the lowering needs in two statements (for
  /// example a loop-condition right operand reused in the entry and body
  /// blocks) must be cloned at the first use and moved at the last.
  ZC_NODISCARD Operand clone() const noexcept;

  Operand(Operand&&) = default;
  Operand& operator=(Operand&&) = default;
  ZC_DISALLOW_COPY(Operand);

  ZC_NODISCARD bool isConstant() const noexcept { return isConstantValue; }
  /// \brief Whether this constant operand carries a floating-point value.
  /// Only valid when `isConstant()` is true.
  ZC_NODISCARD bool isFloatConstant() const noexcept {
    return isConstantValue && constantSlot.is<FloatConstant>();
  }
  /// \brief Whether this constant operand carries an aggregate value.
  /// Only valid when `isConstant()` is true.
  ZC_NODISCARD bool isAggregateConstant() const noexcept {
    return isConstantValue && constantSlot.is<AggregateConstant>();
  }
  ZC_NODISCARD const IntegerConstant& constantValue() const noexcept {
    return constantSlot.get<IntegerConstant>();
  }
  ZC_NODISCARD const FloatConstant& floatConstantValue() const noexcept {
    return constantSlot.get<FloatConstant>();
  }
  ZC_NODISCARD const AggregateConstant& aggregateConstantValue() const noexcept {
    return constantSlot.get<AggregateConstant>();
  }
  /// \brief The carrier of a constant operand, regardless of whether it is an
  /// integer, float, or aggregate constant. Only valid when `isConstant()` is
  /// true.
  ZC_NODISCARD const ValueType& constantCarrier() const noexcept {
    if (constantSlot.is<FloatConstant>()) { return constantSlot.get<FloatConstant>().carrier(); }
    if (constantSlot.is<AggregateConstant>()) {
      return constantSlot.get<AggregateConstant>().carrier();
    }
    return constantSlot.get<IntegerConstant>().carrier();
  }
  ZC_NODISCARD uint32_t localOrdinal() const noexcept { return localSlot; }

private:
  explicit Operand(IntegerConstant value) noexcept : isConstantValue(true), constantSlot(value) {}
  explicit Operand(FloatConstant value) noexcept
      : isConstantValue(true), constantSlot(zc::mv(value)) {}
  explicit Operand(AggregateConstant value) noexcept
      : isConstantValue(true), constantSlot(zc::mv(value)) {}
  explicit Operand(uint32_t localOrdinal) noexcept
      : isConstantValue(false), constantSlot(fallbackConstant()), localSlot(localOrdinal) {}

  ZC_NODISCARD static IntegerConstant fallbackConstant() noexcept;

  bool isConstantValue;
  zc::OneOf<IntegerConstant, FloatConstant, AggregateConstant> constantSlot;
  uint32_t localSlot = 0;
};

/// \brief Closed LIR statement kind.
enum class StatementKind : uint8_t {
  Assign = 0x01,
  Compare = 0x02,
  TakeAddress = 0x03,
  LoadField = 0x04,
  StoreField = 0x05,
  Arithmetic = 0x06,
  ExtractField = 0x07,
  InsertField = 0x08,
  VtableAddr = 0x09,
  VtableSlotLoad = 0x0a,
  GlobalAddr = 0x0b,
  FunctionSymbolAddr = 0x0c,
};

/// \brief One LIR statement: store an operand or a comparison into a local slot,
/// take the address of a whole slot, load one field of a folded aggregate
/// addressed through a pointer slot, store one operand into such a field,
/// extract one field of an aggregate-typed local into a destination, or
/// insert one operand into an aggregate-typed local producing a new aggregate.
///
/// `Assign` stores `value` into `destinationOrdinal`. `Compare` stores the
/// one-bit result of `op` applied to `left` and `right` into the destination.
/// `Arithmetic` stores the same-width integer result of `arithmeticOp` applied
/// to `left` and `right` into the destination.
/// `TakeAddress` stores the address of the whole `sourceOrdinal` slot into a
/// pointer-typed destination. `LoadField` stores into the destination the value
/// loaded `fieldOffsetBytes` bytes from the opaque pointer held in the base
/// slot (a shared-receiver `this` field read). `StoreField` has no destination
/// slot: it stores `storedValue` `fieldOffsetBytes` bytes into the aggregate
/// addressed by the opaque pointer held in the base slot (a mutating-receiver
/// `this.field = value` write).
/// `ExtractField` stores into the destination the value of field
/// `fieldIndex` of the aggregate-typed `sourceOrdinal` slot. `InsertField`
/// stores into the destination a new aggregate equal to `sourceOrdinal` with
/// field `fieldIndex` replaced by `storedValue`. Locals are addressed by
/// one-based ordinal.
class Statement final {
public:
  ZC_NODISCARD static Statement assign(uint32_t destinationOrdinal, Operand value) noexcept;
  ZC_NODISCARD static Statement compare(uint32_t destinationOrdinal, ComparisonOp op, Operand left,
                                        Operand right) noexcept;
  /// \brief Stores the same-width integer result of an arithmetic operation
  /// applied to two operands into a destination slot.
  ZC_NODISCARD static Statement arithmetic(uint32_t destinationOrdinal, ArithmeticOp op,
                                           Operand left, Operand right) noexcept;
  /// \brief Stores the address of a whole source local slot into a pointer
  /// destination slot (the receiver borrow of a caller owner local). Only valid
  /// when the destination carries an opaque pointer and the source is a
  /// declared whole slot (never a constant or a projection).
  ZC_NODISCARD static Statement takeAddress(uint32_t destinationOrdinal,
                                            uint32_t sourceOrdinal) noexcept;
  /// \brief Loads one field of the folded aggregate referenced by a pointer
  /// slot into an integer destination slot (a receiver-parameter field read).
  /// The base slot carries an opaque pointer to a folded one-field owner; the
  /// field is read at `fieldOffsetBytes` from that address. Only the
  /// offset-zero read is admitted until an aggregate layout store exists.
  ZC_NODISCARD static Statement loadField(uint32_t destinationOrdinal, uint32_t basePointerOrdinal,
                                          uint32_t fieldOffsetBytes) noexcept;
  /// \brief Stores an integer operand into one field of the folded aggregate
  /// referenced by a pointer slot (a mutating-receiver field write). The base
  /// slot carries an opaque pointer to a folded one-field owner; the value is
  /// written at `fieldOffsetBytes` from that address. Only the offset-zero
  /// write is admitted until an aggregate layout store exists. This statement
  /// names no destination slot.
  ZC_NODISCARD static Statement storeField(uint32_t basePointerOrdinal, Operand value,
                                           uint32_t fieldOffsetBytes) noexcept;
  /// \brief Extracts one field of an aggregate-typed local into a destination
  /// slot. The source must be a declared local whose carrier is an aggregate;
  /// the destination carrier must match the named field's type.
  ZC_NODISCARD static Statement extractField(uint32_t destinationOrdinal, uint32_t sourceOrdinal,
                                             uint32_t fieldIndex) noexcept;
  /// \brief Inserts one operand into an aggregate-typed local, producing a new
  /// aggregate in the destination. The aggregate operand and destination must
  /// share one aggregate carrier; the inserted value's carrier must match the
  /// named field's type.
  ZC_NODISCARD static Statement insertField(uint32_t destinationOrdinal, uint32_t aggregateOrdinal,
                                            uint32_t fieldIndex, Operand value) noexcept;
  /// \brief Stores the address of a module-level vtable into a pointer
  /// destination slot. The vtable is identified by its module-local ordinal
  /// (one-based, matching the module's vtable vector). The destination must
  /// carry an opaque pointer.
  ZC_NODISCARD static Statement vtableAddr(uint32_t destinationOrdinal,
                                           uint32_t vtableOrdinal) noexcept;
  /// \brief Loads one function pointer from a vtable slot into a pointer
  /// destination slot. The base slot carries an opaque pointer to a vtable
  /// (produced by a `vtableAddr` statement); the slot index selects the
  /// function pointer within that vtable.
  ZC_NODISCARD static Statement vtableSlotLoad(uint32_t destinationOrdinal,
                                               uint32_t vtablePointerOrdinal,
                                               uint32_t slotIndex) noexcept;
  /// \brief Stores the address of a module-level global data constant into a
  /// pointer destination slot. The global is identified by its module-local
  /// ordinal (one-based, matching the module's global vector). The destination
  /// must carry an opaque pointer.
  ZC_NODISCARD static Statement globalAddr(uint32_t destinationOrdinal,
                                           uint32_t globalOrdinal) noexcept;
  /// \brief Stores the address of a module-local function into a pointer
  /// destination slot (a non-capturing closure's bare code pointer). The
  /// function is identified by its module-local ordinal (one-based, matching
  /// the module's function vector). The destination must carry an opaque
  /// pointer; the resulting slot is callable through an IndirectCall
  /// terminator carrying the callee's return and parameter carriers.
  ZC_NODISCARD static Statement functionSymbolAddr(uint32_t destinationOrdinal,
                                                   uint32_t functionOrdinal) noexcept;

  ZC_NODISCARD StatementKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD uint32_t destinationOrdinal() const noexcept { return destinationValue; }
  ZC_NODISCARD const Operand& value() const noexcept { return leftValue; }
  ZC_NODISCARD const Operand& source() const noexcept { return leftValue; }
  ZC_NODISCARD uint32_t sourceOrdinal() const noexcept { return leftValue.localOrdinal(); }
  ZC_NODISCARD uint32_t basePointerOrdinal() const noexcept { return leftValue.localOrdinal(); }
  ZC_NODISCARD const Operand& storedValue() const noexcept { return rightValue; }
  ZC_NODISCARD uint32_t fieldOffsetBytes() const noexcept { return fieldOffsetValue; }
  /// \brief The zero-based field index for an ExtractField or InsertField
  /// statement. This reuses the field-offset storage; the two accessors name
  /// the same slot with the semantics each statement kind requires.
  ZC_NODISCARD uint32_t fieldIndex() const noexcept { return fieldOffsetValue; }
  ZC_NODISCARD ComparisonOp comparisonOp() const noexcept { return opValue; }
  ZC_NODISCARD ArithmeticOp arithmeticOp() const noexcept { return arithmeticOpValue; }
  ZC_NODISCARD const Operand& left() const noexcept { return leftValue; }
  ZC_NODISCARD const Operand& right() const noexcept { return rightValue; }
  /// \brief The one-based module-local vtable ordinal for a VtableAddr
  /// statement. Reuses the field-offset storage; the two accessors name the
  /// same slot with the semantics each statement kind requires.
  ZC_NODISCARD uint32_t vtableOrdinal() const noexcept { return fieldOffsetValue; }
  /// \brief The zero-based vtable slot index for a VtableSlotLoad statement.
  /// Reuses the field-offset storage.
  ZC_NODISCARD uint32_t vtableSlotIndex() const noexcept { return fieldOffsetValue; }
  /// \brief The one-based module-local global ordinal for a GlobalAddr
  /// statement. Reuses the field-offset storage; the two accessors name the
  /// same slot with the semantics each statement kind requires.
  ZC_NODISCARD uint32_t globalOrdinal() const noexcept { return fieldOffsetValue; }
  /// \brief The one-based module-local function ordinal for a
  /// FunctionSymbolAddr statement. Reuses the field-offset storage; the
  /// accessors name the same slot with the semantics each statement kind
  /// requires.
  ZC_NODISCARD uint32_t functionSymbolOrdinal() const noexcept { return fieldOffsetValue; }

private:
  Statement(StatementKind kind, uint32_t destinationOrdinal, ComparisonOp op, Operand left,
            Operand right, uint32_t fieldOffsetBytes = 0) noexcept
      : kindValue(kind),
        destinationValue(destinationOrdinal),
        opValue(op),
        arithmeticOpValue(ArithmeticOp::Add),
        leftValue(zc::mv(left)),
        rightValue(zc::mv(right)),
        fieldOffsetValue(fieldOffsetBytes) {}

  Statement(StatementKind kind, uint32_t destinationOrdinal, ArithmeticOp op, Operand left,
            Operand right) noexcept
      : kindValue(kind),
        destinationValue(destinationOrdinal),
        opValue(ComparisonOp::Eq),
        arithmeticOpValue(op),
        leftValue(zc::mv(left)),
        rightValue(zc::mv(right)) {}

  StatementKind kindValue;
  uint32_t destinationValue;
  ComparisonOp opValue;
  ArithmeticOp arithmeticOpValue;
  Operand leftValue;
  Operand rightValue;
  uint32_t fieldOffsetValue = 0;
};

/// \brief Closed terminator algebra for the supported LIR subset.
///
/// `ReturnInteger` returns an integer constant directly (the scalar-initializer
/// slice); `ReturnFloat` returns an IEEE-754 float constant directly (the
/// float scalar return slice). `Goto` transfers to one block; `CondBranch`
/// selects a block by a boolean local; `ReturnLocal` returns the value held by
/// a local slot. Together these lower the four-block diamond (a `SwitchInt` on
/// a boolean parameter with two `Goto` arms into a `Return` of the result
/// local). Calls and integer switches over wider carriers are later RFC 0021
/// steps.
class Terminator final {
public:
  /// \brief Builds a terminator that returns an integer constant.
  ZC_NODISCARD static Terminator returnInteger(IntegerConstant value) noexcept;
  /// \brief Builds a terminator that returns a floating-point constant.
  ZC_NODISCARD static Terminator returnFloat(FloatConstant value) noexcept;
  /// \brief Builds an unconditional branch to `target`.
  ZC_NODISCARD static Terminator gotoBlock(LirBlockId target) noexcept;
  /// \brief Builds a conditional branch selecting a block by a boolean local.
  ZC_NODISCARD static Terminator condBranch(uint32_t conditionOrdinal, LirBlockId trueTarget,
                                            LirBlockId falseTarget) noexcept;
  /// \brief Builds a terminator that returns the value held by a local slot.
  ZC_NODISCARD static Terminator returnLocal(uint32_t localOrdinal) noexcept;
  /// \brief Builds a call terminator: call a module-local function (by zero-based
  /// index), store its integer result into `destinationOrdinal`, then branch to
  /// `normalTarget`. Each argument is an `Operand`: an integer constant or a use
  /// of a declared parameter/body-local slot. An empty vector is a zero-argument
  /// call. The vector is capped at `kMaxCallArguments` so a call cannot describe
  /// an unbounded argument list.
  /// \return The terminator, or none when the vector is over the cap.
  ZC_NODISCARD static zc::Maybe<Terminator> callFunction(uint32_t calleeIndex,
                                                         uint32_t destinationOrdinal,
                                                         zc::Vector<Operand>&& arguments,
                                                         LirBlockId normalTarget) noexcept;
  /// \brief Builds a void call terminator: call a unit-returning module-local
  /// function (by zero-based index) with no result destination, then branch to
  /// `normalTarget`. The discarded call result is not stored.
  /// \return The terminator, or none when the vector is over the cap.
  ZC_NODISCARD static zc::Maybe<Terminator> callVoidFunction(uint32_t calleeIndex,
                                                             zc::Vector<Operand>&& arguments,
                                                             LirBlockId normalTarget) noexcept;
  /// \brief Builds a terminator that returns no value (a unit-returning
  /// function).
  ZC_NODISCARD static Terminator returnVoid() noexcept;
  /// \brief Builds a terminator that returns a string constant (a pointer to
  /// the materialized global string data).
  ZC_NODISCARD static Terminator returnString(StringConstant&& value) noexcept;
  /// \brief Builds a terminator that returns an ordered bundle of integer
  /// constants as a multi-slot direct return (RFC 0021 carrier bundle rendered as
  /// a literal struct). The slots are returned in the given order.
  /// \param slots The ordered slot constants; must be non-empty and within
  ///        `kMaxAggregateReturnSlots`.
  /// \return The terminator, or none when the bundle is empty or over the cap.
  ZC_NODISCARD static zc::Maybe<Terminator> returnAggregate(
      zc::Vector<IntegerConstant>&& slots) noexcept;
  /// \brief Builds a terminator for a block that is never reached at runtime.
  /// The LLVM translator lowers it to a trap followed by an unreachable
  /// instruction so the program aborts if control flow ever reaches it.
  ZC_NODISCARD static Terminator unreachable() noexcept;
  /// \brief Builds an indirect call terminator: call through a function pointer
  /// held in a local slot, store the integer result into
  /// `destinationOrdinal`, then branch to `normalTarget`. The function
  /// pointer is typically loaded from a vtable slot by a `VtableSlotLoad`
  /// statement. Each argument is an `Operand`: an integer constant or a use
  /// of a declared parameter/body-local slot. The return and parameter
  /// carriers supply the callee signature since there is no module-local
  /// function to resolve it from.
  /// \return The terminator, or none when the vector is over the cap.
  ZC_NODISCARD static zc::Maybe<Terminator> indirectCall(uint32_t functionPointerOrdinal,
                                                         uint32_t destinationOrdinal,
                                                         zc::Vector<Operand>&& arguments,
                                                         ValueType returnCarrier,
                                                         zc::Vector<ValueType>&& parameterCarriers,
                                                         LirBlockId normalTarget) noexcept;
  /// \brief Builds an external call terminator: calls a freestanding runtime
  /// symbol named by the terminator-local `symbol`, stores its integer result
  /// into `destinationOrdinal`, then branches to `normalTarget`. The explicit
  /// return and parameter carriers supply the callee ABI because the symbol is
  /// not a module-local function the verifier can resolve. Symbol-domain
  /// validation (non-empty and inside the `__zom_` runtime domain) is owned by
  /// the structural verifier.
  /// \return The terminator, or none when the vector is over the cap.
  ZC_NODISCARD static zc::Maybe<Terminator> externCall(zc::String&& symbol,
                                                       uint32_t destinationOrdinal,
                                                       zc::Vector<Operand>&& arguments,
                                                       ValueType returnCarrier,
                                                       zc::Vector<ValueType>&& parameterCarriers,
                                                       LirBlockId normalTarget) noexcept;

  Terminator(Terminator&&) = default;
  Terminator& operator=(Terminator&&) = default;
  ZC_DISALLOW_COPY(Terminator);
  ~Terminator() noexcept = default;

  ZC_NODISCARD TerminatorKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD const IntegerConstant& returnIntegerValue() const noexcept { return integerValue; }
  /// \brief The floating-point constant of a ReturnFloat terminator.
  ZC_NODISCARD const FloatConstant& returnFloatValue() const noexcept {
    return ZC_REQUIRE_NONNULL(floatValue);
  }
  ZC_NODISCARD const StringConstant& returnStringValue() const noexcept {
    return ZC_REQUIRE_NONNULL(stringValue);
  }
  ZC_NODISCARD LirBlockId gotoTarget() const noexcept { return trueTargetValue; }
  ZC_NODISCARD uint32_t conditionOrdinal() const noexcept { return localOrdinalValue; }
  ZC_NODISCARD LirBlockId condTrueTarget() const noexcept { return trueTargetValue; }
  ZC_NODISCARD LirBlockId condFalseTarget() const noexcept { return falseTargetValue; }
  ZC_NODISCARD uint32_t returnLocalOrdinal() const noexcept { return localOrdinalValue; }
  ZC_NODISCARD uint32_t calleeIndex() const noexcept { return calleeIndexValue; }
  ZC_NODISCARD uint32_t callDestinationOrdinal() const noexcept { return localOrdinalValue; }
  /// \brief Whether the call stores its result into a destination slot. A
  /// unit-returning void call has no destination.
  ZC_NODISCARD bool hasCallDestination() const noexcept { return hasDestinationValue; }
  ZC_NODISCARD LirBlockId callNormalTarget() const noexcept { return trueTargetValue; }
  /// \brief The ordered call arguments; each is an integer-constant or
  /// local-slot operand. Empty for a zero-argument call.
  ZC_NODISCARD zc::ArrayPtr<const Operand> callArguments() const noexcept {
    return callArgumentsValue.asPtr();
  }
  /// \brief The ordered return slots; valid only for a ReturnAggregate terminator.
  ZC_NODISCARD zc::ArrayPtr<const IntegerConstant> returnAggregateSlots() const noexcept {
    return aggregateSlotsValue.asPtr();
  }
  /// \brief The local ordinal holding the function pointer for an
  /// IndirectCall terminator.
  ZC_NODISCARD uint32_t indirectCallPointerOrdinal() const noexcept { return calleeIndexValue; }
  /// \brief The return carrier of the indirect callee's signature.
  ZC_NODISCARD const ValueType& indirectReturnCarrier() const noexcept {
    return indirectReturnCarrierValue;
  }
  /// \brief The ordered parameter carriers of the indirect callee's signature.
  ZC_NODISCARD zc::ArrayPtr<const ValueType> indirectParameterCarriers() const noexcept {
    return indirectParameterCarriersValue.asPtr();
  }
  /// \brief The freestanding runtime symbol an ExternCall terminator invokes.
  ZC_NODISCARD zc::StringPtr externSymbol() const noexcept { return externSymbolValue; }
  /// \brief The return carrier of the external callee's explicit ABI.
  ZC_NODISCARD const ValueType& externReturnCarrier() const noexcept {
    return indirectReturnCarrierValue;
  }
  /// \brief The ordered parameter carriers of the external callee's ABI.
  ZC_NODISCARD zc::ArrayPtr<const ValueType> externParameterCarriers() const noexcept {
    return indirectParameterCarriersValue.asPtr();
  }

private:
  explicit Terminator(IntegerConstant value) noexcept
      : kindValue(TerminatorKind::ReturnInteger), integerValue(value) {}
  Terminator(TerminatorKind kind, uint32_t localOrdinal, LirBlockId trueTarget,
             LirBlockId falseTarget) noexcept
      : kindValue(kind),
        integerValue(fallbackConstant()),
        localOrdinalValue(localOrdinal),
        trueTargetValue(trueTarget),
        falseTargetValue(falseTarget) {}
  Terminator(uint32_t calleeIndex, uint32_t destinationOrdinal, zc::Vector<Operand>&& arguments,
             LirBlockId normalTarget) noexcept
      : kindValue(TerminatorKind::Call),
        integerValue(fallbackConstant()),
        localOrdinalValue(destinationOrdinal),
        trueTargetValue(normalTarget),
        calleeIndexValue(calleeIndex),
        callArgumentsValue(zc::mv(arguments)) {}
  // IndirectCall reuses the Call field layout: calleeIndexValue holds the
  // function-pointer local ordinal, localOrdinalValue the destination.
  Terminator(uint32_t functionPointerOrdinal, uint32_t destinationOrdinal,
             zc::Vector<Operand>&& arguments, ValueType returnCarrier,
             zc::Vector<ValueType>&& parameterCarriers, LirBlockId normalTarget,
             TerminatorKind kind) noexcept
      : kindValue(kind),
        integerValue(fallbackConstant()),
        localOrdinalValue(destinationOrdinal),
        trueTargetValue(normalTarget),
        calleeIndexValue(functionPointerOrdinal),
        callArgumentsValue(zc::mv(arguments)),
        indirectReturnCarrierValue(zc::mv(returnCarrier)),
        indirectParameterCarriersValue(zc::mv(parameterCarriers)) {}
  // ExternCall reuses the Call field layout for destination, normal target,
  // arguments, and the explicit ABI carriers, adding the runtime symbol string.
  Terminator(zc::String&& symbol, uint32_t destinationOrdinal, zc::Vector<Operand>&& arguments,
             ValueType returnCarrier, zc::Vector<ValueType>&& parameterCarriers,
             LirBlockId normalTarget) noexcept
      : kindValue(TerminatorKind::ExternCall),
        integerValue(fallbackConstant()),
        localOrdinalValue(destinationOrdinal),
        trueTargetValue(normalTarget),
        callArgumentsValue(zc::mv(arguments)),
        externSymbolValue(zc::mv(symbol)),
        indirectReturnCarrierValue(zc::mv(returnCarrier)),
        indirectParameterCarriersValue(zc::mv(parameterCarriers)) {}
  explicit Terminator(zc::Vector<IntegerConstant>&& slots) noexcept
      : kindValue(TerminatorKind::ReturnAggregate),
        integerValue(fallbackConstant()),
        aggregateSlotsValue(zc::mv(slots)) {}
  Terminator(uint32_t calleeIndex, zc::Vector<Operand>&& arguments,
             LirBlockId normalTarget) noexcept
      : kindValue(TerminatorKind::Call),
        integerValue(fallbackConstant()),
        trueTargetValue(normalTarget),
        calleeIndexValue(calleeIndex),
        hasDestinationValue(false),
        callArgumentsValue(zc::mv(arguments)) {}
  explicit Terminator(TerminatorKind kind) noexcept
      : kindValue(kind), integerValue(fallbackConstant()) {}
  explicit Terminator(StringConstant&& value) noexcept
      : kindValue(TerminatorKind::ReturnString),
        integerValue(fallbackConstant()),
        stringValue(zc::mv(value)) {}
  explicit Terminator(FloatConstant value) noexcept
      : kindValue(TerminatorKind::ReturnFloat),
        integerValue(fallbackConstant()),
        floatValue(zc::mv(value)) {}

  ZC_NODISCARD static IntegerConstant fallbackConstant() noexcept;

  TerminatorKind kindValue;
  IntegerConstant integerValue;
  zc::Maybe<StringConstant> stringValue;
  zc::Maybe<FloatConstant> floatValue;
  uint32_t localOrdinalValue = 0;
  LirBlockId trueTargetValue;
  LirBlockId falseTargetValue;
  uint32_t calleeIndexValue = 0;
  bool hasDestinationValue = true;
  zc::Vector<IntegerConstant> aggregateSlotsValue;
  zc::Vector<Operand> callArgumentsValue;
  zc::String externSymbolValue;
  ValueType indirectReturnCarrierValue = ValueType::unit();
  zc::Vector<ValueType> indirectParameterCarriersValue;
};

/// \brief One immutable LIR basic block: an identity, statements, a terminator.
class BasicBlock final {
public:
  BasicBlock(LirBlockId id, Terminator&& terminator) noexcept
      : idValue(id), terminatorValue(zc::mv(terminator)) {}
  BasicBlock(LirBlockId id, zc::Vector<Statement>&& statements, Terminator&& terminator) noexcept
      : idValue(id), statementsValue(zc::mv(statements)), terminatorValue(zc::mv(terminator)) {}
  ZC_DISALLOW_COPY(BasicBlock);
  BasicBlock(BasicBlock&&) = default;
  BasicBlock& operator=(BasicBlock&&) = default;

  ZC_NODISCARD LirBlockId id() const noexcept { return idValue; }
  ZC_NODISCARD zc::ArrayPtr<const Statement> statements() const noexcept {
    return statementsValue.asPtr();
  }
  ZC_NODISCARD const Terminator& terminator() const noexcept { return terminatorValue; }

private:
  LirBlockId idValue;
  zc::Vector<Statement> statementsValue;
  Terminator terminatorValue;
};

/// \brief One immutable LIR local slot: a one-based ordinal and its carrier.
class Local final {
public:
  Local(uint32_t ordinal, ValueType carrier) noexcept
      : ordinalValue(ordinal), carrierValue(carrier) {}

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }

private:
  uint32_t ordinalValue;
  ValueType carrierValue;
};

/// \brief One immutable LIR function: the MIR definition owner it was lowered
/// from, an ASCII symbol, a return carrier, and blocks.
///
/// The owner ties the function back to its verified Built MIR definition so
/// translation validation can prove a Call targets the function the MIR call
/// names, independent of emission position. The function optionally declares
/// parameter locals (each a one-based ordinal and carrier) and body locals;
/// the diamond needs a boolean parameter and a result local. A parameterless
/// single-block function omits both lists.
class Function final {
public:
  Function(identity::DefId owner, zc::String&& symbolName, ValueType returnCarrier,
           zc::Vector<BasicBlock>&& blocks) noexcept
      : ownerValue(owner),
        symbolNameValue(zc::mv(symbolName)),
        returnCarrierValue(returnCarrier),
        blocksValue(zc::mv(blocks)) {}
  Function(identity::DefId owner, zc::String&& symbolName, ValueType returnCarrier,
           zc::Vector<Local>&& parameters, zc::Vector<Local>&& locals,
           zc::Vector<BasicBlock>&& blocks) noexcept
      : ownerValue(owner),
        symbolNameValue(zc::mv(symbolName)),
        returnCarrierValue(returnCarrier),
        parametersValue(zc::mv(parameters)),
        localsValue(zc::mv(locals)),
        blocksValue(zc::mv(blocks)) {}
  ZC_DISALLOW_COPY(Function);
  Function(Function&&) = default;
  Function& operator=(Function&&) = default;

  ZC_NODISCARD identity::DefId owner() const noexcept { return ownerValue; }
  ZC_NODISCARD zc::StringPtr symbolName() const noexcept { return symbolNameValue; }
  ZC_NODISCARD const ValueType& returnCarrier() const noexcept { return returnCarrierValue; }
  /// \brief Whether this function is emitted as an external or internal symbol.
  ZC_NODISCARD FunctionLinkage linkage() const noexcept { return linkageValue; }
  ZC_NODISCARD zc::ArrayPtr<const Local> parameters() const noexcept {
    return parametersValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const Local> locals() const noexcept { return localsValue.asPtr(); }
  ZC_NODISCARD zc::ArrayPtr<const BasicBlock> blocks() const noexcept {
    return blocksValue.asPtr();
  }

  /// \brief Consumes this function and returns one with the symbol replaced.
  /// All other fields move unchanged. Used when combining independently
  /// lowered functions whose lowered symbols collide (the structural
  /// verifier rejects duplicate symbols within a module).
  ZC_NODISCARD Function withSymbol(zc::String&& newSymbol) && noexcept {
    return Function(ownerValue, zc::mv(newSymbol), zc::mv(returnCarrierValue),
                    zc::mv(parametersValue), zc::mv(localsValue), zc::mv(blocksValue),
                    linkageValue);
  }

  /// \brief Consumes this function and returns one with the linkage replaced.
  /// All other fields move unchanged. The G4-4 entry-thunk slice uses this to
  /// mark a synthetic thunk internal.
  ZC_NODISCARD Function withLinkage(FunctionLinkage linkage) && noexcept {
    return Function(ownerValue, zc::mv(symbolNameValue), zc::mv(returnCarrierValue),
                    zc::mv(parametersValue), zc::mv(localsValue), zc::mv(blocksValue), linkage);
  }

private:
  Function(identity::DefId owner, zc::String&& symbolName, ValueType returnCarrier,
           zc::Vector<Local>&& parameters, zc::Vector<Local>&& locals,
           zc::Vector<BasicBlock>&& blocks, FunctionLinkage linkage) noexcept
      : ownerValue(owner),
        symbolNameValue(zc::mv(symbolName)),
        returnCarrierValue(returnCarrier),
        parametersValue(zc::mv(parameters)),
        localsValue(zc::mv(locals)),
        blocksValue(zc::mv(blocks)),
        linkageValue(linkage) {}

  identity::DefId ownerValue;
  zc::String symbolNameValue;
  ValueType returnCarrierValue;
  zc::Vector<Local> parametersValue;
  zc::Vector<Local> localsValue;
  zc::Vector<BasicBlock> blocksValue;
  FunctionLinkage linkageValue = FunctionLinkage::External;
};

/// \brief One immutable LIR vtable: a module-local ordinal, the trait and impl
/// it was generated for, and an ordered sequence of module-local function
/// indices (callee indices into the module's function vector). The LLVM
/// translator emits each vtable as a private constant array of function
/// pointers. The ordinal is one-based and matches the module's vtable vector
/// position.
class Vtable final {
public:
  Vtable(uint32_t ordinal, identity::DefId interface, identity::ImplId impl,
         zc::Vector<uint32_t>&& functionIndices) noexcept
      : ordinalValue(ordinal),
        interfaceValue(interface),
        implValue(impl),
        functionIndicesValue(zc::mv(functionIndices)) {}

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD identity::DefId interface() const noexcept { return interfaceValue; }
  ZC_NODISCARD identity::ImplId impl() const noexcept { return implValue; }
  ZC_NODISCARD zc::ArrayPtr<const uint32_t> functionIndices() const noexcept {
    return functionIndicesValue.asPtr();
  }

private:
  uint32_t ordinalValue;
  identity::DefId interfaceValue;
  identity::ImplId implValue;
  zc::Vector<uint32_t> functionIndicesValue;
};

/// \brief One immutable LIR global data constant: a module-local ordinal and
/// the aggregate constant it holds. The LLVM translator emits each global as a
/// private constant struct. The ordinal is one-based and matches the module's
/// global vector position. A GlobalAddr statement produces a pointer to this
/// global, which outlives the function that references it.
class GlobalData final {
public:
  GlobalData(uint32_t ordinal, AggregateConstant&& value) noexcept
      : ordinalValue(ordinal), valueValue(zc::mv(value)) {}

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD const AggregateConstant& value() const noexcept { return valueValue; }

private:
  uint32_t ordinalValue;
  AggregateConstant valueValue;
};

/// \brief One immutable LIR module: an ordered sequence of LIR functions,
/// optional vtables, and optional global data constants.
class Module final {
public:
  explicit Module(zc::Vector<Function>&& functions) noexcept : functionsValue(zc::mv(functions)) {}
  Module(zc::Vector<Function>&& functions, zc::Vector<Vtable>&& vtables) noexcept
      : functionsValue(zc::mv(functions)), vtablesValue(zc::mv(vtables)) {}
  Module(zc::Vector<Function>&& functions, zc::Vector<Vtable>&& vtables,
         zc::Vector<GlobalData>&& globals) noexcept
      : functionsValue(zc::mv(functions)),
        vtablesValue(zc::mv(vtables)),
        globalsValue(zc::mv(globals)) {}
  ZC_DISALLOW_COPY(Module);
  Module(Module&&) = default;
  Module& operator=(Module&&) = default;

  ZC_NODISCARD zc::ArrayPtr<const Function> functions() const noexcept {
    return functionsValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const Vtable> vtables() const noexcept { return vtablesValue.asPtr(); }
  ZC_NODISCARD zc::ArrayPtr<const GlobalData> globals() const noexcept {
    return globalsValue.asPtr();
  }

  /// \brief Moves the function vector out, leaving the module empty.
  ZC_NODISCARD zc::Vector<Function> takeFunctions() noexcept { return zc::mv(functionsValue); }

private:
  zc::Vector<Function> functionsValue;
  zc::Vector<Vtable> vtablesValue;
  zc::Vector<GlobalData> globalsValue;
};

}  // namespace zomlang::compiler::lir
