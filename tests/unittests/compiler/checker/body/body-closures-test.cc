// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;

ZC_TEST("BodyClosures.PublishIdentityAndFourCaptureModes") {
  constexpr auto source = R"zom(
struct Parcel {
  mut value: i32,
  deinit() { this.value = 0; }
}
fn consume(parcel: Parcel) -> i32 { return parcel.value; }
fn entry(seed: i32) -> i32 {
  mut total: i32 = seed;
  let pair = (seed, true);
  let saved = Parcel { value: seed };
  let owned = Parcel { value: seed };
  let closure = fn (step: i32) -> i32 {
    total += step;
    let view = &saved;
    return consume(owned) + view.value + pair.0 + seed;
  };
  return closure(1);
}
)zom"_zc;
  PrimitiveBinaryFixture fixture(source, true);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto definitions = fixture.closureDefinitions();
  ZC_REQUIRE(definitions.size() == 1);
  ZC_REQUIRE(facts.captures().entries().size() == 5);
  for (const auto& entry : facts.captures().entries()) {
    const auto& fact = entry.value;
    ZC_EXPECT(fact.closure == definitions[0].closureKey);
    ZC_EXPECT(fact.origin == checked::CaptureOrigin::Inferred);
    ZC_EXPECT(fact.place.type == fact.capturedType);
    const auto name = sourceTextAt(source, fact.sourceSpan);
    if (name == "total"_zc) {
      ZC_EXPECT(fact.mode == checked::CaptureMode::MutableReference);
      ZC_EXPECT(fact.place.mutablePlace);
    } else if (name == "saved"_zc) {
      ZC_EXPECT(fact.mode == checked::CaptureMode::SharedReference);
    } else if (name == "owned"_zc) {
      ZC_EXPECT(fact.mode == checked::CaptureMode::Move);
    } else {
      ZC_EXPECT(name == "seed"_zc || name == "pair"_zc);
      ZC_EXPECT(fact.mode == checked::CaptureMode::Copy);
    }
    ZC_EXPECT(fact.place.root.variant().is<checked::CallableParameterPlaceRoot>() ==
              (name == "seed"_zc));
  }
}

ZC_TEST("BodyClosures.PropagateFreeVariablesAcrossRecursiveBodies") {
  PrimitiveBinaryFixture fixture(R"zom(
fn entry(base: i32) -> i32 {
  let outer = fn (input: i32) -> i32 {
    let inner = fn (a: i32, b: i32, c: i32, d: i32) -> i32 {
      let values = [base, input, a, b, c, d];
      mut result: i32 = 0;
      for (let next in values) {
        match (next) {
          when 0 => continue;
          default => result += next;
        }
      }
      return result;
    };
    return inner(1, 2, 3, 4);
  };
  return outer(5);
}
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto definitions = fixture.closureDefinitions();
  ZC_REQUIRE(definitions.size() == 2);
  ZC_EXPECT(facts.captures().entries().size() == 3);
  size_t parameterCaptures = 0;
  for (const auto& entry : facts.captures().entries()) {
    ZC_EXPECT(entry.value.mode == checked::CaptureMode::Copy);
    if (entry.value.place.root.variant().is<checked::CallableParameterPlaceRoot>()) {
      ++parameterCaptures;
    }
  }
  ZC_EXPECT(parameterCaptures == 2);
  auto dispatch = fixture.buildDispatchFacts(facts);
  size_t calls = 0;
  for (const auto& entry : dispatch.facts()) {
    if (!entry.fact.target.variant().is<dispatch::DirectTarget>()) continue;
    ++calls;
  }
  ZC_EXPECT(calls >= 2);
}

ZC_TEST("BodyClosures.AdmitExplicitValueAndReferenceCaptures") {
  PrimitiveBinaryFixture fixture(R"zom(
fn entry(seed: i32) -> i32 {
  let offset: i32 = 3;
  let closure = fn () use [offset, &seed] -> i32 { return offset + seed; };
  return closure();
}
fn relay(seed: i32) -> i32 {
  let outer = () -> i32 => {
    let inner = fn () use [&seed] -> i32 { return 40; };
    return inner();
  };
  return outer();
}
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.captures().entries().size() == 4);
  size_t borrows = 0;
  size_t inferred = 0;
  for (const auto& entry : facts.captures().entries()) {
    if (entry.value.mode == checked::CaptureMode::SharedReference) ++borrows;
    if (entry.value.origin == checked::CaptureOrigin::Inferred) {
      ZC_EXPECT(entry.value.mode == checked::CaptureMode::SharedReference);
      ++inferred;
    }
  }
  ZC_EXPECT(borrows == 3);
  ZC_EXPECT(inferred == 1);
}

ZC_TEST("BodyClosures.ClassifyArrayWritesAndNonCopyProjectionReads") {
  PrimitiveBinaryFixture fixture(R"zom(
struct Node { mut value: i32, deinit() { this.value = 0; } }
struct Counter { mut values: [i32; 2] }
fn entry() -> i32 {
  mut state = Counter { values: [20, 1] };
  let record = Node { value: 32 };
  let read = () -> i32 => record.value;
  let bump = fn (index: i32) -> i32 { state.values[index] += 1; return state.values[index]; };
  let first = bump(0);
  let next = bump(0);
  return first + next + state.values[1] + read() + record.value;
}
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.captures().entries().size() == 2);
  size_t shared = 0;
  size_t mutableBorrow = 0;
  for (const auto& entry : facts.captures().entries()) {
    if (entry.value.mode == checked::CaptureMode::SharedReference) ++shared;
    if (entry.value.mode == checked::CaptureMode::MutableReference) ++mutableBorrow;
  }
  ZC_EXPECT(shared == 1);
  ZC_EXPECT(mutableBorrow == 1);
  size_t composed = 0;
  for (const auto& entry : facts.places().entries()) {
    const auto& projections = entry.value.projections;
    if (projections.size() != 2) continue;
    ++composed;
    ZC_EXPECT(projections[0].variant().is<checked::FieldProjection>());
    ZC_EXPECT(projections[1].variant().is<checked::IndexProjection>());
  }
  ZC_EXPECT(composed == 3);
}

ZC_TEST("BodyClosures.PublishPlacesForNestedProjections") {
  PrimitiveBinaryFixture fixture(R"zom(
struct Cell { mut value: i32 }
struct Grid { mut cells: [Cell; 2] }
fn entry(index: i32) -> i32 {
  mut grid = Grid { cells: [Cell { value: 40 }, Cell { value: 20 }] };
  let matrix = ([1, 2], true);
  let view = &grid;
  let read = () -> i32 => view.cells[index].value + matrix.0[index];
  let before = read();
  let advance = fn () -> i32 {
    grid.cells[index].value += 1;
    return grid.cells[index].value;
  };
  return before + advance();
}
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  size_t borrowedFields = 0;
  size_t writableFields = 0;
  size_t tupleIndexes = 0;
  for (const auto& entry : facts.places().entries()) {
    const auto& place = entry.value;
    const auto& projections = place.projections;
    if (projections.size() == 2 && projections[0].variant().is<checked::TupleIndexProjection>()) {
      ++tupleIndexes;
      ZC_EXPECT(projections[1].variant().is<checked::IndexProjection>());
    }
    if (projections.size() != 3) continue;
    ZC_EXPECT(projections[0].variant().is<checked::FieldProjection>());
    ZC_EXPECT(projections[1].variant().is<checked::IndexProjection>());
    ZC_EXPECT(projections[2].variant().is<checked::FieldProjection>());
    if (place.root.variant().is<checked::DereferencePlaceRoot>()) {
      ++borrowedFields;
      ZC_EXPECT(!place.mutablePlace);
    } else {
      ZC_EXPECT(place.root.variant().is<checked::OwnerLocalPlaceRoot>());
      if (place.mutablePlace) ++writableFields;
    }
  }
  ZC_EXPECT(borrowedFields == 1);
  ZC_EXPECT(writableFields == 2);
  ZC_EXPECT(tupleIndexes == 1);
}

ZC_TEST("BodyClosures.InferBorrowedReceiverCaptures") {
  constexpr auto source = R"zom(
struct Counter {
  mut value: i32,
  mutating fn add(this, amount: i32) -> i32 {
    this.value += amount;
    return this.value;
  }
  fn peek(this) -> i32 { return this.value; }
}
fn entry() -> i32 {
  mut state = Counter { value: 32 };
  let other = Counter { value: 1 };
  let apply = fn (step: i32) -> i32 {
    state.add(step + 0);
    return other.peek();
  };
  return apply(10);
}
)zom"_zc;
  PrimitiveBinaryFixture fixture(source, true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.captures().entries().size() == 2);
  for (const auto& entry : facts.captures().entries()) {
    const auto& capture = entry.value;
    const auto name = sourceTextAt(source, capture.sourceSpan);
    if (name == "state"_zc) {
      ZC_EXPECT(capture.mode == checked::CaptureMode::MutableReference);
    } else {
      ZC_EXPECT(name == "other"_zc);
      ZC_EXPECT(capture.mode == checked::CaptureMode::SharedReference);
    }
  }
}

ZC_TEST("BodyClosures.PublishBareFunctionValuesFromBlockAndArrow") {
  PrimitiveBinaryFixture fixture(R"zom(
fn choose() -> fn(i32, i32, i32, i32) -> i32 {
  return fn (a: i32, b: i32, c: i32, d: i32) -> i32 {
    if (a > b) { return c + d; }
    return c - d;
  };
}
fn apply(callback: fn(i32, i32, i32, i32) -> i32, seed: i32) -> i32 {
  return callback(seed, 2, 3, 4);
}
fn entry() -> i32 {
  let callback = (a: i32, b: i32, c: i32, d: i32) -> i32 => a + b + c + d;
  return apply(callback, 1) + apply(choose(), 5);
}
)zom"_zc,
                                 true);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(fixture.closureDefinitions().size() == 2);
  ZC_EXPECT(facts.captures().entries().size() == 0);
  size_t indirectCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    if (!entry.value.invocation.selected.variant().is<checked::IndirectCallable>()) continue;
    ++indirectCalls;
    ZC_EXPECT(entry.value.invocation.arguments.size() == 4);
  }
  ZC_EXPECT(indirectCalls == 1);
}

ZC_TEST("BodyClosures.RejectEscapingAndUnsupportedSignatures") {
  struct Case {
    zc::StringPtr source;
    Error error;
  };
  const Case cases[] = {
      {"fn f(x: i32) -> fn() -> i32 { let closure = () -> i32 => x; return closure; }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"fn f(x: i32) -> i32 { let closure = fn () -> i32 { x = 3; return x; }; return closure(); }"_zc,
       Error::CannotMutateImmutableVariable()},
      {"fn useValue(call: fn() -> i32) -> i32 { return call(); }"
       "fn f(x: i32) -> i32 { let capture = () -> i32 => x; let invoke = capture; "
       "return useValue(invoke); }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"fn f(x: i32) -> i32 { let closure = () -> &i32 => &x; return 0; }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"fn f() -> i32 { let closure = fn <T>() -> i32 { return 3; }; return closure(); }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"fn f() -> i32 { let closure = () -> i32 raises i32 => 3; return closure(); }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"fn f() -> i32 { let closure = () => 3; return closure(); }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"fn f() -> i32 { let closure = (x: i32) -> i32 => x; return closure(); }"_zc,
       Error::TypeCheckerTypeMismatch()},
      {"fn f() -> i32 { let closure = (x: i32) -> i32 => x; return closure(false); }"_zc,
       Error::TypeCheckerTypeMismatch()},
      {"fn f() -> i32 { let closure = () -> bool => 3; return 0; }"_zc,
       Error::TypeCheckerTypeMismatch()},
      {"struct Row { values: [i32; 2] }"
       "fn f(i: i32) -> i32 { mut row = Row { values: [1, 2] }; "
       "let change = fn () -> i32 { row.values[i] += 1; return row.values[i]; }; "
       "return change(); }"_zc,
       Error::CannotMutateImmutableVariable()},
      {"fn f() -> i32 { mut x: i32 = 1; "
       "let change = fn () use [x] -> i32 { x += 1; return x; }; return change(); }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
      {"struct Parcel { mut value: i32, deinit() { this.value = 0; } }"
       "fn consume(parcel: Parcel) -> i32 { return parcel.value; }"
       "fn f() -> i32 { let parcel = Parcel { value: 1 }; "
       "let take = fn () use [&parcel] -> i32 { return consume(parcel); }; return take(); }"_zc,
       Error::FunctionBodySemanticsUnavailable()},
  };
  for (const auto& test : cases) {
    PrimitiveBinaryFixture fixture(test.source, true);
    auto result = fixture.runBodyChecker();
    ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>(), test.source);
    const auto& failures = result.get<checked::CheckedFactsSourceRejected>().failures;
    ZC_REQUIRE(failures.size() == 1, test.source);
    ZC_EXPECT(failures[0].diagnostic == test.error, test.source);
  }
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
