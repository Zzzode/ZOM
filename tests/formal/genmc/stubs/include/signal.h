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

#ifndef ZOM_GENMC_STUBS_SIGNAL_H
#define ZOM_GENMC_STUBS_SIGNAL_H

// Minimal signal.h for the GenMC panic lock harness. The production POSIX
// branch blocks SIGPIPE before writing the panic record; the stub records the
// call and never touches host signal state.

#define SIGPIPE 13
#define SIG_IGN ((void (*)(int))1)

typedef void (*zom_genmc_sighandler_t)(int);

zom_genmc_sighandler_t signal(int signal_number, zom_genmc_sighandler_t handler);

#endif  // ZOM_GENMC_STUBS_SIGNAL_H
