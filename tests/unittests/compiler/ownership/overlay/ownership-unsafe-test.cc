// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::ownership {
namespace {

using checker::checked::UnsafeOperation;
using checker::checked::UnsafeRequirement;
using diagnostics::DiagID;
using mir::MirPipelineFixture;

zc::ArrayPtr<const MirUnsafeOccurrence> occurrences(const MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto& checked = session.getVerifiedHirModules()[0].admittedCheckedModule();
  const auto functions = session.getOwnershipCheckedMirModules()[0].eventOverlay().functions();
  ZC_REQUIRE(functions.size() == 1);
  const auto values = functions[0].unsafeOccurrences.asPtr();
  ZC_EXPECT(checked.unsafeOperations().size() == values.size());
  for (const auto& item : values) {
    ZC_EXPECT(item.key.event.location.owner == functions[0].owner);
    ZC_EXPECT(item.requirement == UnsafeRequirement::RawPointerBoundary);
    const auto& enter = ZC_REQUIRE_NONNULL(item.acknowledgement);
    ZC_EXPECT(enter.location.owner == functions[0].owner);
    ZC_EXPECT(enter.operandOrdinal == 0);
    ZC_REQUIRE(enter.location.point.kind() == MirPointKind::BeforeStatement);
    const auto& point = enter.location.point.beforeStatementValue();
    const auto& block = fixture.builtMir().functions()[0].blocks[point.block.ordinal() - 1];
    const auto& statement = block.statements[point.ordinal];
    ZC_REQUIRE(statement.kind() == mir::MirStatementKind::UnsafeScopeBoundary);
    ZC_EXPECT(statement.unsafeScopeBoundaryValue().kind == mir::MirUnsafeScopeBoundaryKind::Enter);
    ZC_EXPECT(statement.sourceSpan().byteStart < item.sourceSpan.byteStart);
    ZC_EXPECT(statement.sourceSpan().byteEnd > item.sourceSpan.byteEnd);
  }
  return values;
}

void expectSite(const MirUnsafeOccurrence& occurrence, zc::StringPtr source, zc::StringPtr spelling,
                uint32_t operand, uint32_t ordinal,
                UnsafeOperation operation = UnsafeOperation::RawDereference) {
  ZC_EXPECT(occurrence.operation == operation);
  ZC_EXPECT(occurrence.key.event.operandOrdinal == operand);
  ZC_EXPECT(occurrence.key.unsafeOrdinal == ordinal);
  const auto span = occurrence.sourceSpan;
  ZC_EXPECT(span.file == ir::SourceFileId::ModuleSource);
  ZC_REQUIRE(span.byteStart < span.byteEnd && span.byteEnd <= source.size());
  ZC_EXPECT(source.slice(span.byteStart, span.byteEnd) == spelling.asArray(), spelling);
}

ZC_TEST("Unsafe accesses preserve base-to-result order and restart ordinals at each operand") {
  constexpr auto source = R"zom(
fn read(a: *const *const i32, b: *const *const i32) -> i32 {
  return unsafe { * *a + * *b };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 4);
  expectSite(items[0], source, "*a"_zc, 0, 0);
  expectSite(items[1], source, "* *a"_zc, 0, 1);
  expectSite(items[2], source, "*b"_zc, 1, 0);
  expectSite(items[3], source, "* *b"_zc, 1, 1);
  for (const auto& item : items) {
    ZC_EXPECT(item.key.event.location == items[0].key.event.location);
    ZC_EXPECT(item.acknowledgement == items[0].acknowledgement);
  }
}

ZC_TEST("Unsafe cast follows both input projections without introducing a transfer slot") {
  constexpr auto source = R"zom(
fn reinterpret(p: *const *const *const i32) -> *const u32 {
  return unsafe { (* *p) as *const u32 };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 3);
  expectSite(items[0], source, "*p"_zc, 0, 0);
  expectSite(items[1], source, "* *p"_zc, 0, 1);
  expectSite(items[2], source, "(* *p) as *const u32"_zc, 0, 2, UnsafeOperation::RawCast);
  ZC_EXPECT(items[0].key.event == items[2].key.event);
  ZC_EXPECT(items[1].key.event == items[2].key.event);
}

ZC_TEST("External call follows its unsafe argument accesses and retains their scope") {
  constexpr auto source = R"zom(
extern "C" {
  fn absorb(a: i32, b: i32) -> i32;
}
fn sum(a: *const *const i32, b: *const i32) -> i32 {
  return unsafe { absorb(* *a, *b) };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 4);
  expectSite(items[0], source, "*a"_zc, 0, 0);
  expectSite(items[1], source, "* *a"_zc, 0, 1);
  expectSite(items[2], source, "*b"_zc, 1, 0);
  expectSite(items[3], source, "absorb(* *a, *b)"_zc, 2, 0, UnsafeOperation::ExternCall);
  for (const auto& item : items) {
    ZC_EXPECT(item.key.event.location.point.kind() == MirPointKind::BeforeTerminator);
    ZC_EXPECT(item.key.event.location == items[3].key.event.location);
    ZC_EXPECT(item.acknowledgement == items[3].acknowledgement);
  }
}

ZC_TEST("A shared borrow between raw accesses introduces no unsafe occurrence") {
  constexpr auto source = R"zom(
fn read(left: *const i32, right: *const i32) -> i32 {
  return unsafe {
    let first = *left;
    let loan = &first;
    *loan + *right
  };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 2);
  for (const auto& item : items) {
    ZC_REQUIRE(item.key.event.location.point.kind() == MirPointKind::BeforeStatement);
  }
  expectSite(items[0], source, "*left"_zc, 0, 0);
  expectSite(items[1], source, "*right"_zc, 1, 0);
  ZC_EXPECT(items[0].acknowledgement == items[1].acknowledgement);
  const auto& first = items[0].key.event.location.point.beforeStatementValue();
  const auto& last = items[1].key.event.location.point.beforeStatementValue();
  ZC_REQUIRE(first.block == last.block && first.ordinal < last.ordinal);
  const auto& block = fixture.builtMir().functions()[0].blocks[first.block.ordinal() - 1];
  size_t borrows = 0;
  for (auto index = first.ordinal + 1; index < last.ordinal; ++index) {
    if (block.statements[index].kind() == mir::MirStatementKind::BorrowCreation) ++borrows;
  }
  ZC_EXPECT(borrows == 1);
}

ZC_TEST("Code pointer arguments follow the callee slot and keep their scope on return") {
  constexpr auto source = R"zom(
fn update(operation: fn(i32, i32) -> i32, a: *const *const i32, b: *const i32, c: *const i32) -> i32 {
  return unsafe {
    let sum = operation(* *a, *b);
    sum + *c
  };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 4);
  expectSite(items[0], source, "*a"_zc, 1, 0);
  expectSite(items[1], source, "* *a"_zc, 1, 1);
  expectSite(items[2], source, "*b"_zc, 2, 0);
  expectSite(items[3], source, "*c"_zc, 1, 0);
  ZC_EXPECT(items[0].key.event == items[1].key.event);
  ZC_EXPECT(items[0].key.event.location == items[2].key.event.location);
  for (const auto& item : items) { ZC_EXPECT(item.acknowledgement == items[0].acknowledgement); }
  ZC_REQUIRE(items[0].key.event.location.point.kind() == MirPointKind::BeforeTerminator);
  ZC_REQUIRE(items[3].key.event.location.point.kind() == MirPointKind::BeforeStatement);
  const auto& point = items[0].key.event.location.point.beforeTerminatorValue();
  const auto& end = fixture.builtMir().functions()[0].blocks[point.block.ordinal() - 1].terminator;
  ZC_REQUIRE(end.kind() == mir::MirTerminatorKind::CodePointerCall);
  ZC_EXPECT(items[3].key.event.location.point.beforeStatementValue().block ==
            end.codePointerCallValue().normalTarget);
}

ZC_TEST("Enum tag reads leave the enclosing unsafe scope active in both match arms") {
  constexpr auto source = R"zom(
enum Side { Left, Right }
fn choose(side: Side, left: *const i32, right: *const i32) -> i32 {
  return unsafe {
    let selected = match (side) {
      when Side::Left => *left;
      when Side::Right => *right;
    };
    selected
  };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 2);
  for (const auto& item : items) {
    ZC_REQUIRE(item.key.event.location.point.kind() == MirPointKind::BeforeStatement);
  }
  expectSite(items[0], source, "*left"_zc, 0, 0);
  expectSite(items[1], source, "*right"_zc, 0, 0);
  ZC_EXPECT(items[0].acknowledgement == items[1].acknowledgement);
  const auto& enter = ZC_REQUIRE_NONNULL(items[0].acknowledgement);
  const auto scopeBlock = enter.location.point.beforeStatementValue().block;
  const auto left = items[0].key.event.location.point.beforeStatementValue().block;
  const auto right = items[1].key.event.location.point.beforeStatementValue().block;
  ZC_EXPECT(left != right && left != scopeBlock && right != scopeBlock);
}

ZC_TEST("Unsafe acknowledgement follows branches and early exits and restores its parent") {
  constexpr auto source = R"zom(
fn choose(a: *const i32, b: *const i32, dst: *mut i32, flag: bool, early: bool) -> i32 {
  unsafe {
    if (flag) {
      *dst = *a;
    } else {
      unsafe { *dst = *b; };
    }
    if (early) { return *dst; }
    *dst += *a;
  };
  return unsafe { *dst };
}
)zom"_zc;
  const MirPipelineFixture fixture(source);
  const auto items = occurrences(fixture);
  ZC_REQUIRE(items.size() == 8);
  expectSite(items[0], source, "*a"_zc, 0, 0);
  expectSite(items[1], source, "*dst"_zc, 2, 0);
  expectSite(items[2], source, "*b"_zc, 0, 0);
  expectSite(items[3], source, "*dst"_zc, 2, 0);
  expectSite(items[4], source, "*dst"_zc, 0, 0);
  expectSite(items[5], source, "*dst"_zc, 0, 0);
  expectSite(items[6], source, "*a"_zc, 1, 0);
  expectSite(items[7], source, "*dst"_zc, 0, 0);
  const auto& outer = ZC_REQUIRE_NONNULL(items[0].acknowledgement);
  const auto& nested = ZC_REQUIRE_NONNULL(items[2].acknowledgement);
  const auto& sibling = ZC_REQUIRE_NONNULL(items[7].acknowledgement);
  ZC_EXPECT(outer != nested && nested != sibling && sibling != outer);
  ZC_EXPECT(items[1].acknowledgement == outer);
  ZC_EXPECT(items[3].acknowledgement == nested);
  for (size_t i = 4; i <= 6; ++i) {
    ZC_EXPECT(items[i].acknowledgement == outer);
    ZC_EXPECT(items[i].key.event.location.point.beforeStatementValue().block !=
              outer.location.point.beforeStatementValue().block);
  }

  const auto input =
      fixture.sessionRef().getOwnershipEventOverlayInput(fixture.builtMir().module());
  const auto& context = ZC_REQUIRE_NONNULL(input);
  const auto reject = [&](auto mutation) {
    auto result = EventOverlayBuilder::build(context);
    ZC_REQUIRE(result.isVerified());
    auto candidate = zc::mv(result).takeVerified();
    mutation(candidate.functions[0].unsafeOccurrences);
    auto verified = EventOverlayVerifier::verify(zc::mv(candidate), context);
    ZC_REQUIRE(verified.isIrInvariantRejected());
    ZC_EXPECT(verified.invariantFailures().facts()[0].kind() == ir::IrFailureKind::InvalidFact);
  };
  reject([&](auto& values) { values[2].acknowledgement = outer; });
  reject([&](auto& values) { values[0].acknowledgement = sibling; });
  reject([](auto& values) { values[0].acknowledgement = zc::none; });
  reject([](auto& values) { values[0].sourceSpan = values[1].sourceSpan; });
  reject([](auto& values) { values[0].operation = UnsafeOperation::RawCast; });
  reject([](auto& values) { values[0].requirement = UnsafeRequirement::None; });
  reject([](auto& values) { ++values[0].key.unsafeOrdinal; });
  reject([](auto& values) { values.removeLast(); });
}

ZC_TEST("An unsafe statement cannot acknowledge a sibling or disable ownership diagnostics") {
  const auto reject = [](zc::StringPtr source, DiagID code, size_t errors) {
    mir::MirPipelineProbe probe(source);
    ZC_REQUIRE(probe.parsed() && probe.bound());
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.incidentCount() == 0);
    ZC_EXPECT(probe.mirModuleCount() == 0);
    ZC_EXPECT(probe.hasOnlyDiagnostic(code));
    ZC_EXPECT(probe.diagnosticCount(code) == errors);
  };
  reject(
      "fn read(a: *const i32, b: *const *const i32, flag: bool) -> i32 {"
      "  if (flag) { return unsafe { *a }; } return * *b; }"_zc,
      DiagID::RawPointerBoundaryRequiresUnsafe, 2);
  reject(
      "import core::marker::{Copy}; struct Cell { value: i32 } impl !Copy for Cell;"
      "fn consume(input: Cell) -> i32 { unsafe { let first = input; return input.value; }; return 0; }"_zc,
      DiagID::UseAfterMove, 1);
  reject(
      "fn conflict() -> i32 { mut value: i32 = 0; unsafe { let loan = &mut value;"
      "  value = 2; return *loan; }; return 0; }"_zc,
      DiagID::MutableBorrowConflicts, 1);
  reject(
      "import core::marker::{Copy, Linear}; struct Cell { value: i32 } impl !Copy for Cell;"
      "unsafe impl Linear for Cell; fn leak() -> i32 { unsafe { let cell = Cell { value: 1 }; }; return 0; }"_zc,
      DiagID::LinearNotConsumed, 1);
}

}  // namespace
}  // namespace zomlang::compiler::ownership
