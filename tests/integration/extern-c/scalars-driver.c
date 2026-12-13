// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License").

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

extern int32_t entry(int32_t) __asm__(ENTRY_SYMBOL);

int8_t get_i8(void) { return -113; }
int16_t get_i16(void) { return -32000; }
int64_t get_i64(void) { return INT64_MIN + 17; }
uint8_t get_u8(void) { return 249; }
uint16_t get_u16(void) { return 64001; }
uint32_t get_u32(void) { return UINT32_MAX - 21; }
uint64_t get_u64(void) { return UINT64_MAX - 7; }
bool get_flag(void) { return true; }
uint32_t get_character(void) { return 0x1f642; }
float get_single(void) { return -3.25f; }
double get_double(void) { return 1.125; }

int32_t verify(int8_t a, int16_t b, int32_t c, int64_t d, uint8_t e, uint16_t f, uint32_t g,
               uint64_t h, bool flag, uint32_t character, float single, double wide) {
  if (a != get_i8() || b != get_i16() || c != -41 || d != get_i64() || e != get_u8() ||
      f != get_u16() || g != get_u32() || h != get_u64() || !flag || character != get_character() ||
      single != get_single() || wide != get_double()) {
    return 0;
  }
  return 42;
}

int main(void) {
  const int32_t result = entry(-41);
  printf("scalar return=%d\n", result);
  return result != 42;
}
