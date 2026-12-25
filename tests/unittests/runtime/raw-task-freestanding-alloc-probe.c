// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Uninstrumented raw-task entry used by freestanding-alloc-test to verify that
// the RFC 0063 freestanding allocator works from a Linux raw-clone task with no
// TLS. Compiling this probe without sanitizers keeps ASan TLS state out of the
// no-TLS raw task path.

#include <stddef.h>
#include <stdint.h>

#include "runtime/freestanding-alloc.h"

int64_t zomRawTaskFreestandingAllocProbe(int64_t argument) {
  uint64_t checksum = 0;
  for (uint64_t index = 0; index < 64; ++index) {
    const uint64_t size = 16 + ((index + (uint64_t)argument) % 16) * 16;
    unsigned char* block = (unsigned char*)__zom_alloc(size);
    if (block == NULL || ((uintptr_t)block & 15) != 0) { return -1; }
    for (uint64_t byte = 0; byte < size; ++byte) {
      block[byte] = (unsigned char)(index + byte + (uint64_t)argument);
    }
    for (uint64_t byte = 0; byte < size; ++byte) {
      if (block[byte] != (unsigned char)(index + byte + (uint64_t)argument)) { return -2; }
    }
    checksum += block[size - 1];
    __zom_free(block, size);
  }
  const uint64_t largeSize = 8193;
  unsigned char* large = (unsigned char*)__zom_alloc(largeSize);
  if (large == NULL || ((uintptr_t)large & 15) != 0) { return -3; }
  large[largeSize - 1] = 0x5a;
  if (large[largeSize - 1] != 0x5a) { return -4; }
  checksum += 0x5a;
  __zom_free(large, largeSize);
  void* const sentinel = __zom_alloc(0);
  if (sentinel != ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL) { return -5; }
  __zom_free(sentinel, 0);
  __zom_free(NULL, 0);
  return (int64_t)checksum;
}
