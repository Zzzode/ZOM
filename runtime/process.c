// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stdint.h>

#include "runtime/host-coverage.h"

#if defined(ZOM_FREESTANDING_LINUX_RUNTIME)
#include "runtime/syscall/syscall.h"
#else
#include <stdlib.h>
#endif

_Noreturn void __zom_runtime_exit(int32_t status) {
  ZOM_FLUSH_HOST_COVERAGE();
#if defined(ZOM_FREESTANDING_LINUX_RUNTIME)
  zomExitGroup(status);
#else
  _Exit(status);
#endif
}
