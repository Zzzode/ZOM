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
#include "zc/core/map.h"
#include "zc/core/memory.h"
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

class AggregateTypeTable;

/// \brief One immutable SSA carrier type record.
///
/// Integer carriers are sign-agnostic and pointer carriers are opaque. An
/// aggregate carrier identifies its owning table and its ordinal in that table.
class ValueType final {
public:
  constexpr ValueType() noexcept = default;

  /// \brief Builds an integer carrier of the given closed bit width.
  ZC_NODISCARD static zc::Maybe<ValueType> integer(IntegerBitWidth width) noexcept;
  /// \brief Builds a floating-point carrier of the given closed format.
  ZC_NODISCARD static zc::Maybe<ValueType> floating(FloatFormat format) noexcept;
  /// \brief Builds an opaque pointer carrier in the given address space.
  ZC_NODISCARD static ValueType pointer(uint32_t addressSpace) noexcept;
  /// \brief Builds a zero-sized carrier for a unit return or discarded call.
  ZC_NODISCARD static ValueType unit() noexcept;

  ZC_NODISCARD constexpr ValueTypeKind kind() const noexcept { return kindValue; }
  ZC_NODISCARD constexpr IntegerBitWidth integerWidth() const noexcept {
    return static_cast<IntegerBitWidth>(payload);
  }
  ZC_NODISCARD constexpr FloatFormat floatFormat() const noexcept {
    return static_cast<FloatFormat>(payload);
  }
  ZC_NODISCARD constexpr uint32_t pointerAddressSpace() const noexcept { return payload; }

  constexpr bool operator==(const ValueType& other) const noexcept = default;
  ZC_NODISCARD uint32_t hashCode() const noexcept {
    return zc::hashCode(static_cast<uint8_t>(kindValue), payload);
  }

private:
  friend class AggregateTypeTable;

  struct TableIdentity final {};

  constexpr ValueType(ValueTypeKind kind, uint32_t payload, uintptr_t owner = 0) noexcept
      : kindValue(kind), payload(payload), owner(owner) {}

  ValueTypeKind kindValue = ValueTypeKind::Integer;
  uint32_t payload = static_cast<uint32_t>(IntegerBitWidth::Bit1);
  uintptr_t owner = 0;
};

static_assert(sizeof(ValueType) <= 16);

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
  ZC_NODISCARD uint32_t hashCode() const noexcept {
    return zc::hashCode(zc::StringPtr(name), type);
  }
};

/// \brief Owns the canonical ordered field layouts issued to one LIR module.
class AggregateTypeTable final {
public:
  AggregateTypeTable() = default;
  AggregateTypeTable(AggregateTypeTable&&) = default;
  AggregateTypeTable& operator=(AggregateTypeTable&&) = default;
  ZC_DISALLOW_COPY(AggregateTypeTable);

  /// \brief Interns a nonempty layout with at most `kMaxAggregateFields` fields.
  /// Any nested aggregate carrier must already name a layout in this table.
  ZC_NODISCARD zc::Maybe<ValueType> intern(zc::Vector<AggregateField>&& fields);

  /// \brief Resolves an aggregate carrier within its owning module.
  /// \return An empty slice if the type is scalar or the ordinal is missing.
  ZC_NODISCARD zc::ArrayPtr<const AggregateField> fields(ValueType type) const noexcept;

  ZC_NODISCARD bool contains(ValueType type) const noexcept;

private:
  friend class Module;

  // Import in ordinal order, so children are remapped before parents.
  zc::Vector<ValueType> import(AggregateTypeTable&& other);
  ValueType remap(ValueType type, zc::ArrayPtr<const ValueType> mapping) const noexcept;

  // The slices borrowed by the hash map point into independently owned arrays.
  // Relocating the vector therefore preserves their addresses.
  zc::Own<ValueType::TableIdentity> identity;
  zc::Vector<zc::Array<AggregateField>> layouts;
  zc::HashMap<zc::ArrayPtr<const AggregateField>, ValueType> typesByLayout;
};

}  // namespace zomlang::compiler::lir
