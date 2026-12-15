// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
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
// statements with ';'). Block-expression contexts such as `scope` allow a
// final expression; the same relaxed contract applies to that tail.
ZC_TEST("ErrorFlow.BlockTailReturnContractAcceptsResidualAndRoleUnion") {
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
  expectSingleBodyCode(
      "error E {}\n"
      "fn f() -> i32 raises E { scope { true }; return 0; }\n"_zc,
      checked::CheckerErrorId::TypeCheckerTypeMismatch());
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
