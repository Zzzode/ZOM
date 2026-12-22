// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Phase G1 allocator runtime fixture. The emitted ZOM object calls the managed
// runtime allocator ABI and reports success only after releasing its storage;
// this driver links against the delivered runtime archive and checks the result.
// Under AddressSanitizer, leak detection verifies the allocator released every
// allocation before process exit.

#include <stdint.h>

extern int32_t zom_allocator_probe(void);

int main(void) { return zom_allocator_probe() == 42 ? 0 : 1; }
