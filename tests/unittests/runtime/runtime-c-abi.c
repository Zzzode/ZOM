// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stddef.h>
#include <stdint.h>

#if defined(__linux__)
#include <string.h>
#endif

#include "runtime/drop.h"
#include "runtime/panic.h"
#include "runtime/task/task.h"

#if defined(__APPLE__)
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) __asm__("_zom.module_init");
#else
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) __asm__("zom.module_init");
#endif

static int64_t twice(int64_t value) { return value * 2; }

int32_t zomModuleInit(int32_t argc, char** argv, char** envp) {
  if (argc < 1 || argv == NULL || argv[0] == NULL || envp == NULL) { return 4; }
  for (int64_t value = 0; value < 512; ++value) {
    const int64_t task = __zom_task_spawn(twice, value);
    if (task == 0 || __zom_task_join(task) != value * 2) { return 1; }
  }
  int64_t data = 42;
  __zom_drop(&data);
  __zom_drop(NULL);
  if (data != 42) {
    const ZomPanicInfo info = {.kind = ZOM_PANIC_ASSERTION, .message = "drop modified data"};
    __zom_panic(&info);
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
  return 0;
}
