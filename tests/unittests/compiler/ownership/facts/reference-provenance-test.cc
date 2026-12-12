// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ownership/facts/reference-provenance.h"

#include "tests/unittests/compiler/mir/built-mir-test-access.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::ownership::facts::reference_detail {
namespace {

void expectLocalEscape(zc::StringPtr source) {
  mir::MirPipelineProbe probe(source);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::BorrowDoesNotLiveLongEnough) == 1);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("Named fields retain their own loans through copies and projected writes") {
  expectLocalEscape(R"zom(
struct Holder { kept: &i32, sibling: &i32 }
fn leak(input: &i32, x: i32) -> &i32 {
  let local = x;
  let loan = &local;
  let holder = Holder { kept: input, sibling: loan };
  let view = holder.sibling;
  return view;
}
)zom"_zc);
  expectLocalEscape(R"zom(
struct Holder { mut item: &i32 }
fn leak(input: &i32, x: i32, update: bool) -> &i32 {
  let local = x;
  mut holder = Holder { item: input };
  if (update) { holder.item = &local; }
  return holder.item;
}
)zom"_zc);
  expectLocalEscape(R"zom(
struct Holder { item: &i32 }
fn leak(x: i32) -> &i32 {
  let local = x;
  let loan = &local;
  let holder = Holder { item: loan };
  let view = &holder;
  return (*view).item;
}
)zom"_zc);
}

ZC_TEST("Selecting a sibling, loading a scalar and replacing a loan preserve valid results") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Holder { kept: &i32, mut sibling: &i32 }
fn kept(input: &i32, x: i32) -> &i32 {
  let local = x;
  let loan = &local;
  let holder = Holder { kept: input, sibling: loan };
  return holder.kept;
}
fn loaded(input: &i32, x: i32) -> i32 {
  let local = x;
  let loan = &local;
  let holder = Holder { kept: input, sibling: loan };
  return *holder.sibling;
}
fn replaced(input: &i32, x: i32) -> &i32 {
  let local = x;
  let loan = &local;
  mut holder = Holder { kept: input, sibling: loan };
  holder.sibling = input;
  return holder.sibling;
}
)zom"_zc);
  ZC_EXPECT(fixture.builtMir().functions().size() == 3);
}

ZC_TEST("Constant indices select a single slot and dynamic indices cover every possible slot") {
  const mir::MirPipelineFixture fixture(R"zom(
fn kept(input: &i32, x: i32) -> &i32 {
  let local = x;
  let items = [input, &local];
  return items[0];
}
)zom"_zc);
  ZC_EXPECT(fixture.builtMir().functions().size() == 1);
  expectLocalEscape(R"zom(
fn leak(input: &i32, x: i32) -> &i32 {
  let local = x;
  let items = [input, &local];
  return items[1];
}
)zom"_zc);
  expectLocalEscape(R"zom(
fn leak(input: &i32, x: i32, index: i32) -> &i32 {
  let local = x;
  let items = [input, &local];
  return items[index];
}
)zom"_zc);
}

ZC_TEST("An alias store reaches the destination and a later overwrite removes the stored loan") {
  expectLocalEscape(R"zom(
fn leak(input: &i32, x: i32) -> &i32 {
  let local = x;
  mut slot = input;
  let view = &mut slot;
  *view = &local;
  return slot;
}
)zom"_zc);
  const mir::MirPipelineFixture fixture(R"zom(
fn replaced(input: &i32, x: i32) -> &i32 {
  let local = x;
  mut slot = &local;
  let view = &mut slot;
  *view = input;
  return slot;
}
)zom"_zc);
  ZC_EXPECT(fixture.builtMir().functions().size() == 1);
}

ZC_TEST("Each dereference requires a live pointer and each reborrow preserves its field suffix") {
  expectLocalEscape(R"zom(
struct Holder { mut item: &i32 }
fn load(input: &i32, x: i32) -> i32 {
  mut h = Holder { item: input };
  { let local = x; h.item = &local; }
  let view = &h;
  return *(*view).item;
}
)zom"_zc);
  expectLocalEscape(R"zom(
fn load(input: &i32, x: i32) -> i32 {
  mut slot = input;
  {
    let local = x;
    let view = &mut slot;
    *view = &local;
  }
  return *slot;
}
)zom"_zc);
  const mir::MirPipelineFixture fixture(R"zom(
struct Holder { kept: &i32, mut sibling: &i32 }
fn select(input: &i32, x: i32) -> &i32 {
  let local = x;
  mut h = Holder { kept: input, sibling: input };
  let parent = &mut h;
  let child = &mut (*parent).sibling;
  *child = &local;
  return h.kept;
}
)zom"_zc);
  ZC_EXPECT(fixture.builtMir().functions().size() == 1);
}

ZC_TEST("A whole store observes all surviving field origins after projected overwrites") {
  expectLocalEscape(R"zom(
struct Holder { mut item: i32, other: &i32 }
fn leak(dest: &mut Holder, x: i32) -> i32 {
  let local = x;
  let loan = &local;
  mut holder = Holder { item: 0, other: loan };
  holder.item = x;
  *dest = holder;
  return 0;
}
)zom"_zc);
}

ZC_TEST("Erasure, union payload extraction and environment transfer preserve an issue key") {
  // Exercise the rvalue transfer rules individually using a candidate body.
  // These intermediate carriers need no source-level borrowed-output contract.
  const mir::MirPipelineFixture fixture(
      "fn read(x: i32) -> i32 { let local = x; let loan = &local; return *loan; }"_zc);
  auto handoff = fixture.sessionRef().getOwnershipEventOverlayInput(fixture.builtMir().module());
  auto& input = ZC_REQUIRE_NONNULL(handoff);
  auto repository = fixture.sessionRef().getBorrowEvidenceRepository();
  auto lookup =
      ZC_REQUIRE_NONNULL(repository).capability().lookup(fixture.builtMir().borrowEvidenceLease());
  ZC_REQUIRE(lookup.isResolved());
  auto built = mir::BuiltMirBuilder::build({input.hir, input.body, {}});
  ZC_REQUIRE(built.isVerified());
  auto candidate = zc::mv(built).takeVerified();
  auto& body = mir::BuiltMirTestAccess::functions(candidate)[0];
  auto& block = body.blocks[0];
  auto& statements = block.statements;
  const auto predecessors = predecessorsOf(body);
  ZC_REQUIRE(statements.back().kind() == mir::MirStatementKind::BorrowCreation);
  const auto ordinal = static_cast<uint32_t>(statements.size() - 1);
  const MirEventKey expected{{body.owner, MirPoint::beforeStatement(block.id, ordinal)}, 1};
  const auto loan = statements.back().borrowCreationValue().destination.clone();
  const auto type = loan.resultType();
  const auto append = [&](mir::MirRvalue value) {
    const auto id = ZC_REQUIRE_NONNULL(
        mir::MirLocalId::fromOrdinal(static_cast<uint32_t>(body.locals.size() + 1)));
    body.locals.add(mir::MirLocalDeclaration{id, mir::MirLocalKind::Temporary, type,
                                             block.sourceScope, body.sourceSpan});
    statements.add(mir::MirStatement::storageLive(id, body.sourceSpan));
    mir::MirPlace place(id, type, {}, type);
    statements.add(mir::MirStatement::assign(
        place.clone(), zc::mv(value), mir::MirInitializationKind::Initialize, body.sourceSpan));
    return place;
  };
  const auto trace = [&](const mir::MirPlace& place) {
    return reachingLoans(body, predecessors,
                         {block.id, static_cast<uint32_t>(statements.size()), place.local()},
                         input.body.identities, lookup.evidence(), LoanTrace::Origin);
  };
  const auto erased =
      append(mir::MirRvalue::erase(mir::MirOperand::copy(loan.clone()), type, type));
  const auto wrapped = append(
      mir::MirRvalue::errorUnion(type, type, type, 0, mir::MirOperand::move(erased.clone())));
  const auto tag =
      append(mir::MirRvalue::extractField(mir::MirOperand::copy(wrapped.clone()), 0, type));
  ZC_EXPECT(trace(tag).empty());
  auto payload =
      append(mir::MirRvalue::extractField(mir::MirOperand::move(wrapped.clone()), 1, type));
  const auto taken = append(mir::MirRvalue::takeClosureEnvironment(zc::mv(payload)));
  const auto origins = trace(taken);
  ZC_REQUIRE(origins.size() == 1);
  ZC_EXPECT(origins[0] == expected);
}

}  // namespace
}  // namespace zomlang::compiler::ownership::facts::reference_detail
