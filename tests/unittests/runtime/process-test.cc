// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stdint.h>

#include "zc/core/function.h"
#include "zc/ztest/test.h"

extern "C" [[noreturn]] void __zom_runtime_exit(int32_t status);

namespace {

ZC_TEST("Runtime.ProcessExitReturnsRequestedStatus") { ZC_EXPECT_EXIT(42, __zom_runtime_exit(42)); }

}  // namespace
