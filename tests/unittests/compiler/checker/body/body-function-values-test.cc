// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;

ZC_TEST("BodyFunctionValues.PublishStructuralCallAndDispatchFacts") {
  PrimitiveBinaryFixture fixture(R"zom(
fn increment(value: i32) -> i32 { return value + 1; }
fn choose() -> fn(i32) -> i32 { return increment; }
fn apply(callback: fn(i32) -> i32, value: i32) -> i32 { return callback(value); }
fn packed(value: (fn(i32) -> i32, i32)) -> i32 { return (value.0)(value.1); }
fn entry() -> i32 {
  let callback: fn(i32) -> i32 = choose();
  callback(1);
  return apply(callback, packed((choose(), (choose())(40))));
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t calls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& invocation = entry.value.invocation;
    if (!invocation.selected.variant().is<checked::IndirectCallable>()) continue;
    ++calls;
    ZC_EXPECT(invocation.successType == i32);
    ZC_EXPECT(invocation.resultType == i32);
    ZC_EXPECT(invocation.receiver == zc::none);
    ZC_REQUIRE(invocation.arguments.size() == 1);
    ZC_EXPECT(invocation.arguments[0].sourceType == i32);
    ZC_EXPECT(invocation.arguments[0].parameterType == i32);
  }
  ZC_EXPECT(calls == 4);
  auto dispatch = fixture.buildDispatchFacts(facts);
  size_t targets = 0;
  for (const auto& entry : dispatch.facts()) {
    if (entry.fact.target.variant().is<dispatch::IndirectTarget>()) ++targets;
  }
  ZC_EXPECT(targets == calls);
}

ZC_TEST("BodyFunctionValues.RejectIndirectCallArityAndArgumentType") {
  const zc::StringPtr counts[] = {"1"_zc, "0"_zc};
  const zc::StringPtr types[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure("fn f(call: fn(i32) -> i32) -> i32 { return call(); }"_zc,
                    Error::CallArgumentCountMismatch(), Producer::Call, "call()"_zc,
                    zc::arrayPtr(counts));
  expectBodyFailure("fn f(call: fn(i32) -> i32) -> i32 { return call(false); }"_zc,
                    Error::TypeCheckerTypeMismatch(), Producer::Inference, "false"_zc,
                    zc::arrayPtr(types));
}

ZC_TEST("BodyCompositeValues.PublishNestedTupleTypesAndPositionFacts") {
  PrimitiveBinaryFixture fixture(R"zom(
fn make(seed: i32) -> (bool, (i32, i64)) { return (true, (seed, 9)); }
fn read(values: (bool, (i32, i64))) -> i32 { return values.1.0; }
fn entry(seed: i32) -> i32 {
  let values: (bool, (i32, i64)) = make(seed);
  return read(values);
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  size_t tuples = 0;
  for (const auto& entry : facts.aggregates().entries()) {
    if (!entry.value.kind.variant().is<checked::TupleAggregate>()) continue;
    ZC_REQUIRE(entry.value.elements.size() == 2);
    ZC_EXPECT(entry.value.elements[0].index == 0);
    ZC_EXPECT(entry.value.elements[1].index == 1);
    ++tuples;
  }
  ZC_EXPECT(tuples == 2);
  size_t nested = 0;
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  for (const auto& entry : facts.places().entries()) {
    const auto& place = entry.value;
    ZC_REQUIRE(place.projections.size() == 1);
    const auto& projection = place.projections[0].variant();
    ZC_REQUIRE(projection.is<checked::TupleIndexProjection>());
    const auto index = projection.get<checked::TupleIndexProjection>().index;
    if (index == 0) {
      ZC_EXPECT(place.type == i32);
      ++nested;
    }
  }
  ZC_EXPECT(facts.places().entries().size() == 2);
  ZC_EXPECT(nested == 1);
}

ZC_TEST("BodyCompositeValues.TupleSelectorsAndArrayIndicesHaveDifferentFacts") {
  PrimitiveBinaryFixture fixture(R"zom(
fn read(pair: (i32, bool), array: [i32; 2]) -> i32 {
  return pair.0 + array[0];
}
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  size_t tupleProjections = 0;
  size_t arrayProjections = 0;
  for (const auto& entry : facts.places().entries()) {
    const auto& place = entry.value;
    ZC_REQUIRE(place.projections.size() == 1);
    const auto& direction = place.projections[0].variant();
    const auto& access = fixture.tree().node(entry.key);
    const ast::NodeId selector(access.payload.words[ast::kIndexExpressionIndexWord]);
    if (direction.is<checked::TupleIndexProjection>()) {
      ZC_EXPECT(facts.literals().entryFor(selector) == zc::none);
      ++tupleProjections;
    } else if (direction.is<checked::IndexProjection>()) {
      ZC_EXPECT(facts.literals().entryFor(selector) != zc::none);
      ++arrayProjections;
    }
  }
  ZC_EXPECT(tupleProjections == 1);
  ZC_EXPECT(arrayProjections == 1);
}

ZC_TEST("BodyCompositeValues.RejectInvalidTupleProjection") {
  const zc::StringPtr outOfBounds[] = {"\"2\""_zc, "(i32, bool)"_zc};
  const zc::StringPtr nonTuple[] = {"\"0\""_zc, "i32"_zc};
  expectBodyFailure("fn f(values: (i32, bool)) -> i32 { return values.2; }"_zc,
                    Error::MemberNotFound(), Producer::Inference, "values.2"_zc,
                    zc::arrayPtr(outOfBounds));
  expectBodyFailure("fn f(values: i32) -> i32 { return values.0; }"_zc, Error::MemberNotFound(),
                    Producer::Inference, "values.0"_zc, zc::arrayPtr(nonTuple));
}

ZC_TEST("BodyCompositeValues.EnumPayloadFactsRetainRunTimeArgumentOrder") {
  PrimitiveBinaryFixture fixture(R"zom(
enum Unrelated { Active, }
enum Signal { Quiet, Active(i32, bool), }
fn read(value: i32) -> i32 { return value + 1; }
fn build(value: i32) -> Signal {
  let flag = true;
  return Signal::Active(read(value), flag);
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  const auto& entry = facts.aggregates().entries()[0];
  const auto& elements = entry.value.elements;
  ZC_REQUIRE(elements.size() == 3);
  ZC_EXPECT(elements[0].sourceNode == entry.key);
  ZC_EXPECT(fixture.tree().node(elements[1].sourceNode).kind == ast::SyntaxKind::CallExpression);
  ZC_EXPECT(fixture.tree().node(elements[2].sourceNode).kind == ast::SyntaxKind::IdentExpr);
  ZC_EXPECT(elements[1].index == 1);
  ZC_EXPECT(elements[2].index == 2);
  const auto call = facts.calls().entryFor(elements[1].sourceNode);
  ZC_REQUIRE(call != zc::none);
  ZC_EXPECT(
      ZC_REQUIRE_NONNULL(call).value.invocation.selected.variant().is<checked::DirectCallable>());
}

ZC_TEST("BodyCompositeValues.DiscardedEnumConstructorsStillCheckPayloads") {
  PrimitiveBinaryFixture fixture(R"zom(
enum Signal { Active(i32), }
fn read(value: i32) -> i32 { return value + 1; }
fn discard(value: i32) {
  Signal::Active(read(value));
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  ZC_REQUIRE(facts.aggregates().entries()[0].value.elements.size() == 2);
  const auto argument = facts.aggregates().entries()[0].value.elements[1].sourceNode;
  const auto call = facts.calls().entryFor(argument);
  ZC_REQUIRE(call != zc::none);
  ZC_EXPECT(
      ZC_REQUIRE_NONNULL(call).value.invocation.selected.variant().is<checked::DirectCallable>());
}

ZC_TEST("BodyCompositeValues.RejectEnumPayloadArityAndArgumentType") {
  const zc::StringPtr counts[] = {"1"_zc, "0"_zc};
  const zc::StringPtr types[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure("enum E { V(i32), } fn f() -> E { return E::V(); }"_zc,
                    Error::CallArgumentCountMismatch(), Producer::Call, "E::V()"_zc,
                    zc::arrayPtr(counts));
  expectBodyFailure("enum E { V(i32), } fn f() -> E { return E::V(false); }"_zc,
                    Error::TypeCheckerTypeMismatch(), Producer::Inference, "false"_zc,
                    zc::arrayPtr(types));
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
