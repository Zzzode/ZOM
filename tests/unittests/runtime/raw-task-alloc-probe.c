// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Uninstrumented raw-task entry used by alloc-test to verify that the hosted
// allocator rejects a Linux raw-clone task before reaching libc allocation.
// Compiling this probe without sanitizers keeps ASan TLS state out of the
// no-TLS raw task path.

#include <stdint.h>

#include "runtime/alloc.h"

int64_t zomRawTaskAllocProbe(int64_t argument) {
  (void)argument;
  (void)__zom_heap_alloc(16, 16);
  return 0;
}
