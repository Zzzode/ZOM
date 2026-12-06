// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#pragma once

#if defined(ZOM_RUNTIME_HOST_COVERAGE_TEST) && defined(__clang__)
// The coverage tests run terminating paths in forked processes. Write their
// counters before termination bypasses the profiler's atexit handler.
int __llvm_profile_write_file(void);
#define ZOM_FLUSH_HOST_COVERAGE() ((void)__llvm_profile_write_file())
#else
#define ZOM_FLUSH_HOST_COVERAGE() ((void)0)
#endif
