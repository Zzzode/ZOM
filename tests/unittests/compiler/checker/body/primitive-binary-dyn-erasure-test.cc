// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;

// A concrete value assigned to an annotated bare-principal dyn existential
// records a single DynErase coercion. The interface declares a method (so it is
// a behavior interface) but the body under test is only `erase`; the body
// checker does not require the impl method body here.
ZC_TEST("ConcreteToDynErasure.RecordsDynEraseAtAnnotatedInitializer") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let d: dyn Drawable = c;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  auto& candidate = result.get<checked::CheckedFactsCandidate>();
  ZC_EXPECT(candidate.coercions.size() == 1);
  ZC_REQUIRE(candidate.coercions.size() == 1);
  const auto& adjustment = candidate.coercions.entries()[0].value;
  ZC_EXPECT(adjustment.site == checked::CoercionSite::AnnotatedInitializer);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0].variant().is<checked::DynEraseStep>());
  ZC_IF_SOME(step, adjustment.steps[0].variant().tryGet<checked::DynEraseStep>()) {
    ZC_EXPECT(candidate.witnessStore.contains(step.witnesses));
  }
}

// The recorded DynErase coercion survives the full checked-facts verifier and
// repository adoption with its canonical encoding, proving the fact is
// publishable rather than merely constructed.
ZC_TEST("ConcreteToDynErasure.VerifiesAndAdoptsDynEraseCoercion") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let d: dyn Drawable = c;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.coercions().size() == 1);
}

// A concrete type with no impl of the declared dyn interface is a ZOM4018
// source rejection, never an invariant.
ZC_TEST("ConcreteToDynErasure.RejectsConcreteWithoutImpl") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "struct Square {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(s: Square) -> i32 {\n    let d: dyn Drawable = s;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::CheckerTraitNotImplemented());
}

// An unrelated primitive type erased to a dyn interface is also ZOM4018.
ZC_TEST("ConcreteToDynErasure.RejectsUnrelatedConcreteType") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "fn erase(v: i32) -> i32 {\n    let d: dyn Drawable = v;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::CheckerTraitNotImplemented());
}

// Copying an already-dyn parameter into a same-shape dyn local is an identity
// move: no DynErase coercion and no rejection (previously an invariant ICE).
ZC_TEST("ConcreteToDynErasure.IdentityDynParameterCopyNeedsNoCoercion") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "fn copy(d: dyn Drawable) -> i32 {\n    let b: dyn Drawable = d;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  ZC_EXPECT(result.get<checked::CheckedFactsCandidate>().coercions.size() == 0);
}

ZC_TEST("ConcreteToDynErasure.DirectCallResultKeepsItsExistentialIdentity") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
fn keep(value: dyn Drawable) -> dyn Drawable {
    return value;
}
fn forward(value: dyn Drawable) -> dyn Drawable {
    return keep(value);
}
fn copy(value: dyn Drawable) -> i32 {
    let first = keep(value);
    let next = first;
    let copied: dyn Drawable = next;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.calls().entries().size() == 2);
  ZC_EXPECT(facts.coercions().size() == 0);
}

ZC_TEST("ConcreteToDynErasure.AssociatedTypeWitnessIsSharedAcrossInitializers") {
  PrimitiveBinaryFixture fixture(R"zom(interface Iterator { type Item; }
struct Counter {}
impl Iterator for Counter { type Item = i32; }
fn erase(first: Counter, second: Counter) -> i32 {
    let one: dyn Iterator<Item = i32> = first;
    let two: dyn Iterator<Item = i32> = second;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.coercions().size() == 2);
  const auto& witnesses = facts.witnessStore();
  const auto records = witnesses.records();
  ZC_REQUIRE(records.size() == 1);
  ZC_REQUIRE(records[0].value.entries.size() == 1);
  const auto& entry = records[0].value.entries[0];
  ZC_REQUIRE(entry.associatedBindings.size() == 1);
  ZC_EXPECT(entry.associatedBindings[0].type ==
            fixture.primitive(type::semantic::PrimitiveKind::I32));
  auto witnessId = witnesses.idAt(0);
  ZC_REQUIRE(witnessId != zc::none);
  for (const auto& adjustment : facts.coercions().entries()) {
    ZC_EXPECT(adjustment.value.site == checked::CoercionSite::AnnotatedInitializer);
    ZC_REQUIRE(adjustment.value.steps.size() == 1);
    const auto& step = adjustment.value.steps[0].variant();
    ZC_REQUIRE(step.is<checked::DynEraseStep>());
    ZC_EXPECT(step.get<checked::DynEraseStep>().witnesses == ZC_ASSERT_NONNULL(witnessId));
  }
}

ZC_TEST("DynMarkerBounds.ReorderedBodyAnnotationIsAnIdentityCopy") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface First {}
interface Second {}
fn copy(value: dyn Drawable + Second + First) -> i32 {
    let local: dyn Drawable + First + Second = value;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.coercions().size() == 0);
}

ZC_TEST("DynMarkerBounds.BodyAnnotationMismatchRendersBothMarkers") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface First {}
interface Second {}
fn copy(value: dyn Drawable + First) -> i32 {
    let local: dyn Drawable + Second = value;
    return 1;
}
)zom");
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& failures = result.get<checked::CheckedFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(fixture.render(failures[0].arguments[0]) == "dyn app::Drawable + app::Second"_zc);
  ZC_EXPECT(fixture.render(failures[0].arguments[1]) == "dyn app::Drawable + app::First"_zc);
}

ZC_TEST("DynMarkerBounds.BodyAnnotationReportsEveryInvalidBound") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface Marker {}
struct Plain {}
fn check() -> i32 {
    let local: dyn Drawable + Missing + Plain + Marker + app::Marker;
    return 1;
}
)zom");
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<BodyTypeAnnotationsRejected>());
  const auto& failures = result.get<BodyTypeAnnotationsRejected>().failures;
  ZC_REQUIRE(failures.size() == 3);
  ZC_EXPECT(failures[0].diagnostic == signature::SignatureSourceDiagnostic::TypeNameUnresolved);
  ZC_EXPECT(failures[1].diagnostic ==
            signature::SignatureSourceDiagnostic::DynMarkerNotMarkerInterface);
  ZC_EXPECT(failures[2].diagnostic ==
            signature::SignatureSourceDiagnostic::DuplicateInterfaceBound);
}

ZC_TEST("DynMarkerBounds.PublishesErasureWithExplicitMarkerProof") {
  PrimitiveBinaryFixture fixture(R"zom(interface Drawable { fn draw(this); }
interface Marker {}
struct Circle {}
impl Drawable for Circle {}
unsafe impl Marker for Circle;
fn erase(value: Circle) -> i32 {
    let local: dyn Drawable + Marker = value;
    return 1;
}
)zom");
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.coercions().size() == 1);
  const auto& adjustment = facts.coercions().entries()[0].value;
  ZC_EXPECT(adjustment.site == checked::CoercionSite::AnnotatedInitializer);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  const auto& step = adjustment.steps[0].variant();
  ZC_REQUIRE(step.is<checked::DynEraseStep>());
  const auto& erase = step.get<checked::DynEraseStep>();
  const auto target = fixture.semanticTypes().get(adjustment.destination);
  ZC_REQUIRE(target.is<type::SemanticTypeLookup>());
  const auto& data = target.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  const auto& existential = data.get<type::semantic::ExistentialTypeData>();
  ZC_EXPECT(existential.markers.size() == 1);
  ZC_EXPECT(existential.principal.definition == erase.interface.interface);
  const auto& witness = ZC_REQUIRE_NONNULL(facts.witnessStore().lookup(erase.witnesses)).value;
  ZC_REQUIRE(witness.entries.size() == 1);
  ZC_EXPECT(witness.entries[0].subject == adjustment.source);
  ZC_EXPECT(witness.entries[0].interface.interface == erase.interface.interface);
  ZC_EXPECT(witness.entries[0].impl == erase.impl);
}

// Chaining through an earlier dyn-erased local records only one erasure; the
// dyn-to-dyn second copy is an identity move rather than a fabricated erasure.
ZC_TEST("ConcreteToDynErasure.ErasedLocalChainRecordsSingleErasure") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let a: dyn Drawable = c;\n"
      "    let b: dyn Drawable = a;\n    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsCandidate>());
  ZC_EXPECT(result.get<checked::CheckedFactsCandidate>().coercions.size() == 1);
}

// Moving an erased dyn local back into a concrete local is an unsound
// downcast and must fail as an ordinary type mismatch, never be accepted.
ZC_TEST("ConcreteToDynErasure.RejectsDynToConcreteDowncast") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn erase(c: Circle) -> i32 {\n    let a: dyn Drawable = c;\n"
      "    let b: Circle = a;\n    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic == checked::CheckerErrorId::TypeCheckerTypeMismatch());
}

// A generic concrete type with a real impl is outside the non-generic erasure
// slice; it reports a semantics-unavailable diagnostic, not a false
// "trait not implemented" obligation.
ZC_TEST("ConcreteToDynErasure.GenericConcreteReportsUnsupportedNotMissingImpl") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Box<T> {}\n"
      "impl Drawable for Box<i32> {}\n"
      "fn erase(b: Box<i32>) -> i32 {\n    let d: dyn Drawable = b;\n"
      "    let x: i32 = 1;\n    return x;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::GenericConcreteDynErasureUnsupported());
}

// Passing a concrete value to a dyn parameter attaches a single DynErase
// adjustment to the call's argument fact (argument-position erasure).
ZC_TEST("ConcreteToDynErasure.ArgumentPositionAttachesDynEraseAdjustment") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Circle {}\n"
      "impl Drawable for Circle {}\n"
      "fn render(d: dyn Drawable) -> i32 { return 1; }\n"
      "fn erase(c: Circle) -> i32 {\n    let r: i32 = render(c);\n    return r;\n}\n"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().entries().size() == 1);
  const auto& call = facts.calls().entries()[0].value;
  ZC_REQUIRE(call.invocation.arguments.size() == 1);
  const auto& argument = call.invocation.arguments[0];
  ZC_REQUIRE(argument.adjustment != zc::none);
  const auto& adjustment = ZC_ASSERT_NONNULL(argument.adjustment);
  ZC_EXPECT(adjustment.site == checked::CoercionSite::Argument);
  ZC_EXPECT(adjustment.source == argument.sourceType);
  ZC_EXPECT(adjustment.destination == argument.parameterType);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0].variant().is<checked::DynEraseStep>());
  ZC_IF_SOME(step, adjustment.steps[0].variant().tryGet<checked::DynEraseStep>()) {
    ZC_EXPECT(facts.witnessStore().contains(step.witnesses));
  }
  // Argument erasures do not occupy the top-level coercion map.
  ZC_EXPECT(facts.coercions().size() == 0);
}

// A concrete argument with no impl of the dyn parameter interface is
// ZOM4018 at the argument site.
ZC_TEST("ConcreteToDynErasure.ArgumentPositionRejectsMissingImpl") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Square {}\n"
      "fn render(d: dyn Drawable) -> i32 { return 1; }\n"
      "fn erase(s: Square) -> i32 {\n    let r: i32 = render(s);\n    return r;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::CheckerTraitNotImplemented());
}

// A generic concrete argument with a real impl is ZOM4124, not a false 4018.
ZC_TEST("ConcreteToDynErasure.ArgumentPositionGenericReportsUnsupported") {
  PrimitiveBinaryFixture fixture(
      "class RecoveryOwner {}\n"
      "interface Drawable {\n    fn draw(this);\n}\n"
      "struct Box<T> {}\n"
      "impl Drawable for Box<i32> {}\n"
      "fn render(d: dyn Drawable) -> i32 { return 1; }\n"
      "fn erase(b: Box<i32>) -> i32 {\n    let r: i32 = render(b);\n    return r;\n}\n"_zc);
  auto result = fixture.runBodyChecker();
  ZC_REQUIRE(result.is<checked::CheckedFactsSourceRejected>());
  const auto& rejection = result.get<checked::CheckedFactsSourceRejected>();
  ZC_REQUIRE(rejection.failures.size() >= 1);
  ZC_EXPECT(rejection.failures[0].diagnostic ==
            checked::CheckerErrorId::GenericConcreteDynErasureUnsupported());
}

ZC_TEST("BodyAggregates.PreserveConcreteSourcesOfStructAndEnumErasure") {
  PrimitiveBinaryFixture fixture(R"zom(
interface Signal { fn read(this) -> i32; }
struct Gauge { value: i32 }
enum Mode { Idle, On = 7 }
impl Signal for Gauge { fn read(this) -> i32 { return 1; } }
impl Signal for Mode { fn read(this) -> i32 { return 2; } }
fn from_struct() -> i32 {
  let signal: dyn Signal = Gauge { value: 1 };
  return signal.read();
}
fn from_enum() -> i32 {
  let signal: dyn Signal = Mode::On;
  return signal.read();
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.coercions().size() == 2);
  ZC_REQUIRE(facts.aggregates().entries().size() == 1);
  const auto& literal = facts.aggregates().entries()[0].value;
  const auto& structAdjustment = ZC_REQUIRE_NONNULL(facts.coercions().entryFor(literal.node));
  ZC_EXPECT(structAdjustment.value.source == literal.resultType);

  zc::Maybe<identity::ImplId> structImpl;
  zc::Maybe<identity::ImplId> enumImpl;
  for (const auto& entry : facts.coercions().entries()) {
    const auto& adjustment = entry.value;
    ZC_EXPECT(adjustment.site == checked::CoercionSite::AnnotatedInitializer);
    ZC_EXPECT(adjustment.destination == structAdjustment.value.destination);
    ZC_EXPECT(adjustment.source != adjustment.destination);
    ZC_REQUIRE(adjustment.steps.size() == 1);
    const auto& step = adjustment.steps[0].variant();
    ZC_REQUIRE(step.is<checked::DynEraseStep>());
    const auto& erase = step.get<checked::DynEraseStep>();
    ZC_EXPECT(facts.witnessStore().contains(erase.witnesses));
    if (entry.key == literal.node) {
      structImpl = erase.impl;
      continue;
    }
    enumImpl = erase.impl;
    const auto& discriminant = ZC_REQUIRE_NONNULL(facts.literals().entryFor(entry.key)).value;
    ZC_EXPECT(adjustment.source == discriminant.type);
    const auto integer = discriminant.literal.integerValue();
    const uint8_t expected[] = {7};
    ZC_EXPECT(ZC_REQUIRE_NONNULL(integer).magnitude.asPtr() == zc::arrayPtr(expected));
  }
  ZC_EXPECT(ZC_REQUIRE_NONNULL(structImpl) != ZC_REQUIRE_NONNULL(enumImpl));
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
