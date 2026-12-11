// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <stdint.h>
#include <stdio.h>

#ifndef ZOM_TEST_ENTRY_SYMBOL
#error ZOM_TEST_ENTRY_SYMBOL must name the verified entry function
#endif

#if defined(__APPLE__)
#define ENTRY_SYMBOL "_" ZOM_TEST_ENTRY_SYMBOL
#else
#define ENTRY_SYMBOL ZOM_TEST_ENTRY_SYMBOL
#endif

extern int32_t entry(int32_t* target, int32_t count) __asm__(ENTRY_SYMBOL);

int main(void) {
  int32_t digits = 0;
  const int32_t first = entry(&digits, 2);
  if (first != 4 || digits != 412) {
    fprintf(stderr, "discarded calls returned %d and recorded %d\n", (int)first, (int)digits);
    return 1;
  }
  digits = 7;
  const int32_t no_loop = entry(&digits, 0);
  if (no_loop != 74 || digits != 74) {
    fprintf(stderr, "no-loop call returned %d and recorded %d\n", (int)no_loop, (int)digits);
    return 1;
  }
  return 0;
}
