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

#ifndef ZOM_GENMC_STUBS_UNISTD_H
#define ZOM_GENMC_STUBS_UNISTD_H

#include <stddef.h>

typedef long ssize_t;

#define STDERR_FILENO 2

ssize_t write(int fd, const void* buffer, size_t count);

#endif  // ZOM_GENMC_STUBS_UNISTD_H
