// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "drop-driver.h"

int main(void) {
  // Digits 1 through 4 identify destroyed parcels. The others record control
  // flow, including 7 in transform and 8 before incoming returns its value.
  const struct Scenario scenarios[] = {
      {1, "nested scopes", 43921, 4},
      {2, "unmoved local", 691, 1},
      {3, "moved local", 19, 1},
      {4, "uninitialized local", 9, 0},
      {5, "late initialization", 91, 1},
      {6, "overwrite after RHS", 8192, 2},
      {7, "overwrite with moved RHS", 791, 1},
      {8, "overwrite live arm", 8192, 2},
      {9, "overwrite moved arm", 1892, 2},
      {10, "field overwrite after RHS", 81932, 3},
      {11, "while continue and break", 91238, 3},
      {12, "for continue", 91293, 3},
      {13, "loop carried overwrite", 51255364, 4},
      {14, "early return from loop", 321, 3},
      {15, "loop break before return", 291, 2},
      {16, "owned parameter", 19, 1},
      {17, "unmoved parameter", 918, 1},
      {18, "moved parameter", 198, 1},
      {19, "returned parameter", 791, 1},
  };
  return runScenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]));
}
