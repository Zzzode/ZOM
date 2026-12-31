// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>
#include <cstring>

#include "compiler/checker/facts/constant-evaluation-internal.h"

namespace zomlang::compiler::checker::constant_evaluation::detail {

bool isIntegerKind(PrimitiveKind kind) noexcept {
  return kind == PrimitiveKind::I8 || kind == PrimitiveKind::I16 || kind == PrimitiveKind::I32 ||
         kind == PrimitiveKind::I64 || kind == PrimitiveKind::U8 || kind == PrimitiveKind::U16 ||
         kind == PrimitiveKind::U32 || kind == PrimitiveKind::U64 || kind == PrimitiveKind::Isize ||
         kind == PrimitiveKind::Usize;
}

bool isSignedKind(PrimitiveKind kind) noexcept {
  return kind == PrimitiveKind::I8 || kind == PrimitiveKind::I16 || kind == PrimitiveKind::I32 ||
         kind == PrimitiveKind::I64 || kind == PrimitiveKind::Isize;
}

bool isFloatKind(PrimitiveKind kind) noexcept {
  return kind == PrimitiveKind::F32 || kind == PrimitiveKind::F64;
}

unsigned integerWidth(PrimitiveKind kind) noexcept {
  switch (kind) {
    case PrimitiveKind::I8:
    case PrimitiveKind::U8:
      return 8;
    case PrimitiveKind::I16:
    case PrimitiveKind::U16:
      return 16;
    case PrimitiveKind::I32:
    case PrimitiveKind::U32:
      return 32;
    case PrimitiveKind::I64:
    case PrimitiveKind::U64:
    case PrimitiveKind::Isize:
    case PrimitiveKind::Usize:
      return 64;
    default:
      return 0;
  }
}

IntValue normalized(IntValue value) noexcept {
  if (value.magnitude == 0) value.negative = false;
  return value;
}

zc::Maybe<IntValue> decodeInteger(const CanonicalConstValue& value) {
  ZC_IF_SOME(integer, value.integerValue()) {
    if (integer.magnitude.size() > sizeof(uint64_t)) return zc::none;
    uint64_t magnitude = 0;
    for (const uint8_t byte : integer.magnitude.asPtr()) { magnitude = (magnitude << 8) | byte; }
    return IntValue{integer.sign == IntegerSign::Negative, magnitude};
  }
  return zc::none;
}

bool fitsInteger(IntValue value, PrimitiveKind kind) noexcept {
  value = normalized(value);
  const unsigned width = integerWidth(kind);
  if (width == 0) return false;
  if (!isSignedKind(kind)) {
    if (value.negative) return false;
    const uint64_t maximum = width == 64 ? UINT64_MAX : ((uint64_t{1} << width) - 1);
    return value.magnitude <= maximum;
  }
  const uint64_t negativeLimit = uint64_t{1} << (width - 1);
  const uint64_t positiveLimit = negativeLimit - 1;
  return value.negative ? value.magnitude <= negativeLimit : value.magnitude <= positiveLimit;
}

CanonicalConstValue encodeInteger(IntValue value) {
  value = normalized(value);
  auto integer = CanonicalInteger::fromScalar(
      value.negative ? IntegerSign::Negative : IntegerSign::NonNegative, value.magnitude);
  return CanonicalConstValue::integer(zc::mv(integer));
}

uint64_t widthMask(unsigned width) noexcept {
  return width == 64 ? UINT64_MAX : ((uint64_t{1} << width) - 1);
}

uint64_t toBits(IntValue value, unsigned width) noexcept {
  const uint64_t mask = widthMask(width);
  if (!value.negative) return value.magnitude & mask;
  return ((~value.magnitude) + 1) & mask;
}

IntValue fromBits(uint64_t bits, unsigned width, bool signedKind) noexcept {
  bits &= widthMask(width);
  if (signedKind && width != 0) {
    const uint64_t signBit = uint64_t{1} << (width - 1);
    if ((bits & signBit) != 0) {
      return normalized(IntValue{true, ((~bits) + 1) & widthMask(width)});
    }
  }
  return normalized(IntValue{false, bits});
}

bool addMagnitude(uint64_t left, uint64_t right, uint64_t& result) noexcept {
  if (left > UINT64_MAX - right) return false;
  result = left + right;
  return true;
}

bool mulMagnitude(uint64_t left, uint64_t right, uint64_t& result) noexcept {
  if (left != 0 && right > UINT64_MAX / left) return false;
  result = left * right;
  return true;
}

bool addIntegers(IntValue left, IntValue right, IntValue& result) noexcept {
  left = normalized(left);
  right = normalized(right);
  if (left.negative == right.negative) {
    uint64_t magnitude = 0;
    if (!addMagnitude(left.magnitude, right.magnitude, magnitude)) return false;
    result = normalized(IntValue{left.negative, magnitude});
    return true;
  }
  if (left.magnitude >= right.magnitude) {
    result = normalized(IntValue{left.negative, left.magnitude - right.magnitude});
  } else {
    result = normalized(IntValue{right.negative, right.magnitude - left.magnitude});
  }
  return true;
}

bool multiplyIntegers(IntValue left, IntValue right, IntValue& result) noexcept {
  left = normalized(left);
  right = normalized(right);
  uint64_t magnitude = 0;
  if (!mulMagnitude(left.magnitude, right.magnitude, magnitude)) return false;
  result = normalized(IntValue{left.negative != right.negative, magnitude});
  return true;
}

bool compareIntegers(IntValue left, IntValue right) noexcept {
  left = normalized(left);
  right = normalized(right);
  if (left.negative != right.negative) return left.negative;
  if (left.magnitude == right.magnitude) return false;
  return left.negative ? left.magnitude > right.magnitude : left.magnitude < right.magnitude;
}

bool equalIntegers(IntValue left, IntValue right) noexcept {
  left = normalized(left);
  right = normalized(right);
  return left.negative == right.negative && left.magnitude == right.magnitude;
}

bool isFiniteFloat(bool is32, uint64_t bits) noexcept {
  if (is32) {
    const uint32_t value = static_cast<uint32_t>(bits);
    return (value & 0x7f800000U) != 0x7f800000U;
  }
  return (bits & 0x7ff0000000000000ULL) != 0x7ff0000000000000ULL;
}

double floatToDouble(bool is32, uint64_t bits) noexcept {
  if (is32) {
    const uint32_t raw = static_cast<uint32_t>(bits);
    float value = 0.0f;
    memcpy(&value, &raw, sizeof(value));
    return static_cast<double>(value);
  }
  double value = 0.0;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

zc::Maybe<FloatValue> doubleToFloat(bool is32, double value) {
  if (is32) {
    const float narrowed = static_cast<float>(value);
    uint32_t raw = 0;
    memcpy(&raw, &narrowed, sizeof(raw));
    FloatValue result{true, raw};
    if (!isFiniteFloat(true, raw)) return zc::none;
    return result;
  }
  uint64_t raw = 0;
  memcpy(&raw, &value, sizeof(raw));
  FloatValue result{false, raw};
  if (!isFiniteFloat(false, raw)) return zc::none;
  return result;
}

}  // namespace zomlang::compiler::checker::constant_evaluation::detail
