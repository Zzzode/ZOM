// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <stdint.h>
#include <string.h>

struct Slice {
  int32_t* data;
  int64_t length;
};

extern int32_t zom_f3_slice_read(int32_t index);
extern int32_t zom_f3_subslice(int64_t length, int64_t index);
extern int32_t zom_f3_holder_read(int32_t tag, int64_t index);
extern int32_t zom_f3_dispatch(void);
extern void* zom_f3_dyn_data(void);
extern void* zom_f3_null_ptr(void);

static int32_t values[4] = {10, 20, 30, 40};

int main(int argc, char** argv) {
  if (argc > 1) {
    if (strcmp(argv[1], "oob-read") == 0) { return zom_f3_slice_read(4); }
    if (strcmp(argv[1], "oob-negative") == 0) { return zom_f3_slice_read(-1); }
    if (strcmp(argv[1], "oob-subslice") == 0) { return zom_f3_subslice(2, 0); }
    if (strcmp(argv[1], "oob-index") == 0) { return zom_f3_subslice(4, 2); }
    if (strcmp(argv[1], "oob-holder") == 0) { return zom_f3_holder_read(7, 4); }
    return 0;
  }
  if (zom_f3_slice_read(0) != 10) { return 1; }
  if (zom_f3_slice_read(2) != 30) { return 2; }
  if (zom_f3_subslice(4, 0) != 20) { return 3; }
  if (zom_f3_subslice(4, 1) != 30) { return 4; }
  if (zom_f3_holder_read(7, 1) != 27) { return 5; }
  if (zom_f3_holder_read(3, 3) != 43) { return 6; }
  if (zom_f3_dispatch() != 1) { return 7; }
  if (zom_f3_dyn_data() == 0) { return 8; }
  if (zom_f3_null_ptr() != 0) { return 9; }
  (void)values;
  return 0;
}
