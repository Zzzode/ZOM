// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Phase G2.1 freestanding allocator runtime fixture. The emitted ZOM object
// calls the RFC 0063 Slice 0 allocator entries and reports success only after
// checking and releasing its storage; this driver links against the delivered
// runtime archive and checks the result.

#include <stdint.h>

extern int32_t zom_freestanding_allocator_probe(void);

int main(void) { return zom_freestanding_allocator_probe() == 42 ? 0 : 1; }
