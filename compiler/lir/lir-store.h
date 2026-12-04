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

#include "zc/core/common.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::lir {

// RFC 0021 "SSA Carrier Types". Closed enum tags begin at 0x01 in declaration
// order, matching the canonical encoding rule.

/// \brief Closed SSA carrier kind (RFC 0021 `ValueType`).
enum class ValueTypeKind : uint8_t {
  Integer = 0x01,
  Float = 0x02,
  Pointer = 0x03,
  Unit = 0x04,
  Aggregate = 0x05,
};

/// \brief Upper bound on the field count of an aggregate SSA carrier.
///
/// An aggregate carrier packs its fields into a literal struct. This first
/// slice caps the field count so the carrier cannot describe an unbounded
/// struct; a wider bound is a later step.
inline constexpr uint32_t kMaxAggregateFields = 64;

/// \brief Closed integer carrier width in bits (RFC 0021 `IntegerBitWidth`).
enum class IntegerBitWidth : uint8_t {
  Bit1 = 1,
  Bit8 = 8,
  Bit16 = 16,
  Bit32 = 32,
  Bit64 = 64,
};

/// \brief Closed floating-point carrier format (RFC 0021 `FloatFormat`).
enum class FloatFormat : uint8_t {
  Binary32 = 0x01,
  Binary64 = 0x02,
};

/// \brief One immutable aggregate field descriptor: a field name and its
/// carrier type. Defined after `ValueType` because the field carries a
/// `ValueType` directly.
struct AggregateField;

/// \brief One immutable SSA carrier type record.
///
/// `Integer` has no signedness and `Pointer` is opaque, carrying only an
/// address space, exactly as RFC 0021 requires. `Aggregate` carries an
/// ordered sequence of named fields, each with its own carrier type.
/// Construction fails closed on an out-of-domain width or format, an empty
/// aggregate, or an aggregate above the field cap.
///
/// The aggregate field vector makes this type move-only by default; an
/// explicit deep-copy constructor and copy assignment keep the scalar
/// carrier copy semantics that the LIR module, constants, and translator
/// rely on. The destructor and move operations are defined out-of-line so
/// the incomplete `AggregateField` type is complete when the vector's
/// owning operations are instantiated.
class ValueType final {
public:
  ValueType() noexcept;
  ~ValueType();

  ValueType(const ValueType& other);
  ValueType& operator=(const ValueType& other);
  ValueType(ValueType&& other) noexcept;
  ValueType& operator=(ValueType&& other) noexcept;

  /// \brief Builds an integer carrier of the given closed bit width.
  ZC_NODISCARD static zc::Maybe<ValueType> integer(IntegerBitWidth width) noexcept;
  /// \brief Builds a floating-point carrier of the given closed format.
  ZC_NODISCARD static zc::Maybe<ValueType> floating(FloatFormat format) noexcept;
  /// \brief Builds an opaque pointer carrier in the given address space.
  ZC_NODISCARD static ValueType pointer(uint32_t addressSpace) noexcept;
  /// \brief Builds the zero-sized unit carrier of a void/unit-returning
  /// function or a discarded call result.
  ZC_NODISCARD static ValueType unit() noexcept;
  /// \brief Builds an aggregate carrier from ordered named fields.
  /// \param fields Ordered field descriptors; each names a field and its
  ///        carrier type. Must be non-empty and within `kMaxAggregateFields`.
  /// \return The carrier, or none for an empty or over-cap field vector.
  ZC_NODISCARD static zc::Maybe<ValueType> aggregate(zc::Vector<AggregateField>&& fields) noexcept;

  ZC_NODISCARD ValueTypeKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD IntegerBitWidth integerWidth() const noexcept { return integerValue; }
  ZC_NODISCARD FloatFormat floatFormat() const noexcept { return floatValue; }
  ZC_NODISCARD uint32_t pointerAddressSpace() const noexcept { return addressSpaceValue; }
  /// \brief The ordered fields of an aggregate carrier. Empty for every
  /// scalar kind.
  ZC_NODISCARD zc::ArrayPtr<const AggregateField> aggregateFields() const noexcept {
    return aggregateFieldsValue.asPtr();
  }

  bool operator==(const ValueType& other) const noexcept;
  bool operator!=(const ValueType& other) const noexcept { return !(*this == other); }

private:
  ValueTypeKind kindValue = ValueTypeKind::Integer;
  IntegerBitWidth integerValue = IntegerBitWidth::Bit1;
  FloatFormat floatValue = FloatFormat::Binary32;
  uint32_t addressSpaceValue = 0;
  zc::Vector<AggregateField> aggregateFieldsValue;
};

/// \brief One immutable aggregate field descriptor: a field name and its
/// carrier type.
///
/// Fields are ordered; the name is metadata for debugging and field lookup.
/// The carrier is the SSA type of the field's value. The copy constructor is
/// deleted because `zc::String` is move-only; construct a new field with
/// `zc::str(name)` to deep-copy.
struct AggregateField final {
  zc::String name;
  ValueType type;

  AggregateField(zc::String&& fieldName, ValueType fieldType) noexcept
      : name(zc::mv(fieldName)), type(zc::mv(fieldType)) {}

  bool operator==(const AggregateField& other) const noexcept {
    return name == other.name && type == other.type;
  }
  bool operator!=(const AggregateField& other) const noexcept { return !(*this == other); }
};

}  // namespace zomlang::compiler::lir
