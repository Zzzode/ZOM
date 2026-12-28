// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"

namespace zomlang::compiler::checker::body {
namespace {

using namespace primitive_binary_test;

ZC_TEST("BodyBorrows.ReferenceCallsAndSharedReborrowProduceExactTypes") {
  PrimitiveBinaryFixture fixture(R"zom(
fn initial() -> i32 { return 21; }
fn read(input: &i32) -> i32 { return *input; }
fn forward(input: &i32) -> &i32 { return &*input; }
fn entry() -> i32 {
  mut value = initial();
  let exclusive = &mut value;
  let shared = forward(&*exclusive);
  *exclusive += read(shared);
  return *exclusive;
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_EXPECT(facts.unsafeOperations().entries().size() == 0);
  size_t referenceCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& call = entry.value.invocation;
    if (!call.selected.variant().is<checked::DirectCallable>() || call.arguments.empty()) {
      continue;
    }
    ++referenceCalls;
    ZC_REQUIRE(call.arguments.size() == 1);
    const auto& argument = call.arguments[0];
    ZC_EXPECT(argument.sourceType == argument.parameterType);
    ZC_EXPECT(argument.adjustment == zc::none);
    auto type = fixture.semanticTypes().get(argument.sourceType);
    ZC_REQUIRE(type.is<type::SemanticTypeLookup>());
    const auto& data = type.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(data.is<type::semantic::ReferenceTypeData>());
    ZC_EXPECT(data.get<type::semantic::ReferenceTypeData>().mutability ==
              type::semantic::Mutability::Const);
  }
  ZC_EXPECT(referenceCalls == 2);
}

ZC_TEST("BodyBorrows.ExternCallsRetainDirectIdentityAndLexicalAcknowledgement") {
  PrimitiveBinaryFixture fixture(R"zom(
extern "Cdecl" { fn foreign(value: *mut i32) -> *mut i32; }
fn local(value: *mut i32) -> *mut i32 { return value; }
fn checked(value: *mut i32) -> *mut i32 { return unsafe { local(foreign(value)) }; }
fn unchecked(value: *mut i32) -> *mut i32 { return foreign(value); }
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().size() == 3);
  ZC_REQUIRE(facts.unsafeOperations().size() == 2);
  zc::Maybe<identity::DefId> foreign;
  zc::Maybe<identity::DefId> local;
  size_t acknowledged = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& call = entry.value.invocation;
    ZC_REQUIRE(call.selected.variant().is<checked::DirectCallable>());
    const auto definition = call.selected.variant().get<checked::DirectCallable>().callee;
    ZC_REQUIRE(call.arguments.size() == 1);
    const auto& argument = call.arguments[0];
    ZC_EXPECT(argument.sourceType == argument.parameterType);
    ZC_EXPECT(argument.adjustment == zc::none);
    ZC_EXPECT(call.resultType == argument.parameterType);
    const auto& tree = fixture.tree();
    const ast::NodeId callee(tree.node(entry.key).payload.words[ast::kCallExpressionCalleeWord]);
    const auto name =
        tree.ident(ast::IdentId(tree.node(callee).payload.words[ast::kIdentExprNameWord]));
    const auto operation = facts.unsafeOperations().entryFor(entry.key);
    if (name == "local"_zc) {
      local = definition;
      ZC_EXPECT(operation == zc::none);
      continue;
    }
    ZC_REQUIRE(name == "foreign"_zc);
    ZC_IF_SOME(previous, foreign) { ZC_EXPECT(previous == definition); }
    foreign = definition;
    const auto& boundary = ZC_REQUIRE_NONNULL(operation).value;
    ZC_EXPECT(boundary.operationNode == entry.key);
    ZC_EXPECT(boundary.operation == checked::UnsafeOperation::ExternCall);
    const auto enclosing = tree.enclosingUnsafeBlock(entry.key);
    ZC_EXPECT(boundary.acknowledged == static_cast<bool>(enclosing));
    if (boundary.acknowledged) {
      ++acknowledged;
      ZC_EXPECT(ZC_REQUIRE_NONNULL(boundary.enclosingUnsafeNode) == enclosing);
    } else {
      ZC_EXPECT(boundary.enclosingUnsafeNode == zc::none);
    }
  }
  ZC_EXPECT(acknowledged == 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(foreign) != ZC_REQUIRE_NONNULL(local));
}

ZC_TEST("BodyBorrows.ProjectedPlacesCarryMutabilityAndFieldIdentity") {
  PrimitiveBinaryFixture fixture(R"zom(
struct Cell { mut value: i32, }
fn entry() -> i32 {
  mut cell = Cell { value: 12 };
  let field = &mut cell.value;
  *field += 1;
  let reference = &mut cell;
  (*reference).value = 22;
  reference.value += 1;
  mut values: [i32; 2] = [1, 2];
  let item = &mut values[1];
  *item = reference.value;
  return *item;
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  size_t writableDereferencedFields = 0;
  size_t borrowedIndex = 0;
  for (const auto& entry : facts.places().entries()) {
    const auto& place = entry.value;
    if (place.projections.size() != 1) continue;
    const auto& projection = place.projections[0].variant();
    if (place.root.variant().is<checked::DereferencePlaceRoot>()) {
      ZC_EXPECT(projection.is<checked::FieldProjection>());
      ZC_EXPECT(place.mutablePlace);
      ++writableDereferencedFields;
    } else if (projection.is<checked::IndexProjection>()) {
      ZC_EXPECT(place.mutablePlace);
      ++borrowedIndex;
    }
  }
  ZC_EXPECT(writableDereferencedFields == 3);
  ZC_EXPECT(borrowedIndex == 1);
}

ZC_TEST("BodyBorrows.ReceiverCallsCarrySharedAndMutableArguments") {
  PrimitiveBinaryFixture fixture(R"zom(
struct Counter {
  mut value: i32,
  mutating fn exchange(this, other: &mut i32, add: &i32) {
    let previous = this.value;
    this.value = *other + *add;
    *other = previous;
  }
}
fn entry() -> i32 {
  mut box = Counter { value: 18 };
  mut other: i32 = 21;
  let add: i32 = 3;
  box.exchange(&mut other, &add);
  return box.value + other;
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  size_t methodCalls = 0;
  for (const auto& entry : facts.calls().entries()) {
    const auto& call = entry.value.invocation;
    if (!call.selected.variant().is<checked::ConcreteMethodCallable>()) continue;
    ++methodCalls;
    ZC_REQUIRE(call.receiverMode != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(call.receiverMode) == signature::ReceiverMode::Mutable);
    ZC_REQUIRE(call.arguments.size() == 2);
    for (const auto& argument : call.arguments) {
      ZC_EXPECT(argument.sourceType == argument.parameterType);
      ZC_EXPECT(argument.adjustment == zc::none);
    }
  }
  ZC_EXPECT(methodCalls == 1);
}

ZC_TEST("BodyBorrows.DestructorCallsSharedMethodThroughMutableReceiver") {
  PrimitiveBinaryFixture fixture(R"zom(
struct Resource {
  handle: i32,
  fn cleanup(this) -> i32 { return this.handle; }
  deinit() { this.cleanup(); }
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.calls().size() == 1);
  const auto& call = facts.calls().entries()[0].value.invocation;
  ZC_EXPECT(call.selected.variant().is<checked::ConcreteMethodCallable>());
  ZC_EXPECT(call.arguments.empty());
  ZC_EXPECT(call.resultType == fixture.primitive(type::semantic::PrimitiveKind::I32));
  ZC_EXPECT(call.receiverMode == checked::ReceiverMode::Shared);
  const auto& receiver = ZC_REQUIRE_NONNULL(call.receiver);
  ZC_EXPECT(fixture.tree().node(receiver.sourceNode).kind == ast::SyntaxKind::ThisExpr);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(facts.nodeTypes().entryFor(receiver.sourceNode)).value ==
            receiver.sourceType);
  const auto& adjustment = ZC_REQUIRE_NONNULL(call.receiverAdjustment);
  ZC_EXPECT(adjustment.source == receiver.sourceType);
  ZC_EXPECT(adjustment.destination == receiver.parameterType);
  ZC_REQUIRE(adjustment.steps.size() == 1);
  ZC_EXPECT(adjustment.steps[0] == checked::ReceiverAdjustmentStep::BorrowShared);
  auto source = fixture.semanticTypes().get(receiver.sourceType);
  auto parameter = fixture.semanticTypes().get(receiver.parameterType);
  ZC_REQUIRE(source.is<type::SemanticTypeLookup>());
  ZC_REQUIRE(parameter.is<type::SemanticTypeLookup>());
  const auto& from = source.get<type::SemanticTypeLookup>().data();
  const auto& to = parameter.get<type::SemanticTypeLookup>().data();
  using type::semantic::ReferenceTypeData;
  ZC_REQUIRE(from.is<ReferenceTypeData>());
  ZC_REQUIRE(to.is<ReferenceTypeData>());
  ZC_EXPECT(from.get<ReferenceTypeData>().mutability == type::semantic::Mutability::Mutable);
  ZC_EXPECT(to.get<ReferenceTypeData>().mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(from.get<ReferenceTypeData>().referent == to.get<ReferenceTypeData>().referent);
}

ZC_TEST("BodyBorrows.DestructorRejectsMutatingSelfCall") {
  expectBodyFailure(R"zom(
struct Resource {
  mut handle: i32,
  mutating fn cleanup(this) { this.handle = 0; }
  deinit() { this.cleanup(); }
}
)zom"_zc,
                    Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "this"_zc);
}

ZC_TEST("BodyBorrows.UnsafeStatementsAndExpressionTailProduceDistinctTypes") {
  PrimitiveBinaryFixture fixture(R"zom(
fn sink() -> i32 { return 1; }
fn entry(pointer: *mut i32, source: *const i32, active: bool) -> i32 {
  let destination = pointer;
  unsafe {};
  unsafe { sink(); };
  unsafe { *destination = 1; };
  unsafe {
    let snapshot = *source;
    if (active) { *destination += snapshot; }
  };
  return unsafe {
    let snapshot = *destination;
    (active ? snapshot + 1 : *source)
  };
}
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  const auto unit = fixture.primitive(type::semantic::PrimitiveKind::Unit);
  const auto i32 = fixture.primitive(type::semantic::PrimitiveKind::I32);
  size_t unitBlocks = 0;
  size_t valueBlocks = 0;
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (fixture.tree().node(entry.key).kind != ast::SyntaxKind::UnsafeBlockExpr) continue;
    if (entry.value == unit) ++unitBlocks;
    if (entry.value == i32) ++valueBlocks;
  }
  ZC_EXPECT(unitBlocks == 4);
  ZC_EXPECT(valueBlocks == 1);
  ZC_REQUIRE(facts.unsafeOperations().entries().size() == 5);
  for (const auto& entry : facts.unsafeOperations().entries()) {
    ZC_EXPECT(entry.value.operation == checked::UnsafeOperation::RawDereference);
    ZC_EXPECT(entry.value.acknowledged);
    ZC_EXPECT(entry.value.enclosingUnsafeNode != zc::none);
  }
}

ZC_TEST("BodyBorrows.RejectsInvalidMutableBorrowsAndDereferenceWrites") {
  const zc::StringPtr local[] = {"`value`"_zc};
  const zc::StringPtr reference[] = {"`reference`"_zc};
  const zc::StringPtr pointer[] = {"`pointer`"_zc};
  const zc::StringPtr types[] = {"i32"_zc, "bool"_zc};
  expectBodyFailure("fn f() { let value = 5; let r = &mut value; }"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "&mut value"_zc,
                    zc::arrayPtr(local));
  expectBodyFailure("fn f(reference: &i32) { let r = &mut *reference; }"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation,
                    "&mut *reference"_zc, zc::arrayPtr(reference));
  expectBodyFailure("fn f(reference: &i32) { *reference = 1; }"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "*reference = 1"_zc,
                    zc::arrayPtr(reference));
  expectBodyFailure("fn f(pointer: *const i32) { unsafe { *pointer = 1; }; }"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "*pointer = 1"_zc,
                    zc::arrayPtr(pointer));
  expectBodyFailure("fn f(reference: &mut i32) { *reference = false; }"_zc,
                    Error::TypeCheckerTypeMismatch(), Producer::Inference, "*reference = false"_zc,
                    zc::arrayPtr(types));
}

ZC_TEST("BodyBorrows.RejectsConstructingSafeReferencesThroughRawPointers") {
  expectBodyFailure("fn f(pointer: *const &i32) { unsafe { let r = &*(*pointer); }; }"_zc,
                    Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "*pointer"_zc);
  expectBodyFailure("fn f(pointer: *const &i32) { let r = unsafe { *pointer }; }"_zc,
                    Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "*pointer"_zc);
  expectBodyFailure(
      "struct Pair { value: i32, } "
      "fn f(pointer: *const Pair) { unsafe { let r = &(*pointer).value; }; }"_zc,
      Error::FunctionBodySemanticsUnavailable(), Producer::Inference, "&(*pointer).value"_zc);
}

ZC_TEST("BodyBorrows.ConstAddressabilityRejectsBorrowsAndKeepsImmutableLetRules") {
  const zc::StringPtr names[] = {"`C`"_zc};
  expectBodyFailure("const C: i32 = 1; fn f() { let r = &C; }"_zc,
                    Error::ConstantAddressUnavailable(), Producer::Mutation, "&C"_zc,
                    zc::arrayPtr(names));
  expectBodyFailure("const C: i32 = 1; fn f() { let r = &mut C; }"_zc,
                    Error::ConstantAddressUnavailable(), Producer::Mutation, "&mut C"_zc,
                    zc::arrayPtr(names));
  expectBodyFailure("const C: i32 = 1; fn f() { C = 2; }"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "C = 2"_zc,
                    zc::arrayPtr(names));
  expectBodyFailure("fn f() { const C: i32 = 1; let r = &C; }"_zc,
                    Error::ConstantAddressUnavailable(), Producer::Mutation, "&C"_zc,
                    zc::arrayPtr(names));

  PrimitiveBinaryFixture sharedLet("let B: i32 = 1; fn f() { let r = &B; }"_zc);
  auto sharedResult = sharedLet.runBodyChecker();
  ZC_EXPECT(sharedResult.is<checked::CheckedFactsCandidate>());

  const zc::StringPtr localNames[] = {"`B`"_zc};
  expectBodyFailure("let B: i32 = 1; fn f() { let r = &mut B; }"_zc,
                    Error::CannotMutateImmutableVariable(), Producer::Mutation, "&mut B"_zc,
                    zc::arrayPtr(localNames));
  expectBodyFailure("let B: i32 = 1; fn f() { B = 2; }"_zc, Error::CannotMutateImmutableVariable(),
                    Producer::Mutation, "B = 2"_zc, zc::arrayPtr(localNames));
}

}  // namespace
}  // namespace zomlang::compiler::checker::body
