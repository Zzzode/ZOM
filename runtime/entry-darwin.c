// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include <stdint.h>

_Noreturn void __zom_runtime_exit(int32_t status);
int32_t zomModuleInit(void) __asm__("_zom.module_init");

int main(void) { __zom_runtime_exit(zomModuleInit()); }
