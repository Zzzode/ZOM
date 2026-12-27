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

#include <stdint.h>

#include "tests/formal/cbmc/stubs/zom_formal_stubs.h"

int zom_cbmc_module_init_calls = 0;
int32_t zom_cbmc_module_init_argc = -1;
char** zom_cbmc_module_init_argv = NULL;
char** zom_cbmc_module_init_envp = NULL;
int32_t zom_cbmc_module_init_result = 0;
int32_t zom_cbmc_expected_argc = -1;
char** zom_cbmc_expected_argv = NULL;
char** zom_cbmc_expected_envp = NULL;
int32_t zom_cbmc_expected_status = 0;
int zom_cbmc_entry_flush_calls = 0;
int zom_cbmc_entry_exit_calls = 0;
int32_t zom_cbmc_entry_exit_status = 0;

// TCB boundary: the compiled ZOM module entry symbol is modeled by a stub that
// records the forwarded process arguments and returns the selected status.
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) {
  zom_cbmc_module_init_calls++;
  zom_cbmc_module_init_argc = argc;
  zom_cbmc_module_init_argv = argv;
  zom_cbmc_module_init_envp = envp;
  return zom_cbmc_module_init_result;
}

// TCB boundary: the clang profile-flush routine is modeled by a stub that
// records its position relative to the host exit call.
int __llvm_profile_write_file(void) {
  zom_cbmc_entry_flush_calls++;
  __CPROVER_assert(zom_cbmc_entry_exit_calls == 0, "coverage flush before host exit");
  __CPROVER_assert(zom_cbmc_module_init_calls == 1, "module init ran before exit");
  return 0;
}

// TCB boundary: the hosted C runtime exit is replaced by a stub that checks the
// forwarded status and flush ordering before ending the path.
void exit(int status) {
  __CPROVER_assert(zom_cbmc_entry_exit_calls == 0, "host exit called once");
  zom_cbmc_entry_exit_calls++;
  zom_cbmc_entry_exit_status = (int32_t)status;
  __CPROVER_assert(zom_cbmc_module_init_calls == 1, "module init called once");
  __CPROVER_assert(zom_cbmc_module_init_argc == zom_cbmc_expected_argc, "argc forwarded");
  __CPROVER_assert(zom_cbmc_module_init_argv == zom_cbmc_expected_argv, "argv forwarded");
  __CPROVER_assert(zom_cbmc_module_init_envp == zom_cbmc_expected_envp, "envp forwarded");
  __CPROVER_assert(status == zom_cbmc_expected_status, "exit status forwarded unchanged");
  __CPROVER_assert(zom_cbmc_entry_flush_calls == 1, "coverage flush ran once before exit");
  ZOM_COVER(status == 0 && zom_cbmc_entry_flush_calls == 1);
  ZOM_COVER(status != 0 && status == zom_cbmc_expected_status);
  ZOM_COVER(zom_cbmc_module_init_calls == 1 && zom_cbmc_expected_argc >= 0);
  __CPROVER_assume(0);
}
