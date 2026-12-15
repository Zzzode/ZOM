// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/operator-kind.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;
using checked::ErrorUnionShapeOrigin;

size_t countOrigins(const checked::VerifiedCheckedFacts& facts, ErrorUnionShapeOrigin origin) {
  size_t count = 0;
  for (const auto& entry : facts.errorUnionShapes().entries()) {
    if (entry.value.origin == origin) ++count;
  }
  return count;
}

void expectSingleBodyCode(zc::StringPtr source, checked::CheckerErrorId code) {
  PrimitiveBinaryFixture fixture(source);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>(), source);
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1, source);
  ZC_EXPECT(rejection.failures[0].diagnostic == code, source);
}

ZC_TEST("ErrorFlow.OriginTagsMatchChapterElevenContract") {
  ZC_EXPECT(static_cast<uint8_t>(ErrorUnionShapeOrigin::RaisingCall) == 0x01);
  ZC_EXPECT(static_cast<uint8_t>(ErrorUnionShapeOrigin::BindingFlow) == 0x02);
  ZC_EXPECT(static_cast<uint8_t>(ErrorUnionShapeOrigin::ControlFlowJoin) == 0x03);
  ZC_EXPECT(static_cast<uint8_t>(ErrorUnionShapeOrigin::Coercion) == 0x04);
}

ZC_TEST("ErrorFlow.RaisingCallPublishesSuccessResidualRole") {
  PrimitiveBinaryFixture fixture(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry() -> i32 raises E { return fetch()?!; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::RaisingCall) >= 1);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  bool matched = false;
  for (const auto& entry : facts.errorUnionShapes().entries()) {
    const auto& shape = entry.value;
    if (shape.origin != ErrorUnionShapeOrigin::RaisingCall) continue;
    if (shape.successType == i32) matched = true;
  }
  ZC_EXPECT(matched);
  ZC_REQUIRE(facts.errorOperators().entries().size() == 1);
  ZC_EXPECT(facts.errorOperators().entries()[0].value.kind ==
            checked::ErrorOperatorKind::Propagate);
}

ZC_TEST("ErrorFlow.BindingFlowPreservesRoleThroughLetAndRead") {
  PrimitiveBinaryFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str {\n"
      "  let x = fetch();\n"
      "  return x?!;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::RaisingCall) >= 1);
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::BindingFlow) >= 1);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto str = fixture.primitive(type::semantic::PrimitiveKind::Str);
  bool bindingMatched = false;
  for (const auto& entry : facts.errorUnionShapes().entries()) {
    const auto& shape = entry.value;
    if (shape.origin != ErrorUnionShapeOrigin::BindingFlow) continue;
    if (shape.successType == i32 && shape.residualType == str) bindingMatched = true;
  }
  ZC_EXPECT(bindingMatched);
}

ZC_TEST("ErrorFlow.ParenthesesPreserveTheRole") {
  // Parentheses are AST-transparent in ZOM; the postfix operand is the call
  // node itself, so the RaisingCall role is found through the grouping.
  PrimitiveBinaryFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str { return (fetch())?!; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.errorOperators().entries().size() == 1);
}

ZC_TEST("ErrorFlow.ControlFlowJoinPreservesMatchingTernaryRoles") {
  PrimitiveBinaryFixture fixture(
      "fn fetchA() -> i32 raises str { return 1; }\n"
      "fn fetchB() -> i32 raises str { return 2; }\n"
      "fn entry(flag: bool) -> i32 raises str {\n"
      "  let x = flag ? fetchA() : fetchB();\n"
      "  return x?!;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::ControlFlowJoin) >= 1);
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::BindingFlow) >= 1);
}

ZC_TEST("ErrorFlow.ControlFlowJoinPreservesMatchingMatchRoles") {
  PrimitiveBinaryFixture fixture(
      "fn fetchA() -> i32 raises str { return 1; }\n"
      "fn fetchB() -> i32 raises str { return 2; }\n"
      "fn entry(flag: bool) -> i32 raises str {\n"
      "  let x = match (flag) {\n"
      "    when true => fetchA();\n"
      "    when false => fetchB();\n"
      "  };\n"
      "  return x?!;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::ControlFlowJoin) >= 1);
}

ZC_TEST("ErrorFlow.ControlFlowJoinDropsConflictingRoles") {
  // The two branches have the same canonical union type but opposite
  // success/residual decompositions. The join must not retain a role, so the
  // later propagation reports ZOM4032.
  expectSingleBodyCode(
      "fn fetchI32() -> i32 raises str { return 1; }\n"
      "fn fetchStr() -> str raises i32 { return \"x\"; }\n"
      "fn entry(flag: bool) -> i32 {\n"
      "  let x = flag ? fetchI32() : fetchStr();\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());
}

ZC_TEST("ErrorFlow.BindingFlowClearsOnUnrelatedUnionWrite") {
  // The parameter union has no role. Assigning it to the role-bearing local
  // clears the role, so the subsequent `?!` is ZOM4032.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E) -> i32 {\n"
      "  mut x = fetch();\n"
      "  x = extra;\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());
}

ZC_TEST("ErrorFlow.BindingFlowClearsOnConflictingRoleWrite") {
  expectSingleBodyCode(
      "fn fetchI32() -> i32 raises str { return 1; }\n"
      "fn fetchStr() -> str raises i32 { return \"x\"; }\n"
      "fn entry() -> i32 {\n"
      "  mut x = fetchI32();\n"
      "  x = fetchStr();\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());
}

ZC_TEST("ErrorFlow.AssignmentLhsDoesNotPublishBindingFlow") {
  PrimitiveBinaryFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str {\n"
      "  mut x = fetch();\n"
      "  x = fetch();\n"
      "  return x?!;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& tree = fixture.tree();
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return;
    const ast::NodeId lhs(syntax.payload.words[ast::kAssignmentExprLhsWord]);
    if (!tree.contains(lhs) || tree.node(lhs).kind != ast::SyntaxKind::IdentExpr) return;
    // A write target must never carry a BindingFlow role fact.
    ZC_EXPECT(facts.errorUnionShapes().entryFor(lhs) == zc::none);
  });
}

ZC_TEST("ErrorFlow.RaisesReturnAcceptsSuccessResidualBranchAndRoleUnion") {
  PrimitiveBinaryFixture success(
      "error E {}\n"
      "fn f() -> i32 raises E { return 42; }\n"_zc);
  ZC_EXPECT(success.runBodyChecker().is<checked::CheckedFactsCandidate>());

  PrimitiveBinaryFixture residual(
      "error E {}\n"
      "fn f() -> i32 raises E { return E{}; }\n"_zc);
  ZC_EXPECT(residual.runBodyChecker().is<checked::CheckedFactsCandidate>());

  PrimitiveBinaryFixture unionBranch(
      "error E1 {}\n"
      "error E2 {}\n"
      "fn f() -> i32 raises E1 | E2 { return E1{}; }\n"_zc);
  ZC_EXPECT(unionBranch.runBodyChecker().is<checked::CheckedFactsCandidate>());

  PrimitiveBinaryFixture roleUnion(
      "error E {}\n"
      "fn g() -> i32 raises E { return 42; }\n"
      "fn f() -> i32 raises E { return g(); }\n"_zc);
  ZC_EXPECT(roleUnion.runBodyChecker().is<checked::CheckedFactsCandidate>());
}

// Function bodies use explicit `return` (the grammar terminates expression
// statements with ';'). A nested `scope` block's final expression is the
// scope value, not the enclosing function's return tail; it only propagates
// the error-union role (covered by ScopeAndUnsafeTailPropagateRole).
ZC_TEST("ErrorFlow.ScopeTailIsAcceptedAsAValue") {
  PrimitiveBinaryFixture residualTail(
      "error E {}\n"
      "fn f() -> i32 raises E {\n"
      "  scope { E{} };\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_EXPECT(residualTail.runBodyChecker().is<checked::CheckedFactsCandidate>());

  PrimitiveBinaryFixture roleTail(
      "error E {}\n"
      "fn g() -> i32 raises E { return 42; }\n"
      "fn f() -> i32 raises E {\n"
      "  scope { g() };\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_EXPECT(roleTail.runBodyChecker().is<checked::CheckedFactsCandidate>());
}

ZC_TEST("ErrorFlow.RaisesReturnRejectsUnmatchedTypeWithZOM4009") {
  expectSingleBodyCode(
      "error E {}\n"
      "fn f() -> i32 raises E { return true; }\n"_zc,
      checked::CheckerErrorId::TypeCheckerTypeMismatch());
  expectSingleBodyCode(
      "error E {}\n"
      "error Other {}\n"
      "fn f() -> i32 raises E { return Other{}; }\n"_zc,
      checked::CheckerErrorId::TypeCheckerTypeMismatch());
  // An ordinary union value with no error-union role is not a legal return.
  expectSingleBodyCode(
      "error E {}\n"
      "fn f(u: i32 | E) -> i32 raises E { return u; }\n"_zc,
      checked::CheckerErrorId::TypeCheckerTypeMismatch());
  // A role whose success/residual decomposition is reversed is not accepted
  // for a callable expecting success i32 and residual E.
  expectSingleBodyCode(
      "error E {}\n"
      "fn g() -> str raises i32 { return \"x\"; }\n"
      "fn f() -> i32 raises E { return g(); }\n"_zc,
      checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

// A final expression inside a nested scope/unsafe block is that block's value,
// not the enclosing function's return tail. It must not trigger ZOM4009.
ZC_TEST("ErrorFlow.NestedBlockTailDoesNotCrossCheckReturnContract") {
  PrimitiveBinaryFixture scopeBool(
      "error E {}\n"
      "fn f() -> i32 raises E {\n"
      "  let ok: bool = scope { true };\n"
      "  if (ok) { return 1; }\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_EXPECT(scopeBool.runBodyChecker().is<checked::CheckedFactsCandidate>());

  PrimitiveBinaryFixture unsafeBool(
      "error E {}\n"
      "fn f() -> i32 raises E {\n"
      "  let ok: bool = unsafe { true };\n"
      "  if (ok) { return 1; }\n"
      "  return 0;\n"
      "}\n"_zc);
  ZC_EXPECT(unsafeBool.runBodyChecker().is<checked::CheckedFactsCandidate>());
}

// A role flows through a scope/unsafe block tail so the block expression and a
// binding initialized from it remain usable with ?!.
ZC_TEST("ErrorFlow.ScopeAndUnsafeTailPropagateRole") {
  PrimitiveBinaryFixture scopeBind(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry() -> i32 raises E {\n"
      "  let x = scope { fetch() };\n"
      "  return x?!;\n"
      "}\n"_zc);
  const auto& scopeFacts = scopeBind.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(scopeFacts, ErrorUnionShapeOrigin::Coercion) >= 1);
  ZC_EXPECT(scopeFacts.errorOperators().entries().size() == 1);

  PrimitiveBinaryFixture scopeReturn(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry() -> i32 raises E { return scope { fetch() }; }\n"_zc);
  ZC_EXPECT(scopeReturn.runBodyChecker().is<checked::CheckedFactsCandidate>());
}

// Branch/loop role joins must be sound: a role is kept only when every edge
// preserves the identical (success, residual) triple.
ZC_TEST("ErrorFlow.ControlFlowRoleIntersection") {
  // One-sided assignment from a non-role union: the no-else edge keeps the
  // pre-loop/pre-branch absence, so after the if the role is cleared.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = extra;\n"
      "  if (flag) { x = fetch(); }\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // then clears, else restores the role: intersection drops it.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = fetch();\n"
      "  if (flag) { x = extra; } else { x = fetch(); }\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // A loop back-edge may observe a cleared role; the read inside the body
  // must already be rejected.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = fetch();\n"
      "  while (flag) { let y = x?!; x = extra; }\n"
      "  return 0;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // A loop that never assigns the read local preserves the role after it.
  PrimitiveBinaryFixture loopPreserves(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(flag: bool) -> i32 raises E {\n"
      "  let x = fetch();\n"
      "  while (flag) { let y = 1; }\n"
      "  return x?!;\n"
      "}\n"_zc);
  ZC_EXPECT(loopPreserves.runBodyChecker().is<checked::CheckedFactsCandidate>());

  // A role invented only inside a loop must not survive the zero-iteration
  // path.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = extra;\n"
      "  while (flag) { x = fetch(); }\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // Both branches assign the identical role: the join keeps it.
  PrimitiveBinaryFixture ifJoinKeeps(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(flag: bool) -> i32 raises E {\n"
      "  mut x = fetch();\n"
      "  if (flag) { x = fetch(); } else { x = fetch(); }\n"
      "  return x?!;\n"
      "}\n"_zc);
  ZC_EXPECT(ifJoinKeeps.runBodyChecker().is<checked::CheckedFactsCandidate>());
}

// Round-2 soundness regressions: a break path followed by a reassignment must
// not resurrect the role after the loop; expression branches and short-circuit
// operands must join assignment side effects.
ZC_TEST("ErrorFlow.LoopBreakAndExpressionBranchSideEffects") {
  // while + conditional break (clear) + fall-through reassignment.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool, cond: bool) -> i32 raises E {\n"
      "  mut x = fetch();\n"
      "  while (flag) {\n"
      "    if (cond) { x = extra; break; }\n"
      "    x = fetch();\n"
      "  }\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // Ternary arms assign conflicting roles through scope blocks.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = fetch();\n"
      "  let v = flag ? (scope { x = extra; 1 }) : (scope { x = fetch(); 2 });\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // One ternary arm assigns a role, the other does not.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = extra;\n"
      "  let v = flag ? (scope { x = fetch(); 1 }) : 2;\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // && right operand assigns conditionally.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = extra;\n"
      "  let v = flag && scope { x = fetch(); true };\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // || right operand assigns conditionally.
  expectSingleBodyCode(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(extra: i32 | E, flag: bool) -> i32 {\n"
      "  mut x = extra;\n"
      "  let v = flag || scope { x = fetch(); true };\n"
      "  return x?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateNonUnion());

  // Positive: both ternary arms assign the identical role; the join keeps it.
  PrimitiveBinaryFixture ternaryJoinKeeps(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(flag: bool) -> i32 raises E {\n"
      "  mut x = fetch();\n"
      "  let v = flag ? (scope { x = fetch(); 1 }) : (scope { x = fetch(); 2 });\n"
      "  return x?!;\n"
      "}\n"_zc);
  ZC_EXPECT(ternaryJoinKeeps.runBodyChecker().is<checked::CheckedFactsCandidate>());

  // A short-circuit operand without an assignment preserves the role.
  PrimitiveBinaryFixture logicalNoSideEffect(
      "error E {}\n"
      "fn fetch() -> i32 raises E { return 42; }\n"
      "fn entry(flag: bool) -> i32 raises E {\n"
      "  let x = fetch();\n"
      "  let v = flag && true;\n"
      "  return x?!;\n"
      "}\n"_zc);
  ZC_EXPECT(logicalNoSideEffect.runBodyChecker().is<checked::CheckedFactsCandidate>());
}

ZC_TEST("ErrorFlow.NonRaisesReturnKeepsStrictSuccessCheck") {
  expectSingleBodyCode("fn f() -> i32 { return true; }\n"_zc,
                       checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("ErrorFlow.PropagateDiagnosticsKeepCodes") {
  expectSingleBodyCode(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises());
  expectSingleBodyCode(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 raises bool { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises());
  expectSingleBodyCode(
      "error X {}\n"
      "fn f(x: i32) -> i32 raises X { return x?!; }\n"_zc,
      Error::ErrorPropagateNonUnion());
  expectSingleBodyCode("fn f() { let x: i32 = 1; let y: i32 = x!!; }\n"_zc,
                       Error::ErrorUnwrapNonUnion());
  // ZOM4025 keeps its ErrorOperator producer and primary span.
  const zc::StringPtr noRaises[] = {"str"_zc, "str"_zc};
  expectBodyFailure(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises(), Producer::ErrorOperator, "fetch()?!"_zc,
      zc::arrayPtr(noRaises));
}

ZC_TEST("ErrorFlow.RaisesConcreteMethodCallProducesRoleAndDiagnostics") {
  PrimitiveBinaryFixture fixture(
      "struct Box {\n"
      "  value: i32,\n"
      "  fn fetch(this) -> i32 raises str { return this.value; }\n"
      "}\n"
      "fn entry() -> i32 raises str {\n"
      "  let box = Box { value: 7 };\n"
      "  return box.fetch()?!;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::RaisingCall) >= 1);
  ZC_REQUIRE(facts.errorOperators().entries().size() == 1);

  expectSingleBodyCode(
      "struct Box {\n"
      "  fn fetch(this) -> i32 raises str { return 1; }\n"
      "}\n"
      "fn entry() -> i32 {\n"
      "  let box = Box {};\n"
      "  return box.fetch()?!;\n"
      "}\n"_zc,
      checked::CheckerErrorId::ErrorPropagateOutsideRaises());
}

ZC_TEST("ErrorFlow.RaisesFunctionValueCallProducesRole") {
  PrimitiveBinaryFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str {\n"
      "  let g = fetch;\n"
      "  return g()?!;\n"
      "}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(countOrigins(facts, ErrorUnionShapeOrigin::RaisingCall) >= 1);
  ZC_REQUIRE(facts.errorOperators().entries().size() == 1);
}

ZC_TEST("ErrorFlow.RaisesClosureCallRemainsFailClosed") {
  // Raising closures have no verified callable signature yet; the closure
  // capability gate must keep draining ZOM4099 until D2.
  expectSingleBodyCode(
      "fn f() -> i32 { let closure = () -> i32 raises i32 => 3; return closure(); }\n"_zc,
      checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("ErrorFlow.ErrorUnionEmptyFactoryUsesRegisteredCode") {
  PrimitiveBinaryFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises str { return fetch()?!; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.errorUnionShapes().size() != 0);
  const auto& span = facts.errorUnionShapes().entries()[0].value.sourceSpan;
  checked::CheckedNodeKey key{0, 0, span.clone()};
  detail::BodyProductionSite site{ast::NodeId(1), zc::mv(key),
                                  detail::CheckedFactGroup::ErrorOperator,
                                  detail::BodyProductionKind::ErrorOperator};
  auto rejection = detail::rejectErrorUnionEmpty(site, 0);
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == Error::ErrorUnionEmpty());
  ZC_EXPECT(rejection.failures[0].producer == Producer::ErrorOperator);
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
