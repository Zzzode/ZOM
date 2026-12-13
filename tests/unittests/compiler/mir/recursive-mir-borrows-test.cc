// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/mir-unsafe-scopes.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"

namespace zomlang::compiler::mir {
namespace {

ZC_TEST("Unsafe CFG entries identify the same acknowledgement along both branch edges") {
  const auto type = tests::testSemanticType();
  const ir::CompactSpan span{ir::SourceFileId::ModuleSource, 0, 10};
  const auto root = ZC_REQUIRE_NONNULL(MirSourceScopeId::fromOrdinal(1));
  const auto scope = ZC_REQUIRE_NONNULL(MirSourceScopeId::fromOrdinal(2));
  const auto split = ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(1));
  const auto yes = ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(2));
  const auto no = ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(3));
  const auto join = ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(4));

  MirFunction function{tests::testDefinition(0),
                       MirFunctionKind::Function,
                       identity::DefinitionKind::Function,
                       type,
                       span,
                       {},
                       {},
                       {}};
  function.sourceScopes.add(MirSourceScope{root, zc::none, span});
  function.sourceScopes.add(MirSourceScope{scope, root, span});
  zc::Vector<MirStatement> enter;
  enter.add(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter, scope, span));
  zc::Vector<MirSwitchIntArm> arms;
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), yes});
  function.blocks.add(MirBasicBlock{
      split, root, zc::mv(enter),
      MirTerminator::switchInt(
          MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(false)),
          zc::mv(arms), no, span)});
  function.blocks.add(MirBasicBlock{yes, scope, {}, MirTerminator::gotoTarget(join, span)});
  function.blocks.add(MirBasicBlock{no, scope, {}, MirTerminator::gotoTarget(join, span)});
  zc::Vector<MirStatement> exit;
  exit.add(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit, scope, span));
  function.blocks.add(MirBasicBlock{join, scope, zc::mv(exit), MirTerminator::returnVoid(span)});

  const auto result = computeUnsafeScopeEntries(function);
  const auto& entries = ZC_REQUIRE_NONNULL(result);
  ZC_EXPECT(entries[0].empty());
  for (size_t index = 1; index < entries.size(); ++index) {
    ZC_REQUIRE(entries[index].size() == 1);
    ZC_EXPECT((entries[index][0] == MirUnsafeScopeEntry{scope, split, 0}));
  }
  ZC_EXPECT(verifyMirStructure(function));

  function.sourceScopes[1].sourceSpan = {ir::SourceFileId::ModuleSource, 1, 10};
  ZC_EXPECT(computeUnsafeScopeEntries(function) == zc::none);
  function.sourceScopes[1].sourceSpan = span;

  function.blocks[1].statements.add(
      MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit, scope, span));
  ZC_EXPECT(!verifyMirStructure(function));
  function.blocks[1].statements.add(
      MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter, scope, span));
  ZC_EXPECT(!verifyMirStructure(function));
  function.blocks[1].statements.clear();
  function.blocks[3].statements.clear();
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("A cloned C call retains its definition and stays distinct from a source edge") {
  const auto owner = tests::testDefinition(0);
  const auto external = MirCallableIdentity::externalCdecl(owner);
  const auto clone = external.clone();
  ZC_EXPECT(clone == external);
  ZC_EXPECT(clone.externalDefinition() == owner);
  ZC_EXPECT(clone != MirCallableIdentity::externalCdecl(tests::testDefinition(1)));
  ZC_EXPECT(clone != MirCallableIdentity::source(owner));
  ZC_EXPECT(!clone.isSourceFor(owner));
}

ZC_TEST("Built MIR balances an unsafe scope on branch, loop jump, and return paths") {
  const MirPipelineFixture fixture(R"zom(
fn adjust(ptr: *mut i32, early: bool, count: i32) -> i32 {
  mut index: i32 = 0;
  while (index < count) {
    unsafe {
      index += 1;
      if (early) { return *ptr; }
      if (index < 2) { continue; }
      *ptr += index;
      if (*ptr > 3) { break; }
    };
  }
  return index;
}
)zom"_zc);

  const auto& function = fixture.builtMir().functions()[0];
  ZC_EXPECT(computeUnsafeScopeEntries(function) != zc::none);
  size_t entered = 0;
  size_t exited = 0;
  size_t directReturnReads = 0;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != MirStatementKind::UnsafeScopeBoundary) continue;
      if (statement.unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Enter) {
        ++entered;
      } else {
        ++exited;
      }
    }
    if (block.terminator.kind() != MirTerminatorKind::Return) continue;
    ZC_IF_SOME(result, block.terminator.returnValue().value) {
      if (result.kind() != MirOperandKind::Constant && result.place().projections().size() != 0) {
        ++directReturnReads;
      }
    }
  }
  ZC_EXPECT(entered == 1);
  ZC_EXPECT(exited == 4);
  ZC_EXPECT(directReturnReads == 0);
}

ZC_TEST("Built MIR ends an affine reference local after preserving its dereferenced result") {
  const MirPipelineFixture fixture(R"zom(
fn adjust(value: &mut i32, early: bool) -> i32 {
  if (early) {
    let borrowed: &mut i32 = &mut *value;
    *borrowed += 1;
    return *borrowed;
  }
  return *value;
}
)zom"_zc);

  const auto& function = fixture.builtMir().functions()[0];
  size_t reborrows = 0;
  size_t referentWrites = 0;
  size_t released = 0;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::BorrowCreation) {
        const auto& request = statement.borrowCreationValue();
        ZC_REQUIRE(request.source.projections().size() == 1);
        ZC_EXPECT(request.source.projections()[0].kind() == MirProjectionKind::Dereference);
        ZC_EXPECT(request.kind == MirBorrowKind::Mutable);
        ++reborrows;
      } else if (statement.kind() == MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        if (assign.destination.projections().size() == 1 &&
            assign.destination.projections()[0].kind() == MirProjectionKind::Dereference) {
          ++referentWrites;
        }
      } else if (statement.kind() == MirStatementKind::StorageDead) {
        const auto& local = function.locals[statement.storageLocal().ordinal() - 1];
        ZC_EXPECT(local.kind == MirLocalKind::UserLocal);
        ++released;
      }
    }
  }
  ZC_EXPECT(reborrows == 1);
  ZC_EXPECT(referentWrites == 1);
  ZC_EXPECT(released == 1);
}

ZC_TEST("Borrow source checking follows returned references across reborrows and direct calls") {
  MirPipelineProbe probe(R"zom(
fn forward(value: &i32) -> &i32 { return value; }
fn escape(flag: bool) -> &i32 {
  let value: i32 = 3;
  let first = &value;
  let second = first;
  if (flag) { return &*second; }
  return forward(second);
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::BorrowDoesNotLiveLongEnough) == 2);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("A borrow issued for a direct call stays live until argument consumption") {
  MirPipelineProbe probe(R"zom(
fn compare(a: &mut i32, b: &mut i32) -> i32 { return *a + *b; }
fn rejected() -> i32 {
  mut value: i32 = 3;
  return compare(&mut value, &mut value);
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::MutableBorrowConflicts) == 1);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("Arithmetic through forwarded references keeps the originating loans live") {
  MirPipelineProbe probe(R"zom(
fn reborrowTwice(value: &mut i32) -> i32 {
  let first = &mut *value;
  let second = &mut *value;
  return *first + *second;
}
fn forwardBorrow() -> i32 {
  mut value: i32 = 3;
  let first = &mut value;
  let forwarded = first;
  let second = &mut value;
  return *forwarded + *second;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::MutableBorrowConflicts) == 2);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("A reference cannot read storage already ended by a lexical scope") {
  MirPipelineProbe probe(R"zom(
fn rejected() -> i32 {
  let escaped = scope {
    let value: i32 = 3;
    &value
  };
  return *escaped;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::BorrowDoesNotLiveLongEnough) == 1);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("Returning a reference to ended storage reports one escape and its origin") {
  MirPipelineProbe probe(R"zom(
fn leak() -> &i32 {
  mut slot: &i32;
  {
    let value: i32 = 41;
    slot = &value;
  }
  return slot;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  const auto result = probe.diagnostics();
  const auto batch = ZC_REQUIRE_NONNULL(result).authoritative().diagnostics();
  ZC_REQUIRE(batch.size() == 1);
  ZC_EXPECT(batch[0].code() == diagnostics::DiagID::BorrowDoesNotLiveLongEnough);
  const auto notes = batch[0].related();
  ZC_REQUIRE(notes.size() == 1);
  ZC_EXPECT(notes[0].code == diagnostics::DiagID::BorrowReferentHere);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("A dereferenced write consumes an initialized address") {
  MirPipelineProbe probe(R"zom(
fn useRef(value: &mut i32) -> i32 { return *value; }
fn rejected() -> i32 {
  mut value: i32 = 3;
  let borrowed = &mut value;
  let previous = useRef(borrowed);
  *borrowed = 5;
  return previous;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::UseAfterMove) == 1);
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("A write through a parent reference conflicts with its active shared reborrow") {
  MirPipelineProbe probe(R"zom(
fn writesParent(parent: &mut i32) -> i32 {
  let child = &*parent;
  *parent = 4;
  return *child;
}
fn writesThroughAlias() -> i32 {
  mut value: i32 = 3;
  let parent = &mut value;
  let forwarded = parent;
  let child = &*forwarded;
  value = 4;
  return *child;
}
)zom"_zc);
  ZC_REQUIRE(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::MutableBorrowConflicts) == 2);
  ZC_EXPECT(probe.incidentCount() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::mir
