// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stddef.h>
#include <stdint.h>

#if defined(__linux__)
#include <string.h>
#endif

#include "runtime/alloc.h"
#include "runtime/freestanding-alloc.h"
#include "runtime/panic.h"
#include "runtime/task/task.h"

#if defined(__APPLE__)
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) __asm__("_zom.module_init");
#else
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) __asm__("zom.module_init");
#endif

static int64_t twice(int64_t value) { return value * 2; }

_Static_assert(sizeof(ZomPanicKind) == 1, "ZomPanicKind must remain one byte");
_Static_assert(ZOM_PANIC_RUNTIME == 7, "ZOM_PANIC_RUNTIME must remain seven");
_Static_assert(ZOM_PANIC_FORCED_CAST == 8, "ZOM_PANIC_FORCED_CAST must remain appended");

int32_t zomModuleInit(int32_t argc, char** argv, char** envp) {
  if (argc < 1 || argv == NULL || argv[0] == NULL || envp == NULL) { return 4; }
  for (int64_t value = 0; value < 512; ++value) {
    const int64_t task = __zom_task_spawn(twice, value);
    if (task == 0 || __zom_task_join(task) != value * 2) { return 1; }
  }
#if defined(__linux__)
  char bytes[5];
  if (memset(bytes, 'x', sizeof(bytes)) != bytes || memcpy(bytes, "abc", 3) != bytes ||
      memmove(bytes + 1, bytes, 3) != bytes + 1 || memmove(bytes, bytes + 2, 2) != bytes) {
    return 2;
  }
  if (bytes[0] != 'b' || bytes[1] != 'c' || bytes[2] != 'b' || bytes[3] != 'c' || bytes[4] != 'x') {
    return 3;
  }
#endif
  void* allocated = __zom_heap_alloc(64, 16);
  if (allocated == NULL || ((uintptr_t)allocated % 16) != 0) { return 5; }
  for (uint64_t index = 0; index < 64; ++index) {
    ((unsigned char*)allocated)[index] = (unsigned char)(index * 3 + 1);
  }
  void* zeroed = __zom_heap_alloc_zeroed(64, 4096);
  if (zeroed == NULL || ((uintptr_t)zeroed % 4096) != 0) { return 6; }
  for (uint64_t index = 0; index < 64; ++index) {
    if (((unsigned char*)zeroed)[index] != 0) { return 7; }
  }
  void* resized = __zom_heap_realloc(allocated, 64, 256, 16);
  if (resized == NULL || ((uintptr_t)resized % 16) != 0) { return 8; }
  for (uint64_t index = 0; index < 64; ++index) {
    if (((unsigned char*)resized)[index] != (unsigned char)(index * 3 + 1)) { return 9; }
  }
  __zom_heap_dealloc(zeroed, 64, 4096);
  __zom_heap_dealloc(resized, 256, 16);
  void* sentinel = __zom_heap_alloc(0, 32);
  if (sentinel == NULL || ((uintptr_t)sentinel % 32) != 0 ||
      (uintptr_t)sentinel != (uintptr_t)0 - (uintptr_t)32) {
    return 10;
  }
  __zom_heap_dealloc(sentinel, 0, 32);

  const uint64_t freestandingSizes[] = {16, 1536, 4096, 4097, 65537};
  for (uint64_t index = 0; index < sizeof(freestandingSizes) / sizeof(freestandingSizes[0]);
       ++index) {
    const uint64_t size = freestandingSizes[index];
    unsigned char* block = (unsigned char*)__zom_alloc(size);
    if (block == NULL || ((uintptr_t)block % 16) != 0) { return 11; }
    for (uint64_t byte = 0; byte < size; ++byte) {
      block[byte] = (unsigned char)(byte * 5 + index);
    }
    for (uint64_t byte = 0; byte < size; ++byte) {
      if (block[byte] != (unsigned char)(byte * 5 + index)) { return 12; }
    }
    __zom_free(block, size);
  }
  void* const freestandingSentinel = __zom_alloc(0);
  if (freestandingSentinel == NULL || ((uintptr_t)freestandingSentinel % 16) != 0 ||
      freestandingSentinel != ZOM_FREESTANDING_ALLOC_ZERO_SIZE_SENTINEL) {
    return 13;
  }
  __zom_free(freestandingSentinel, 0);
  __zom_free(NULL, 0);
  return 0;
}
