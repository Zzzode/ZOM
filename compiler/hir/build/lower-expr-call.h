// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/hir/build/hir-pending.h"

namespace zomlang::compiler::hir {
namespace detail {

/// \brief Lowers one bare direct-call return through the recursive driver:
/// `return callee(<args>);`. Node stride: function, body, return, call. The call
/// node is the return value; each argument is already a resolved scalar constant
/// or parameter key in the pending call record.
void lowerDirectCallReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one closure-value copy-chain caller through the recursive
/// driver: `let f = fn(..) { .. }; let g = f; ...; return g(args);`. For a
/// chain of K slots (one origin plus K-1 copies) the fixed source-preorder
/// stride is function F, body F+1, then per slot one binding and one
/// initializer node (F+2+2i / F+3+2i), then return F+2+2K, the indirect call's
/// pointer local reference F+3+2K, and the indirect call F+4+2K. The origin
/// initializer is the closure address; each later slot initializes from a
/// reference to the previous slot. The indirect call through the final slot is
/// the return value.
void lowerClosureValueCallReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one direct-call local initializer through the recursive driver:
/// `let value = callee(<args>); return value;`. Node stride: function, body,
/// local, call initializer, return, local reference. The call lowers into the
/// local's initializer destination and the returned place lowers into the return
/// destination.
void lowerDirectCallInitializerFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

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

/// \brief Lowers one by-value aggregate call body through the recursive driver:
/// `let p: P = P { .. }; return f(p);`. Node stride: function, body, local,
/// aggregate initializer, return, direct call. The aggregate lowers into the
/// local's initializer destination and the direct call, whose sole argument is
/// that local passed by value, is the return value.
void lowerDirectAggregateCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one existential-call body through the recursive driver:
/// `let a: dyn I = makeExistential(); return f(a);`. Node stride: function,
/// body, local, direct-call initializer, return, direct call. The
/// initializer call produces the existential fat-pointer carrier directly,
/// and the return call, whose sole argument is that existential local
/// passed by value, is the return value.
void lowerDirectExistentialCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one scalar-local call body through the recursive driver:
/// `let a: i32 = <literal>; return f(a);`. Node stride: function, body, local,
/// scalar-literal initializer, return, direct call. The literal lowers into the
/// local's initializer destination and the direct call, whose sole argument is
/// that i32 local copied by value, is the return value.
void lowerDirectScalarLocalCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one RFC 0058 B1/B2 capturing-closure-alias caller through the
/// recursive driver: one or two `let a: T = <literal>;` leading locals followed
/// by `return f();` against the slotless closure alias. Node stride for N
/// captures: function, body, then per capture a local and its scalar-literal
/// initializer, then return and direct call (4 + 2N nodes). Each literal lowers
/// into its local's initializer destination; the direct call passes the N
/// locals by value as the implicit environment arguments and is the return
/// value.
void lowerCapturingClosureAliasCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one mutable-receiver call body through the recursive driver:
/// `mut cell = T { .. }; return cell.method(<args>);`. Node stride: function,
/// body, local, aggregate initializer, return, receiver reference, receiver
/// call. The aggregate lowers into the local's initializer destination, the
/// receiver reference lowers into its own destination, and the receiver call is
/// the return value.
void lowerReceiverCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one shared-receiver self-call body through the recursive
/// driver: `return this.method();`. Node stride: function, body, return, self
/// call. The implicit receiver is a header parameter forwarded directly, so the
/// receiver allocates no body node and the self-call record's receiver slot is
/// unset.
void lowerReceiverSelfCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one parameter receiver call body through the recursive driver:
/// `fn f(a: dyn I) -> T { return a.method(); }`. Node stride: function, body,
/// return, receiver parameter reference, receiver call. The receiver is an
/// explicit dyn-trait parameter that allocates a parameter reference node; the
/// receiver call dispatches indirectly through the vtable at runtime.
void lowerParameterReceiverCallFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

/// \brief Lowers one dyn field-access body through the recursive driver:
/// `let zoo = Zoo { animal: Dog { .. } }; let a: dyn I = zoo.animal;
/// return a.method();`. Node stride: function, body, aggregate local, aggregate
/// initializer, field-read local, field projection, return, receiver reference,
/// receiver call. The aggregate carries a per-field erasure, the field read
/// copies the fat-pointer carrier into the second local, and the receiver call
/// dispatches indirectly through the vtable.
void lowerDynFieldAccessReturnFunction(PendingFunctionDeclaration&& function, HirFnCtx& ctx);

}  // namespace detail
}  // namespace zomlang::compiler::hir
