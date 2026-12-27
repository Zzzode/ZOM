// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stdint.h>

// The hosted platform startup calls this real C main with the process
// arguments and environment. It forwards them to the ZOM module entry and
// returns the process status through the runtime exit path.
#if defined(ZOM_FORMAL_CBMC)
// CBMC does not model the platform asm symbol alias for the ZOM module entry;
// formal harnesses bind the plain zomModuleInit symbol to a stub instead.
int32_t zomModuleInit(int32_t argc, char** argv, char** envp);
#elif defined(__APPLE__)
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) __asm__("_zom.module_init");
#else
int32_t zomModuleInit(int32_t argc, char** argv, char** envp) __asm__("zom.module_init");
#endif

_Noreturn void __zom_runtime_exit(int32_t status);

int main(int argc, char** argv, char** envp) {
  const int32_t status = zomModuleInit(argc, argv, envp);
  __zom_runtime_exit(status);
}
