// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "drop-driver.h"

int main(void) {
  const struct Scenario scenarios[] = {
      {1, "nested aggregate", 321, 3},
      {2, "initialize both fields", 921, 2},
      {3, "initialize only first field", 91, 1},
      {4, "partial move", 192, 2},
      {5, "moved field reinitialized", 1924, 3},
      {6, "live field overwritten", 1924, 3},
      {7, "tuple", 21, 2},
      {8, "fixed array", 321, 3},
      {9, "empty variant", 9, 0},
      {10, "single payload", 91, 1},
      {11, "double payload", 921, 2},
      {12, "matched payload moved", 17, 1},
      {13, "matched payload partially moved", 182, 2},
      {14, "matched empty variant", 6, 0},
      {15, "exit order of locals and parameters", 94321, 4},
      {16, "change active variant", 2193, 3},
      {17, "overwrite moving own field", 2941, 3},
      {18, "overwrite tuple", 21943, 4},
      {19, "overwrite fixed array", 21943, 4},
      {20, "partial tuple move", 192, 2},
      {21, "partial array move", 2931, 3},
      {22, "reinitialize array element", 29341, 4},
      {23, "scalar payload", 9, 0},
      {24, "nested struct payload", 921, 2},
      {25, "payload following bool", 93, 1},
  };
  return runScenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]));
}
