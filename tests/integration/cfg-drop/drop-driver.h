// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <stdint.h>
#include <stdio.h>

#if defined(__APPLE__)
#define ENTRY_SYMBOL "_" ZOM_TEST_ENTRY_SYMBOL
#else
#define ENTRY_SYMBOL ZOM_TEST_ENTRY_SYMBOL
#endif

extern int32_t entry(int32_t* digits, int32_t* count, int32_t choice) __asm__(ENTRY_SYMBOL);

struct Scenario {
  int32_t choice;
  const char* name;
  int32_t digits;
  int32_t drops;
};

static int runScenarios(const struct Scenario* scenarios, size_t size) {
  int failed = 0;
  for (size_t i = 0; i < size; ++i) {
    const struct Scenario test = scenarios[i];
    int32_t digits = 0, count = 0;
    const int32_t result = entry(&digits, &count, test.choice);
    printf("%d %s returned %d, trace %d, drops %d\n", (int)test.choice, test.name, (int)result,
           (int)digits, (int)count);
    fflush(stdout);
    if (result != test.choice || digits != test.digits || count != test.drops) {
      fprintf(stderr, "%s expected return %d, trace %d, drops %d\n", test.name, (int)test.choice,
              (int)test.digits, (int)test.drops);
      failed = 1;
    }
  }
  return failed;
}
