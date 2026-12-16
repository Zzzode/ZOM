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

#pragma once

// The LLVM C ABI unit shares the translator's target-facing dependency surface.
// Keeping the include list here lets the hand-authored C ABI module stay free
// of direct external-header directives while the backend_llvm target remains
// the only target that receives LLVM include directories and definitions.

#include <llvm/ADT/ArrayRef.h>       // IWYU pragma: keep
#include <llvm/IR/Attributes.h>      // IWYU pragma: keep
#include <llvm/IR/BasicBlock.h>      // IWYU pragma: keep
#include <llvm/IR/Constants.h>       // IWYU pragma: keep
#include <llvm/IR/DataLayout.h>      // IWYU pragma: keep
#include <llvm/IR/DerivedTypes.h>    // IWYU pragma: keep
#include <llvm/IR/Function.h>        // IWYU pragma: keep
#include <llvm/IR/GlobalValue.h>     // IWYU pragma: keep
#include <llvm/IR/IRBuilder.h>       // IWYU pragma: keep
#include <llvm/IR/Instructions.h>    // IWYU pragma: keep
#include <llvm/IR/LLVMContext.h>     // IWYU pragma: keep
#include <llvm/IR/Module.h>          // IWYU pragma: keep
#include <llvm/IR/Type.h>            // IWYU pragma: keep
#include <llvm/Support/Alignment.h>  // IWYU pragma: keep
