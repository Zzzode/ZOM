// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <stdarg.h>
#include <stdint.h>

struct Compact {
  uint32_t first;
  uint32_t second;
  uint32_t third;
};

struct Wide {
  uint32_t first;
  uint64_t second;
  uint32_t third;
};

struct FloatPair {
  float first;
  float second;
};

struct FloatQuad {
  float first;
  float second;
  float third;
  float fourth;
};

struct DoublePair {
  double first;
  double second;
};

struct NestedFloat {
  struct FloatPair inner;
  struct FloatPair outer;
};

struct MixedIntFloat {
  int32_t integer;
  float floating;
};

struct MixedIntDouble {
  int64_t integer;
  double floating;
};

struct BigFloat {
  double a;
  double b;
  double c;
  double d;
  double e;
};

struct Compact abi_registers(struct Compact value) {
  const uint32_t sum = value.first + value.second + value.third;
  return (struct Compact){0, 0, sum};
}

struct Compact abi_register_pressure(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                                     struct Compact value) {
  const uint32_t prefix = (uint32_t)(a + b + c + d + e);
  return (struct Compact){0, 0, prefix + value.first + value.second + value.third};
}

struct Wide abi_memory(struct Wide value) {
  const uint32_t sum = value.first + (uint32_t)value.second + value.third;
  return (struct Wide){0, 0, sum};
}

struct FloatPair abi_hfa_pair(struct FloatPair value) {
  return (struct FloatPair){value.first + 10.0f, value.second + 20.0f};
}

struct FloatQuad abi_hfa_quad(struct FloatQuad value) {
  return (struct FloatQuad){value.first + 1.0f, value.second + 2.0f, value.third + 3.0f,
                            value.fourth + 4.0f};
}

struct DoublePair abi_hfa_double_pair(struct DoublePair value) {
  return (struct DoublePair){value.first + 1.5, value.second + 2.5};
}

struct NestedFloat abi_hfa_nested(struct NestedFloat value) {
  struct NestedFloat result;
  result.inner.first = value.inner.first + 1.0f;
  result.inner.second = value.inner.second + 2.0f;
  result.outer.first = value.outer.first + 3.0f;
  result.outer.second = value.outer.second + 4.0f;
  return result;
}

struct MixedIntFloat abi_mixed_int_float(struct MixedIntFloat value) {
  return (struct MixedIntFloat){value.integer + 5, value.floating + 1.5f};
}

struct MixedIntDouble abi_mixed_int_double(struct MixedIntDouble value) {
  return (struct MixedIntDouble){value.integer + 7, value.floating + 2.25};
}

struct BigFloat abi_big_float(struct BigFloat value) {
  return (struct BigFloat){value.a + 1.0, value.b + 2.0, value.c + 3.0, value.d + 4.0,
                           value.e + 5.0};
}

struct DoublePair abi_sse_pressure(double a, double b, double c, double d, double e, double f,
                                   double g, struct DoublePair value) {
  return (struct DoublePair){value.first + a + g, value.second + b + f};
}

struct MixedIntFloat abi_gp_pressure(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                                     struct MixedIntFloat value) {
  return (struct MixedIntFloat){(int32_t)(value.integer + (int32_t)(a + b + c + d + e)),
                                value.floating + 3.0f};
}

int32_t abi_narrow_mix(int8_t s8, uint8_t u8, int16_t s16, uint16_t u16, _Bool flag) {
  return (s8 == -5 && u8 == 250 && s16 == -300 && u16 == 65000 && flag == 1) ? 1 : 0;
}

int8_t abi_narrow_s8(int8_t value) { return value; }

uint8_t abi_narrow_u8(uint8_t value) { return value; }

int16_t abi_narrow_s16(int16_t value) { return value; }

uint16_t abi_narrow_u16(uint16_t value) { return value; }

_Bool abi_narrow_bool(_Bool value) { return value; }

int64_t abi_variadic_mix(int32_t count, ...) {
  va_list args;
  va_start(args, count);
  int8_t s8 = (int8_t)va_arg(args, int);
  uint8_t u8 = (uint8_t)va_arg(args, int);
  int16_t s16 = (int16_t)va_arg(args, int);
  uint16_t u16 = (uint16_t)va_arg(args, int);
  _Bool flag = (_Bool)va_arg(args, int);
  float promoted = (float)va_arg(args, double);
  double d = va_arg(args, double);
  int64_t wide = va_arg(args, int64_t);
  struct FloatPair pair = va_arg(args, struct FloatPair);
  va_end(args);
  if (count != 9) return 0;
  if (s8 != -7 || u8 != 251 || s16 != -300 || u16 != 65000 || flag != 1) return 0;
  if (promoted != 3.5f || d != 4.5 || wide != 1234567890123LL) return 0;
  if (pair.first != 1.5f || pair.second != 2.5f) return 0;
  return 1;
}

extern uint32_t zom_abi_registers(void);
extern uint32_t zom_abi_register_pressure(void);
extern uint32_t zom_abi_memory(void);
extern int32_t zom_abi_hfa_pair(void);
extern int32_t zom_abi_hfa_quad(void);
extern int32_t zom_abi_hfa_double_pair(void);
extern int32_t zom_abi_hfa_nested(void);
extern int32_t zom_abi_mixed_int_float(void);
extern int32_t zom_abi_mixed_int_double(void);
extern int32_t zom_abi_big_float(void);
extern int32_t zom_abi_sse_pressure(void);
extern int32_t zom_abi_gp_pressure(void);
extern int32_t zom_abi_narrow_mix(void);
extern int32_t zom_abi_narrow_s8(void);
extern int32_t zom_abi_narrow_u8(void);
extern int32_t zom_abi_narrow_s16(void);
extern int32_t zom_abi_narrow_u16(void);
extern int32_t zom_abi_narrow_bool(void);
extern int32_t zom_abi_variadic_mix(void);

int main(void) {
  if (zom_abi_registers() != 42) return 1;
  if (zom_abi_register_pressure() != 57) return 2;
  if (zom_abi_memory() != 42) return 3;
  if (zom_abi_hfa_pair() != 1) return 4;
  if (zom_abi_hfa_quad() != 1) return 5;
  if (zom_abi_hfa_double_pair() != 1) return 6;
  if (zom_abi_hfa_nested() != 1) return 7;
  if (zom_abi_mixed_int_float() != 1) return 8;
  if (zom_abi_mixed_int_double() != 1) return 9;
  if (zom_abi_big_float() != 1) return 10;
  if (zom_abi_sse_pressure() != 1) return 11;
  if (zom_abi_gp_pressure() != 1) return 12;
  if (zom_abi_narrow_mix() != 1) return 13;
  if (zom_abi_narrow_s8() != 1) return 14;
  if (zom_abi_narrow_u8() != 1) return 15;
  if (zom_abi_narrow_s16() != 1) return 16;
  if (zom_abi_narrow_u16() != 1) return 17;
  if (zom_abi_narrow_bool() != 1) return 18;
  if (zom_abi_variadic_mix() != 1) return 19;
  return 0;
}
