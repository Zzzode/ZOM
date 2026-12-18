// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stdint.h>
#include <stdlib.h>

#include "runtime/host-coverage.h"

_Noreturn void __zom_runtime_exit(int32_t status) {
  ZOM_FLUSH_HOST_COVERAGE();
  // Hosted programs link the platform C runtime: use its exit path so stdio
  // buffers flush and registered exit handlers run.
  exit(status);
}
