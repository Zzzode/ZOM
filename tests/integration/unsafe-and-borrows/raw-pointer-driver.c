// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <stdint.h>
#include <stdio.h>

// The package emits one source function. The native object prefixes the symbol
// with an underscore on Mach-O.
#if defined(__APPLE__)
#define RAW_POINTER_SYMBOL "_zom.function.0"
#else
#define RAW_POINTER_SYMBOL "zom.function.0"
#endif

extern int32_t raw_pointer_entry(int32_t* destination, const int32_t* source,
                                 int32_t limit) __asm__(RAW_POINTER_SYMBOL);

int main(void) {
  int32_t destination = 0;
  const int32_t first = 20;
  const int32_t normal = raw_pointer_entry(&destination, &first, 5);
  if (normal != 44 || destination != 44) {
    fprintf(stderr, "break path returned %d and left %d\n", (int)normal, (int)destination);
    return 1;
  }
  destination = 0;
  const int32_t second = 40;
  const int32_t early = raw_pointer_entry(&destination, &second, 5);
  if (early != 85 || destination != 84) {
    fprintf(stderr, "early return yielded %d and left %d\n", (int)early, (int)destination);
    return 1;
  }
  return 0;
}
