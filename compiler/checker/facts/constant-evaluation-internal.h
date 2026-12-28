// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/checker/facts/constant-evaluation.h"
#include "zc/core/array.h"
#include "zc/core/common.h"

namespace zomlang::compiler::checker::constant_evaluation::detail {

using signature::CanonicalConstValue;
using signature::CanonicalInteger;
using signature::IntegerSign;
using PrimitiveKind = type::semantic::PrimitiveKind;

struct IntValue final {
  bool negative = false;
  uint64_t magnitude = 0;
};

struct FloatValue final {
  bool is32 = false;
  uint64_t bits = 0;
};

bool isIntegerKind(PrimitiveKind kind) noexcept;
bool isSignedKind(PrimitiveKind kind) noexcept;
bool isFloatKind(PrimitiveKind kind) noexcept;
unsigned integerWidth(PrimitiveKind kind) noexcept;
IntValue normalized(IntValue value) noexcept;
zc::Maybe<IntValue> decodeInteger(const CanonicalConstValue& value);
bool fitsInteger(IntValue value, PrimitiveKind kind) noexcept;
CanonicalConstValue encodeInteger(IntValue value);
uint64_t widthMask(unsigned width) noexcept;
uint64_t toBits(IntValue value, unsigned width) noexcept;
IntValue fromBits(uint64_t bits, unsigned width, bool signedKind) noexcept;
bool addMagnitude(uint64_t left, uint64_t right, uint64_t& result) noexcept;
bool mulMagnitude(uint64_t left, uint64_t right, uint64_t& result) noexcept;
bool addIntegers(IntValue left, IntValue right, IntValue& result) noexcept;
bool multiplyIntegers(IntValue left, IntValue right, IntValue& result) noexcept;
bool compareIntegers(IntValue left, IntValue right) noexcept;
bool equalIntegers(IntValue left, IntValue right) noexcept;
bool isFiniteFloat(bool is32, uint64_t bits) noexcept;
double floatToDouble(bool is32, uint64_t bits) noexcept;
zc::Maybe<FloatValue> doubleToFloat(bool is32, double value);

}  // namespace zomlang::compiler::checker::constant_evaluation::detail
