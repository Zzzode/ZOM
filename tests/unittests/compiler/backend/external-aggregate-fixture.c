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
// See the License for the specific language governing permissions and limitations under
// the License.

#include <stdint.h>

struct Compact {
  uint32_t first;
  uint32_t second;
  uint32_t third;
};

struct Wide {
  uint32_t first;
  uint64_t second;
  uint32_t third;
};

struct Compact abi_registers(struct Compact value) {
  const uint32_t sum = value.first + value.second + value.third;
  return (struct Compact){0, 0, sum};
}

struct Compact abi_register_pressure(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                                     struct Compact value) {
  const uint32_t prefix = (uint32_t)(a + b + c + d + e);
  return (struct Compact){0, 0, prefix + value.first + value.second + value.third};
}

struct Wide abi_memory(struct Wide value) {
  const uint32_t sum = value.first + (uint32_t)value.second + value.third;
  return (struct Wide){0, 0, sum};
}

extern uint32_t zom_abi_registers(void);
extern uint32_t zom_abi_register_pressure(void);
extern uint32_t zom_abi_memory(void);

int main(void) {
  if (zom_abi_registers() != 42) return 1;
  if (zom_abi_register_pressure() != 57) return 2;
  if (zom_abi_memory() != 42) return 3;
  return 0;
}
