// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/checker/operator-kind.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;

const checked::TypedCallFact& soleEqualityCall(const checked::VerifiedCheckedFacts& facts) {
  zc::Maybe<const checked::TypedCallFact&> found;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    ZC_REQUIRE(found == zc::none);
    found = entry.value;
  }
  ZC_IF_SOME(value, found) { return value; }
  ZC_FAIL_REQUIRE("expected exactly one primitive equality call fact");
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveEqualityCallFactForScalarParameters") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32, b: i32) -> bool { if (a == b) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.successType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_EXPECT(call.invocation.receiver == zc::none);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[0].parameterType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].parameterType == i32);

  bool binaryNodeIsBool = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == call.node) binaryNodeIsBool = entry.value == boolType;
  }
  ZC_EXPECT(binaryNodeIsBool);
}

ZC_TEST("PrimitiveBinaryOperation.ProjectsBinaryOperatorDispatchSite") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32, b: i32) -> bool { if (a == b) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  auto dispatch = fixture.buildDispatchFacts(facts);

  zc::Maybe<const dispatch::VerifiedDispatchFact&> primitive;
  for (const auto& fact : dispatch.facts()) {
    if (!fact.fact.target.variant().is<dispatch::PrimitiveTarget>()) continue;
    ZC_REQUIRE(primitive == zc::none);
    primitive = fact;
  }
  ZC_REQUIRE(primitive != zc::none);
  ZC_IF_SOME(value, primitive) {
    ZC_EXPECT(value.fact.target.variant().get<dispatch::PrimitiveTarget>().operation ==
              PrimitiveOperation::Eq);
    ZC_EXPECT(value.fact.arguments.size() == 2);
  }
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveOrderingCallFactForScalarParameters") {
  PrimitiveBinaryFixture fixture(
      "fn lt(a: i32, b: i32) -> bool { if (a < b) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.successType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.RejectsNonComparisonScalarBinaryOperation") {
  // An arithmetic result is not bool, so it cannot drive an `if` discriminant.
  // The arithmetic operator stays unsupported in condition position; the body
  // checker drains the free function body as ZOM4099 rather than a
  // missing-fact invariant.
  PrimitiveBinaryFixture fixture(
      "fn add(a: i32, b: i32) -> bool { if (a + b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("PrimitiveUnaryOperation.ReportsLogicalNotOnIntegerAsTypeError") {
  // `!a` on an integer operand is a type error: LogicalNot is defined for bool
  // only. The body checker reports ZOM4132 instead of draining as ZOM4099.
  PrimitiveBinaryFixture fixture("fn not(a: i32) -> bool { return !a; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::InvalidUnaryOperands());
}

ZC_TEST("ConditionalExpression.ReportsNonBoolConditionAsTypeError") {
  // A ternary whose condition is an integer reference is a type error: the
  // condition must have type bool. The body checker reports ZOM4045 instead of
  // draining as ZOM4099.
  PrimitiveBinaryFixture fixture("fn tern(a: i32) -> i32 { let x = a ? 1 : 2; return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::ConditionMustBeBool());
}

ZC_TEST("ConditionalExpression.ReportsMismatchedBranchTypesAsTypeError") {
  // A ternary whose two branches carry different types (i32 vs bool) is a type
  // error. The body checker reports ZOM4009 instead of draining as ZOM4099.
  PrimitiveBinaryFixture fixture(
      "fn tern(a: bool) -> i32 { let x = a ? 1 : true; return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("MatchExpression.ReportsNonBoolScrutineeAsTypeError") {
  // A boolean match whose scrutinee is an integer reference is a type error:
  // the scrutinee type must match the bool pattern type. The body checker
  // reports ZOM4133 instead of draining as ZOM4099.
  PrimitiveBinaryFixture fixture(
      "fn m(a: i32) -> i32 { let x = match (a) { when true => 1; when false => 2; }; "
      "return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::MatchScrutineePatternMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedScalarOperandTypes") {
  // i32 and i64 are both scalars but not the same scalar. The comparison is not
  // defined for them, which is a user error rather than a compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32, b: i64) -> bool { if (a == b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsArithmeticOperatorOnBoolOperands") {
  // Arithmetic is not defined for bool (bool combines with the logical
  // operators), so `a + b` on bool parameters is a type error, not an
  // unimplemented form or a compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn add(a: bool, b: bool) -> i32 { let y: i32 = 0; let x: bool = a + b; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::InvalidBinaryOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsOrderingComparisonOnBoolOperands") {
  // Ordering comparisons are not defined for bool (bool supports equality but
  // not ordering), so `a < b` on bool parameters reports ZOM4029.
  PrimitiveBinaryFixture fixture(
      "fn lt(a: bool, b: bool) -> bool { if (a < b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveEqualityCallFactForParameterAndLiteral") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32) -> bool { if (a == 0) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);

  // The literal operand carries a literal-backed CheckedArgumentFact whose node
  // resolves to a scalar-literal node with a matching literal fact.
  bool literalArgumentBacked = false;
  for (const auto& literal : facts.literals().entries()) {
    if (literal.value.node == call.invocation.arguments[1].sourceNode &&
        literal.value.type == i32) {
      literalArgumentBacked = true;
    }
  }
  ZC_EXPECT(literalArgumentBacked);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveEqualityCallFactForLiteralAndParameter") {
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32) -> bool { if (0 == a) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  bool literalArgumentBacked = false;
  for (const auto& literal : facts.literals().entries()) {
    if (literal.value.node == call.invocation.arguments[0].sourceNode &&
        literal.value.type == i32) {
      literalArgumentBacked = true;
    }
  }
  ZC_EXPECT(literalArgumentBacked);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveOrderingCallFactForParameterAndLiteral") {
  PrimitiveBinaryFixture fixture(
      "fn lt(a: i32) -> bool { if (a < 5) { return true; } else { return false; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedLiteralOperandType") {
  // The parameter is i32 while the literal is a float. Operands the comparison
  // is not defined for are a user error, so this reports ZOM4029 rather than a
  // compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn eq(a: i32) -> bool { if (a == 1.0) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveComparisonCallFactForReturnPositionComparison") {
  // The checker keys on the BinaryExpr node, not its syntactic position, so a
  // `return a < b` body produces the same PrimitiveCallable fact as the
  // conditional-condition form.
  PrimitiveBinaryFixture fixture("fn lt(a: i32, b: i32) -> bool { return a < b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.successType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_EXPECT(call.invocation.receiver == zc::none);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);

  bool binaryNodeIsBool = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == call.node) binaryNodeIsBool = entry.value == boolType;
  }
  ZC_EXPECT(binaryNodeIsBool);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveArithmeticCallFactWithOperandResultType") {
  // `return a + b` for two i32 parameters produces a PrimitiveCallable{Add}
  // whose result type is the operand type (i32), NOT bool. This is the key
  // difference from a comparison, whose result is always bool.
  PrimitiveBinaryFixture fixture("fn add(a: i32, b: i32) -> i32 { return a + b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  // The result type is the operand type i32, not bool.
  ZC_EXPECT(call.invocation.successType == i32);
  ZC_EXPECT(call.invocation.resultType == i32);
  ZC_EXPECT(call.invocation.resultType != boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);

  bool binaryNodeIsOperandType = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == call.node) binaryNodeIsOperandType = entry.value == i32;
  }
  ZC_EXPECT(binaryNodeIsOperandType);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveBitwiseCallFactWithOperandResultType") {
  // A bitwise operator behaves like an arithmetic operator: the result is the
  // operand type, not bool.
  PrimitiveBinaryFixture fixture("fn band(a: i32, b: i32) -> i32 { return a & b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::BitAnd);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(call.invocation.resultType == i32);
}

ZC_TEST("PrimitiveBinaryOperation.RejectsArithmeticConditionAsNonBool") {
  // An arithmetic result is not bool, so it cannot drive an `if` discriminant;
  // the arithmetic operator stays unsupported in condition position and the body
  // is rejected as an unsupported function body construct (ZOM4099).
  PrimitiveBinaryFixture fixture(
      "fn add(a: i32, b: i32) -> bool { if (a + b) { return true; } else { return false; } }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsLogicalAndCallFactForReturnPosition") {
  // Logical `&&` lowers to a PrimitiveCallable{LogicalAnd} call fact. The
  // body checker admits it as a primitive binary operation on Bool.
  PrimitiveBinaryFixture fixture("fn conj(a: bool, b: bool) -> bool { return a && b; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::LogicalAnd);

  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == boolType);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsPrimitiveArithmeticCallFactForBinaryLocalInitializer") {
  // `let x: i32 = a + b` as a sequential local initializer produces a
  // PrimitiveCallable{Add} whose result type is the operand type i32.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == i32);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsBinaryLocalInitializerReferencingEarlierLocal") {
  // The second initializer `x * b` references the earlier local x; the checker
  // resolves it and emits a second PrimitiveCallable{Mul}. Two binary local
  // initializers yield two primitive call facts.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x * b; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  bool sawAdd = false;
  bool sawMul = false;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    const auto operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation == PrimitiveOperation::Add) sawAdd = true;
    if (operation == PrimitiveOperation::Mul) sawMul = true;
  }
  ZC_EXPECT(sawAdd);
  ZC_EXPECT(sawMul);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsBoolComparisonBinaryLocalInitializer") {
  // A relational comparison initializer `let f: bool = a < b` produces a
  // PrimitiveCallable{Lt} whose result type is bool.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> bool { let g: bool = a < b; let h: bool = g; return h; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Lt);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.ChecksLiteralOperandsInReturnType") {
  PrimitiveBinaryFixture fixture("fn f() -> u8 { return 40 + 2; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
  const auto u8 = fixture.primitive(type::semantic::PrimitiveKind::U8);
  ZC_EXPECT(call.invocation.resultType == u8);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_REQUIRE(facts.literals().size() == 2);
  for (const auto& argument : call.invocation.arguments) { ZC_EXPECT(argument.sourceType == u8); }
  ZC_EXPECT(facts.literals().entryFor(call.node) == zc::none);
}

ZC_TEST("PrimitiveUnaryOperation.EmitsNegationOfLiteralAsOperation") {
  PrimitiveBinaryFixture fixture("fn f() -> i32 { return -40; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Neg);
  ZC_EXPECT(facts.literals().size() == 1);
  ZC_EXPECT(facts.literals().entryFor(call.node) == zc::none);
}

ZC_TEST("PrimitiveBinaryOperation.ChecksLiteralPairsInAnnotatedInitializers") {
  PrimitiveBinaryFixture fixture("fn f() -> i32 { let y: i32 = 40 + 2; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
}

ZC_TEST("ArrayIndex.ChecksBranchWriteAndFollowingReadAsPlaces") {
  PrimitiveBinaryFixture fixture(
      "fn f(flag: bool) -> i32 { mut a: [i32; 3] = [1, 2, 3]; "
      "if (flag) { a[0] = 41; } return a[0]; }\n"_zc,
      /*standardMarkerPolicies=*/true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.indexes().size() == 2);
  size_t writes = 0;
  size_t reads = 0;
  for (const auto& entry : facts.indexes().entries()) {
    const auto& index = entry.value;
    const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(index.node)).value;
    const auto& call = ZC_REQUIRE_NONNULL(facts.calls().entryFor(index.node)).value;
    const auto& selected = call.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    ZC_EXPECT(place.root.variant().is<checked::OwnerLocalPlaceRoot>());
    ZC_REQUIRE(place.projections.size() == 1);
    ZC_EXPECT(place.projections[0].variant().is<checked::IndexProjection>());
    ZC_EXPECT(facts.literals().entryFor(index.node) == zc::none);
    ZC_EXPECT(call.invocation.resultType == index.accessResultType);
    ZC_EXPECT(place.type == index.elementType);
    if (index.accessMode == checked::IndexAccessMode::MutablePlace) {
      ++writes;
      ZC_EXPECT(place.mutablePlace);
      ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation ==
                PrimitiveOperation::IndexMut);
      auto result = fixture.semanticTypes().get(index.accessResultType);
      ZC_REQUIRE(result.is<type::SemanticTypeLookup>());
      const auto& data = result.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(data.is<type::semantic::ReferenceTypeData>());
      const auto& reference = data.get<type::semantic::ReferenceTypeData>();
      ZC_EXPECT(reference.mutability == type::semantic::Mutability::Mutable);
      ZC_EXPECT(reference.referent == index.elementType);
    } else {
      ++reads;
      ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Index);
      ZC_EXPECT(index.accessResultType == index.elementType);
    }
  }
  ZC_EXPECT(writes == 1);
  ZC_EXPECT(reads == 1);
}

ZC_TEST("ArrayIndex.DistinguishesOwnedSlotsFromRuntimeCopies") {
  PrimitiveBinaryFixture fixture(R"zom(
struct Parcel { value: i32, deinit() {} }
fn replace(items: [Parcel; 2], value: Parcel) -> Parcel {
  mut row = items;
  let old = row[1];
  row[1] = value;
  return old;
}
fn select(values: [i32; 2], index: i32) -> i32 { return values[index]; }
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.indexes().size() == 3);
  ZC_REQUIRE(facts.markerObligations().size() == 1);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  for (const auto& entry : facts.indexes().entries()) {
    const auto& index = entry.value;
    const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(index.node)).value;
    const auto proof = facts.markerObligations().entryFor(index.node);
    if (index.elementType == i32) {
      ZC_EXPECT(!place.movable);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(proof).value.polarity == checked::Polarity::Positive);
    } else {
      ZC_EXPECT(place.movable);
      ZC_EXPECT(proof == zc::none);
      ZC_EXPECT(place.mutablePlace == (index.accessMode == checked::IndexAccessMode::MutablePlace));
    }
  }
}

ZC_TEST("ArrayIndex.RejectsUntrackedMovesBorrowsAndOverwrites") {
  for (const auto source : {"struct P { value: i32, deinit() {} } "
                            "fn f(a: [P; 1], i: i32) -> P { return a[i]; }"_zc,
                            "struct P { value: i32, deinit() {} } "
                            "fn f(a: [P; 1]) -> P { return a[1]; }"_zc,
                            "struct P { value: i32, deinit() {} } "
                            "fn f(a: [P; 1], i: i32) { let x = a; let v = &x[i]; }"_zc,
                            "struct P { value: i32, deinit() {} } "
                            "fn f(a: [P; 1], i: i32, v: P) { mut x = a; x[i] = v; }"_zc,
                            "struct P { value: i32, deinit() {} } "
                            "fn f(a: [P; 1], v: P) { mut x = a; x[1] = v; }"_zc}) {
    PrimitiveBinaryFixture fixture(source, true);
    auto result = fixture.runBodyChecker();
    ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>(), source);
    const auto& failures = result.get<checked::CheckedFactsSourceRejected>().failures;
    ZC_REQUIRE(failures.size() == 1, source);
    ZC_EXPECT(failures[0].diagnostic == checked::CheckerErrorId::FunctionBodySemanticsUnavailable(),
              source);
  }
}

ZC_TEST("ArrayLiteral.ReportsAnElementTypeErrorBeforeCheckingLoweringSupport") {
  PrimitiveBinaryFixture fixture(
      "fn f(value: bool) -> i32 { let values: [i32; 2] = [1, value]; return 0; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& diagnostics = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].diagnostic == checked::CheckerErrorId::ArrayElementTypeMismatch());
}

ZC_TEST("BodyChecking.UnsupportedOptionalMemberProducesASourceDiagnostic") {
  PrimitiveBinaryFixture fixture(
      "fn f(value: i32) { let member = value?.field; let fallback = value ?? 0; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& diagnostics = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedOperandTypesInsideAMethodBody") {
  // The same refusal inside a method body. A diagnostic needs an owner to build
  // its recovery root, and the owner lookup once admitted only
  // DefinitionKind::Function, so every owner-scoped checker diagnostic silently
  // fell through to the invariant rail inside a method, constructor, or
  // destructor.
  PrimitiveBinaryFixture fixture(
      "class C {\n"
      "    fn m(a: i32, b: i64) -> i32 { if (a != b) { return 1; } else { return 0; } }\n"
      "}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::InvalidComparisonOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsMismatchedArithmeticOperandTypes") {
  // The arithmetic sibling of ReportsMismatchedScalarOperandTypes: i32 and i64
  // are both scalars but not the same scalar, so `+` is not defined for them.
  // This is a user error and reports ZOM4028, not a compiler invariant.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i64) -> i32 { let x: i32 = a + b; let y: i32 = a; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::InvalidBinaryOperands());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsTypeMismatchedIdentifierLocalInitializer") {
  // `let x: bool = a` declares a bool local from an i32 parameter. The
  // annotation is authoritative, so the mismatch must be reported. This was
  // previously accepted silently: ownerLocalReferenceType reports a local's type
  // as its initializer's type, so the bool local bound an i32 with no
  // diagnostic at all.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> i32 { let x: bool = a; return x; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsTypeMismatchedBinaryLocalInitializer") {
  // `let x: bool = a + b` declares a bool local but the arithmetic result is i32.
  // The annotation is authoritative, so this is a user error and reports ZOM4009,
  // the same as the bare-identifier form `let x: bool = a`.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: bool = a + b; let y: i32 = b; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.ReportsTypeMismatchedComparisonLocalInitializer") {
  // The other direction: `let x: i32 = a < b` declares an i32 local but a
  // comparison produces bool.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a < b; let y: i32 = b; return y; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("PrimitiveBinaryOperation.EmitsLogicalAndCallFactForBoolLocalInitializer") {
  // `let x: bool = a && b` produces a PrimitiveCallable{LogicalAnd} call fact
  // whose result type is the operand type Bool.
  PrimitiveBinaryFixture fixture(
      "fn f(a: bool, b: bool) -> bool { let x: bool = a && b; let y: bool = x; return y; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::LogicalAnd);

  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == boolType);
  ZC_EXPECT(call.invocation.resultType == boolType);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == boolType);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsTwoArithmeticCallFactsForNestedOperand") {
  // `let z: i32 = a + b * c` nests a `b * c` binary as the right operand of the
  // outer `+`. Both the outer Add and the inner Mul produce PrimitiveCallable
  // facts of operand type i32, so the body carries two primitive call facts.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32, c: i32) -> i32 { let z: i32 = a + b * c; let w: i32 = z; return w; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  bool sawAdd = false;
  bool sawMul = false;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    const auto operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation == PrimitiveOperation::Add) sawAdd = true;
    if (operation == PrimitiveOperation::Mul) sawMul = true;
    ZC_EXPECT(entry.value.invocation.calleeType == i32);
    ZC_EXPECT(entry.value.invocation.resultType == i32);
  }
  ZC_EXPECT(sawAdd);
  ZC_EXPECT(sawMul);
}

ZC_TEST("PrimitiveBinaryOperation.EmitsLogicalAndWithNestedLogicalOrCallFacts") {
  // `(a || b) && c` nests a `a || b` binary as the left operand of the outer
  // `&&`. Both the outer LogicalAnd and the inner LogicalOr produce
  // PrimitiveCallable facts, so the body carries two primitive call facts.
  PrimitiveBinaryFixture fixture(
      "fn f(a: bool, b: bool, c: bool) -> bool { let z: bool = (a || b) && c; let w: bool = z; "
      "return w; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  bool sawLogicalAnd = false;
  bool sawLogicalOr = false;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    const auto operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation == PrimitiveOperation::LogicalAnd) sawLogicalAnd = true;
    if (operation == PrimitiveOperation::LogicalOr) sawLogicalOr = true;
    ZC_EXPECT(entry.value.invocation.calleeType == boolType);
    ZC_EXPECT(entry.value.invocation.resultType == boolType);
  }
  ZC_EXPECT(sawLogicalAnd);
  ZC_EXPECT(sawLogicalOr);
}

ZC_TEST("PrimitiveBinaryOperation.RejectsTypeMismatchedNestedOperandInitializer") {
  // `let z: bool = a + b * c` declares a bool local but the nested arithmetic
  // result is i32. The inner binary's node-type fact is produced later in
  // schema preorder than the outer binary site, so the declared-vs-result
  // comparison derives the nested result type structurally and reports ZOM4009,
  // the same user error as the flat `let x: bool = a + b` form.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32, c: i32) -> i32 { let z: bool = a + b * c; let w: i32 = c; return w; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

ZC_TEST("LocalWrite.EmitsParameterReferenceWriteValueFact") {
  // `x = a` where `a` is an i32 parameter: the body checker admits the write and
  // types the write target and the parameter-reference RHS as i32, exactly as
  // the scalar-literal write does but with an identifier value. The RHS resolves
  // to the callable parameter, so it lowers downstream to a place-use.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> i32 { mut x: i32 = 0; x = a; return x; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);

  // Locate the assignment node `x = a` and its RHS identifier `a` in the tree.
  const auto& tree = fixture.tree();
  ast::NodeId assignmentNode;
  ast::NodeId writeValueNode;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return;
    assignmentNode = node;
    writeValueNode = ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  });
  ZC_REQUIRE(tree.contains(assignmentNode));
  ZC_REQUIRE(tree.contains(writeValueNode));
  ZC_EXPECT(tree.node(writeValueNode).kind == ast::SyntaxKind::IdentExpr);

  // Both the assignment node and the parameter-reference RHS are typed i32.
  bool assignmentIsI32 = false;
  bool writeValueIsI32 = false;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (entry.key == assignmentNode) assignmentIsI32 = entry.value == i32;
    if (entry.key == writeValueNode) writeValueIsI32 = entry.value == i32;
  }
  ZC_EXPECT(assignmentIsI32);
  ZC_EXPECT(writeValueIsI32);

  // The RHS is a plain scalar reference, not a literal: no literal fact is
  // produced for it.
  for (const auto& entry : facts.literals().entries()) { ZC_EXPECT(entry.key != writeValueNode); }
}

ZC_TEST("LocalWrite.EmitsBinaryWriteValueCallFact") {
  // `x = a + b` where `a` and `b` are i32 parameters: the body checker admits the
  // write and produces a primitive-binary call fact for the RHS binary node,
  // keyed on the assignment's value node, of operand and result type i32. The
  // RHS is not a literal, so no literal fact is produced for the binary node.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { mut x: i32 = 0; x = a + b; return x; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);

  // Locate the assignment node `x = a + b` and its RHS binary node in the tree.
  const auto& tree = fixture.tree();
  ast::NodeId assignmentNode;
  ast::NodeId writeValueNode;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return;
    assignmentNode = node;
    writeValueNode = ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  });
  ZC_REQUIRE(tree.contains(assignmentNode));
  ZC_REQUIRE(tree.contains(writeValueNode));
  ZC_EXPECT(tree.node(writeValueNode).kind == ast::SyntaxKind::BinaryExpr);

  // The RHS binary node carries a primitive Add call fact of operand type i32.
  bool sawAddWrite = false;
  for (const auto& entry : facts.calls().entries()) {
    if (entry.key != writeValueNode) continue;
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    sawAddWrite = selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add;
    ZC_EXPECT(entry.value.invocation.calleeType == i32);
    ZC_EXPECT(entry.value.invocation.resultType == i32);
  }
  ZC_EXPECT(sawAddWrite);

  // The RHS binary is not a literal: no literal fact is produced for its node.
  for (const auto& entry : facts.literals().entries()) { ZC_EXPECT(entry.key != writeValueNode); }
}

ZC_TEST("LocalWrite.EmitsDirectCallWriteValueFact") {
  PrimitiveBinaryFixture fixture(
      "fn g() -> i32 { return 7; }\n"
      "fn f() -> i32 { mut x: i32 = 0; x = g(); return x; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);

  const auto& tree = fixture.tree();
  ast::NodeId assignmentNode;
  ast::NodeId writeValueNode;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return;
    assignmentNode = node;
    writeValueNode = ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  });
  ZC_REQUIRE(tree.contains(writeValueNode));
  ZC_EXPECT(tree.node(writeValueNode).kind == ast::SyntaxKind::CallExpression);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(facts.nodeTypes().entryFor(assignmentNode)).value == i32);
  const auto& call = ZC_REQUIRE_NONNULL(facts.calls().entryFor(writeValueNode)).value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::DirectCallable>());
  ZC_EXPECT(call.resultType == i32);
  ZC_EXPECT(call.arguments.size() == 0);
}

ZC_TEST("PrimitiveBinaryOperation.InfersOperandTypeForUnannotatedArithmeticLocal") {
  // An unannotated local initialized from a parameter-plus-literal binary infers
  // the operand type: `let z = a + 1` binds i32 without an annotation.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> i32 { let z = a + 1; return z; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(call.invocation.resultType == i32);
  ZC_REQUIRE(call.invocation.arguments.size() == 2);
  ZC_EXPECT(call.invocation.arguments[0].sourceType == i32);
  ZC_EXPECT(call.invocation.arguments[1].sourceType == i32);
}

ZC_TEST("PrimitiveBinaryOperation.InfersBoolForUnannotatedComparisonLocal") {
  // An unannotated local initialized from a relational comparison infers bool:
  // `let z = a == 1` binds bool without an annotation.
  PrimitiveBinaryFixture fixture("fn f(a: i32) -> bool { let z = a == 1; return z; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = soleEqualityCall(facts);
  const auto& selected = call.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Eq);

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_EXPECT(call.invocation.calleeType == i32);
  ZC_EXPECT(call.invocation.resultType == boolType);
}

ZC_TEST("PrimitiveBinaryOperation.InfersThroughUnannotatedBinaryLocalChain") {
  // Each unannotated local follows its binary initializer: the second
  // initializer `z + 2` references the first inferred local z and produces a
  // second Add fact, so the chain types without any annotation.
  PrimitiveBinaryFixture fixture(
      "fn f(a: i32) -> i32 { let z = a + 1; let w = z + 2; return w; }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  ZC_REQUIRE(facts.calls().entries().size() == 2);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
    ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
    ZC_EXPECT(entry.value.invocation.resultType == i32);
  }
}

ZC_TEST("PrimitiveBinaryOperation.RejectsFunctionValueOperandForUnannotatedLocal") {
  // A function name is not a first-class value in the lowering slice, so
  // `let a = g + 1` has no typed operand to infer from. The body drains with
  // ZOM4099 (FunctionBodySemanticsUnavailable), never an invariant.
  PrimitiveBinaryFixture fixture(
      "fn g() -> i32 { return 5; }\nfn f() -> i32 { let a = g + 1; return a; }\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::FunctionBodySemanticsUnavailable());
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
