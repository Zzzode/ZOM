// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/hir/build/hir-pending.h"

namespace zomlang::compiler::hir {
namespace detail {

/// \brief Lowers one RFC 0066 task_join initializer through the recursive
/// driver: `let answer: i64 = __zom_task_join(handle); return answer;`. Fixed
/// seven-node source-preorder stride: function F, block F+1, local binding F+2,
/// task-join initializer F+3, the handle parameter reference F+4, return F+5,
/// and the returned local reference F+6. The join record's handle points at
/// F+4 and the local's initializer points at F+3.
void lowerTaskJoinInitializerFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one RFC 0066 task_spawn initializer through the recursive
/// driver: `let task: Task<i64> = __zom_task_spawn(entry, 21); return 0;`.
/// Fixed seven-node stride: function F, block F+1, local binding F+2,
/// task-spawn initializer F+3, the i64 argument literal F+4, return F+5, and
/// the returned literal F+6. The entry function carries no node; the spawn
/// record's argument points at F+4 and the local's initializer at F+3.
void lowerTaskSpawnInitializerFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one RFC 0060 R2 combined spawn-join caller with an owner-local
/// i64 spawn argument:
/// `let seed = 21; let h = spawn f(seed); let a = h.join(); return a;`.
/// Fixed twelve-node source-preorder stride: function F, block F+1, seed local
/// F+2 and its literal F+3, handle local F+4, task spawn F+5, spawn argument
/// local reference F+6, answer local F+7, task join F+8, join handle local
/// reference F+9, return F+10, and the returned answer local reference F+11.
/// The single block carries three local statements plus the return; the MIR
/// builder turns the two task initializers into a three-block CFG.
void lowerCombinedTaskSpawnJoinFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

}  // namespace detail
}  // namespace zomlang::compiler::hir
