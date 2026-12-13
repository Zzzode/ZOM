// Copyright (c) 2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#include "tests/unittests/compiler/driver/session/compiler-session-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::driver::session_test {

namespace {

size_t relatedDiagnosticCount(CompilerSession& session, diagnostics::DiagID id) {
  size_t count = 0;
  for (const auto& diagnostic : finalizedDiagnostics(session).authoritative().diagnostics()) {
    for (const auto& related : diagnostic.related()) {
      if (related.code == id) { ++count; }
    }
  }
  return count;
}

ZC_TEST("CompilerSessionTest.PublishesGenericDirectBorrowSignature") {
  auto session = packageSession("fn borrow<T>(value: &T) -> &T { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto facts = session->getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() == 1);
  ZC_REQUIRE(facts[0].signatures().size() == 1);
  const auto& payload = facts[0].signatures()[0].payload.variant();
  ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
  ZC_EXPECT(payload.get<checker::signature::CallableSignature>().genericParameters.size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesGenericMutableBorrowSignature") {
  auto session = packageSession("fn borrow<T>(value: &mut T) -> &mut T { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto facts = session->getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() == 1);
  ZC_REQUIRE(facts[0].signatures().size() == 1);
  const auto& payload = facts[0].signatures()[0].payload.variant();
  ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
  const auto& callable = payload.get<checker::signature::CallableSignature>();
  ZC_REQUIRE(callable.parameters.size() == 1);
  ZC_EXPECT(callable.parameters[0].mode == checker::signature::ParameterMode::MutableReference);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

static void expectParameterReborrow(const CompilerSession& session,
                                    type::semantic::Mutability mutability, bool alias) {
  const auto modules = session.getVerifiedHirModules();
  ZC_REQUIRE(modules.size() == 1);
  const auto& hir = modules[0];
  ZC_REQUIRE(hir.functions().size() == 1 && hir.functions()[0].parameters.size() == 1);
  ZC_REQUIRE(hir.borrows().size() == 1);
  const auto& borrow = hir.borrows()[0];
  ZC_EXPECT(borrow.mutability == mutability);
  const auto dereference = hir.dereferences(borrow.place);
  ZC_REQUIRE(dereference != zc::none);
  const auto& place = ZC_ASSERT_NONNULL(dereference);
  ZC_EXPECT(!place.isRawPointer);
  ZC_EXPECT(borrow.sourceType == place.type);
  if (!alias) {
    const auto parameter = hir.parameterReferences(place.operand);
    ZC_REQUIRE(parameter != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(parameter).parameter == hir.functions()[0].parameters[0].key);
    return;
  }
  const auto local = hir.localReferences(place.operand);
  ZC_REQUIRE(local != zc::none);
  ZC_REQUIRE(hir.locals().size() == 1 && hir.locals()[0].initializer != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(local).local == hir.locals()[0].local);
  const auto parameter = hir.parameterReferences(ZC_ASSERT_NONNULL(hir.locals()[0].initializer));
  ZC_REQUIRE(parameter != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(parameter).parameter == hir.functions()[0].parameters[0].key);
}

ZC_TEST("CompilerSessionTest.PublishesSharedParameterReborrow") {
  auto session = packageSession("fn reborrow(value: &i32) -> &i32 { return &*value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  expectParameterReborrow(*session, type::semantic::Mutability::Const, false);
  const auto& mir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(mir.functions().size() == 1);
  const auto& function = mir.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 2);
  ZC_REQUIRE(function.blocks[0].statements[1].kind() == mir::MirStatementKind::BorrowCreation);
  const auto& borrow = function.blocks[0].statements[1].borrowCreationValue();
  ZC_EXPECT(borrow.kind == mir::MirBorrowKind::Shared);
  ZC_REQUIRE(borrow.source.projections().size() == 1);
  ZC_EXPECT(borrow.source.projections()[0].kind() == mir::MirProjectionKind::Dereference);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  const auto& inputs = checkedMir[0].facts();
  const auto& movePaths = inputs.movePaths();
  const auto& initialization = inputs.initialization();
  const auto& loans = inputs.loans();
  const auto& references = inputs.references();
  const auto& regions = inputs.regions();
  const auto& states = inputs.states();
  ZC_EXPECT(inputs.builtRevision().digest() == mir.revision().digest());
  ZC_EXPECT(inputs.overlayRevision() == checkedMir[0].eventOverlay().revision());
  ZC_EXPECT(inputs.borrowEvidenceRevision().digest() == mir.borrowEvidenceRevision().digest());
  ZC_REQUIRE(loans.loans().size() == 1);
  const auto& loan = loans.loans()[0];
  ZC_EXPECT(loan.owner == function.owner);
  ZC_EXPECT(loan.issue.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.issue.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.issue.operandOrdinal == 1);
  ZC_EXPECT(loan.commit.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.commit.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.commit.operandOrdinal == 2);
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Shared);
  ZC_EXPECT(loan.activeFrom.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(loan.activeFrom.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(loan.source.place.local() == borrow.source.local());
  ZC_EXPECT(loan.destination.place.local() == borrow.destination.local());
  ZC_REQUIRE(references.definitions().size() == 1);
  const auto& reference = references.definitions()[0];
  ZC_EXPECT(reference.owner == function.owner);
  ZC_EXPECT(reference.introduction.operandOrdinal == 2);
  ZC_EXPECT(reference.loan.operandOrdinal == 1);
  ZC_EXPECT(reference.origin.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(reference.origin.entry.operandOrdinal == 0);
  ZC_EXPECT(reference.origin.activation.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.origin.activation.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == borrow.source.local());
  ZC_REQUIRE(reference.origin.referent.place.projections().size() == 1);
  ZC_EXPECT(reference.origin.referent.place.projections()[0].kind() ==
            mir::MirProjectionKind::Dereference);
  ZC_EXPECT(reference.returned.location.point.kind() == ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.returned.operandOrdinal == 0);
  ZC_EXPECT(reference.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(reference.livePoints.afterCommit.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterCommit.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::AfterStatement);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.livePoints.beforeReturn.kind() == ownership::facts::PointKind::BeforeEvent);
  ZC_EXPECT(reference.livePoints.beforeReturn.beforeEventValue().event.operandOrdinal == 0);
  ZC_EXPECT(reference.livePoints.afterReturn.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterReturn.afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(regions.regions().size() == 1);
  const auto& region = regions.regions()[0];
  ZC_EXPECT(region.owner == function.owner);
  ZC_EXPECT(region.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(region.entry.operandOrdinal == 0);
  ZC_EXPECT(region.loan.operandOrdinal == 1);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_REQUIRE(region.members.size() == 6);
  ZC_EXPECT(region.members[0].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[0].afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(region.members[5].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[5].afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(states.states().size() == 5);
  const auto& referenceState = states.states()[0];
  ZC_EXPECT(referenceState.owner == function.owner);
  ZC_EXPECT(referenceState.loan.operandOrdinal == 1);
  ZC_EXPECT(referenceState.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter ==
            0);
  ZC_EXPECT(referenceState.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(referenceState.point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(referenceState.point.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(states.states()[4].point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(states.states()[4].point.afterEventValue().event.operandOrdinal == 0);

  ZC_REQUIRE(movePaths.functions().size() == 1);
  bool foundDerefPath = false;
  for (const auto& path : movePaths.functions()[0].facts) {
    if (path.key.place.local() != borrow.source.local() ||
        path.key.place.projections().size() != 1 ||
        path.key.place.projections()[0].kind() != mir::MirProjectionKind::Dereference) {
      continue;
    }
    ZC_REQUIRE(path.parent != zc::none);
    ZC_IF_SOME(parent, path.parent) {
      ZC_EXPECT(parent.place.local() == borrow.source.local());
      ZC_EXPECT(parent.place.projections().size() == 0);
    }
    foundDerefPath = true;
  }
  ZC_EXPECT(foundDerefPath);

  ZC_REQUIRE(initialization.functions().size() == 1);
  bool foundInitializedBorrowTemporary = false;
  for (const auto& fact : initialization.functions()[0].facts) {
    if (fact.point.kind() != ownership::MirPointKind::AfterStatement ||
        fact.point.afterStatementValue().ordinal != 1 ||
        fact.key.place.local() != borrow.destination.local() ||
        fact.key.place.projections().size() != 0) {
      continue;
    }
    ZC_EXPECT(fact.state == ownership::facts::InitializationState::initialized());
    foundInitializedBorrowTemporary = true;
  }
  ZC_EXPECT(foundInitializedBorrowTemporary);
}

ZC_TEST("CompilerSessionTest.PublishesMutableParameterReborrow") {
  auto session =
      packageSession("fn reborrow(value: &mut i32) -> &mut i32 { return &mut *value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  expectParameterReborrow(*session, type::semantic::Mutability::Mutable, false);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& functions = session->getOwnershipCheckedMirModules()[0].builtMir().functions();
  ZC_REQUIRE(functions.size() == 1);
  const auto& function = functions[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 2);
  ZC_REQUIRE(function.blocks[0].statements[1].kind() == mir::MirStatementKind::BorrowCreation);
  const auto& borrow = function.blocks[0].statements[1].borrowCreationValue();
  ZC_EXPECT(borrow.kind == mir::MirBorrowKind::Mutable);
  ZC_REQUIRE(borrow.source.projections().size() == 1);
  ZC_EXPECT(borrow.source.projections()[0].kind() == mir::MirProjectionKind::Dereference);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  const auto& inputs = checkedMir[0].facts();
  const auto& movePaths = inputs.movePaths();
  const auto& initialization = inputs.initialization();
  const auto& loans = inputs.loans();
  const auto& references = inputs.references();
  const auto& regions = inputs.regions();
  const auto& states = inputs.states();
  ZC_REQUIRE(checkedMir[0].eventOverlay().functions().size() == 1);
  ZC_EXPECT(checkedMir[0].eventOverlay().functions()[0].owner == function.owner);
  ZC_EXPECT(loans.builtRevision().digest() ==
            session->getOwnershipCheckedMirModules()[0].builtMir().revision().digest());
  ZC_EXPECT(loans.overlayRevision() == checkedMir[0].eventOverlay().revision());
  ZC_EXPECT(
      loans.borrowEvidenceRevision().digest() ==
      session->getOwnershipCheckedMirModules()[0].builtMir().borrowEvidenceRevision().digest());
  ZC_REQUIRE(loans.loans().size() == 1);
  const auto& loan = loans.loans()[0];
  ZC_EXPECT(loan.owner == function.owner);
  ZC_EXPECT(loan.issue.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.issue.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.issue.operandOrdinal == 1);
  ZC_EXPECT(loan.commit.location.point.kind() == ownership::MirPointKind::BeforeStatement);
  ZC_EXPECT(loan.commit.location.point.beforeStatementValue().ordinal == 1);
  ZC_EXPECT(loan.commit.operandOrdinal == 2);
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Mutable);
  ZC_EXPECT(loan.activeFrom.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(loan.activeFrom.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(loan.source.place.local() == borrow.source.local());
  ZC_EXPECT(loan.destination.place.local() == borrow.destination.local());
  ZC_REQUIRE(references.definitions().size() == 1);
  const auto& reference = references.definitions()[0];
  ZC_EXPECT(reference.owner == function.owner);
  ZC_EXPECT(reference.introduction.operandOrdinal == 2);
  ZC_EXPECT(reference.loan.operandOrdinal == 1);
  ZC_EXPECT(reference.origin.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(reference.origin.entry.operandOrdinal == 0);
  ZC_EXPECT(reference.origin.activation.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.origin.activation.afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == borrow.source.local());
  ZC_REQUIRE(reference.origin.referent.place.projections().size() == 1);
  ZC_EXPECT(reference.origin.referent.place.projections()[0].kind() ==
            mir::MirProjectionKind::Dereference);
  ZC_EXPECT(reference.returned.location.point.kind() == ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.returned.operandOrdinal == 0);
  ZC_EXPECT(reference.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(reference.livePoints.afterCommit.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterCommit.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.afterCommitCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::AfterStatement);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.kind() == ownership::facts::PointKind::Cfg);
  ZC_EXPECT(reference.livePoints.beforeReturnCfg.cfgValue().point.kind() ==
            ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.livePoints.beforeReturn.kind() == ownership::facts::PointKind::BeforeEvent);
  ZC_EXPECT(reference.livePoints.beforeReturn.beforeEventValue().event.operandOrdinal == 0);
  ZC_EXPECT(reference.livePoints.afterReturn.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(reference.livePoints.afterReturn.afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(regions.regions().size() == 1);
  const auto& region = regions.regions()[0];
  ZC_EXPECT(region.owner == function.owner);
  ZC_EXPECT(region.entry.location.point.kind() == ownership::MirPointKind::Entry);
  ZC_EXPECT(region.entry.operandOrdinal == 0);
  ZC_EXPECT(region.loan.operandOrdinal == 1);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_REQUIRE(region.members.size() == 6);
  ZC_EXPECT(region.members[0].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[0].afterEventValue().event.operandOrdinal == 1);
  ZC_EXPECT(region.members[5].kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(region.members[5].afterEventValue().event.operandOrdinal == 0);
  ZC_REQUIRE(states.states().size() == 5);
  const auto& referenceState = states.states()[0];
  ZC_EXPECT(referenceState.owner == function.owner);
  ZC_EXPECT(referenceState.loan.operandOrdinal == 1);
  ZC_EXPECT(referenceState.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter ==
            0);
  ZC_EXPECT(referenceState.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(referenceState.point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(referenceState.point.afterEventValue().event.operandOrdinal == 2);
  ZC_EXPECT(states.states()[4].point.kind() == ownership::facts::PointKind::AfterEvent);
  ZC_EXPECT(states.states()[4].point.afterEventValue().event.operandOrdinal == 0);

  bool foundBorrowRead = false;
  bool foundBorrowIssue = false;
  bool foundBorrowCommit = false;
  for (const auto& slot : checkedMir[0].eventOverlay().functions()[0].slots) {
    if (slot.key.location.point.kind() != ownership::MirPointKind::BeforeStatement ||
        slot.key.location.point.beforeStatementValue().ordinal != 1) {
      continue;
    }
    if (slot.key.operandOrdinal == 0) {
      ZC_EXPECT(slot.stage == ownership::EventStage::Source);
      ZC_REQUIRE(slot.roles.size() == 1);
      ZC_EXPECT(slot.roles[0] == ownership::EventRole::OperandRead);
      foundBorrowRead = true;
    } else if (slot.key.operandOrdinal == 1) {
      ZC_EXPECT(slot.stage == ownership::EventStage::Effect);
      ZC_REQUIRE(slot.roles.size() == 2);
      ZC_EXPECT(slot.roles[0] == ownership::EventRole::Operation);
      ZC_EXPECT(slot.roles[1] == ownership::EventRole::BorrowIssue);
      foundBorrowIssue = true;
    } else if (slot.key.operandOrdinal == 2) {
      ZC_EXPECT(slot.stage == ownership::EventStage::Commit);
      ZC_REQUIRE(slot.roles.size() == 1);
      ZC_EXPECT(slot.roles[0] == ownership::EventRole::DestinationWrite);
      foundBorrowCommit = true;
    }
  }
  ZC_EXPECT(foundBorrowRead);
  ZC_EXPECT(foundBorrowIssue);
  ZC_EXPECT(foundBorrowCommit);

  ZC_REQUIRE(movePaths.functions().size() == 1);
  bool foundDerefPath = false;
  for (const auto& path : movePaths.functions()[0].facts) {
    if (path.key.place.local() != borrow.source.local() ||
        path.key.place.projections().size() != 1 ||
        path.key.place.projections()[0].kind() != mir::MirProjectionKind::Dereference) {
      continue;
    }
    ZC_REQUIRE(path.parent != zc::none);
    ZC_IF_SOME(parent, path.parent) {
      ZC_EXPECT(parent.place.local() == borrow.source.local());
      ZC_EXPECT(parent.place.projections().size() == 0);
    }
    foundDerefPath = true;
  }
  ZC_EXPECT(foundDerefPath);

  ZC_REQUIRE(initialization.functions().size() == 1);
  bool foundInitializedBorrowTemporary = false;
  for (const auto& fact : initialization.functions()[0].facts) {
    if (fact.point.kind() != ownership::MirPointKind::AfterStatement ||
        fact.point.afterStatementValue().ordinal != 1 ||
        fact.key.place.local() != borrow.destination.local() ||
        fact.key.place.projections().size() != 0) {
      continue;
    }
    ZC_EXPECT(fact.state == ownership::facts::InitializationState::initialized());
    foundInitializedBorrowTemporary = true;
  }
  ZC_EXPECT(foundInitializedBorrowTemporary);
}

ZC_TEST("CompilerSessionTest.PublishesGenericMutableParameterReborrow") {
  auto session =
      packageSession("fn reborrow<T>(value: &mut T) -> &mut T { return &mut *value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& functions = session->getOwnershipCheckedMirModules()[0].builtMir().functions();
  ZC_REQUIRE(functions.size() == 1);
  ZC_REQUIRE(functions[0].blocks.size() == 1);
  ZC_REQUIRE(functions[0].blocks[0].statements.size() == 2);
  const auto& borrow = functions[0].blocks[0].statements[1].borrowCreationValue();
  ZC_EXPECT(borrow.kind == mir::MirBorrowKind::Mutable);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& inputs = session->getOwnershipCheckedMirModules()[0].facts();
  ZC_REQUIRE(inputs.loans().loans().size() == 1);
  ZC_REQUIRE(inputs.references().definitions().size() == 1);
  const auto& reference = inputs.references().definitions()[0];
  ZC_EXPECT(reference.destination.place.local() == borrow.destination.local());
  ZC_EXPECT(reference.returned.location.point.kind() == ownership::MirPointKind::BeforeTerminator);
  ZC_EXPECT(reference.returned.operandOrdinal == 0);
  ZC_REQUIRE(inputs.regions().regions().size() == 1);
  ZC_REQUIRE(inputs.states().states().size() == 5);
}

ZC_TEST("CompilerSessionTest.PublishesUncalledGenericParameterTemplateWithoutInstances") {
  // RFC 0056 stage 2/3: an unbounded generic function with no call site is a
  // valid parametric Source template. The old borrow-surface rejection
  // (ZOM4061) no longer applies; checkSources publishes the template and an
  // empty monomorphized instance set because no Instance edge is reachable.
  auto session = packageSession("fn identity<T>(value: T) -> T { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  const auto monoSets = session->getVerifiedMonoInstanceSets();
  ZC_REQUIRE(monoSets.size() == 1);
  ZC_EXPECT(monoSets[0].instances().size() == 0);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForParameterInitializedLocalReturn") {
  auto session =
      packageSession("fn identity(value: i32) -> i32 { let copy: i32 = value; return copy; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.RejectsInvalidLocalTypeWithOrWithoutInitializer") {
  for (const auto source : {
           "fn entry(value: i32) -> i32 { let x: [i32; value] = value; return value; }\n"_zc,
           "fn entry(value: i32) -> i32 { let x: [i32; value]; return value; }\n"_zc,
       }) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ConstantExpressionNotAllowed) == 1);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.RejectsGenericLocalInitializerMismatch") {
  auto session =
      packageSession("fn entry<T>(value: T) -> T { let local: T = true; return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsWrongLocalTypeArgumentCount") {
  auto session = packageSession(
      "struct Box<T> { value: T, }\n"
      "fn entry(value: i32) -> i32 { let x: Box<i32, i32>; return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExplicitTypeArgumentCountMismatch) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.TypesLastMethodFieldReceiver") {
  auto session =
      packageSession("struct Cell { value: i32, fn get(this) -> i32 { return this.value; } }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.PublishesOwnershipInputsForLocalAliasReborrow") {
  auto session = packageSession(
      "fn reborrow(value: &i32) -> &i32 { let local = value; return &*local; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());

  expectParameterReborrow(*session, type::semantic::Mutability::Const, true);

  const auto& mir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(mir.functions().size() == 1);
  const auto& function = mir.functions()[0];
  ZC_REQUIRE(function.locals.size() == 3);
  ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
  ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::UserLocal);
  ZC_EXPECT(function.locals[2].kind == mir::MirLocalKind::Temporary);
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 4);
  ZC_EXPECT(function.blocks[0].statements[1].kind() == mir::MirStatementKind::Assign);
  ZC_EXPECT(function.blocks[0].statements[3].kind() == mir::MirStatementKind::BorrowCreation);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  ZC_EXPECT(checkedMir[0].facts().loans().loans().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().references().definitions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().regions().regions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().states().states().size() == 5);
  const auto& loan = checkedMir[0].facts().loans().loans()[0];
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Shared);
  ZC_EXPECT(loan.source.place.local() == function.locals[1].id);
  ZC_EXPECT(loan.destination.place.local() == function.locals[2].id);
  const auto& reference = checkedMir[0].facts().references().definitions()[0];
  ZC_EXPECT(reference.loan == loan.issue);
  ZC_EXPECT(reference.introduction == loan.commit);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == function.locals[1].id);
  ZC_EXPECT(reference.destination.place.local() == function.locals[2].id);
  const auto& region = checkedMir[0].facts().regions().regions()[0];
  ZC_EXPECT(region.loan == loan.issue);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  const auto& state = checkedMir[0].facts().states().states()[0];
  ZC_EXPECT(state.loan == loan.issue);
  ZC_EXPECT(state.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(state.destination.place.local() == function.locals[2].id);
}

ZC_TEST("CompilerSessionTest.PublishesOwnershipInputsForMutableLocalAliasReborrow") {
  auto session = packageSession(
      "fn reborrow(value: &mut i32) -> &mut i32 { let local = value; return &mut *local; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());

  expectParameterReborrow(*session, type::semantic::Mutability::Mutable, true);

  const auto& mir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(mir.functions().size() == 1);
  const auto& function = mir.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_REQUIRE(function.blocks[0].statements.size() == 4);
  ZC_REQUIRE(function.blocks[0].statements[3].kind() == mir::MirStatementKind::BorrowCreation);
  ZC_EXPECT(function.blocks[0].statements[3].borrowCreationValue().kind ==
            mir::MirBorrowKind::Mutable);

  const auto checkedMir = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(checkedMir.size() == 1);
  ZC_EXPECT(checkedMir[0].facts().loans().loans().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().references().definitions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().regions().regions().size() == 1);
  ZC_EXPECT(checkedMir[0].facts().states().states().size() == 5);
  const auto& loan = checkedMir[0].facts().loans().loans()[0];
  ZC_EXPECT(loan.kind == mir::MirBorrowKind::Mutable);
  ZC_EXPECT(loan.source.place.local() == function.locals[1].id);
  ZC_EXPECT(loan.destination.place.local() == function.locals[2].id);
  const auto& reference = checkedMir[0].facts().references().definitions()[0];
  ZC_EXPECT(reference.loan == loan.issue);
  ZC_EXPECT(reference.introduction == loan.commit);
  ZC_EXPECT(
      reference.origin.detail.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(reference.origin.referent.place.local() == function.locals[1].id);
  ZC_EXPECT(reference.destination.place.local() == function.locals[2].id);
  const auto& region = checkedMir[0].facts().regions().regions()[0];
  ZC_EXPECT(region.loan == loan.issue);
  ZC_EXPECT(region.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  const auto& state = checkedMir[0].facts().states().states()[0];
  ZC_EXPECT(state.loan == loan.issue);
  ZC_EXPECT(state.origin.get<ownership::facts::ParameterReferenceOrigin>().rootParameter == 0);
  ZC_EXPECT(state.destination.place.local() == function.locals[2].id);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForInitializedAggregateFieldReturn") {
  auto session = packageSession(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesVerifiedOwnershipInputsForAggregateFieldOverwrite") {
  auto session = packageSession(
      "struct Cell { mut value: i32, }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; cell.value = 1; return cell.value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
  const auto& builtMir = session->getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(builtMir.functions().size() == 1);
  const auto& function = builtMir.functions()[0];
  ZC_REQUIRE(function.blocks.size() == 1);
  const auto& block = function.blocks[0];
  ZC_REQUIRE(block.statements.size() == 3);
  ZC_REQUIRE(block.statements[2].kind() == mir::MirStatementKind::Assign);
  const auto& overwrite = block.statements[2].assignmentValue();
  ZC_EXPECT(overwrite.initialization == mir::MirInitializationKind::Overwrite);
  ZC_REQUIRE(overwrite.destination.projections().size() == 1);
  ZC_EXPECT(overwrite.destination.projections()[0].kind() == mir::MirProjectionKind::Field);
  ZC_REQUIRE(block.terminator.returnValue().value != zc::none);
  ZC_IF_SOME(value, block.terminator.returnValue().value) {
    ZC_REQUIRE(value.place().projections().size() == 1);
    ZC_EXPECT(value.place().projections()[0].kind() == mir::MirProjectionKind::Field);
    ZC_EXPECT(value.place().projections()[0].fieldValue().field ==
              overwrite.destination.projections()[0].fieldValue().field);
  }
}

ZC_TEST("CompilerSessionTest.RejectsUninitializedLocalUseWithoutPublishingOwnershipInputs") {
  auto session = packageSession("fn entry() -> i32 { let value: i32; return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  const auto failures = session->getIrCapabilityFailureGroups();
  ZC_EXPECT(failures.size() == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UninitializedPlaceUse) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::PlaceBecameUnavailableHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST("CompilerSessionTest.RejectsUseAfterMoveWithoutPublishingOwnershipInputs") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Cell { value: i32, }\n"
      "impl !Copy for Cell;\n"
      "fn entry() -> Cell { let first = Cell { value: 0 }; let second = first; return first; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(session->getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UseAfterMove) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::ValueMovedHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST("CompilerSessionTest.AcceptsCopyAfterLocalTransfer") {
  auto session =
      packageSession("fn entry() -> i32 { let first = 0; let second = first; return first; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

// RFC 0060 Slice 2 capability baseline. A generic nominal class declaration
// that is never instantiated in a body parses, binds, and checks cleanly: the
// marker/type machinery accepts generic declarations; the wall found during
// Slice 2a exploration is specifically body materialization of an instance.
ZC_TEST("CompilerSessionTest.Rfc0060GenericClassDeclarationChecksCleanly") {
  auto session = packageSession(
      "class Task<T> { handle: i64, }\n"
      "fn entry() -> i64 { return 1; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

// A non-generic nominal instantiated in a body checks cleanly, confirming the
// generic-instance drain below is specific to instantiating a generic type and
// not a general nominal/lowering limitation.
ZC_TEST("CompilerSessionTest.Rfc0060NonGenericNominalInstantiationChecksCleanly") {
  auto session = packageSession(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 {\n"
      "  let x: Cell = Cell { value: 7 };\n"
      "  return x.value;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

// The established non-generic negative-Copy path makes a concrete nominal
// non-Copy: moving it then using the origin is rejected with UseAfterMove.
// This is the marker behavior RFC 0060 wants for Task<i64>, proven on the
// non-generic surface that currently lowers.
ZC_TEST("CompilerSessionTest.Rfc0060NonGenericNegativeCopyRejectsUseAfterMove") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Cell { value: i32, }\n"
      "impl !Copy for Cell;\n"
      "fn entry() -> Cell { let first = Cell { value: 0 }; let second = first; return first; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UseAfterMove) == 1);
}

// RFC 0060 Slice 2 prerequisite, enabled: a generic nominal instance
// materialized in a function body now flows through the checker into HIR and
// the full pipeline. The substituted field type drives every fact, so the
// i64 field of `Task<i64>` is checked and lowered without a widening
// coercion. This is the capability a corelib `Task<i64>` handle needs.
ZC_TEST("CompilerSessionTest.Rfc0060GenericNominalInstantiationFlowsThroughPipeline") {
  auto session = packageSession(
      "class Task<T> { handle: i64, }\n"
      "fn entry() -> i64 {\n"
      "  let x: Task<i64> = Task<i64> { handle: 7 };\n"
      "  return x.handle;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

// A generic struct instantiation exercises the ownership overlay's
// substituted stored-field enumeration for the first time. Moving the
// instantiation then re-using the origin must be rejected with UseAfterMove,
// proving the generic branch participates in move analysis rather than
// soft-failing to a leaf. The shape mirrors the established non-generic
// negative-Copy precedent (whole-value move, no field projection).
ZC_TEST("CompilerSessionTest.Rfc0060GenericStructMoveReuseRejectsUseAfterMove") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Box<T> { value: T, }\n"
      "impl !Copy for Box<i64>;\n"
      "fn entry() -> Box<i64> {\n"
      "  let first: Box<i64> = Box<i64> { value: 0 };\n"
      "  let second = first;\n"
      "  return first;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UseAfterMove) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::ValueMovedHere) == 1);
}

// The same generic struct with one move and a return of the destination (no
// re-use) checks cleanly and reaches ownership-checked MIR, pinning the
// overlay's clean-drop path on a generic instantiation rather than only its
// failure path.
ZC_TEST("CompilerSessionTest.Rfc0060GenericStructSingleMoveChecksCleanly") {
  auto session = packageSession(
      "import core::marker::{Copy};\n"
      "struct Box<T> { value: T, }\n"
      "impl !Copy for Box<i64>;\n"
      "fn entry() -> Box<i64> {\n"
      "  let first: Box<i64> = Box<i64> { value: 0 };\n"
      "  let second = first;\n"
      "  return second;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.AcceptsThreeSequentialScalarLocals") {
  auto session = packageSession(
      "fn entry(a: i32) -> i32 { let x: i32 = a; let y: i32 = x; let z: i32 = 5; return z; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.AcceptsFourSequentialLocalsReturningParameter") {
  auto session = packageSession(
      "fn entry(a: i32, b: i32) -> i32 { let w: i32 = a; let x: i32 = w; let y: i32 = b; "
      "let z: i32 = 7; return a; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.AcceptsBinaryInitializerInSequentialLocalBody") {
  // A primitive arithmetic binary operation is now admitted as a local
  // initializer (slice 2 of G2), including an operand that references an earlier
  // local (`x * b`). The full body lowers end-to-end.
  auto session = packageSession(
      "fn entry(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x * b; return y; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.LogicalInitializerAdmitsPrimitiveBinaryOperation") {
  // A logical short-circuit `&&` in a let-binding initializer is admitted as a
  // primitive binary operation. The checker produces a PrimitiveCallable fact
  // and the full IR pipeline succeeds without diagnostics or incidents.
  auto session = packageSession(
      "fn entry(a: bool, b: bool) -> bool { let x: bool = a && b; let y: bool = x; return y; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::BinaryOperatorSemanticsUnavailable) ==
            0);
  ZC_EXPECT(session->getIncidents().descriptors().size() == 0);
}

ZC_TEST(
    "CompilerSessionTest.RejectsUninitializedAggregateFieldUseWithoutPublishingOwnershipInputs") {
  auto session = packageSession(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 { let cell: Cell; return cell.value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UninitializedPlaceUse) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::PlaceBecameUnavailableHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

ZC_TEST(
    "CompilerSessionTest."
    "RejectsUninitializedAggregateSiblingFieldWithoutPublishingOwnershipInputs") {
  auto session = packageSession(
      "struct Pair { mut left: i32, mut right: bool, }\n"
      "fn entry() -> bool { mut pair: Pair; pair.left = 0; return pair.right; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::UninitializedPlaceUse) == 1);
  ZC_EXPECT(relatedDiagnosticCount(*session, diagnostics::DiagID::PlaceBecameUnavailableHere) == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 0);
}

}  // namespace
}  // namespace zomlang::compiler::driver::session_test
