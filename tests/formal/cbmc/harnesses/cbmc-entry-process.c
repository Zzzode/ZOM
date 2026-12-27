// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Bounded CBMC harness for runtime/entry.c and runtime/process.c. The harness
// is compiled with ZOM_RUNTIME_HOST_COVERAGE_TEST and the CBMC frontend's
// missing __clang__ macro supplied so ZOM_FLUSH_HOST_COVERAGE calls the stubbed
// profile writer. TCB boundaries: the ZOM module entry symbol, the host
// coverage flush routine, and the hosted C runtime exit.

#include <stddef.h>
#include <stdint.h>

#include "runtime/entry.c"
#include "runtime/process.c"
#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

int cbmc_harness(void) {
  int32_t argc;
  int32_t status;
  char** argv;
  char** envp;
  __CPROVER_assume(argc >= 0 && argc <= 8);
  __CPROVER_assume(status >= -100 && status <= 100);
  __CPROVER_assume(argv != NULL && envp != NULL);
  zom_cbmc_expected_argc = argc;
  zom_cbmc_expected_argv = argv;
  zom_cbmc_expected_envp = envp;
  zom_cbmc_expected_status = status;
  zom_cbmc_module_init_result = status;
  int result = main(argc, argv, envp);
  (void)result;
  __CPROVER_assert(0, "main must terminate through __zom_runtime_exit");
  return 0;
}
