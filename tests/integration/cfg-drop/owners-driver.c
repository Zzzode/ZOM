// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "drop-driver.h"

int main(void) {
  const struct Scenario scenarios[] = {
      {1, "overwrite beneath live owner", 197, 2},
      {2, "transfer repaired owner", 179, 2},
      {3, "repair moved subfield", 197, 2},
      {4, "replace incomplete owner", 197, 2},
      {5, "replace complete owner", 797, 2},
      {6, "swap both fields on overwrite", 912, 2},
      {7, "class local", 59, 1},
      {8, "nested variant", 921, 2},
      {9, "move nested payload", 192, 2},
      {10, "empty outer variant", 9, 0},
  };
  return runScenarios(scenarios, sizeof(scenarios) / sizeof(scenarios[0]));
}
