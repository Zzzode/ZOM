// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stddef.h>
#include <stdint.h>

#ifdef ZOM_RUNTIME_HOST_COVERAGE_TEST
// The hosted test executable must leave libc's memory symbols available to
// the profiler and to the rest of the process.
#define memcpy __zom_runtime_memcpy
#define memmove __zom_runtime_memmove
#define memset __zom_runtime_memset
#endif

// The LLVM target can emit these calls when legalizing aggregate operations.
// The freestanding archive supplies them even though its own C code is built
// with -fno-builtin.

void* memcpy(void* restrict destination, const void* restrict source, size_t size) {
  unsigned char* output = destination;
  const unsigned char* input = source;
  for (size_t index = 0; index < size; ++index) { output[index] = input[index]; }
  return destination;
}

void* memmove(void* destination, const void* source, size_t size) {
  unsigned char* output = destination;
  const unsigned char* input = source;
  if ((uintptr_t)output <= (uintptr_t)input) {
    for (size_t index = 0; index < size; ++index) { output[index] = input[index]; }
  } else {
    while (size != 0) {
      --size;
      output[size] = input[size];
    }
  }
  return destination;
}

void* memset(void* destination, int value, size_t size) {
  unsigned char* output = destination;
  for (size_t index = 0; index < size; ++index) { output[index] = (unsigned char)value; }
  return destination;
}
