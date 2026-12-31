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

#include "compiler/basic/extern-contract.h"
#include "compiler/identity/handle.h"
#include "compiler/identity/semantic/type-id.h"
#include "compiler/ir/ir-identity.h"
#include "compiler/lir/lir-store.h"
#include "zc/core/debug.h"
#include "zc/core/one-of.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::lir {

// In-memory LIR functions embed their carrier records as `ValueType` values.
// Block targets use the branded `LirBlockId` from ir-identity.h.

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

/// \brief One immutable null pointer constant carried by a LIR pointer type.
///
/// Only an opaque pointer in address space zero has a representable null value;
/// every other address space fails closed.
class NullPointerConstant final {
public:
  /// \brief Builds a null pointer constant for an address-space-zero pointer.
  /// \param carrier Pointer SSA carrier occupying the value.
  /// \return The constant, or none when the carrier is not an address-space-zero
  ///         pointer.
  ZC_NODISCARD static zc::Maybe<NullPointerConstant> from(ValueType carrier) noexcept;

  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }

private:
  explicit NullPointerConstant(ValueType carrier) noexcept : carrierValue(carrier) {}

  ValueType carrierValue;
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
  SwitchInt = 0x0d,
};

/// \brief The linkage of one LIR function.
///
/// Internal linkage keeps runtime adapters within the object that owns them.
enum class FunctionLinkage : uint8_t {
  External = 0x01,
  Internal = 0x02,
};

/// \brief The symbol visibility of one LIR function.
///
/// Module-initialization functions are externally linked so the root
/// coordinator can call them across objects, but hidden so they never enter a
/// dynamic symbol table or an exported interface.
enum class FunctionVisibility : uint8_t {
  Default = 0x01,
  Hidden = 0x02,
};

/// \brief Upper bound on the slot count of a multi-slot aggregate return.
///
/// RFC 0021 packs a direct return of more than one value into an ordered carrier
/// bundle rendered as a literal struct. This first slice caps the bundle so the
/// terminator cannot describe an unbounded struct; a wider bound is a later step.
inline constexpr uint32_t kMaxAggregateReturnSlots = 64;

using basic::kMaxExternCallArguments;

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
/// complete when the vector's owning operations are instantiated.
class AggregateConstant final {
public:
  /// \brief Builds an aggregate constant for an aggregate carrier.
  /// \param carrier Aggregate SSA carrier occupying the value.
  /// \param types Table owning the aggregate carrier.
  /// \param fields Ordered constant field values; each must be a constant
  ///        (never a local use) whose carrier matches the corresponding
  ///        aggregate field type.
  /// \return The constant, or none when the carrier is not an aggregate,
  ///         the field count differs, a field is a local use, or a field
  ///         carrier does not match.
  ZC_NODISCARD static zc::Maybe<AggregateConstant> from(const AggregateTypeTable& types,
                                                        ValueType carrier,
                                                        zc::Vector<Operand>&& fields) noexcept;

  AggregateConstant(AggregateConstant&&) noexcept;
  AggregateConstant& operator=(AggregateConstant&&) noexcept;
  ZC_DISALLOW_COPY(AggregateConstant);
  ~AggregateConstant();

  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }
  ZC_NODISCARD zc::ArrayPtr<const Operand> fields() const noexcept { return fieldsValue.asPtr(); }

private:
  friend class Operand;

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
  /// \brief A null-pointer constant operand.
  ZC_NODISCARD static Operand constant(NullPointerConstant value) noexcept;
  /// \brief An immutable string reference operand.
  ZC_NODISCARD static Operand constant(StringConstant value) noexcept;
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
  ZC_NODISCARD bool isStringConstant() const noexcept {
    return isConstantValue && constantSlot.is<StringConstant>();
  }
  ZC_NODISCARD bool isNullPointerConstant() const noexcept {
    return isConstantValue && constantSlot.is<NullPointerConstant>();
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
  ZC_NODISCARD const NullPointerConstant& nullPointerConstantValue() const noexcept {
    return constantSlot.get<NullPointerConstant>();
  }
  ZC_NODISCARD const StringConstant& stringConstantValue() const noexcept {
    return constantSlot.get<StringConstant>();
  }
  ZC_NODISCARD StringConstant releaseStringConstant() && noexcept {
    return zc::mv(constantSlot.get<StringConstant>());
  }
  ZC_NODISCARD AggregateConstant releaseAggregateConstant() && noexcept {
    return zc::mv(constantSlot.get<AggregateConstant>());
  }
  /// \brief The carrier of a constant operand, regardless of whether it is an
  /// integer, float, pointer, or aggregate constant. Only valid when
  /// `isConstant()` is true.
  ZC_NODISCARD const ValueType& constantCarrier() const noexcept {
    if (constantSlot.is<FloatConstant>()) { return constantSlot.get<FloatConstant>().carrier(); }
    if (constantSlot.is<AggregateConstant>()) {
      return constantSlot.get<AggregateConstant>().carrier();
    }
    if (constantSlot.is<NullPointerConstant>()) {
      return constantSlot.get<NullPointerConstant>().carrier();
    }
    if (constantSlot.is<StringConstant>()) { return constantSlot.get<StringConstant>().carrier(); }
    return constantSlot.get<IntegerConstant>().carrier();
  }
  ZC_NODISCARD uint32_t localOrdinal() const noexcept { return localSlot; }

private:
  explicit Operand(IntegerConstant value) noexcept : isConstantValue(true), constantSlot(value) {}
  explicit Operand(FloatConstant value) noexcept
      : isConstantValue(true), constantSlot(zc::mv(value)) {}
  explicit Operand(AggregateConstant value) noexcept
      : isConstantValue(true), constantSlot(zc::mv(value)) {}
  explicit Operand(NullPointerConstant value) noexcept
      : isConstantValue(true), constantSlot(zc::mv(value)) {}
  explicit Operand(StringConstant value) noexcept
      : isConstantValue(true), constantSlot(zc::mv(value)) {}
  explicit Operand(uint32_t localOrdinal) noexcept
      : isConstantValue(false), constantSlot(fallbackConstant()), localSlot(localOrdinal) {}

  ZC_NODISCARD static IntegerConstant fallbackConstant() noexcept;

  bool isConstantValue;
  zc::OneOf<IntegerConstant, FloatConstant, AggregateConstant, NullPointerConstant, StringConstant>
      constantSlot;
  uint32_t localSlot = 0;
};

/// \brief Canonical closed identity of one interface instantiation.
///
/// A bare definition identity cannot distinguish instances of a generic
/// interface (for example `I<i32>` and `I<u64>`), so every vtable, layout, and
/// slot-load key names both the definition and its closed canonical type
/// arguments.
class InterfaceInstanceId final {
public:
  InterfaceInstanceId() noexcept = default;
  InterfaceInstanceId(identity::DefId interfaceDefId,
                      zc::Array<identity::SemanticTypeId>&& arguments) noexcept;

  ZC_DISALLOW_COPY(InterfaceInstanceId);
  InterfaceInstanceId(InterfaceInstanceId&&) noexcept = default;
  InterfaceInstanceId& operator=(InterfaceInstanceId&&) noexcept = default;

  ZC_NODISCARD bool isValid() const noexcept { return interfaceDefIdValue.isValid(); }
  ZC_NODISCARD identity::DefId interfaceDefId() const noexcept { return interfaceDefIdValue; }
  ZC_NODISCARD zc::ArrayPtr<const identity::SemanticTypeId> arguments() const noexcept {
    return argumentsValue.asPtr();
  }
  ZC_NODISCARD InterfaceInstanceId clone() const;
  ZC_NODISCARD uint32_t hashCode() const noexcept;
  ZC_NODISCARD bool operator<(const InterfaceInstanceId& other) const noexcept;
  bool operator==(const InterfaceInstanceId& other) const noexcept;
  bool operator!=(const InterfaceInstanceId& other) const noexcept { return !(*this == other); }

private:
  identity::DefId interfaceDefIdValue{};
  zc::Array<identity::SemanticTypeId> argumentsValue;
};

/// \brief Closed role of one vtable slot load.
enum class VtableSlotRole : uint8_t {
  Method = 0x01,
  Ancestor = 0x02,
  Drop = 0x03,
};

/// \brief The reserved sentinel encoding one empty (null) vtable method slot.
inline constexpr uint32_t kNullVtableFunctionIndex = UINT32_MAX;

/// \brief Verified payload of one `Statement::vtableSlotLoad`.
struct VtableSlotLoadData final {
  InterfaceInstanceId interfaceId;
  VtableSlotRole role = VtableSlotRole::Method;
  uint32_t slotIndex = 0;

  VtableSlotLoadData() noexcept = default;
  VtableSlotLoadData(InterfaceInstanceId&& instance, VtableSlotRole slotRole,
                     uint32_t index) noexcept
      : interfaceId(zc::mv(instance)), role(slotRole), slotIndex(index) {}
  ZC_DISALLOW_COPY(VtableSlotLoadData);
  VtableSlotLoadData(VtableSlotLoadData&&) noexcept = default;
  VtableSlotLoadData& operator=(VtableSlotLoadData&&) noexcept = default;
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
  ZeroInitialize = 0x0d,
  OffsetAddress = 0x0e,
  BoundsCheck = 0x0f,
  FrameSentinelAddr = 0x10,
  GlobalLoad = 0x11,
  ExternalGlobalAddr = 0x12,
  ExternalGlobalLoad = 0x13,
  GlobalStore = 0x14,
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
  /// \brief Loads a value through a pointer slot at an ABI byte displacement.
  ZC_NODISCARD static Statement loadField(uint32_t destinationOrdinal, uint32_t basePointerOrdinal,
                                          uint32_t fieldOffsetBytes) noexcept;
  /// \brief Stores a value through a pointer slot at an ABI byte displacement.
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
  /// \brief Loads a method, ancestor, or drop slot through a typed vtable
  /// pointer.
  ///
  /// The payload carries the full closed `InterfaceInstanceId`, the slot role,
  /// and the zero-based slot index. The verifier resolves the total slot count
  /// from the module's closed `InterfaceVtableLayout`; the statement never
  /// carries a self-reported count.
  ZC_NODISCARD static Statement vtableSlotLoad(uint32_t destinationOrdinal,
                                               uint32_t vtablePointerOrdinal,
                                               InterfaceInstanceId interfaceId, VtableSlotRole role,
                                               uint32_t slotIndex) noexcept;
  /// \brief Stores the address of a verified frame sentinel slot into a
  /// pointer destination slot. The storage is identified by its one-based
  /// dense ordinal in the function's `FrameSentinelStorage` list.
  ZC_NODISCARD static Statement frameSentinelAddr(uint32_t destinationOrdinal,
                                                  uint32_t storageOrdinal) noexcept;
  /// \brief Stores the address of a module-level global data constant into a
  /// pointer destination slot. The global is identified by its module-local
  /// ordinal (one-based, matching the module's global vector). The destination
  /// must carry an opaque pointer.
  ZC_NODISCARD static Statement globalAddr(uint32_t destinationOrdinal,
                                           uint32_t globalOrdinal) noexcept;
  /// \brief Loads the value of a module-level global data constant into a
  /// destination slot. The global is identified by its module-local ordinal
  /// (one-based, matching the module's global vector). The destination carrier
  /// must equal the global value carrier; zero-sized sentinel globals are
  /// never loaded.
  ZC_NODISCARD static Statement globalLoad(uint32_t destinationOrdinal,
                                           uint32_t globalOrdinal) noexcept;
  /// \brief Stores a value into a writable module-level source global.
  /// The global is identified by its one-based module-local ordinal; the
  /// target must be a writable source binding whose carrier matches `value`.
  ZC_NODISCARD static Statement globalStore(uint32_t globalOrdinal, Operand value) noexcept;
  /// \brief Stores the address of an external read-only module global into a
  /// pointer destination slot. The external global is identified by its
  /// one-based dense ordinal in the module's external global vector.
  ZC_NODISCARD static Statement externalGlobalAddr(uint32_t destinationOrdinal,
                                                   uint32_t externalGlobalOrdinal) noexcept;
  /// \brief Loads the value of an external read-only module global into a
  /// destination slot. The external global is identified by its one-based
  /// dense ordinal in the module's external global vector; the destination
  /// carrier must match the declared read-only global carrier.
  ZC_NODISCARD static Statement externalGlobalLoad(uint32_t destinationOrdinal,
                                                   uint32_t externalGlobalOrdinal) noexcept;
  /// \brief Stores the address of a module-local function into a pointer
  /// destination slot (a non-capturing closure's bare code pointer). The
  /// function is identified by its module-local ordinal (one-based, matching
  /// the module's function vector). The destination must carry an opaque
  /// pointer; the resulting slot is callable through an IndirectCall
  /// terminator carrying the callee's return and parameter carriers.
  ZC_NODISCARD static Statement functionSymbolAddr(uint32_t destinationOrdinal,
                                                   uint32_t functionOrdinal) noexcept;
  ZC_NODISCARD static Statement zeroInitialize(uint32_t destinationOrdinal) noexcept;
  ZC_NODISCARD static Statement offsetAddress(uint32_t destinationOrdinal,
                                              uint32_t basePointerOrdinal, Operand index,
                                              uint32_t strideBytes,
                                              uint32_t upperBound = 0) noexcept;
  /// \brief Traps unless `index < upperBound` (or `index <= upperBound` when
  /// `inclusive` is true), comparing unsigned integer operands of any width.
  ///
  /// The statement has no destination slot and no branch target in LIR: the
  /// translator emits an internal trap plus unreachable block, so an
  /// out-of-bounds execution cannot escape to a declared block.
  ZC_NODISCARD static Statement boundsCheck(Operand index, Operand upperBound,
                                            bool inclusive = false) noexcept;

  ZC_NODISCARD StatementKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD uint32_t destinationOrdinal() const noexcept { return destinationValue; }
  ZC_NODISCARD const Operand& value() const noexcept { return leftValue; }
  ZC_NODISCARD const Operand& source() const noexcept { return leftValue; }
  ZC_NODISCARD uint32_t sourceOrdinal() const noexcept { return leftValue.localOrdinal(); }
  ZC_NODISCARD uint32_t basePointerOrdinal() const noexcept { return leftValue.localOrdinal(); }
  ZC_NODISCARD const Operand& storedValue() const noexcept { return rightValue; }
  ZC_NODISCARD uint32_t fieldOffsetBytes() const noexcept { return fieldOffsetValue; }
  ZC_NODISCARD uint32_t addressIndexUpperBound() const noexcept { return upperBoundValue; }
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
  /// \brief The full closed interface instance named by a VtableSlotLoad.
  ZC_NODISCARD const InterfaceInstanceId& vtableInterfaceId() const noexcept {
    return vtableLoadValue.interfaceId;
  }
  /// \brief The role of a VtableSlotLoad statement.
  ZC_NODISCARD VtableSlotRole vtableSlotRole() const noexcept { return vtableLoadValue.role; }
  /// \brief The zero-based vtable slot index for a VtableSlotLoad statement.
  ZC_NODISCARD uint32_t vtableSlotIndex() const noexcept { return vtableLoadValue.slotIndex; }
  /// \brief The one-based frame sentinel ordinal for a FrameSentinelAddr
  /// statement.
  ZC_NODISCARD uint32_t frameSentinelOrdinal() const noexcept { return fieldOffsetValue; }
  /// \brief The one-based module-local global ordinal for a GlobalAddr or
  /// GlobalLoad statement. Reuses the field-offset storage; the two accessors
  /// name the same slot with the semantics each statement kind requires.
  ZC_NODISCARD uint32_t globalOrdinal() const noexcept { return fieldOffsetValue; }
  /// \brief The one-based external-global ordinal for an ExternalGlobalAddr or
  /// ExternalGlobalLoad statement.
  ZC_NODISCARD uint32_t externalGlobalOrdinal() const noexcept { return fieldOffsetValue; }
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
  uint32_t upperBoundValue = 0;
  VtableSlotLoadData vtableLoadValue;
};

/// \brief Signedness of narrow C integer carriers, before target ABI classification.
enum class NarrowInteger : uint8_t { None, Signed, Unsigned };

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
struct SwitchArm final {
  uint64_t bits;
  LirBlockId target;
};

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
  ZC_NODISCARD static Terminator switchInt(uint32_t discriminantOrdinal, LirBlockId defaultTarget,
                                           zc::Vector<SwitchArm>&& arms) noexcept;
  /// \brief Builds a terminator that returns the value held by a local slot.
  ZC_NODISCARD static Terminator returnLocal(uint32_t localOrdinal) noexcept;
  /// \brief Builds a call terminator: call a module-local function (by zero-based
  /// index), store its integer result into `destinationOrdinal`, then branch to
  /// `normalTarget`. Each argument is an `Operand`: an integer constant or a use
  /// of a declared parameter/body-local slot. An empty vector is a zero-argument
  /// call.
  /// \return The terminator, or none when the argument count cannot be indexed.
  ZC_NODISCARD static zc::Maybe<Terminator> callFunction(uint32_t calleeIndex,
                                                         uint32_t destinationOrdinal,
                                                         zc::Vector<Operand>&& arguments,
                                                         LirBlockId normalTarget) noexcept;
  /// \brief Builds a void call terminator: call a unit-returning module-local
  /// function (by zero-based index) with no result destination, then branch to
  /// `normalTarget`. The discarded call result is not stored.
  /// \return The terminator, or none when the argument count cannot be indexed.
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
  /// \return The terminator, or none when the argument count cannot be indexed.
  ZC_NODISCARD static zc::Maybe<Terminator> indirectCall(uint32_t functionPointerOrdinal,
                                                         uint32_t destinationOrdinal,
                                                         zc::Vector<Operand>&& arguments,
                                                         ValueType returnCarrier,
                                                         zc::Vector<ValueType>&& parameterCarriers,
                                                         LirBlockId normalTarget) noexcept;
  /// \brief Calls the one-based external declaration and branches to normalTarget.
  /// A zero destination represents a void return. For a variadic declaration,
  /// `variadicIntegers` records one narrow-integer signedness per variadic
  /// argument after the fixed prefix; non-narrow positions carry None.
  ZC_NODISCARD static zc::Maybe<Terminator> externCall(
      uint32_t symbolOrdinal, uint32_t destinationOrdinal, zc::Vector<Operand>&& arguments,
      LirBlockId normalTarget, zc::Vector<NarrowInteger>&& variadicIntegers = {}) noexcept;

  Terminator(Terminator&&) = default;
  Terminator& operator=(Terminator&&) = default;
  ZC_DISALLOW_COPY(Terminator);
  ~Terminator() noexcept = default;

  ZC_NODISCARD TerminatorKind kind() const noexcept;
  ZC_NODISCARD const IntegerConstant& returnIntegerValue() const noexcept {
    return payload.get<IntegerConstant>();
  }
  ZC_NODISCARD const FloatConstant& returnFloatValue() const noexcept {
    return payload.get<FloatConstant>();
  }
  ZC_NODISCARD const StringConstant& returnStringValue() const noexcept {
    return payload.get<StringConstant>();
  }
  ZC_NODISCARD LirBlockId gotoTarget() const noexcept { return payload.get<Goto>().target; }
  ZC_NODISCARD uint32_t conditionOrdinal() const noexcept {
    return payload.get<CondBranch>().conditionOrdinal;
  }
  ZC_NODISCARD LirBlockId condTrueTarget() const noexcept {
    return payload.get<CondBranch>().trueTarget;
  }
  ZC_NODISCARD LirBlockId condFalseTarget() const noexcept {
    return payload.get<CondBranch>().falseTarget;
  }
  ZC_NODISCARD uint32_t switchDiscriminantOrdinal() const noexcept {
    return payload.get<SwitchInt>().discriminantOrdinal;
  }
  ZC_NODISCARD LirBlockId switchDefaultTarget() const noexcept {
    return payload.get<SwitchInt>().defaultTarget;
  }
  ZC_NODISCARD zc::ArrayPtr<const SwitchArm> switchArms() const noexcept {
    return payload.get<SwitchInt>().arms.asPtr();
  }
  ZC_NODISCARD uint32_t returnLocalOrdinal() const noexcept {
    return payload.get<ReturnLocal>().ordinal;
  }
  ZC_NODISCARD uint32_t calleeIndex() const noexcept { return payload.get<Call>().calleeIndex; }
  ZC_NODISCARD uint32_t callDestinationOrdinal() const noexcept {
    return callSite().destinationOrdinal;
  }
  /// \brief Whether the call stores its result into a destination slot.
  ZC_NODISCARD bool hasCallDestination() const noexcept {
    if (payload.is<Call>()) { return payload.get<Call>().hasDestination; }
    return callSite().destinationOrdinal != 0;
  }
  ZC_NODISCARD LirBlockId callNormalTarget() const noexcept { return callSite().normalTarget; }
  ZC_NODISCARD zc::ArrayPtr<const Operand> callArguments() const noexcept {
    return callSite().arguments.asPtr();
  }
  /// \brief The ordered return slots, empty for every other terminator kind.
  ZC_NODISCARD zc::ArrayPtr<const IntegerConstant> returnAggregateSlots() const noexcept {
    ZC_IF_SOME(slots, payload.tryGet<ReturnAggregate>()) { return slots.slots.asPtr(); }
    return {};
  }
  ZC_NODISCARD uint32_t indirectCallPointerOrdinal() const noexcept {
    return payload.get<IndirectCall>().functionPointerOrdinal;
  }
  ZC_NODISCARD const ValueType& indirectReturnCarrier() const noexcept {
    return payload.get<IndirectCall>().signature.returnCarrier;
  }
  ZC_NODISCARD zc::ArrayPtr<const ValueType> indirectParameterCarriers() const noexcept {
    return payload.get<IndirectCall>().signature.parameterCarriers.asPtr();
  }
  ZC_NODISCARD uint32_t externSymbolOrdinal() const noexcept {
    return payload.get<ExternCall>().symbolOrdinal;
  }
  /// \brief Signedness annotations for the variadic suffix of an ExternCall.
  /// Empty for every non-variadic call and for a variadic call whose suffix
  /// contains no narrow integer carrier.
  ZC_NODISCARD zc::ArrayPtr<const NarrowInteger> variadicIntegers() const noexcept {
    ZC_IF_SOME(call, payload.tryGet<ExternCall>()) { return call.variadicIntegers.asPtr(); }
    return {};
  }

private:
  struct Goto final {
    LirBlockId target;
  };
  struct CondBranch final {
    uint32_t conditionOrdinal;
    LirBlockId trueTarget;
    LirBlockId falseTarget;
  };
  struct ReturnLocal final {
    uint32_t ordinal;
  };
  struct SwitchInt final {
    uint32_t discriminantOrdinal;
    LirBlockId defaultTarget;
    zc::Array<SwitchArm> arms;
  };
  struct ReturnAggregate final {
    zc::Array<IntegerConstant> slots;
  };
  struct ReturnVoid final {};
  struct Unreachable final {};

  struct CallSite final {
    uint32_t destinationOrdinal;
    LirBlockId normalTarget;
    zc::Array<Operand> arguments;
  };
  struct CallSignature final {
    ValueType returnCarrier;
    zc::Array<ValueType> parameterCarriers;
  };
  struct Call final {
    CallSite site;
    uint32_t calleeIndex;
    bool hasDestination;
  };
  struct IndirectCall final {
    CallSite site;
    CallSignature signature;
    uint32_t functionPointerOrdinal;
  };
  struct ExternCall final {
    CallSite site;
    uint32_t symbolOrdinal;
    zc::Array<NarrowInteger> variadicIntegers;
  };

  template <typename Payload>
  explicit Terminator(Payload&& value) noexcept : payload(zc::fwd<Payload>(value)) {}

  ZC_NODISCARD const CallSite& callSite() const noexcept;

  zc::OneOf<IntegerConstant, Goto, CondBranch, ReturnLocal, Call, ReturnAggregate, ReturnVoid,
            StringConstant, Unreachable, IndirectCall, FloatConstant, ExternCall, SwitchInt>
      payload;
};

// A block carries only its active terminator payload and discriminator.
static_assert(sizeof(Terminator) <= 104);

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

/// \brief LLVM pointer attributes for one safe-reference carrier.
///
/// Raw pointers (`*const T`/`*mut T`), `str`, `null`, and function pointers
/// keep every field at its default empty value because they may be null,
/// dangling, or underaligned. Only safe references (`&T`/`&mut T`) carry a
/// complete, sound set: `nonNull`, the referent's ABI alignment, and its
/// non-zero size as `dereferenceable`. The translator never emits `noalias`.
struct PointerAttributes final {
  bool nonNull = false;
  uint32_t alignBytes = 0;
  uint32_t dereferenceableBytes = 0;

  /// \brief Whether any attribute is set.
  ZC_NODISCARD bool empty() const noexcept {
    return !nonNull && alignBytes == 0 && dereferenceableBytes == 0;
  }

  bool operator==(const PointerAttributes&) const noexcept = default;
};

/// \brief Closed module table of interface vtable layouts keyed by the full
/// closed `InterfaceInstanceId`.
struct InterfaceVtableLayout final {
  InterfaceInstanceId interfaceId;
  uint32_t methodSlotCount = 0;
  uint32_t ancestorSlotCount = 0;
  zc::Vector<InterfaceInstanceId> ancestorInterfaces;
  uint32_t totalSlotCount = 0;

  InterfaceVtableLayout() noexcept = default;
  InterfaceVtableLayout(InterfaceInstanceId&& instance, uint32_t methods, uint32_t ancestors,
                        zc::Vector<InterfaceInstanceId>&& strictAncestors, uint32_t total) noexcept;
  ZC_DISALLOW_COPY(InterfaceVtableLayout);
  InterfaceVtableLayout(InterfaceVtableLayout&&) noexcept = default;
  InterfaceVtableLayout& operator=(InterfaceVtableLayout&&) noexcept = default;
  ZC_NODISCARD InterfaceVtableLayout clone() const;
};

/// \brief Closed three-state decision for one core marker.
enum class MarkerDecisionState : uint8_t {
  Positive = 0x01,
  Negative = 0x02,
  Unsatisfied = 0x03,
};

/// \brief One verified per-marker decision binding for a concrete erased type.
struct MarkerDecisionBinding final {
  identity::DefId marker{};
  MarkerDecisionState state = MarkerDecisionState::Unsatisfied;
  zc::Array<uint8_t> digest;
  zc::Array<uint8_t> markerKey;

  MarkerDecisionBinding() noexcept = default;
  MarkerDecisionBinding(identity::DefId markerId, MarkerDecisionState decision,
                        zc::Array<uint8_t>&& factDigest,
                        zc::Array<uint8_t>&& canonicalKey = zc::Array<uint8_t>()) noexcept
      : marker(markerId),
        state(decision),
        digest(zc::mv(factDigest)),
        markerKey(zc::mv(canonicalKey)) {}
  ZC_DISALLOW_COPY(MarkerDecisionBinding);
  MarkerDecisionBinding(MarkerDecisionBinding&&) noexcept = default;
  MarkerDecisionBinding& operator=(MarkerDecisionBinding&&) noexcept = default;
  ZC_NODISCARD MarkerDecisionBinding clone() const;
  bool operator==(const MarkerDecisionBinding& other) const noexcept;
};

/// \brief Authenticated proof snapshot bound to one concrete vtable.
struct MarkerBitmapProof final {
  identity::SemanticTypeId concreteType{};
  identity::ModuleId requester{};
  zc::Array<uint8_t> concreteTypeDigest;
  zc::Array<uint8_t> signatureFactsRevision;
  zc::Array<uint8_t> markerPolicyRevision;
  zc::Array<uint8_t> coherenceRevision;
  zc::Array<uint8_t> checkedFactsRevision;
  zc::Array<uint8_t> targetLayoutIdentity;
  uint32_t concreteSizeBytes = 0;
  uint32_t concreteAlignment = 0;
  uint64_t markerBitmap = 0;
  zc::Vector<MarkerDecisionBinding> decisions;

  MarkerBitmapProof() noexcept = default;
  ZC_DISALLOW_COPY(MarkerBitmapProof);
  MarkerBitmapProof(MarkerBitmapProof&&) noexcept = default;
  MarkerBitmapProof& operator=(MarkerBitmapProof&&) noexcept = default;
  ZC_NODISCARD MarkerBitmapProof clone() const;
  /// \brief Whether the requester, proof-snapshot revisions, and target layout
  /// identity agree with module metadata.
  ZC_NODISCARD bool sameSnapshot(const MarkerBitmapProof& other) const noexcept;
};

/// \brief Modules-level authenticated target and proof snapshot metadata.
struct ModuleAbiMetadata final {
  identity::ModuleId requester{};
  zc::Array<uint8_t> signatureFactsRevision;
  zc::Array<uint8_t> markerPolicyRevision;
  zc::Array<uint8_t> coherenceRevision;
  zc::Array<uint8_t> checkedFactsRevision;
  zc::Array<uint8_t> targetLayoutIdentity;

  ModuleAbiMetadata() noexcept = default;
  ZC_DISALLOW_COPY(ModuleAbiMetadata);
  ModuleAbiMetadata(ModuleAbiMetadata&&) noexcept = default;
  ModuleAbiMetadata& operator=(ModuleAbiMetadata&&) noexcept = default;
  ZC_NODISCARD ModuleAbiMetadata clone() const;
};

/// \brief Semantic binding of one published vtable to its concrete drop recipe.
struct DropRecipeBinding final {
  identity::SemanticTypeId concreteSourceTypeId{};
  InterfaceInstanceId principalInterfaceId;
  uint32_t vtableOrdinal = 0;
  zc::Maybe<identity::DefId> declaredDeinitTarget = zc::none;
  zc::Array<uint8_t> structuralComponentPlan;
  zc::Array<uint8_t> markerSnapshot;

  DropRecipeBinding() noexcept = default;
  ZC_DISALLOW_COPY(DropRecipeBinding);
  DropRecipeBinding(DropRecipeBinding&&) noexcept = default;
  DropRecipeBinding& operator=(DropRecipeBinding&&) noexcept = default;
  ZC_NODISCARD DropRecipeBinding clone() const;
};

/// \brief Encodes one marker proof snapshot into deterministic canonical bytes.
ZC_NODISCARD zc::Array<uint8_t> encodeMarkerSnapshot(const MarkerBitmapProof& proof);

/// \brief Storage class of one module global or frame sentinel slot.
enum class GlobalStorageClass : uint8_t {
  ReadOnly = 0x01,
  Writable = 0x02,
};

/// \brief Linkage of one LIR global data entry.
///
/// Exported source bindings use external linkage; module-private bindings and
/// compiler-generated constant data use internal linkage.
enum class GlobalLinkage : uint8_t {
  Internal = 0x01,
  External = 0x02,
};

/// \brief Visibility of one LIR global data entry.
///
/// Module-private globals carry module visibility, while exported source
/// bindings carry external visibility. The pair must agree with the global
/// linkage.
enum class GlobalVisibility : uint8_t {
  Module = 0x01,
  External = 0x02,
};

/// \brief One verified frame-local sentinel storage slot.
struct FrameSentinelStorage final {
  uint32_t storageOrdinal = 0;
  uint32_t sizeBytes = 0;
  uint32_t alignmentBytes = 0;
  GlobalStorageClass storageClass = GlobalStorageClass::ReadOnly;
  identity::SemanticTypeId sourceType{};

  bool operator==(const FrameSentinelStorage&) const noexcept = default;
};

/// \brief Typed ABI provenance of one dynamic parameter, return, or local.
enum class AbiProvenanceKind : uint8_t {
  Opaque = 0x00,
  OwnedDyn = 0x01,
  RefToDyn = 0x02,
  VtablePointer = 0x03,
};

/// \brief Closed typed provenance record for one dynamic ABI slot.
class AbiProvenance final {
public:
  AbiProvenance() noexcept = default;
  ZC_NODISCARD static AbiProvenance opaque() noexcept;
  ZC_NODISCARD static AbiProvenance ownedDyn(InterfaceInstanceId&& instance) noexcept;
  ZC_NODISCARD static AbiProvenance refToDyn(InterfaceInstanceId&& instance,
                                             bool mutableReference) noexcept;
  ZC_NODISCARD static AbiProvenance vtablePointer(InterfaceInstanceId&& instance) noexcept;

  ZC_DISALLOW_COPY(AbiProvenance);
  AbiProvenance(AbiProvenance&&) noexcept = default;
  AbiProvenance& operator=(AbiProvenance&&) noexcept = default;

  ZC_NODISCARD AbiProvenanceKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD const InterfaceInstanceId& interfaceId() const noexcept { return interfaceIdValue; }
  ZC_NODISCARD bool mutableReference() const noexcept { return mutableReferenceValue; }
  ZC_NODISCARD bool isValid() const noexcept {
    return kindValue == AbiProvenanceKind::Opaque || interfaceIdValue.isValid();
  }
  ZC_NODISCARD AbiProvenance clone() const;
  bool operator==(const AbiProvenance& other) const noexcept;
  bool operator!=(const AbiProvenance& other) const noexcept { return !(*this == other); }

private:
  AbiProvenanceKind kindValue = AbiProvenanceKind::Opaque;
  InterfaceInstanceId interfaceIdValue;
  bool mutableReferenceValue = false;
};

/// \brief One ABI slot provenance plus optional atomic pair-origin evidence.
struct AbiSlotProvenance final {
  AbiProvenance provenance;
  zc::Maybe<InterfaceInstanceId> pairOrigin = zc::none;

  AbiSlotProvenance() noexcept = default;
  AbiSlotProvenance(AbiProvenance&& value,
                    zc::Maybe<InterfaceInstanceId>&& pair = zc::none) noexcept
      : provenance(zc::mv(value)), pairOrigin(zc::mv(pair)) {}
  ZC_DISALLOW_COPY(AbiSlotProvenance);
  AbiSlotProvenance(AbiSlotProvenance&&) noexcept = default;
  AbiSlotProvenance& operator=(AbiSlotProvenance&&) noexcept = default;
  ZC_NODISCARD AbiSlotProvenance clone() const;
};

/// \brief One immutable LIR local slot: a one-based ordinal and its carrier.
class Local final {
public:
  Local(uint32_t ordinal, ValueType carrier,
        PointerAttributes pointerAttributes = PointerAttributes{}) noexcept
      : ordinalValue(ordinal), carrierValue(carrier), pointerAttributesValue(pointerAttributes) {}
  Local(uint32_t ordinal, ValueType carrier, PointerAttributes pointerAttributes,
        identity::SemanticTypeId storageType, AbiSlotProvenance&& provenance) noexcept
      : ordinalValue(ordinal),
        carrierValue(carrier),
        pointerAttributesValue(pointerAttributes),
        storageTypeValue(storageType),
        provenanceValue(zc::mv(provenance)),
        hasStorageType(true) {}

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD const ValueType& carrier() const noexcept { return carrierValue; }
  /// \brief The parameter attributes for this slot, empty for body locals and
  /// for carriers that are not safe references.
  ZC_NODISCARD const PointerAttributes& pointerAttributes() const noexcept {
    return pointerAttributesValue;
  }
  /// \brief The verified semantic storage type of this slot, when recorded.
  ZC_NODISCARD zc::Maybe<identity::SemanticTypeId> storageType() const noexcept {
    if (!hasStorageType) return zc::none;
    return storageTypeValue;
  }
  /// \brief The typed dynamic provenance recorded for this slot.
  ZC_NODISCARD const AbiSlotProvenance& abiProvenance() const noexcept { return provenanceValue; }

private:
  uint32_t ordinalValue;
  ValueType carrierValue;
  PointerAttributes pointerAttributesValue;
  identity::SemanticTypeId storageTypeValue{};
  AbiSlotProvenance provenanceValue;
  bool hasStorageType = false;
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
///
/// A function lowered from a monomorphized instance additionally carries that
/// instance's canonical identity and its encoded identity frame. Source
/// functions and synthesized `zom.task.entry.*` / `zom.module_init` functions
/// carry neither. The frame is the canonical expansion `IrFailureFactory`
/// requires to admit an instance-owned LIR verification failure fact.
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
           zc::Vector<BasicBlock>&& blocks,
           PointerAttributes returnAttributes = PointerAttributes{},
           zc::Vector<FrameSentinelStorage>&& frameSentinels = {},
           AbiSlotProvenance&& returnProvenance = {}) noexcept
      : ownerValue(owner),
        symbolNameValue(zc::mv(symbolName)),
        returnCarrierValue(returnCarrier),
        returnAttributesValue(returnAttributes),
        parametersValue(zc::mv(parameters)),
        localsValue(zc::mv(locals)),
        blocksValue(zc::mv(blocks)),
        frameSentinelsValue(zc::mv(frameSentinels)),
        returnProvenanceValue(zc::mv(returnProvenance)) {}
  ZC_DISALLOW_COPY(Function);
  Function(Function&&) = default;
  Function& operator=(Function&&) = default;

  ZC_NODISCARD identity::DefId owner() const noexcept { return ownerValue; }
  ZC_NODISCARD zc::StringPtr symbolName() const noexcept { return symbolNameValue; }
  ZC_NODISCARD const ValueType& returnCarrier() const noexcept { return returnCarrierValue; }
  /// \brief The return-value pointer attributes, empty unless the result is a
  /// safe reference.
  ZC_NODISCARD const PointerAttributes& returnPointerAttributes() const noexcept {
    return returnAttributesValue;
  }
  /// \brief The verified frame sentinel storage records of this function.
  ZC_NODISCARD zc::ArrayPtr<const FrameSentinelStorage> frameSentinels() const noexcept {
    return frameSentinelsValue.asPtr();
  }
  /// \brief The typed ABI provenance recorded for this function's return.
  ZC_NODISCARD const AbiSlotProvenance& returnProvenance() const noexcept {
    return returnProvenanceValue;
  }
  /// \brief Whether this function is emitted as an external or internal symbol.
  ZC_NODISCARD FunctionLinkage linkage() const noexcept { return linkageValue; }
  /// \brief Whether this function carries default or hidden symbol visibility.
  ZC_NODISCARD FunctionVisibility visibility() const noexcept { return visibilityValue; }
  /// \brief The monomorphized instance this function was lowered from, if any.
  ZC_NODISCARD zc::Maybe<ir::InstanceId> instance() const noexcept {
    ZC_IF_SOME(value, instanceValue) { return value; }
    return zc::none;
  }
  /// \brief The canonical instance identity frame, empty for a source function.
  ///
  /// The bytes are the same length-framed expansion `InstanceBody` publishes
  /// and `deriveMonoInstanceSymbol` consumes, so they can be re-admitted as the
  /// canonical identity of an instance-owned failure fact.
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> instanceIdentityFrame() const noexcept {
    return instanceFrameValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const Local> parameters() const noexcept {
    return parametersValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const Local> locals() const noexcept { return localsValue.asPtr(); }
  ZC_NODISCARD zc::ArrayPtr<const BasicBlock> blocks() const noexcept {
    return blocksValue.asPtr();
  }

  /// \brief Consumes this function and returns one with the linkage replaced.
  /// All other fields, including the instance identity, move unchanged.
  ZC_NODISCARD Function withLinkage(FunctionLinkage linkage) && noexcept {
    return Function(ownerValue, zc::mv(symbolNameValue), zc::mv(returnCarrierValue),
                    returnAttributesValue, zc::mv(parametersValue), zc::mv(localsValue),
                    zc::mv(blocksValue), linkage, visibilityValue, zc::mv(instanceValue),
                    zc::mv(instanceFrameValue), zc::mv(frameSentinelsValue),
                    zc::mv(returnProvenanceValue));
  }
  /// \brief Consumes this function and returns one with hidden or default visibility.
  ZC_NODISCARD Function withVisibility(FunctionVisibility visibility) && noexcept {
    return Function(ownerValue, zc::mv(symbolNameValue), zc::mv(returnCarrierValue),
                    returnAttributesValue, zc::mv(parametersValue), zc::mv(localsValue),
                    zc::mv(blocksValue), linkageValue, visibility, zc::mv(instanceValue),
                    zc::mv(instanceFrameValue), zc::mv(frameSentinelsValue),
                    zc::mv(returnProvenanceValue));
  }
  /// \brief Consumes this function and returns one with a new symbol and linkage.
  ZC_NODISCARD Function withSymbolAndLinkage(zc::String&& symbol,
                                             FunctionLinkage linkage) && noexcept {
    return Function(ownerValue, zc::mv(symbol), zc::mv(returnCarrierValue), returnAttributesValue,
                    zc::mv(parametersValue), zc::mv(localsValue), zc::mv(blocksValue), linkage,
                    FunctionVisibility::Default, zc::mv(instanceValue), zc::mv(instanceFrameValue),
                    zc::mv(frameSentinelsValue), zc::mv(returnProvenanceValue));
  }

  /// \brief Consumes this function and returns one carrying an instance identity.
  /// The linkage and every other field move unchanged.
  ZC_NODISCARD Function withInstance(ir::InstanceId instance,
                                     zc::Array<uint8_t>&& identityFrame) && noexcept {
    return Function(ownerValue, zc::mv(symbolNameValue), zc::mv(returnCarrierValue),
                    returnAttributesValue, zc::mv(parametersValue), zc::mv(localsValue),
                    zc::mv(blocksValue), linkageValue, visibilityValue,
                    zc::Maybe<ir::InstanceId>(instance), zc::mv(identityFrame),
                    zc::mv(frameSentinelsValue), zc::mv(returnProvenanceValue));
  }

private:
  Function(identity::DefId owner, zc::String&& symbolName, ValueType returnCarrier,
           PointerAttributes returnAttributes, zc::Vector<Local>&& parameters,
           zc::Vector<Local>&& locals, zc::Vector<BasicBlock>&& blocks, FunctionLinkage linkage,
           FunctionVisibility visibility, zc::Maybe<ir::InstanceId> instance,
           zc::Array<uint8_t>&& identityFrame, zc::Vector<FrameSentinelStorage>&& frameSentinels,
           AbiSlotProvenance&& returnProvenance) noexcept
      : ownerValue(owner),
        symbolNameValue(zc::mv(symbolName)),
        returnCarrierValue(returnCarrier),
        returnAttributesValue(returnAttributes),
        parametersValue(zc::mv(parameters)),
        localsValue(zc::mv(locals)),
        blocksValue(zc::mv(blocks)),
        linkageValue(linkage),
        visibilityValue(visibility),
        instanceValue(zc::mv(instance)),
        instanceFrameValue(zc::mv(identityFrame)),
        frameSentinelsValue(zc::mv(frameSentinels)),
        returnProvenanceValue(zc::mv(returnProvenance)) {}

  identity::DefId ownerValue;
  zc::String symbolNameValue;
  ValueType returnCarrierValue;
  PointerAttributes returnAttributesValue;
  zc::Vector<Local> parametersValue;
  zc::Vector<Local> localsValue;
  zc::Vector<BasicBlock> blocksValue;
  FunctionLinkage linkageValue = FunctionLinkage::External;
  FunctionVisibility visibilityValue = FunctionVisibility::Default;
  zc::Maybe<ir::InstanceId> instanceValue = zc::none;
  zc::Array<uint8_t> instanceFrameValue;
  zc::Vector<FrameSentinelStorage> frameSentinelsValue;
  AbiSlotProvenance returnProvenanceValue;
};

/// \brief An immutable vtable for a concrete type and closed interface instance.
///
/// The method slot array contains zero-based function indices (or the single
/// `kNullVtableFunctionIndex` null encoding), the ancestor slot array contains
/// one-based ancestor vtable ordinals in strict ancestor order, and the final
/// drop-glue slot names a callable internal-linkage drop thunk for the concrete
/// type. The table's own ordinal names its one-based module position.
class Vtable final {
public:
  Vtable(uint32_t ordinal, InterfaceInstanceId interfaceInstance, identity::ImplId impl,
         zc::Vector<uint32_t>&& functionIndices, zc::Vector<uint32_t>&& superVtableOrdinals,
         uint64_t concreteSizeBytes, uint64_t concreteAlignment, MarkerBitmapProof&& markerProof,
         uint32_t dropThunkFunction) noexcept;

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD const InterfaceInstanceId& interfaceInstance() const noexcept {
    return interfaceInstanceValue;
  }
  ZC_NODISCARD identity::DefId interface() const noexcept {
    return interfaceInstanceValue.interfaceDefId();
  }
  ZC_NODISCARD identity::ImplId impl() const noexcept { return implValue; }
  ZC_NODISCARD zc::ArrayPtr<const uint32_t> functionIndices() const noexcept {
    return functionIndicesValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const uint32_t> superVtableOrdinals() const noexcept {
    return superVtableOrdinalsValue.asPtr();
  }
  ZC_NODISCARD uint64_t concreteSizeBytes() const noexcept { return concreteSizeBytesValue; }
  ZC_NODISCARD uint64_t concreteAlignment() const noexcept { return concreteAlignmentValue; }
  ZC_NODISCARD const MarkerBitmapProof& markerBitmapProof() const noexcept {
    return markerBitmapProofValue;
  }
  ZC_NODISCARD uint32_t methodSlotCount() const noexcept {
    return static_cast<uint32_t>(functionIndicesValue.size());
  }
  ZC_NODISCARD uint32_t ancestorSlotCount() const noexcept {
    return static_cast<uint32_t>(superVtableOrdinalsValue.size());
  }
  ZC_NODISCARD uint32_t dropThunkFunction() const noexcept { return dropThunkFunctionValue; }
  /// \brief Consumes this vtable and returns one naming the final drop thunk
  /// module function index.
  ZC_NODISCARD Vtable withDropThunkFunction(uint32_t thunk) && noexcept;

private:
  uint32_t ordinalValue;
  InterfaceInstanceId interfaceInstanceValue;
  identity::ImplId implValue;
  zc::Vector<uint32_t> functionIndicesValue;
  zc::Vector<uint32_t> superVtableOrdinalsValue;
  uint64_t concreteSizeBytesValue = 0;
  uint64_t concreteAlignmentValue = 0;
  MarkerBitmapProof markerBitmapProofValue;
  uint32_t dropThunkFunctionValue = kNullVtableFunctionIndex;
};

/// \brief One immutable LIR global data entry: a module-local ordinal, the
/// constant operand it holds, and its linkage, visibility, and optional source
/// provenance. Source module bindings carry their declaring `DefId` identity
/// and deterministic `zom.global.<digest>` symbol; compiler-generated helper
/// data has no `DefId` provenance. The LLVM translator emits each global as a
/// constant or writable global according to its verified storage class. The
/// ordinal is one-based and matches the module's global vector position.
class GlobalData final {
public:
  GlobalData(uint32_t ordinal, Operand value, zc::String&& symbol,
             GlobalStorageClass storageClass = GlobalStorageClass::ReadOnly, uint32_t sizeBytes = 1,
             uint32_t alignmentBytes = 1, identity::SemanticTypeId sourceType = {},
             GlobalLinkage linkage = GlobalLinkage::Internal,
             GlobalVisibility visibility = GlobalVisibility::Module,
             identity::DefId definition = {}, bool zeroSizedSentinel = false) noexcept
      : ordinalValue(ordinal),
        valueValue(zc::mv(value)),
        symbolValue(zc::mv(symbol)),
        storageClassValue(storageClass),
        sizeBytesValue(sizeBytes),
        alignmentBytesValue(alignmentBytes),
        sourceTypeValue(sourceType),
        hasSourceType(sourceType.isValid()),
        linkageValue(linkage),
        visibilityValue(visibility),
        definitionValue(definition),
        zeroSizedSentinelValue(zeroSizedSentinel) {}
  ZC_DISALLOW_COPY(GlobalData);
  GlobalData(GlobalData&&) noexcept = default;
  GlobalData& operator=(GlobalData&&) noexcept = default;
  ~GlobalData() noexcept = default;

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD const Operand& value() const noexcept { return valueValue; }
  ZC_NODISCARD zc::StringPtr symbol() const noexcept { return symbolValue; }
  ZC_NODISCARD GlobalStorageClass storageClass() const noexcept { return storageClassValue; }
  ZC_NODISCARD uint32_t sizeBytes() const noexcept { return sizeBytesValue; }
  ZC_NODISCARD uint32_t alignmentBytes() const noexcept { return alignmentBytesValue; }
  ZC_NODISCARD GlobalLinkage linkage() const noexcept { return linkageValue; }
  ZC_NODISCARD GlobalVisibility visibility() const noexcept { return visibilityValue; }
  ZC_NODISCARD identity::DefId definition() const noexcept { return definitionValue; }
  ZC_NODISCARD bool isSourceBinding() const noexcept { return definitionValue.isValid(); }
  ZC_NODISCARD bool isZeroSizedSentinel() const noexcept { return zeroSizedSentinelValue; }
  ZC_NODISCARD zc::Maybe<identity::SemanticTypeId> sourceType() const noexcept {
    if (!hasSourceType) return zc::none;
    return sourceTypeValue;
  }

private:
  uint32_t ordinalValue;
  Operand valueValue;
  zc::String symbolValue;
  GlobalStorageClass storageClassValue = GlobalStorageClass::ReadOnly;
  uint32_t sizeBytesValue = 1;
  uint32_t alignmentBytesValue = 1;
  identity::SemanticTypeId sourceTypeValue{};
  bool hasSourceType = false;
  GlobalLinkage linkageValue = GlobalLinkage::Internal;
  GlobalVisibility visibilityValue = GlobalVisibility::Module;
  identity::DefId definitionValue{};
  bool zeroSizedSentinelValue = false;
};

/// \brief One immutable external read-only module global declaration.
///
/// Unlike `GlobalData`, an external global defines no storage in this module.
/// It names a storage-backed immutable module binding owned by another module
/// and identified by the same domain-separated `zom.global.<digest>` symbol.
/// The declaration carries only the verified carrier geometry, shared semantic
/// type, and declaring `DefId` provenance; it is never zero-sized and never
/// writable. The ordinal is one-based and matches the module's external global
/// vector position.
class ExternalGlobal final {
public:
  ExternalGlobal(uint32_t ordinal, zc::String&& symbol, ValueType carrier, uint32_t sizeBytes,
                 uint32_t alignmentBytes, identity::SemanticTypeId sourceType,
                 identity::DefId definition) noexcept
      : ordinalValue(ordinal),
        symbolValue(zc::mv(symbol)),
        carrierValue(carrier),
        sizeBytesValue(sizeBytes),
        alignmentBytesValue(alignmentBytes),
        sourceTypeValue(sourceType),
        definitionValue(definition) {}
  ZC_DISALLOW_COPY(ExternalGlobal);
  ExternalGlobal(ExternalGlobal&&) noexcept = default;
  ExternalGlobal& operator=(ExternalGlobal&&) noexcept = default;
  ~ExternalGlobal() noexcept = default;

  ZC_NODISCARD uint32_t ordinal() const noexcept { return ordinalValue; }
  ZC_NODISCARD zc::StringPtr symbol() const noexcept { return symbolValue; }
  ZC_NODISCARD ValueType carrier() const noexcept { return carrierValue; }
  ZC_NODISCARD uint32_t sizeBytes() const noexcept { return sizeBytesValue; }
  ZC_NODISCARD uint32_t alignmentBytes() const noexcept { return alignmentBytesValue; }
  ZC_NODISCARD identity::SemanticTypeId sourceType() const noexcept { return sourceTypeValue; }
  ZC_NODISCARD identity::DefId definition() const noexcept { return definitionValue; }

private:
  uint32_t ordinalValue;
  zc::String symbolValue;
  ValueType carrierValue;
  uint32_t sizeBytesValue = 0;
  uint32_t alignmentBytesValue = 0;
  identity::SemanticTypeId sourceTypeValue{};
  identity::DefId definitionValue{};
};

enum class ExternalSymbolKind : uint8_t { Runtime, C, ModuleInitializer };

/// \brief A C ABI declaration, indexed by its one-based module ordinal.
///
/// A variadic C declaration carries at least one fixed parameter; runtime
/// declarations are always fixed-arity.
class ExternalSymbol final {
public:
  ExternalSymbol(ExternalSymbolKind kind, zc::String&& symbol, ValueType result,
                 zc::Vector<ValueType>&& parameters,
                 NarrowInteger resultInteger = NarrowInteger::None,
                 zc::Vector<NarrowInteger>&& parameterIntegers = {}, bool variadic = false) noexcept
      : kindValue(kind),
        symbolValue(zc::mv(symbol)),
        resultValue(result),
        parameterValues(parameters.releaseAsArray()),
        resultInteger(resultInteger),
        parameterIntegers(parameterIntegers.releaseAsArray()),
        variadicValue(variadic) {}

  ZC_NODISCARD NarrowInteger returnInteger() const noexcept { return resultInteger; }
  ZC_NODISCARD zc::ArrayPtr<const NarrowInteger> argumentIntegers() const noexcept {
    return parameterIntegers.asPtr();
  }
  ZC_NODISCARD NarrowInteger argumentInteger(size_t index) const noexcept {
    return parameterIntegers.size() == 0 ? NarrowInteger::None : parameterIntegers[index];
  }
  ZC_NODISCARD ExternalSymbolKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD zc::StringPtr symbol() const noexcept { return symbolValue; }
  ZC_NODISCARD ValueType returnCarrier() const noexcept { return resultValue; }
  ZC_NODISCARD zc::ArrayPtr<const ValueType> parameterCarriers() const noexcept {
    return parameterValues.asPtr();
  }
  ZC_NODISCARD bool isVariadic() const noexcept { return variadicValue; }

private:
  ExternalSymbolKind kindValue;
  zc::String symbolValue;
  ValueType resultValue;
  zc::Array<ValueType> parameterValues;
  NarrowInteger resultInteger;
  zc::Array<NarrowInteger> parameterIntegers;
  bool variadicValue = false;
};

/// \brief Ordered module-initialization metadata published with one LIR module.
///
/// A module that owns dynamic actions defines exactly one hidden external
/// `zom.module.init.<sha256>` function. The root coordinator, when emitted,
/// calls every symbol in `coordinatorOrder` exactly once in that order before
/// transferring to the process entry or returning zero.
struct ModuleInitializationInfo final {
  bool definesModuleInit = false;
  zc::String moduleInitSymbol;
  bool emitsCoordinator = false;
  zc::Vector<zc::String> coordinatorOrder;
  bool blockedInvalidEntry = false;
  zc::String invalidEntryName;
};

/// \brief Immutable functions, external declarations, vtables, constants, and aggregate types.
class Module final {
public:
  Module() = default;
  explicit Module(zc::Vector<Function>&& functions) noexcept : functionsValue(zc::mv(functions)) {}
  Module(zc::Vector<Function>&& functions, zc::Vector<Vtable>&& vtables) noexcept
      : functionsValue(zc::mv(functions)), vtablesValue(zc::mv(vtables)) {}
  Module(zc::Vector<Function>&& functions, zc::Vector<Vtable>&& vtables,
         zc::Vector<GlobalData>&& globals) noexcept
      : functionsValue(zc::mv(functions)),
        vtablesValue(zc::mv(vtables)),
        globalsValue(zc::mv(globals)) {}
  Module(AggregateTypeTable&& aggregateTypes, zc::Vector<Function>&& functions,
         zc::Vector<Vtable>&& vtables = {}, zc::Vector<GlobalData>&& globals = {},
         zc::Vector<ExternalSymbol>&& externalSymbols = {},
         zc::Vector<InterfaceVtableLayout>&& interfaceLayouts = {},
         zc::Vector<DropRecipeBinding>&& dropRecipeBindings = {},
         ModuleAbiMetadata&& abiMetadata = {}, zc::Vector<ExternalGlobal>&& externalGlobals = {},
         ModuleInitializationInfo&& moduleInitialization = {}) noexcept
      : functionsValue(zc::mv(functions)),
        vtablesValue(zc::mv(vtables)),
        globalsValue(zc::mv(globals)),
        aggregateTypesValue(zc::mv(aggregateTypes)),
        externalSymbolsValue(zc::mv(externalSymbols)),
        externalGlobalsValue(zc::mv(externalGlobals)),
        interfaceLayoutsValue(zc::mv(interfaceLayouts)),
        dropRecipeBindingsValue(zc::mv(dropRecipeBindings)),
        abiMetadataValue(zc::mv(abiMetadata)),
        moduleInitializationValue(zc::mv(moduleInitialization)) {}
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
  ZC_NODISCARD zc::ArrayPtr<const ExternalGlobal> externalGlobals() const noexcept {
    return externalGlobalsValue.asPtr();
  }

  ZC_NODISCARD zc::ArrayPtr<const ExternalSymbol> externalSymbols() const noexcept {
    return externalSymbolsValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const InterfaceVtableLayout> interfaceVtableLayouts() const noexcept {
    return interfaceLayoutsValue.asPtr();
  }
  ZC_NODISCARD zc::ArrayPtr<const DropRecipeBinding> dropRecipeBindings() const noexcept {
    return dropRecipeBindingsValue.asPtr();
  }
  ZC_NODISCARD const ModuleAbiMetadata& abiMetadata() const noexcept { return abiMetadataValue; }

  ZC_NODISCARD const AggregateTypeTable& aggregateTypes() const noexcept {
    return aggregateTypesValue;
  }
  ZC_NODISCARD const ModuleInitializationInfo& moduleInitialization() const noexcept {
    return moduleInitializationValue;
  }

private:
  zc::Vector<Function> functionsValue;
  zc::Vector<Vtable> vtablesValue;
  zc::Vector<GlobalData> globalsValue;
  AggregateTypeTable aggregateTypesValue;
  zc::Vector<ExternalSymbol> externalSymbolsValue;
  zc::Vector<ExternalGlobal> externalGlobalsValue;
  zc::Vector<InterfaceVtableLayout> interfaceLayoutsValue;
  zc::Vector<DropRecipeBinding> dropRecipeBindingsValue;
  ModuleAbiMetadata abiMetadataValue;
  ModuleInitializationInfo moduleInitializationValue;
};

}  // namespace zomlang::compiler::lir
