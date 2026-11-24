// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/ast/tree.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/hir/hir-module.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::hir {
namespace detail {

// One initializer kind admitted for a sequential local binding. A reference is
// discriminated further by whether it names an earlier local or a parameter. A
// primitive binary operation carries two operands (see PendingSequentialBinary).
enum class SequentialInitializerKind : uint8_t {
  Literal,
  Aggregate,
  LocalReference,
  ParameterReference,
  PrimitiveBinary,
  PrimitiveUnary,
  Increment,
  PostfixIncrement,
  Cast,
  Ternary,
  EnumVariant,
  EnumVariantConstruction,
  FoldedStringLength,
  FoldedStringConcat,
  /// A `let x = <op> <int-literal>;` for an integer unary operator. The body
  /// checker folds the operation to an integer literal fact, so the binding
  /// lowers to a scalar literal. The reference-operand spelling keeps
  /// `PrimitiveUnary`.
  FoldedLiteralUnary,
  /// An unannotated `let x = <int-literal> <op> <int-literal>;`. The body
  /// checker folds the operation to an integer literal fact, so the binding
  /// lowers to a scalar literal. The annotated spelling keeps
  /// `PrimitiveBinary` because its annotation anchors the operand type.
  FoldedLiteralArithmetic,
  DirectCall
};

// One operand of a sequential primitive-binary initializer. Exactly one payload
// is populated per kind: `literal` for a scalar literal, `parameter` for a
// parameter reference, `referencedLocal` (zero-based index into the enclosing
// body's bindings) for a reference to an earlier local, and a nested one-level
// primitive binary (`a + b * c`) whose own two operands are classified into
// `nestedLeft` / `nestedRight` (each a literal, parameter, or earlier local).
enum class SequentialBinaryOperandKind : uint8_t {
  Literal,
  ParameterReference,
  LocalReference,
  NestedBinary
};

// One classified operand of a sequential primitive-binary initializer. `node` is
// the AST operand node; the kind discriminates a scalar literal, a parameter
// reference, a reference to an earlier local (with `referencedLocal` its
// zero-based binding index), or a nested one-level primitive binary. A nested
// operand additionally carries its inner operation and the two classified leaf
// operands (each a literal, parameter, or earlier local -- never a further
// binary, which keeps two-level nesting unsupported).
struct SequentialBinaryLeafOperand final {
  ast::NodeId node;
  SequentialBinaryOperandKind kind;
  size_t referencedLocal = 0;
};

struct SequentialBinaryOperand final {
  ast::NodeId node;
  SequentialBinaryOperandKind kind;
  size_t referencedLocal = 0;
  zc::Maybe<checker::PrimitiveOperation> nestedOperation;
  zc::Maybe<SequentialBinaryLeafOperand> nestedLeft;
  zc::Maybe<SequentialBinaryLeafOperand> nestedRight;
};

struct SequentialLocalBinding final {
  ast::NodeId declarator;
  ast::NodeId pattern;
  ast::NodeId initializer;
  SequentialInitializerKind initializerKind;
  // Populated for LocalReference: the zero-based index of the earlier binding it
  // references. Unused for the other kinds.
  size_t referencedLocal = 0;
  // Populated for PrimitiveBinary: the two operand classifications.
  zc::Maybe<SequentialBinaryOperand> leftOperand;
  zc::Maybe<SequentialBinaryOperand> rightOperand;
  // Populated for PrimitiveUnary: the desugared binary operation and the real
  // operand classification (parameter or earlier local). The synthetic operand
  // has no AST node and is derived by the builder from the operation + type.
  zc::Maybe<checker::PrimitiveOperation> unaryOperation;
  zc::Maybe<SequentialBinaryOperand> unaryOperand;
  // Populated for Cast: the inner expression node of the `as` cast. The cast
  // target type is derived from the initializer's node-type fact.
  ast::NodeId castInnerNode;
  // Populated for Cast: true when the inner expression is an identifier naming
  // an earlier binding; `castReferencedLocal` is that binding's zero-based
  // index. A false identifier inner names a parameter.
  bool castInnerIsLocal = false;
  size_t castReferencedLocal = 0;
  // Populated for Ternary: the condition, then-branch, and else-branch AST
  // nodes. The condition is a bool reference or a bool literal; both branches
  // are scalar literals of the same type. `ternaryConditionIsLocal` is true
  // when the condition names an earlier local (rather than a parameter);
  // `ternaryConditionIsLiteral` is true when the condition is a bool literal.
  ast::NodeId ternaryCondNode;
  ast::NodeId ternaryThenNode;
  ast::NodeId ternaryElseNode;
  bool ternaryConditionIsLocal = false;
  bool ternaryConditionIsLiteral = false;
  // True when this Ternary binding is normalized from a boolean match
  // expression that carries a default (wildcard) arm. The default arm body is
  // semantically unreachable for bool (true+false cover all bool values) and is
  // dropped during normalization, but the checker still produces node-type and
  // literal facts for it, which the count equations must credit.
  bool matchHasDefaultArm = false;
};

// One plain scalar assignment that follows the leading bindings of a
// sequential-local body: `mut s = 0; s = 41;`. The target is a zero-based index
// into the body's bindings; the value is a scalar literal, a parameter copy, or
// a copy of an earlier binding.
struct SequentialLocalWrite final {
  ast::NodeId statement;
  size_t targetBinding = 0;
  SequentialInitializerKind valueKind = SequentialInitializerKind::Literal;
  // The write's value expression; the builder resolves its literal or parameter
  // payload from the checker facts.
  ast::NodeId value = ast::NodeId();
  // Populated for LocalReference: the zero-based index of the earlier binding
  // the value copies. Unused for the other value kinds.
  size_t referencedBinding = 0;
};

struct SequentialLocalShape final {
  ast::NodeId body;
  ast::NodeId returnStatement;
  ast::NodeId returnValue;
  zc::Vector<SequentialLocalBinding> bindings;
  // Plain scalar assignments that follow the bindings and precede the return, in
  // source order: `let z = 1; mut s = 0; s = 41; return s;`. Each target names
  // one of the leading bindings. Empty for the plain multi-let shape.
  zc::Vector<SequentialLocalWrite> localWrites;
  // The zero-based index of the returned local, or none when the return names a
  // parameter.
  zc::Maybe<size_t> returnsLocal;
  // True when the statement list was expanded from one or more
  // statement-position scopes (`scope { ... };`). Such a body is consumable
  // only by the sequential rail: every other classifier reads the raw statement
  // list, where the scope statement stands in for the statements it
  // contributes. The expansion also lifts the single-write bound, because each
  // scope contributes its own effects.
  bool statementScopeExpanded = false;
  // True when the return value is a scalar literal independent of every
  // leading binding (`let b = 7; return 2;`). The leading bindings stay in
  // the lowered body even when the return itself reads none of them.
  bool returnsLiteral = false;
};

// K leading scalar-local bindings followed by one conditional tail. Each
// binding initializer is a scalar literal, a parameter copy, or a copy of an
// earlier binding (only the reference part of SequentialLocalBinding is
// populated). The trailing statement is either a relational comparison whose
// arms each return a scalar literal, a bare identifier (parameter or local
// reference), or a one-level binary expression with leaf operands (literal,
// parameter, or local reference), or a bool match whose arms carry the same
// arm-value contract and may themselves lead with `let` bindings.
struct LeadingLocalConditionalShape final {
  ast::NodeId body;
  // The trailing IfStmt or MatchStmt that carries the conditional arms.
  ast::NodeId tailStatement;
  // An early-return body (`if (c) { return X; } return Y;`) has no else block;
  // its trailing return value stands in for the missing arm.
  zc::Maybe<ast::NodeId> elseOverride;
  zc::Vector<SequentialLocalBinding> bindings;
};

// A single scalar-let binding in a destructor void-let body: the let statement,
// its binding pattern, and its scalar-literal initializer.
struct VoidLetBinding final {
  ast::NodeId statement;
  ast::NodeId pattern;
  ast::NodeId initializer;
};

struct FunctionReturnShape final {
  ast::NodeId body;
  ast::NodeId returnStatement;
  ast::NodeId value;
  ast::NodeId localPattern;
  zc::Maybe<ast::NodeId> localInitializer;
  ast::NodeList localWrites;
  bool returnsLocal = false;
  ast::NodeId localReference;
  // Two-statement local-return shape: `mut x = <lit>; return ++x;` (or
  // `--x`). The prefix increment/decrement desugars to a binary write
  // (`x = x +/- 1`) followed by a local reference return; the write is
  // synthetic (no AST expression statement) and pools into the same
  // increment-write digest as the expression-statement form.
  bool returnsLocalIncrement = false;
  // Two-statement local-return shape: `mut x = <lit>; return x++;` (or
  // `x--`). The postfix increment/decrement returns the old value; the write
  // is dead (the local is destroyed after return) and elides to a local
  // reference return. The PostfixExpression node carries the call fact.
  bool returnsLocalPostfixIncrement = false;
  // Two-statement primitive-unary return: `let x: T = <lit>; return !x;`
  // (or `+x` / `-x` / `~x`). The unary desugars to an equivalent binary
  // with a synthetic constant operand (e.g. `!x == false`). The operand
  // must be an identifier naming the declared local or a parameter.
  bool returnsPrimitiveUnary = false;
  // Two-statement primitive-arithmetic return:
  // `let x: T = <lit>; return x <op> <operand>;` where each operand is a
  // scalar literal or the declared local. Carries the real AST operand nodes;
  // the operation is resolved from the binary's checked call fact. A sibling of
  // `returnsPrimitiveUnary`, which handles the desugared unary spelling with a
  // synthetic operand.
  bool returnsPrimitiveBinary = false;
  ast::NodeId primitiveBinaryLeft;
  ast::NodeId primitiveBinaryRight;
  bool returnsLocalField = false;
  // Two-statement field-arithmetic return:
  // `let p: Point = Point { ..constants.. }; return p.x <op> p.y;`.
  // The leading binding is a struct-literal-initialized local and the return
  // value is a primitive binary whose two operands are each a dot
  // MemberExpression on that same local. The operands are carried in source
  // order; the operator family (arithmetic or comparison) is a checker
  // decision resolved from the binary's checked call fact.
  bool returnsLocalFieldBinary = false;
  ast::NodeId localFieldBinaryLeft;
  ast::NodeId localFieldBinaryRight;
  // Single-statement free-function shape: `return <ordinary-parameter>.<field>;`
  // reading one field of a by-value struct parameter with one field projection.
  bool returnsParameterField = false;
  // Single-statement inherent-method shape: `return this.<field>;` read through
  // the implicit shared receiver parameter with one field projection.
  bool returnsReceiverField = false;
  // Single-statement inherent-method shape: `return this.<method>();` forwarding
  // the implicit shared receiver parameter to a zero-argument method of the same
  // owner. The call node is `value`; the callee member is derived from it.
  bool returnsReceiverSelfCall = false;
  // Single-statement inherent-method shape:
  // `return <free-fn>(this.<field>);` returning a direct call to an ordinary
  // same-module function whose sole by-value argument is one field projected
  // off the implicit receiver parameter. The call node is `value`; the
  // receiver-field argument is derived from its sole argument node.
  bool returnsReceiverFieldCall = false;
  // Two-statement mutating-method shape: `this.<field> = <scalar literal>;`
  // followed by `return this.<field>;` through the mutable receiver. The write
  // statement, its assignment, and the written literal nodes are carried for
  // the builder; the returned field uses `value` and returnsReceiverField.
  bool writesReceiverField = false;
  ast::NodeId receiverWriteStatement;
  ast::NodeId receiverWriteAssignment;
  ast::NodeId receiverWriteValue;
  bool returnsLocalReborrow = false;
  // Sequential-local shape: N leading `let id: T = <literal | aggregate |
  // identifier>;` statements followed by `return <identifier>;`. Per-binding
  // detail is derived from the block node on demand via sequentialLocalShape so
  // this struct stays copyable; only the discriminator is stored here.
  bool isSequentialLocalReturn = false;
  bool returnsReceiverCall = false;
  // Single-statement dyn-trait method call on a callable parameter:
  // `fn f(a: dyn I) -> T { return a.m(); }`. The receiver is a parameter
  // whose declared type is existential; the concrete type is not statically
  // known, so the call dispatches indirectly through a vtable at runtime.
  bool returnsParameterReceiverCall = false;
  // Three-statement dyn field-access shape: an aggregate-initialized local
  // with per-field erasure (`let zoo = Zoo { animal: Dog { .. } };`), a
  // field-read local (`let a: dyn I = zoo.animal;`), and a trailing
  // method-call return (`return a.speak();`). The aggregate carries a
  // concrete-to-existential erasure on its dyn-typed field; the field read
  // copies the fat-pointer carrier into the second local; the method call
  // dispatches indirectly through the vtable.
  bool dynFieldAccessReturn = false;
  // Two-statement by-value struct call shape: a leading aggregate-initialized
  // local passed as the sole argument of a returned direct free-function call:
  // `let p: P = P { .. }; return f(p);`.
  bool returnsDirectAggregateCall = false;
  // Single-statement enum construction return: `return Result::Ok(41);`.
  // The return value is a CallExpression whose callee is a qualified
  // MemberExpression (e.g. `Result::Ok`). The body checker produces an
  // aggregate fact for the construction; the HIR builder lowers it to a
  // HirNominalAggregateExpression wired directly to the return value.
  bool returnsEnumConstruction = false;
  // Single-statement aggregate construction return:
  // `fn f() -> dyn I { return P { ..constants.. }; }`. The return value is a
  // StructLiteralExpr whose type is a concrete nominal aggregate; the body
  // checker produces a DynErase coercion from the concrete type to the
  // existential return type. The HIR builder lowers the aggregate to a
  // HirNominalAggregateExpression and attaches a HirErasureRecord to the
  // function declaration so downstream stages emit the fat-pointer carrier.
  bool returnsAggregateConstruction = false;
  // Single-statement error-propagate return: `return f(args)?!;`. The return
  // value is a PostfixExpression whose operator is ErrorPropagate and whose
  // operand is a CallExpression to a raising function. The operator is a
  // codegen no-op: the error-union aggregate `{tag, payload}` passes through
  // unchanged, so the builder lowers the operand call through the direct-call
  // return carrier.
  bool returnsErrorPropagateCall = false;
  // Single-statement forced-unwrap return: `return f(args)!!;`. The return
  // value is a PostfixExpression whose operator is ErrorUnwrap and whose
  // operand is a CallExpression to a raising function. The operator tests the
  // error-union tag and traps on error, so the builder lowers through a
  // multi-block CFG with a trap block.
  bool returnsErrorUnwrapCall = false;
  // Two-statement scalar-local call shape: a leading i32 local initialized from
  // an integer literal passed as the sole argument of a returned direct
  // free-function call: `let a: i32 = 21; return f(a);`.
  bool returnsDirectScalarLocalCall = false;
  // Two-statement closure-alias call shape: a leading `let f = fn(..) { .. };`
  // alias for a zero-capture closure followed by `return f(args);`. The alias
  // exists only for name resolution and carries no HIR slot or value; the
  // returned call targets the anonymous closure definition directly through
  // the ordinary direct-call edge.
  bool returnsClosureAliasCall = false;
  ast::NodeId closureAliasLet{};
  ast::NodeId closureAliasPattern{};
  ast::NodeId closureAliasInitializer{};
  // Closure-value copy-chain call shape: a leading `let f = fn(..) { .. };`
  // origin for a zero-capture closure, one or more identifier-copy lets
  // (`let g = f;`), and a trailing `return g(args);` through the final slot.
  // The origin reuses closureAliasLet/closureAliasPattern/closureAliasInitializer;
  // each entry here is one middle copy statement, in source order. Unlike the
  // slotless alias, every chain statement materializes a HIR local, so the
  // lowered call goes through the closure-address/indirect-call value path.
  bool returnsClosureValueCall = false;
  struct ClosureValueCopy final {
    ast::NodeId let{};
    ast::NodeId pattern{};
    ast::NodeId initializer{};
  };
  zc::Vector<ClosureValueCopy> closureValueCopies;
  // RFC 0058 B1/B2 capturing-closure-alias shape: one or two leading
  // scalar-literal-initialized lets, a slotless `let f = fn() -> T { .. };`
  // alias for the closure, and a trailing zero-source-argument `return f();`:
  // `let x: T = <lit>; let f = fn() -> T { return x; }; return f();` or
  // `let a: T = <lit>; let b: T = <lit>; let f = fn() -> T { return a + b; };
  // return f();`. Each leading local is captured by value and lowered to one
  // implicit closure argument; `capturedLocals` follows owner-local declaration
  // order, the canonical environment field order. The alias statement itself
  // stays slotless.
  bool returnsCapturingClosureAliasCall = false;
  // RFC 0057 slice 2 captured closure-value shape: one or two leading
  // scalar-literal-initialized lets captured by value, a leading
  // `let f = fn() -> T { .. };` origin, one or more identifier-copy lets
  // (`let g = f;`), and a trailing zero-source-argument `return g();` through
  // the final pointer slot. The pointer chain reuses the closure value fields
  // above; `capturedLocals` holds the leading captured scalar locals in
  // owner-local declaration order, the canonical environment field order.
  bool returnsCapturingClosureValueCall = false;
  struct CapturedScalarLocal final {
    ast::NodeId let{};
    ast::NodeId pattern{};
    ast::NodeId initializer{};
  };
  zc::Vector<CapturedScalarLocal> capturedLocals;
  // Declared-argument expressions of the trailing indirect call, in source
  // order. Empty for the environment-only B1/B2 forms; the mixed
  // one-parameter form carries one scalar-literal expression.
  zc::Vector<ast::NodeId> closureValueCallArguments;
  // Two-statement existential-call shape: a leading existential-initialized
  // local whose initializer is a direct call returning the existential type,
  // passed as the sole argument of a returned direct free-function call:
  // `let a: dyn I = makeExistential(); return f(a);`. No erasure is needed:
  // the call already produces the existential fat-pointer carrier.
  bool returnsDirectExistentialCall = false;
  bool returnsLocalBorrow = false;
  zc::Maybe<ast::NodeId> unsafeBlock;
  bool isConditional = false;
  // Leading scalar-local bindings plus a trailing comparison conditional:
  // `let id = <literal | parameter | earlier local>; ...; if (a CMP b) { return
  // <literal>; } else { return <literal>; }` with one or more leading bindings.
  // Per-binding layout is derived on demand via leadingLocalConditionalShape.
  bool isLeadingLocalConditional = false;
  ast::NodeId condition;
  // When the condition is an `a CMP b` relational comparison, the condition node
  // is a BinaryExpr and these hold its two operands. Each operand is either an
  // IdentExpr parameter reference or a scalar literal; the two literal flags
  // record which. At least one operand is a parameter.
  bool conditionIsEquality = false;
  ast::NodeId conditionLeft;
  ast::NodeId conditionRight;
  bool conditionLeftIsLiteral = false;
  bool conditionRightIsLiteral = false;
  // When one comparison operand is itself a one-level arithmetic binary (e.g.
  // `a + 1 < 5`), the corresponding flag is set and these fields carry the
  // arithmetic operator's two leaf operands. The HIR builder synthesizes one
  // leading local binding for the arithmetic result, then compares that local.
  bool conditionLeftIsNestedArithmetic = false;
  bool conditionRightIsNestedArithmetic = false;
  ast::NodeId nestedArithmeticLeft;
  ast::NodeId nestedArithmeticRight;
  bool nestedArithmeticLeftIsLiteral = false;
  bool nestedArithmeticRightIsLiteral = false;
  // When the condition is a unary `!x` expression, the condition node is a
  // UnaryExpression and this holds its operand. The operand is an IdentExpr
  // parameter reference or a scalar literal. The HIR builder desugars the
  // unary to an equivalent equality comparison, reusing the comparison
  // condition path.
  bool conditionIsUnary = false;
  ast::NodeId conditionUnaryOperand;
  bool conditionUnaryOperandIsLiteral = false;
  // When the condition is a bare bool identifier (a parameter or local
  // reference), the HIR builder desugars it to `c == true`, reusing the
  // comparison condition path. The condition node is the IdentExpr; the
  // synthetic true operand has no AST node and carries no checker fact.
  bool conditionIsBoolReference = false;
  // When the condition is a bare bool literal (`if (true)` / `if (false)`), the
  // builder desugars it to `<literal> == true`, the same path the bool
  // reference takes. The literal carries a checker literal fact, so the
  // comparison folds through the ordinary constant path.
  bool conditionIsBoolLiteral = false;
  // When the condition is a direct call expression (`if (f(args))`), the
  // condition node is a CallExpression and this flag is set. The HIR builder
  // resolves the checked call fact and lowers the call result as the
  // conditional discriminant. The callee is an IdentExpr naming a free
  // function; every argument is a scalar literal or an identifier.
  bool conditionIsCall = false;
  ast::NodeId thenReturnValue;
  ast::NodeId elseReturnValue;
  // When the body is a single `return <BinaryExpr comparison>` of two same-typed
  // scalar operands, `shape.value` is the BinaryExpr node and these hold its two
  // operands. Each operand is an IdentExpr parameter reference or a scalar
  // literal; at least one is a parameter. The selected relational operator comes
  // from the checked comparison call fact, not from the shape.
  bool returnsComparison = false;
  ast::NodeId comparisonLeft;
  ast::NodeId comparisonRight;
  bool comparisonLeftIsLiteral = false;
  bool comparisonRightIsLiteral = false;
  // When the body is a single `return <UnaryExpression>` of one scalar operand,
  // `shape.value` is the UnaryExpression node and these hold its operand. The
  // operand is an IdentExpr parameter reference or a scalar literal. The
  // selected unary operator comes from the checked call fact, not from the
  // shape. The HIR builder desugars the unary operation to an equivalent binary
  // operation, reusing the comparison-return materialization path.
  bool returnsUnary = false;
  ast::NodeId unaryOperand;
  bool unaryOperandIsLiteral = false;
  // Single-statement raw-pointer dereference return: `return unsafe { *ptr };`
  // where `ptr` is a `*const T` or `*mut T` parameter. The return value is a
  // UnaryExpression with the Deref operator; the operand is an IdentExpr
  // parameter reference. The HIR builder lowers it to a
  // HirParameterReferenceExpression wrapped in a HirUnsafeBlockExpression.
  bool returnsRawDereference = false;
  ast::NodeId rawDereferenceOperand;
  // Two-statement raw-pointer write-read shape:
  // `unsafe { *ptr = <literal>; }; return unsafe { *ptr };` where `ptr` is a
  // `*mut T` parameter. The leading statement is an ExpressionStatement
  // wrapping an UnsafeBlockExpr whose tail expression is an AssignmentExpr
  // with a Deref unary target and a scalar-literal value. The trailing return
  // reuses the raw-deref-return fields (returnsRawDereference,
  // rawDereferenceOperand, unsafeBlock). These fields carry the write details.
  bool writesRawDereference = false;
  ast::NodeId rawDereferenceWriteStatement;
  ast::NodeId rawDereferenceWriteAssignment;
  ast::NodeId rawDereferenceWriteValue;
  ast::NodeId rawDereferenceWriteUnsafeBlock;
  // When the body is a single `return "a" + "b"` of two string literals, the
  // body checker folds the concatenation to a string constant at compile time.
  // `shape.value` is the BinaryExpr node; the builder looks up its checked
  // literal fact and lowers the return to a scalar literal, reusing the
  // string-literal-return path.
  bool returnsFoldedStringConcat = false;
  // A `return <int-literal> <op> <int-literal>` whose value the body checker
  // folded to an integer literal fact for the binary node.
  bool returnsFoldedLiteralArithmetic = false;
  // A single `return <op> <int-literal>;` for an integer unary operator
  // (`-1`, `+42`, `~5`). The body checker folds the operation to an integer
  // literal fact for the unary node, so the builder lowers the return to that
  // scalar constant. The reference-operand spelling keeps `returnsUnary`.
  bool returnsFoldedLiteralUnary = false;
  // When the body is a single `return <float-literal> as <integer-primitive>;`,
  // the body checker folds the cast to an integer constant at compile time.
  // `shape.value` is the CastExpression node; the builder looks up its checked
  // literal fact and lowers the return to a scalar literal, reusing the
  // literal-return path.
  bool returnsFoldedFloatCast = false;
  // Two-statement array-index fold shape: a leading array-literal-initialized
  // local (`let a: [T; N] = [e0, ..];`) followed by `return a[k];` where `k`
  // is a constant integer index. The body checker folds the index read to the
  // selected element at compile time, so the builder looks up the checked
  // literal fact on the IndexExpression node and lowers the return to a scalar
  // literal, reusing the literal-return path. `shape.value` is the
  // IndexExpression node; `localReference` is the base IdentExpr.
  bool returnsArrayIndexFold = false;
  // Two-statement length fold shape: a leading array-literal- or
  // string-literal-initialized local (`let a: [T; N] = [e0, ..];` /
  // `let s = "text";`) followed by `return a.length;` / `return s.length;`.
  // The body checker folds the length read to the array's fixed element count
  // or the string's UTF-8 byte length at compile time, so the builder looks up
  // the checked literal fact on the MemberExpression node and lowers the
  // return to a scalar literal, reusing the literal-return path.
  // `shape.value` is the MemberExpression node; `localReference` is the base
  // IdentExpr.
  bool returnsLengthFold = false;
  // Single-statement shared-receiver method shape:
  // `return this.<field> OP <scalar literal>;` (or the mirrored operand order)
  // reading the field through the implicit receiver with one field projection.
  // There are no ordinary parameters. The non-field operand must be a scalar
  // literal; parameter and nested operands keep their own shapes.
  bool returnsReceiverFieldArithmetic = false;
  ast::NodeId loopCondition{};
  ast::NodeId loopStatement{};
  // Loop-body composite shape: a leading `mut` local declaration, an admitted
  // `while` whose body writes that local, and a trailing local return. Reuses
  // the mut-local fields (localPattern, localInitializer, localWrites,
  // localReference, returnsLocal) and adds only the loop discriminator, the loop
  // condition node, and the loop statement node.
  bool isLoopBody = false;
  // True when the loop-body composite's loop statement is a `do { <body> }
  // while (<cond>);` rather than a `while`. The condition is a binary
  // comparison (ident/literal operands) or a bare identifier, and the CFG is
  // body-before-condition. The loop condition and statement nodes reuse
  // `loopCondition` and `loopStatement`.
  bool isDoWhileLoopBody = false;
  // Conditional-local-write diamond shape: a leading initializer-less local
  // binding, a statement-level if/else whose two arms each contain exactly
  // one plain assignment to that binding, and a trailing local return. The
  // condition (`conditionalCondition`) is a bare bool parameter or a foldable
  // scalar comparison; the two arm assignment nodes and their value nodes are
  // carried separately from the flat `localWrites` list.
  bool isConditionalLocalWrite = false;
  // The binding this diamond writes already has an initializer, so the arm
  // writes are Overwrite rather than Initialize. The late-init form (no
  // initializer) keeps the Initialize contract the definite-assignment rail
  // verifies.
  bool conditionalLocalWriteOverwrites = false;
  ast::NodeId conditionalStatement{};
  ast::NodeId conditionalCondition{};
  ast::NodeId thenAssignment{};
  ast::NodeId thenValue{};
  ast::NodeId elseAssignment{};
  ast::NodeId elseValue{};
  // Error-preserving diamond: an arm block may be empty, meaning the target is
  // not initialized on that path. The body still lowers to a four-block CFG so
  // the ownership rail emits ZOM4093 at the join read. Exactly one arm may be
  // missing (both empty never initializes the target).
  bool thenArmMissing = false;
  bool elseArmMissing = false;
  // Loop-body composite: when the loop body's trailing statement is a
  // `break;` or `continue;` (labeled or unlabeled), these record its AST
  // node (empty otherwise). At most one is set; both are empty when the body
  // ends with a write, so the back-edge falls through to the header.
  // `localWrites` covers only the write prefix, excluding the trailing
  // break/continue.
  ast::NodeId loopBodyBreak{};
  ast::NodeId loopBodyContinue{};
  // For-loop shape: a C-style `for (let id = <lit>; <ident> <cmp> <lit>;
  // <ident> = <binary>) {}` followed by a scalar return. The for-loop
  // desugars to a leading local binding plus a loop whose condition is the
  // comparison and whose body is the update write. The init, cond, update,
  // and body AST nodes are carried for the builder.
  bool isForLoop = false;
  ast::NodeId forLoopInit{};
  ast::NodeId forLoopCond{};
  ast::NodeId forLoopUpdate{};
  ast::NodeId forLoopBody{};
  // The ForStmt node itself, carried for the loop source span.
  ast::NodeId forLoopStatement{};
  // When the for-loop is wrapped in a LabeledStatement, this carries the
  // LabeledStatement AST node (empty otherwise). The HIR builder reads the
  // label and pushes a LoopContext with it for break/continue resolution.
  ast::NodeId forLoopLabeledStatement{};
  // For-loop accumulator shape: N leading scalar `mut` accumulator locals, a
  // C-style `for` loop whose body writes each accumulator, and a trailing
  // `return <accumulator-local>;`. Reuses the for-loop fields. The accumulator
  // patterns, their scalar-literal initializers, and the body write AST nodes
  // are carried for the builder. The return names the first accumulator.
  bool isForLoopAccumulator = false;
  zc::Vector<ast::NodeId> forLoopAccumulatorPatterns;
  zc::Vector<ast::NodeId> forLoopAccumulatorInitializers;
  zc::Vector<ast::NodeId> forLoopBodyWrites;
  // For-loop accumulator composite: when the loop body's trailing statement is
  // a `break;` or `continue;` (labeled or unlabeled), these record its AST
  // node (empty otherwise). At most one is set; both are empty when the body
  // ends with a write, so the back-edge falls through to the header.
  // `forLoopBodyWrites` covers only the write prefix, excluding the trailing
  // break/continue.
  ast::NodeId forLoopBodyBreak{};
  ast::NodeId forLoopBodyContinue{};
  // For-loop accumulator if-guarded break: when the loop body's first statement
  // is `if (<cond>) { break; }`, this records the condition comparison AST node
  // (empty otherwise). The guard evaluates before the accumulator writes in
  // source order, so the builder resolves it to a break-condition comparison
  // and the MIR builder lowers a guard block. `forLoopBodyWrites` covers only
  // the write suffix, excluding the leading guarded break.
  ast::NodeId forLoopBodyBreakCondition{};
  // Nested for-loop accumulator shape: N leading scalar `mut` accumulator
  // locals, an outer C-style `for` loop whose sole body statement is an inner
  // C-style `for` loop that writes each accumulator, and a trailing
  // `return <accumulator-local>;`. The outer loop reuses the for-loop fields
  // (forLoopInit, forLoopCond, forLoopUpdate, forLoopBody, forLoopStatement);
  // the inner loop nodes are carried here. The accumulator patterns,
  // initializers, and body writes reuse the forLoopAccumulator* fields.
  bool isNestedForLoopAccumulator = false;
  ast::NodeId nestedForLoopInnerInit{};
  ast::NodeId nestedForLoopInnerCond{};
  ast::NodeId nestedForLoopInnerUpdate{};
  ast::NodeId nestedForLoopInnerBody{};
  ast::NodeId nestedForLoopInnerStatement{};
  // Nested for-loop accumulator: when the inner loop body's trailing statement
  // is a `break;` or `continue;` (labeled or unlabeled), these record its AST
  // node (empty otherwise). At most one is set; both are empty when the inner
  // body ends with a write, so the back-edge falls through to the inner header.
  ast::NodeId nestedForLoopInnerBreak{};
  ast::NodeId nestedForLoopInnerContinue{};
  // For-in loop accumulator shape: N leading scalar `mut` accumulator locals,
  // a `for (let x in [<lit>, ...]) { <accumulator-write> }` loop whose body
  // writes each accumulator using the loop binding, and a trailing
  // `return <accumulator-local>;`. The loop is unrolled at compile time: each
  // array element literal is substituted for the binding in the body write
  // template, producing N sequential writes. The accumulator patterns, their
  // scalar-literal initializers, the binding pattern, the array literal
  // collection, and the body write AST nodes are carried for the builder.
  bool isForInLoopAccumulator = false;
  zc::Vector<ast::NodeId> forInAccumulatorPatterns;
  zc::Vector<ast::NodeId> forInAccumulatorInitializers;
  ast::NodeId forInBindingPattern{};
  ast::NodeId forInCollection{};
  zc::Vector<ast::NodeId> forInBodyWrites;
  ast::NodeId forInLoopStatement{};
  // Void mutating-method shape: the sole statement is
  // `this.<field> = <ordinary-parameter>;` with no return. The callable result
  // is Unit; there is no return statement or return value. The write statement,
  // its assignment, and the parameter RHS reuse receiverWriteStatement,
  // receiverWriteAssignment, and receiverWriteValue.
  bool isVoidBody = false;
  // True in a void body when the sole write RHS is an ordinary parameter
  // reference (IdentExpr) rather than a scalar literal. Resolving it to the
  // parameter is a builder decision; shape only records the structure.
  bool voidWriteValueIsParameter = false;
  // Destructor empty-body shape: `deinit() { }` with zero statements. The
  // callable result is Unit; there is no return statement, return value,
  // receiver, or ordinary parameters. The body block is carried for the
  // per-node correspondence validator.
  bool isEmptyBody = false;
  // Destructor void-let-body shape: `deinit() { let x: T = <scalar-literal>;
  // ... }` with one or more scalar-let statements. The callable result is
  // Unit; there is no return statement or return value. Each let statement,
  // its binding pattern, and its scalar-literal initializer are carried for
  // the builder and the per-node correspondence validator.
  bool isVoidLetBody = false;
  zc::Vector<VoidLetBinding> voidLetBindings;
  // Destructor field-write-body shape: `deinit() { this.<field> =
  // <scalar-literal>; }` with exactly one statement. The callable result is
  // Unit; there is no return statement or return value. The write statement,
  // its assignment, and the scalar-literal RHS reuse receiverWriteStatement,
  // receiverWriteAssignment, and receiverWriteValue. The store is dead-folded
  // by the HIR builder when the destructor is never called.
  bool isDestructorFieldWriteBody = false;
  // Destructor method-call-body shape: `deinit() { this.<method>(); }` with
  // exactly one statement. The callable result is Unit; there is no return
  // statement or return value. The call is dead-folded by the HIR builder
  // when the destructor is never called.
  bool isDestructorMethodCallBody = false;
  // Function shape: a leading aggregate-initialized owner local, one discarded
  // receiver-call expression statement on that local, and a trailing
  // `return <owner-local>.<method>(...);`. This slice admits exactly one
  // intermediate statement (three statements total). The statement node is
  // carried; the trailing return routes through returnsReceiverCall.
  bool hasDiscardedReceiverCallStatement = false;
  ast::NodeId discardedCallStatement;
  // Match-return shape: a single `match (b) { when true => return <lit>; when
  // false => return <lit>; }` statement. The scrutinee is a bare identifier
  // (a bool parameter reference); the two arms tail-return scalar literals.
  // One arm may instead be a `default` (wildcard) arm covering the remaining
  // bool value. The HIR builder lowers this to the same conditional path as a
  // bare-parameter `if`, reusing `condition` (the scrutinee),
  // `thenReturnValue` (the true arm's return value), and `elseReturnValue`
  // (the false arm's). `matchStatement` carries the MatchStmt node for the
  // conditional source span.
  bool isMatchReturn = false;
  ast::NodeId matchStatement;
  // True when at least one arm body leads with `let` bindings ahead of its
  // tail return. Those bindings hoist into the leading-local conditional
  // carrier: the HIR builder lowers them as ordinary function-level locals
  // ahead of the synthesized conditional. This is observationally identical
  // because every hoisted binding is a pure scalar initializer, and a guard is
  // not admitted (the guard left-fold already consumes the scrutinee). The
  // match then lowers through the leading-local conditional strategy, and the
  // scrutinee is classified as a bare bool reference.
  bool matchArmHasBindings = false;
  // True when the match-return shape has a default (wildcard) arm instead of
  // a second literal arm. The default arm produces one fewer pattern-literal
  // fact, which the count equations must subtract.
  bool matchHasDefaultArm = false;
  // True when the match-return shape is an integer match with one literal
  // pattern arm and one default arm. The HIR builder lowers this to the
  // equality conditional path, synthesizing `scrutinee == literal` without
  // an AST BinaryExpr node. `matchEqualityLiteral` carries the pattern
  // literal node so the builder can read its checked literal fact.
  bool isMatchEquality = false;
  ast::NodeId matchEqualityLiteral{};
  // True when the match-return shape is an integer match with two or more
  // literal pattern arms and one default arm. The HIR builder lowers this to
  // a chained conditional: `if scrutinee == lit0 then val0 else if scrutinee
  // == lit1 then val1 ... else defaultValue`. Each entry in
  // `matchChainedLiterals` carries the pattern literal node (for the builder
  // to read its checked literal fact) and the corresponding entry in
  // `matchChainedThenValues` carries that arm's return value.
  // `matchChainedElseValue` carries the default arm's return value.
  bool isMatchChainedEquality = false;
  zc::Vector<ast::NodeId> matchChainedLiterals;
  zc::Vector<ast::NodeId> matchChainedThenValues;
  ast::NodeId matchChainedElseValue{};
  // True when the match-return shape is an enum match with N (>= 2)
  // unit-variant pattern arms. Two arms lower to the equality conditional
  // path; three or more lower to the chained conditional path with the last
  // arm as the else branch. `matchEqualityLiteral` carries the first
  // EnumPattern node (two-arm case) so the builder can read its checked
  // literal fact (the variant discriminant); `matchChainedLiterals` carries
  // the first N-1 EnumPattern nodes (chained case).
  bool isMatchEnum = false;
  // True when the match-return shape is an enum destructure with N (>= 2)
  // tuple-variant pattern arms, each returning the pattern binding directly.
  // The HIR builder synthesizes discriminant comparison + downcast + field
  // extraction for each arm. `matchDestructureBindings` carries the
  // IdentifierPattern node for each arm (parallel to enumPatternNodes) so the
  // builder can resolve the binding to a local.
  bool isMatchEnumDestructure = false;
  zc::Vector<ast::NodeId> matchDestructureBindings;
  // True when the match-return shape has a guard on the literal (then) arm.
  // The guard is a single binary expression whose one operand is a bare
  // identifier (a parameter reference) and whose other operand is a scalar
  // literal. The HIR builder lowers the match to a conjunctive condition
  // (scrutinee AND guard) keeping the four-block diamond CFG, so the guard
  // node is carried for the builder to read its checked call and node-type
  // facts. Only bool-literal matches admit a guard; integer matches do not.
  bool hasMatchGuard = false;
  ast::NodeId matchGuard{};
  // RFC 0060 R2 W6 combined spawn-join caller: a leading owner-local seed let,
  // a keyword `spawn` handle let, a method-form `join` answer let, and a
  // trailing local-reference return. The HIR builder's task branch owns the
  // lowering; this flag only routes the otherwise-unclassified four-statement
  // body through that branch with body/return/value populated.
  bool isCombinedTaskSpawnJoin = false;
};

zc::Maybe<ast::NodeId> statementItem(const ast::Tree& tree, ast::NodeId statement);

/// \brief Extracts the single VariableDeclarator from a let statement.
/// Returns none when the statement is not a let with exactly one declarator.
zc::Maybe<ast::NodeId> localDeclarator(const ast::Tree& tree, ast::NodeId statement);

zc::Maybe<ast::NodeId> reborrowReference(const ast::Tree& tree, ast::NodeId expression);

// Classifies a function body as the sequential N-local shape: N (>= 2) leading
// `let id: T = <literal | aggregate | identifier>;` statements followed by a
// single `return <identifier>;`. Each identifier initializer names an earlier
// local or a parameter; the return names one of the locals or a parameter.
// Returns none for any other body. The result is recomputed from the AST wher-
// ever the per-binding layout is needed, keeping FunctionReturnShape copyable
// and guaranteeing the producer and verifiers derive one identical layout.
zc::Maybe<SequentialLocalShape> sequentialLocalShape(const ast::Tree& tree, ast::NodeId body);

// Computes the backward-liveness dead set for a sequential-local shape. A
// binding is live when it is the returned local or is referenced (directly or
// transitively) by a live binding's initializer. Every other binding is dead:
// it is written but never read, so skipping it during lowering changes no
// observable value. The returned vector has one entry per shape binding.
zc::Vector<bool> deadSequentialBindings(const ast::Tree& tree, const SequentialLocalShape& shape);

// Restricts `dead` to the erasure cone: a dead binding is removed only when its
// initializer is one of `erasedInitializers` (an admitted dead-erase coercion
// site) or it is referenced (transitively) by a removed binding. Unrelated dead
// scalar locals stay in the shape so ordinary sequential-local bodies lower
// unchanged. A removed binding that is still referenced by a kept binding is
// kept instead (and its references with it), so the remap is always
// well-defined; such a shape is rejected downstream by the LIR slice. The
// returned vector has one entry per shape binding.
zc::Vector<bool> erasureRelatedDeadBindings(const ast::Tree& tree,
                                            const SequentialLocalShape& shape,
                                            const zc::Vector<bool>& dead,
                                            const zc::Vector<ast::NodeId>& erasedInitializers);

// Returns a copy of `shape` with the bindings flagged in `removed` dropped and
// every binding-index field (LocalReference, binary/unary/ternary operands,
// returnsLocal) remapped to the filtered binding order. A kept binding never
// references a removed one, so the remap is always well-defined. The caller
// must reject the result when it carries fewer than two bindings, since the
// MIR sequential-local-return classifier requires at least two statements.
SequentialLocalShape filterDeadSequentialBindings(const SequentialLocalShape& shape,
                                                  const zc::Vector<bool>& removed);

// Classifies a function body as K (>= 1) leading scalar `let` bindings followed
// by one explicit-else `if` whose relational comparison condition reads
// identifier or literal operands and whose two arms tail-return scalar
// literals. Binding initializers are scalar literals, parameter references, or
// references to earlier bindings. Returns none for every other body.
zc::Maybe<LeadingLocalConditionalShape> leadingLocalConditionalShape(const ast::Tree& tree,
                                                                     ast::NodeId body);

/// \brief Tree-only classifier for the four-statement combined keyword-spawn
/// plus method-join caller (`let seed = <lit>; let h = spawn f(seed);
/// let a = h.join(); return a;`). Returns none for every other body.
zc::Maybe<FunctionReturnShape> combinedTaskSpawnJoinShape(const ast::Tree& tree, ast::NodeId body,
                                                          const ast::NodeList& statements);

zc::Maybe<FunctionReturnShape> functionReturnShape(const ast::Tree& tree,
                                                   const ast::Node& function);

}  // namespace detail
}  // namespace zomlang::compiler::hir
