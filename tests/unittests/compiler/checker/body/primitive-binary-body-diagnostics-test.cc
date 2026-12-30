// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/operator-kind.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;

// A shared-receiver inherent method call on an immutable owner local is
// well-formed and the body checker now produces and verifies its call facts.
// The shared borrow lowering is admitted later at HIR; the checker itself
// accepts the call.
ZC_TEST("InherentMethodCall.SharedReceiverCallProducesCheckedFacts") {
  PrimitiveBinaryFixture fixture(
      "struct Cell {\n    value: i32,\n    fn get(this) -> i32 { return 7; }\n}\n"
      "fn entry() -> i32 {\n    let cell = Cell { value: 0 };\n    return cell.get();\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  const auto& selected = call.selected.variant();
  ZC_REQUIRE(selected.is<checked::ConcreteMethodCallable>());
  ZC_EXPECT(call.receiverMode != zc::none);
  ZC_IF_SOME(mode, call.receiverMode) { ZC_EXPECT(mode == checked::ReceiverMode::Shared); }
}

// A `.length` projection on an immutable local whose initializer is not an
// array or string literal is not the static length shape; it falls through to
// ordinary member diagnostics.
ZC_TEST("InherentMethodCall.StaticLengthOnNonLiteralLocalIsRejected") {
  PrimitiveBinaryFixture fixture(
      "fn entry() -> i32 {\n"
      "    let value = 1;\n"
      "    return value.length;\n"
      "}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_EXPECT(result.is<checked::CheckedFactsSourceRejected>());
}

// Reading a field through the implicit `this` receiver inside a shared-receiver
// inherent method body now produces a receiver-parameter place fact with one
// field projection, with no source rejection or internal invariant.
ZC_TEST("InherentMethodCall.ThisFieldReadProducesReceiverParameterPlace") {
  PrimitiveBinaryFixture fixture(
      "struct Cell {\n    value: i32,\n"
      "    fn get(this) -> i32 { return this.value; }\n}\n"
      "fn entry() -> i32 {\n    let cell = Cell { value: 0 };\n    return cell.value;\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.members().entries().size() == 2);
  ZC_REQUIRE(facts.places().entries().size() == 2);
  bool foundReceiverFieldRead = false;
  for (const auto& entry : facts.places().entries()) {
    const auto& place = entry.value;
    if (place.root.variant().is<checked::CallableParameterPlaceRoot>()) {
      ZC_EXPECT(place.projections.size() == 1);
      ZC_EXPECT(place.projections[0].variant().is<checked::FieldProjection>());
      foundReceiverFieldRead = true;
    }
  }
  ZC_EXPECT(foundReceiverFieldRead);
}

ZC_TEST("DirectCall.Argument.EmitsCheckedArgumentFactForI32OwnerLocal") {
  // A literal-initialized i32 owner local passed as the sole direct-call
  // argument rides the by-value scalar-local carrier: the call fact records one
  // ordinary argument with no coercion, just like a parameter argument.
  PrimitiveBinaryFixture fixture(
      "fn h(x: i32) -> i32 { return x; }\n"
      "fn f() -> i32 { let a: i32 = 7; return h(a); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t directCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::DirectCallable>()) continue;
    ++directCalls;
    const auto& invocation = entry.value.invocation;
    ZC_REQUIRE(invocation.arguments.size() == 1);
    ZC_EXPECT(invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(invocation.arguments[0].parameterType == i32);
    ZC_EXPECT(invocation.arguments[0].adjustment == zc::none);
    ZC_EXPECT(invocation.successType == i32);
    ZC_EXPECT(invocation.resultType == i32);
  }
  ZC_EXPECT(directCalls == 1);
}

ZC_TEST("DirectCall.Argument.EmitsCheckedArgumentFactForInferredI32OwnerLocal") {
  // The unannotated form `let a = 7` infers i32 from its integer initializer,
  // so the scalar-local carrier admits it without a declared annotation.
  PrimitiveBinaryFixture fixture(
      "fn h(x: i32) -> i32 { return x; }\n"
      "fn f() -> i32 { let a = 7; return h(a); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t directCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::DirectCallable>()) continue;
    ++directCalls;
    ZC_REQUIRE(entry.value.invocation.arguments.size() == 1);
    ZC_EXPECT(entry.value.invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.arguments[0].parameterType == i32);
  }
  ZC_EXPECT(directCalls == 1);
}

ZC_TEST("DirectCall.Argument.EmitsCheckedArgumentFactsForI64OwnerLocals") {
  PrimitiveBinaryFixture fixture(R"zom(
fn value(x: i64) -> i64 { return x + 1; }
fn consume(x: i64) { if (x == 0) { return; } }
fn f(input: i64, enabled: bool) -> i64 {
  let initialized: i64 = input;
  consume(initialized);
  mut late: i64;
  if (enabled) { late = input; } else { late = input + 1; }
  return value((late));
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i64 = fixture.primitive(type::semantic::PrimitiveKind::I64);
  size_t directCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& call = entry.value.invocation;
    if (!call.selected.variant().is<checked::DirectCallable>()) continue;
    ++directCalls;
    ZC_REQUIRE(call.arguments.size() == 1);
    ZC_EXPECT(call.arguments[0].sourceType == i64);
    ZC_EXPECT(call.arguments[0].parameterType == i64);
    ZC_EXPECT(call.arguments[0].adjustment == zc::none);
  }
  ZC_EXPECT(directCalls == 2);
}

ZC_TEST("DirectCall.Argument.AdmitsAnF64OwnerLocalAtTheDirectCall") {
  PrimitiveBinaryFixture fixture(
      "fn h(x: f64) -> f64 { return x; }\n"
      "fn f() -> f64 { let a: f64 = 7.0; return h(a); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto f64 = fixture.primitive(type::semantic::PrimitiveKind::F64);
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_REQUIRE(call.arguments.size() == 1);
  ZC_EXPECT(call.arguments[0].sourceType == f64);
  ZC_EXPECT(call.arguments[0].parameterType == f64);
  ZC_EXPECT(call.arguments[0].adjustment == zc::none);
}

ZC_TEST("LeadingLocalConditional.AdmitsComparisonOverLeadingI32Local") {
  // A scalar-local binding followed by an explicit-else comparison conditional
  // is an admitted body: the comparison's left operand reads the leading local
  // and its right operand is a scalar literal, and both arms return a literal.
  PrimitiveBinaryFixture fixture(
      "fn entry() -> i32 { let a: i32 = 1; if (a < 5) { return 41; } else { return 7; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  const auto boolType = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  size_t comparisons = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::PrimitiveCallable>()) continue;
    const auto& operation = selected.get<checked::PrimitiveCallable>().operation;
    if (operation != checker::PrimitiveOperation::Lt) continue;
    ++comparisons;
    ZC_REQUIRE(entry.value.invocation.arguments.size() == 2);
    ZC_EXPECT(entry.value.invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.arguments[1].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.successType == boolType);
    ZC_EXPECT(entry.value.invocation.resultType == boolType);
  }
  ZC_EXPECT(comparisons == 1);
}

ZC_TEST("LeadingLocalConditional.AdmitsComparisonOverTwoLeadingI32Locals") {
  // Two leading locals may both feed the comparison; each operand resolves to a
  // distinct owner local of the shared operand type.
  PrimitiveBinaryFixture fixture(
      "fn entry() -> i32 { let a: i32 = 1; let b: i32 = 2;"
      " if (a < b) { return 41; } else { return 7; } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();

  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t comparisons = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& selected = entry.value.invocation.selected.variant();
    if (!selected.is<checked::PrimitiveCallable>()) continue;
    if (selected.get<checked::PrimitiveCallable>().operation != checker::PrimitiveOperation::Lt) {
      continue;
    }
    ++comparisons;
    ZC_REQUIRE(entry.value.invocation.arguments.size() == 2);
    ZC_EXPECT(entry.value.invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(entry.value.invocation.arguments[1].sourceType == i32);
  }
  ZC_EXPECT(comparisons == 1);
}

ZC_TEST("BodyBorrows.ByValueParameter") {
  PrimitiveBinaryFixture fixture("fn borrow(a: i32) -> i32 { let r = &a; return 0; }\n"_zc);
  fixture.adoptVerifiedFacts();
}

ZC_TEST("BodyBorrows.CallInitializedOwnerLocal") {
  PrimitiveBinaryFixture fixture(
      "fn callee(a: i32) -> i32 { return a; }\n"
      "fn borrow(a: i32) -> i32 { let x = callee(a); let r = &x; return 0; }\n"_zc);
  fixture.adoptVerifiedFacts();
}

ZC_TEST("BodyCallArguments.EmitCheckedFactsForNestedBinaryExpression") {
  constexpr zc::StringPtr source =
      "fn callee(a: i32) -> i32 { return a; }\n"
      "fn caller(a: i32) -> i32 { return callee(a + 1); }\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_REQUIRE(facts.calls().size() == 2);

  zc::Maybe<const checked::TypedCallFact&> directCall;
  for (const auto& entry : facts.calls().entries()) {
    if (entry.value.invocation.selected.variant().is<checked::DirectCallable>()) {
      directCall = entry.value;
    }
  }
  const auto& callFact = ZC_REQUIRE_NONNULL(directCall);
  ZC_EXPECT(sourceTextAt(source, callFact.sourceSpan) == "callee(a + 1)"_zc);
  const auto& call = callFact.invocation;
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  ZC_EXPECT(argument.sourceType == i32);
  ZC_EXPECT(argument.parameterType == i32);
  ZC_EXPECT(argument.adjustment == zc::none);

  const auto& nested = ZC_REQUIRE_NONNULL(facts.calls().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(sourceTextAt(source, nested.sourceSpan) == "a + 1"_zc);
  const auto& selected = nested.invocation.selected.variant();
  ZC_REQUIRE(selected.is<checked::PrimitiveCallable>());
  ZC_EXPECT(selected.get<checked::PrimitiveCallable>().operation == PrimitiveOperation::Add);
  ZC_EXPECT(nested.invocation.resultType == i32);
}

ZC_TEST("BodyCallDiagnostics.DistinguishValueArityFromExplicitTypeArity") {
  const zc::StringPtr arity[] = {"1"_zc, "2"_zc};
  expectBodyFailure(
      "fn id(value: i32) -> i32 { return value; }\n"
      "fn f() -> i32 { return id(1, 2); }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "id(1, 2)"_zc, zc::arrayPtr(arity));
  expectBodyFailure(
      "fn id<T>(value: T) -> T { return value; }\n"
      "fn f() -> i32 { return id(1, 2); }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "id(1, 2)"_zc, zc::arrayPtr(arity));
  expectBodyFailure(
      "fn id<T>(value: T) -> T { return value; }\n"
      "fn f() -> i32 { return id<i32, bool>(1); }\n"_zc,
      Error::ExplicitTypeArgumentCountMismatch(), Producer::Call, "id<i32, bool>(1)"_zc,
      zc::arrayPtr(arity));
  expectBodyFailure(
      "fn id(value: i32) -> i32 { return value; }\n"
      "fn f() -> i32 { return id<i32>(1); }\n"_zc,
      Error::ExplicitTypeArgumentsRequireGenericCallee(), Producer::Call, "id<i32>(1)"_zc);
}

ZC_TEST("BodyCallDiagnostics.RetainUnsolvedAndConflictingTypeArguments") {
  const zc::StringPtr unsolved[] = {"<type-parameter#0>"_zc};
  expectBodyFailure(
      "fn make<T>() -> i32 { return 0; }\n"
      "fn f() -> i32 { return make(); }\n"_zc,
      Error::CannotInferTypeParameter(), Producer::Inference, "make()"_zc, zc::arrayPtr(unsolved));
  const zc::StringPtr conflicting[] = {"i32"_zc, "bool"_zc, "argument"_zc};
  expectBodyFailure(
      "fn same<T>(a: T, b: T) -> T { return a; }\n"
      "fn f() -> i32 { return same(1, true); }\n"_zc,
      Error::CannotUnifyTypes(), Producer::Inference, "same(1, true)"_zc,
      zc::arrayPtr(conflicting));
}

ZC_TEST("BodyCallDiagnostics.RetainMethodArityAndImmutableReceiverName") {
  const zc::StringPtr arity[] = {"1"_zc, "2"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, fn get(this, a: i32) -> i32 { return a; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 0 }; return cell.get(1, 2); }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "cell.get(1, 2)"_zc, zc::arrayPtr(arity));
  const zc::StringPtr receiver[] = {"`cell`"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, mutating fn bump(this) -> i32 { return 7; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 0 }; return cell.bump(); }\n"_zc,
      Error::CannotMutateImmutableVariable(), Producer::Mutation, "cell.bump()"_zc,
      zc::arrayPtr(receiver));
}

ZC_TEST("BodyCallArguments.PublishFieldPlaceForOwnerLocalMethodArgument") {
  PrimitiveBinaryFixture fixture(
      "struct Cell { value: i32, fn echo(this, answer: i32) -> i32 { return answer; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 7 }; return cell.echo(cell.value); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::ConcreteMethodCallable>());
  const auto& receiver = ZC_REQUIRE_NONNULL(call.receiver);
  const auto& adjustment = ZC_REQUIRE_NONNULL(call.receiverAdjustment);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0] == checked::ReceiverAdjustmentStep::BorrowShared);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(argument.sourceType == i32);
  ZC_EXPECT(argument.parameterType == i32);
  ZC_EXPECT(argument.adjustment == zc::none);
  const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(place.type == i32);
  ZC_REQUIRE(place.root.variant().is<checked::OwnerLocalPlaceRoot>());
  ZC_EXPECT(fixture.tree().node(receiver.sourceNode).kind == ast::SyntaxKind::IdentExpr);
  ZC_EXPECT(receiver.sourceType == adjustment.source);
  ZC_EXPECT(receiver.parameterType == adjustment.destination);
  ZC_REQUIRE(place.projections.size() == 1);
  const auto& projection = place.projections[0].variant();
  ZC_REQUIRE(projection.is<checked::FieldProjection>());
  const auto& member = ZC_REQUIRE_NONNULL(facts.members().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(projection.get<checked::FieldProjection>().field == member.member);
  ZC_EXPECT(member.receiverType == receiver.sourceType);
}

ZC_TEST("BodyOperatorDiagnostics.PreserveTypesForInvalidOperands") {
  const zc::StringPtr dereference[] = {"i32"_zc};
  expectBodyFailure("fn f(x: i32) -> i32 { return *x; }\n"_zc, Error::CannotDereferenceType(),
                    Producer::Dereference, "*x"_zc, zc::arrayPtr(dereference));
  const zc::StringPtr cast[] = {"bool"_zc, "i32"_zc};
  expectBodyFailure("fn f() -> i32 { return true as i32; }\n"_zc, Error::CheckerInvalidCast(),
                    Producer::Cast, "true as i32"_zc, zc::arrayPtr(cast));
  const zc::StringPtr postfix[] = {"bool"_zc};
  expectBodyFailure("fn f(flag: bool) { flag++; }\n"_zc, Error::PostfixUpdateRequiresNumeric(),
                    Producer::Operator, "flag++"_zc, zc::arrayPtr(postfix));
}

ZC_TEST("BodyAggregateDiagnostics.RetainMissingUnknownAndDuplicateFields") {
  const zc::StringPtr unknown[] = {"`z`"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: 1, z: 3 }; return p.x; }\n"_zc,
      Error::UnknownStructField(), Producer::Aggregate, "P { x: 1, z: 3 }"_zc,
      zc::arrayPtr(unknown));
  const zc::StringPtr duplicate[] = {"`x`"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: 1, x: 3 }; return p.x; }\n"_zc,
      Error::DuplicateStructField(), Producer::Aggregate, "P { x: 1, x: 3 }"_zc,
      zc::arrayPtr(duplicate));
  const zc::StringPtr missing[] = {"app::P::y"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: 1 }; return p.x; }\n"_zc,
      Error::MissingStructField(), Producer::Aggregate, "P { x: 1 }"_zc, zc::arrayPtr(missing));
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p: P = P { x: true, y: 3 }; return p.x; }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "P { x: true, y: 3 }"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyWriteDiagnostics.PreserveTargetIdentityAndTypePrecedence") {
  const zc::StringPtr local[] = {"`value`"_zc};
  expectBodyFailure("fn f() -> i32 { let value: i32 = 1; value = 2; return value; }\n"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "value = 2"_zc,
                    zc::arrayPtr(local));
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure("fn f() -> i32 { let value: i32 = 1; value = true; return value; }\n"_zc,
                    Error::TypeCheckerTypeMismatch(), Producer::Inference, "value = true"_zc,
                    zc::arrayPtr(mismatch));
  expectBodyFailure(
      "struct Cell { value: i32 }\n"
      "fn f() -> i32 { mut cell = Cell { value: 0 }; cell.value = 42; return cell.value; }\n"_zc,
      Error::CannotMutateImmutableVariable(), Producer::Mutation, "cell.value = 42"_zc,
      zc::arrayPtr(local));
  expectBodyFailure(
      "struct Cell { value: i32, fn bump(this) -> i32 { this.value = 42; return this.value; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 1 }; return cell.bump(); }\n"_zc,
      Error::CannotMutateSharedReceiver(), Producer::Mutation, "this.value = 42"_zc);
}

ZC_TEST("BodyWriteDiagnostics.PublishBothConditionalPathFailuresWithDistinctLedgers") {
  const auto source =
      "fn f(c: bool) -> i32 {\n"
      "  let v: i32;\n"
      "  if (c) { v = 41; v = 42; } else {}\n"
      "  return v;\n"
      "}\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() == 2);
  ZC_REQUIRE(rejection.recoveryLedgers.size() == 2);
  const auto& write = rejection.failures[0];
  ZC_EXPECT(write.diagnostic == Error::CannotMutateImmutableVariable());
  ZC_EXPECT(sourceTextAt(source, write.primarySpan) == "v = 42"_zc);
  ZC_REQUIRE(write.arguments.size() == 1);
  ZC_EXPECT(fixture.render(write.arguments[0]) == "`v`"_zc);

  const auto& read = rejection.failures[1];
  ZC_EXPECT(read.diagnostic == Error::UninitializedPlaceUse());
  ZC_EXPECT(sourceTextAt(source, read.primarySpan) == "return v;"_zc);
  ZC_REQUIRE(read.notes.size() == 1);
  ZC_EXPECT(read.notes[0].diagnostic == checked::CheckerNoteId::PlaceBecameUnavailableHere());
  ZC_EXPECT(sourceTextAt(source, read.notes[0].span) == "v"_zc);
  ZC_EXPECT(read.notes[0].span.byteStart() < write.primarySpan.byteStart());
  ZC_EXPECT(write.primarySpan.byteEnd() < read.primarySpan.byteStart());
  ZC_EXPECT(read.emitterOrdinal.itemOrdinal == write.emitterOrdinal.itemOrdinal + 1);
  ZC_REQUIRE(write.recovery != zc::none);
  ZC_REQUIRE(read.recovery != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(write.recovery) != ZC_REQUIRE_NONNULL(read.recovery));
}

ZC_TEST("BodyAggregates.PublishOrderedTupleElementsAndClosedType") {
  const auto source = "fn make() -> (i32, bool) { return (7, true); }\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  const auto& tuple = facts.aggregates().entries()[0].value;
  ZC_EXPECT(tuple.kind.variant().is<checked::TupleAggregate>());
  ZC_EXPECT(sourceTextAt(source, tuple.sourceSpan) == "7, true"_zc);
  const auto lookup = fixture.semanticTypes().get(tuple.resultType);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::TupleTypeData>());
  const auto& types = data.get<type::semantic::TupleTypeData>().elements;
  const identity::SemanticTypeId expected[] = {
      fixture.primitive(type::semantic::PrimitiveKind::I32),
      fixture.primitive(type::semantic::PrimitiveKind::Bool),
  };
  ZC_REQUIRE(tuple.elements.size() == 2);
  ZC_REQUIRE(types.size() == 2);
  for (size_t i = 0; i < tuple.elements.size(); ++i) {
    const auto& element = tuple.elements[i];
    ZC_EXPECT(element.index == i);
    ZC_EXPECT(element.field == zc::none);
    ZC_EXPECT(element.adjustment == zc::none);
    ZC_EXPECT(element.sourceType == expected[i]);
    ZC_EXPECT(element.destinationType == types[i]);
    const auto& literal = ZC_REQUIRE_NONNULL(facts.literals().entryFor(element.sourceNode));
    ZC_EXPECT(literal.value.type == expected[i]);
  }
}

ZC_TEST("BodyCallDiagnostics.CheckEnumPayloadArityAndTypeIndependently") {
  const zc::StringPtr arity[] = {"1"_zc, "2"_zc};
  expectBodyFailure(
      "enum Result { Ok(i32), Err }\n"
      "fn f() -> Result { let r: Result = Result::Ok(1, 2); return r; }\n"_zc,
      Error::CallArgumentCountMismatch(), Producer::Call, "Result::Ok(1, 2)"_zc,
      zc::arrayPtr(arity));
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "enum Result { Ok(i32), Err }\n"
      "fn f() -> Result { let r: Result = Result::Ok(true); return r; }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "true"_zc, zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.RetainRaisingResidualAndEnclosingContract") {
  const zc::StringPtr noRaises[] = {"str"_zc, "str"_zc};
  expectBodyFailure(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises(), Producer::ErrorOperator, "fetch()?!"_zc,
      zc::arrayPtr(noRaises));
  const zc::StringPtr mismatch[] = {"str"_zc, "bool"_zc};
  expectBodyFailure(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn f() -> i32 raises bool { return fetch()?!; }\n"_zc,
      Error::ErrorPropagateOutsideRaises(), Producer::ErrorOperator, "fetch()?!"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.ResolveDirectLiteralAndMethodParameterTypes") {
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "fn echo(value: i32) -> i32 { return value; }\n"
      "fn entry() -> i32 { return echo(true); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "echo(true)"_zc,
      zc::arrayPtr(mismatch));
  expectBodyFailure(
      "struct Counter { value: i32, fn echo(this, n: i32) -> i32 { return n; } }\n"
      "fn entry() -> i32 { let c = Counter { value: 0 }; return c.echo(true); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "c.echo(true)"_zc,
      zc::arrayPtr(mismatch));
  const zc::StringPtr fieldMismatch[] = {"bool"_zc, "i32"_zc};
  expectBodyFailure(
      "struct Counter { value: i32, fn echo(this, flag: bool) -> bool { return flag; } }\n"
      "fn entry() -> bool { let c = Counter { value: 0 }; return c.echo(c.value); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "c.echo(c.value)"_zc,
      zc::arrayPtr(fieldMismatch));
}

ZC_TEST("BodyCallArguments.RetainEnumDiscriminantPassedToDirectCallee") {
  const auto source =
      "enum Color { Red, Green = 7 }\n"
      "fn pass(color: Color) -> Color { return color; }\n"
      "fn f() -> Color { return pass(Color::Green); }\n"_zc;
  PrimitiveBinaryFixture fixture(source);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::DirectCallable>());
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  ZC_EXPECT(argument.sourceType == call.resultType);
  ZC_EXPECT(argument.parameterType == call.resultType);
  ZC_EXPECT(argument.adjustment == zc::none);
  const auto& literal = ZC_REQUIRE_NONNULL(facts.literals().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(literal.type == call.resultType);
  ZC_EXPECT(sourceTextAt(source, literal.sourceSpan) == "Color::Green"_zc);
  const auto magnitude = literal.literal.integerValue();
  const auto& integer = ZC_REQUIRE_NONNULL(magnitude);
  ZC_EXPECT(integer.sign == signature::IntegerSign::NonNegative);
  const uint8_t expectedMagnitude[] = {7};
  ZC_EXPECT(integer.magnitude.asPtr() == zc::arrayPtr(expectedMagnitude));
}

ZC_TEST("BodyCallArguments.PassReceiverFieldAsScalarToDirectCallee") {
  PrimitiveBinaryFixture fixture(
      "fn echo(value: i32) -> i32 { return value; }\n"
      "struct Counter { value: i32, fn get(this) -> i32 { return echo(this.value); } }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::DirectCallable>());
  ZC_EXPECT(call.receiver == zc::none);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = call.arguments[0];
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  ZC_EXPECT(argument.sourceType == i32);
  ZC_EXPECT(argument.parameterType == i32);
  const auto& place = ZC_REQUIRE_NONNULL(facts.places().entryFor(argument.sourceNode)).value;
  ZC_EXPECT(place.root.variant().is<checked::CallableParameterPlaceRoot>());
  ZC_REQUIRE(place.projections.size() == 1);
  ZC_EXPECT(place.projections[0].variant().is<checked::FieldProjection>());
}

ZC_TEST("BodyWriteDiagnostics.RejectsWriteThroughPointerToConst") {
  const zc::StringPtr pointer[] = {"`ptr`"_zc};
  expectBodyFailure("fn f(ptr: *const i32) -> i32 { unsafe { *ptr = 41; }; return 0; }\n"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "*ptr = 41"_zc,
                    zc::arrayPtr(pointer));
}

ZC_TEST("BodyCallDiagnostics.CheckBinaryMethodArgumentAgainstParameterType") {
  const zc::StringPtr mismatch[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, fn get(this, n: i32) -> i32 { return n; } }\n"
      "fn f() -> i32 { let cell = Cell { value: 1 }; return cell.get(cell.value > 0); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "cell.get(cell.value > 0)"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.NameResolvedMethodsWhenCallCarriersCannotLower") {
  const zc::StringPtr method[] = {"base"_zc};
  expectBodyFailure(
      "struct Cell {\n"
      "  value: i32,\n"
      "  fn base(this, n: i32) -> i32 { return n; }\n"
      "  fn get(this) -> i32 { return this.base(7); }\n"
      "}\n"_zc,
      Error::MethodCallSemanticsUnavailable(), Producer::Call, "this.base(7)"_zc,
      zc::arrayPtr(method));
  const zc::StringPtr localMethod[] = {"get"_zc};
  expectBodyFailure(
      "struct Cell { value: i32, fn get(this, n: i32) -> i32 { return n; } }\n"
      "fn f(n: i32) -> i32 { let cell = Cell { value: 1 }; return cell.get(n); }\n"_zc,
      Error::MethodCallSemanticsUnavailable(), Producer::Call, "cell.get(n)"_zc,
      zc::arrayPtr(localMethod));
}

ZC_TEST("BodyCallDiagnostics.CheckEveryExplicitSubstitutionArgument") {
  expectBodyFailure(
      "fn make<T>() -> i32 { return 42; }\n"
      "fn f() -> i32 { return make<u8>(); }\n"_zc,
      Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "make<u8>()"_zc);
  expectBodyFailure(
      "fn keep<T, U>(x: T) -> T { return x; }\n"
      "fn f() -> i32 { return keep<i32, ()>(42); }\n"_zc,
      Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "keep<i32, ()>(42)"_zc);
}

ZC_TEST("BodyCallDiagnostics.CheckLaterArgumentsBeforeRejectingAnUnusedType") {
  const zc::StringPtr mismatch[] = {"i64"_zc, "bool"_zc};
  expectBodyFailure(
      "fn first<T, U>(a: T, b: T) -> T { return a; }\n"
      "fn f() -> i64 { let n: i64 = 42; return first<i64, u8>(n, true); }\n"_zc,
      Error::TypeCheckerTypeMismatch(), Producer::Inference, "first<i64, u8>(n, true)"_zc,
      zc::arrayPtr(mismatch));
}

ZC_TEST("BodyCallDiagnostics.CheckLiteralRangeBeforeRejectingAnUnusedType") {
  const zc::StringPtr range[] = {"300"_zc, "u8"_zc};
  expectBodyFailure(
      "fn first<T, U, V>(a: T, b: U) -> T { return a; }\n"
      "fn f() -> i64 { let n: i64 = 42; return first<i64, u8, u8>(n, 300); }\n"_zc,
      Error::BodyLiteralOutOfRange(), Producer::Constant, "300"_zc, zc::arrayPtr(range));
}

ZC_TEST("DirectCall.MapsReorderedValueParametersByGenericKey") {
  PrimitiveBinaryFixture fixture(
      "fn choose<T, U>(other: U, value: T) -> T { return value; }\n"
      "fn f() -> i64 { let n: i64 = 42; return choose<i64, bool>(true, n); }\n"
      "fn g() -> i64 { let n: i64 = 7; return choose(true, n); }\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i64 = fixture.primitive(type::semantic::PrimitiveKind::I64);
  const auto boolean = fixture.primitive(type::semantic::PrimitiveKind::Bool);
  ZC_REQUIRE(facts.substitutionStore().records().size() == 1);
  ZC_REQUIRE(facts.calls().entries().size() == 2);
  for (const auto& call : facts.calls().entries()) {
    const auto& invocation = call.value.invocation;
    const auto id = ZC_REQUIRE_NONNULL(invocation.substitutions);
    const auto& data = ZC_REQUIRE_NONNULL(facts.substitutionStore().lookup(id)).value;
    ZC_REQUIRE(data.arguments.size() == 2 && invocation.arguments.size() == 2);
    ZC_EXPECT(data.arguments[0] == i64 && data.arguments[1] == boolean);
    ZC_EXPECT(invocation.arguments[0].parameterType == boolean);
    ZC_EXPECT(invocation.arguments[1].parameterType == i64);
    ZC_EXPECT(invocation.resultType == i64);
  }
}

ZC_TEST("BodyConstantDiagnostics.ProjectConstantEvaluationFailures") {
  PrimitiveBinaryFixture fixture(
      "const broken: i32 = 1 + 2;\nfn entry() -> i32 { return 0; }\n"_zc);
  auto limits = constant_evaluation::EvaluationLimits::defaults();
  limits.maxSteps = 0;
  limits.maxEncodedValueBytes = 0;
  fixture.setConstantEvaluationLimits(limits);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& failures = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == Error::ConstantEvaluationLimitExceeded());
}

ZC_TEST("BodyCallDiagnostics.PreserveResolvedGenericCarrierRejection") {
  expectBodyFailure(
      "fn id<T>(value: T) -> T { return value; }\n"
      "fn f() -> u8 { return id<u8>(42); }\n"_zc,
      Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "id<u8>(42)"_zc);
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
