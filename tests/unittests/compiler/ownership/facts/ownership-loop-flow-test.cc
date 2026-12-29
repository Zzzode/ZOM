// Copyright (c) 2026 Zode.Z. All rights reserved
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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/driver/session/compiler-session.h"
#include "compiler/mir/built-mir.h"
#include "compiler/ownership/facts/flow-subset.h"
#include "compiler/ownership/facts/flow.h"
#include "compiler/ownership/facts/init.h"
#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/facts/region-membership.h"
#include "compiler/ownership/overlay/ownership-event-overlay.h"
#include "tests/unittests/compiler/mir/built-mir-test-access.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::ownership {
namespace {

namespace mir = zomlang::compiler::mir;
namespace identity = zomlang::compiler::identity;
namespace checker = zomlang::compiler::checker;
namespace facts = zomlang::compiler::ownership::facts;

// ---------------------------------------------------------------------------
// Hand-built MIR helpers (mirror ownership-flow-subset-test.cc)
// ---------------------------------------------------------------------------

ir::CompactSpan testSpan() { return {ir::SourceFileId::ModuleSource, 1, 7}; }

mir::MirBlockId blockId(uint32_t ordinal) {
  auto result = mir::MirBlockId::fromOrdinal(ordinal);
  ZC_REQUIRE(result != zc::none);
  return ZC_REQUIRE_NONNULL(result);
}

mir::MirTerminator returnTerminator() { return mir::MirTerminator::returnVoid(testSpan()); }

mir::MirTerminator gotoTerminator(mir::MirBlockId target) {
  return mir::MirTerminator::gotoTarget(target, testSpan());
}

mir::MirTerminator switchIntTerminator(zc::Vector<mir::MirSwitchIntArm>&& arms,
                                       mir::MirBlockId defaultTarget) {
  const auto type = tests::testSemanticType();
  auto discriminant =
      mir::MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(true));
  return mir::MirTerminator::switchInt(zc::mv(discriminant), zc::mv(arms), defaultTarget,
                                       testSpan());
}

mir::MirBasicBlock makeBlock(mir::MirBlockId id, mir::MirTerminator&& terminator) {
  return mir::MirBasicBlock{id, mir::MirSourceScopeId{}, zc::Vector<mir::MirStatement>{},
                            zc::mv(terminator)};
}

mir::MirFunction makeFunction(zc::Vector<mir::MirBasicBlock>&& blocks) {
  return mir::MirFunction{tests::testDefinition(0),
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          tests::testSemanticType(),
                          testSpan(),
                          zc::Vector<mir::MirSourceScope>{},
                          zc::Vector<mir::MirLocalDeclaration>{},
                          zc::mv(blocks)};
}

// ---------------------------------------------------------------------------
// Reducible loops are admitted
// ---------------------------------------------------------------------------

ZC_TEST("Flow subset admits a simple SwitchInt loop with an exit") {
  // bb1 -> bb2 (header); bb2 switches to bb3 (body) or bb4 (exit); bb3 -> bb2.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(2), switchIntTerminator(zc::mv(arms), blockId(4))));
  blocks.add(makeBlock(blockId(3), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(4), returnTerminator()));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(facts::isAdmittedFlowSubset(function));
}

ZC_TEST("Flow subset admits a SwitchInt self-loop") {
  // The cycle targets the entry block itself.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(1)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), switchIntTerminator(zc::mv(arms), blockId(2))));
  blocks.add(makeBlock(blockId(2), returnTerminator()));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(facts::isAdmittedFlowSubset(function));
}

ZC_TEST("Flow subset admits nested loops") {
  // bb1 -> bb2 (outer header); bb2 switches to bb3 (inner header) or bb5 (outer
  // exit); bb3 switches to bb3 (inner self-loop) or bb4; bb4 -> bb2 (outer
  // back edge); bb5 returns.
  zc::Vector<mir::MirSwitchIntArm> outerArms;
  outerArms.add(
      mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(3)});
  zc::Vector<mir::MirSwitchIntArm> innerArms;
  innerArms.add(
      mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(2), switchIntTerminator(zc::mv(outerArms), blockId(5))));
  blocks.add(makeBlock(blockId(3), switchIntTerminator(zc::mv(innerArms), blockId(4))));
  blocks.add(makeBlock(blockId(4), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(5), returnTerminator()));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(facts::isAdmittedFlowSubset(function));
}

ZC_TEST("Flow subset admits a loop whose header is a diamond join") {
  // bb1 switches to bb2 or bb3; both join at bb4; bb4 switches to bb4 (self
  // loop) or bb5 (exit); bb5 returns. The join feeds the loop header.
  zc::Vector<mir::MirSwitchIntArm> entryArms;
  entryArms.add(
      mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  zc::Vector<mir::MirSwitchIntArm> loopArms;
  loopArms.add(
      mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(4)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), switchIntTerminator(zc::mv(entryArms), blockId(3))));
  blocks.add(makeBlock(blockId(2), gotoTerminator(blockId(4))));
  blocks.add(makeBlock(blockId(3), gotoTerminator(blockId(4))));
  blocks.add(makeBlock(blockId(4), switchIntTerminator(zc::mv(loopArms), blockId(5))));
  blocks.add(makeBlock(blockId(5), returnTerminator()));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(facts::isAdmittedFlowSubset(function));
}

// ---------------------------------------------------------------------------
// Irreducible control flow is admitted
// ---------------------------------------------------------------------------

ZC_TEST("Flow subset admits an irreducible loop with two entries") {
  // bb1 switches to bb2 (arm) or bb3 (default); bb2 -> bb3; bb3 switches to
  // bb2 (back to the loop) or bb4 (exit); bb4 returns. The loop {bb2, bb3}
  // has two entry blocks, both reachable directly from bb1.
  zc::Vector<mir::MirSwitchIntArm> entryArms;
  entryArms.add(
      mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  zc::Vector<mir::MirSwitchIntArm> loopArms;
  loopArms.add(
      mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), switchIntTerminator(zc::mv(entryArms), blockId(3))));
  blocks.add(makeBlock(blockId(2), gotoTerminator(blockId(3))));
  blocks.add(makeBlock(blockId(3), switchIntTerminator(zc::mv(loopArms), blockId(4))));
  blocks.add(makeBlock(blockId(4), returnTerminator()));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(facts::isAdmittedFlowSubset(function));
}

ZC_TEST("Flow subset admits an irreducible loop entered from a branch body") {
  // bb1 -> bb2; bb2 switches to bb3 (arm) or bb4 (default); bb3 -> bb4;
  // bb4 -> bb3. The cycle can enter from either successor of bb2.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(2), switchIntTerminator(zc::mv(arms), blockId(4))));
  blocks.add(makeBlock(blockId(3), gotoTerminator(blockId(4))));
  blocks.add(makeBlock(blockId(4), gotoTerminator(blockId(3))));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(facts::isAdmittedFlowSubset(function));
}

// ---------------------------------------------------------------------------
// Coverage and target-resolution checks still apply to loops
// ---------------------------------------------------------------------------

ZC_TEST("Flow subset rejects a loop with an unreachable block") {
  // bb1 -> bb2; bb2 self-loops (arm) or exits to bb3 (default); bb3 returns.
  // bb4 returns but is never reached. The loop is reducible, yet the coverage
  // check fails because bb4 is unreachable.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(2), switchIntTerminator(zc::mv(arms), blockId(3))));
  blocks.add(makeBlock(blockId(3), returnTerminator()));
  blocks.add(makeBlock(blockId(4), returnTerminator()));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(!facts::isAdmittedFlowSubset(function));
}

ZC_TEST("Flow subset rejects a loop exit dangling to a nonexistent block") {
  // bb1 switches to bb1 (self-loop) or bb99 (dangling exit). The
  // target-resolution check rejects the nonexistent exit block.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(1)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), switchIntTerminator(zc::mv(arms), blockId(99))));
  auto function = makeFunction(zc::mv(blocks));
  ZC_EXPECT(!facts::isAdmittedFlowSubset(function));
}

// ---------------------------------------------------------------------------
// Source-backed ownership pipeline.
// ---------------------------------------------------------------------------

/// Returns true when the flow graph carries the CFG edge point (from, ordinal, to).
bool flowHasEdgePoint(const facts::FlowFunction& flow, mir::MirBlockId from, uint32_t ordinal,
                      mir::MirBlockId to) {
  const auto edgePoint = facts::Point::cfg(MirPoint::edge(from, ordinal, to));
  for (const auto& point : flow.points) {
    if (point == edgePoint) return true;
  }
  return false;
}

// The conditional-write source lowers to a four-block Goto-joined SwitchInt
// diamond: bb1 switches to bb2 (true arm) or bb3 (false arm / default); each
// branch initializes the result local and jumps to the bb4 join, which
// performs the single return. The flow builder must emit the switch edge
// points and both branch->join edge points, and the independent verifier must
// reconstruct the same graph. This is the acyclic fan-out/fan-in path shared
// with loop back-edge handling.

ZC_TEST("Flow builder derives the edge points of a conditional write diamond") {
  mir::MirPipelineFixture fixture(R"zom(
fn choose(cond: bool) -> i32 {
  mut result: i32;
  if (cond) { result = 1; } else { result = 2; }
  return result;
}
)zom"_zc);
  const auto& builtMir = fixture.builtMir();
  const auto& overlay = fixture.sessionRef().getOwnershipCheckedMirModules()[0].eventOverlay();
  ZC_REQUIRE(builtMir.functions().size() == 1);

  auto candidateResult = facts::FlowBuilder::build(builtMir, overlay);
  ZC_REQUIRE(candidateResult.isVerified());
  auto candidate = zc::mv(candidateResult).takeVerified();
  ZC_REQUIRE(candidate.functions().size() == 1);
  const auto& flow = candidate.functions()[0];

  const auto& blocks = builtMir.functions()[0].blocks;
  ZC_REQUIRE(blocks.size() == 4);
  const auto& entry = blocks[0];
  ZC_REQUIRE(entry.terminator.kind() == mir::MirTerminatorKind::SwitchInt);
  const auto& branch = entry.terminator.switchIntValue();
  ZC_REQUIRE(branch.arms.size() == 1);
  const auto whenTrue = branch.arms[0].target;
  const auto whenFalse = branch.defaultTarget;
  const auto join = blocks.back().id;
  ZC_EXPECT(whenTrue != whenFalse);
  ZC_EXPECT(flowHasEdgePoint(flow, entry.id, 0, whenTrue));
  ZC_EXPECT(flowHasEdgePoint(flow, entry.id, 1, whenFalse));
  ZC_EXPECT(!flowHasEdgePoint(flow, entry.id, 2, whenFalse));
  ZC_EXPECT(flowHasEdgePoint(flow, whenTrue, 0, join));
  ZC_EXPECT(flowHasEdgePoint(flow, whenFalse, 0, join));
}

// The condition parameter seeds an Input region at every point in the diamond.

ZC_TEST("Region membership fixpoint converges on a conditional diamond") {
  mir::MirPipelineFixture fixture(
      "fn choose(cond: bool) -> i32 { if (cond) { return 1; } else { return 2; } }"_zc);

  const auto& module = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  auto candidateResult = facts::RegionMembershipBuilder::build(
      module.facts().flow(), module.facts().loans(), fixture.builtMir(), module.eventOverlay());
  ZC_REQUIRE(candidateResult.isVerified());
  auto candidate = zc::mv(candidateResult).takeVerified();
  ZC_EXPECT(candidate.memberships().size() != 0);
}

}  // namespace

// ---------------------------------------------------------------------------
// Initialization fixpoint over hand-built CFGs.
// ---------------------------------------------------------------------------

namespace {

mir::MirLocalDeclaration makeLocal(uint32_t ordinal, mir::MirLocalKind kind) {
  return mir::MirLocalDeclaration{ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(ordinal)), kind,
                                  identity::SemanticTypeId(), mir::MirSourceScopeId{}, testSpan()};
}

mir::MirFunction makeFunctionWithLocals(identity::DefId owner,
                                        zc::Vector<mir::MirLocalDeclaration>&& locals,
                                        zc::Vector<mir::MirBasicBlock>&& blocks) {
  return mir::MirFunction{owner,
                          mir::MirFunctionKind::Function,
                          identity::DefinitionKind::Function,
                          identity::SemanticTypeId(),
                          testSpan(),
                          zc::Vector<mir::MirSourceScope>{},
                          zc::mv(locals),
                          zc::mv(blocks)};
}

mir::MirBasicBlock makeStmtBlock(mir::MirBlockId id, zc::Vector<mir::MirStatement>&& statements,
                                 mir::MirTerminator&& terminator) {
  return mir::MirBasicBlock{id, mir::MirSourceScopeId{}, zc::mv(statements), zc::mv(terminator)};
}

mir::MirPlace localPlace(uint32_t local) {
  return mir::MirPlace(ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(local)),
                       identity::SemanticTypeId(), zc::Vector<mir::MirProjection>{},
                       identity::SemanticTypeId());
}

mir::MirStatement storageLive(uint32_t local) {
  return mir::MirStatement::storageLive(ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(local)),
                                        testSpan());
}

mir::MirStatement assignConstant(uint32_t local, mir::MirInitializationKind kind) {
  auto value = mir::MirRvalue::use(mir::MirOperand::constant(
      identity::SemanticTypeId(), checker::checked::CanonicalConstValue::boolean(true)));
  return mir::MirStatement::assign(localPlace(local), zc::mv(value), kind, testSpan());
}

mir::MirStatement deinitialize(uint32_t local) {
  return mir::MirStatement::deinitialize(localPlace(local), testSpan());
}

facts::MovePathFunction makeMovePaths(identity::DefId owner, zc::ArrayPtr<const uint32_t> locals) {
  facts::MovePathFunction paths;
  paths.owner = owner;
  for (const auto local : locals) {
    paths.facts.add(facts::MovePathFact{facts::MovePathKey{owner, localPlace(local)}, zc::none});
  }
  return paths;
}

struct CfgEdge final {
  uint32_t from;
  uint32_t ordinal;
  uint32_t to;
};

facts::FlowFunction makeFlow(identity::DefId owner, zc::ArrayPtr<const CfgEdge> edges) {
  facts::FlowFunction flow;
  flow.owner = owner;
  for (const auto& edge : edges) {
    flow.points.add(
        facts::Point::cfg(MirPoint::edge(blockId(edge.from), edge.ordinal, blockId(edge.to))));
  }
  return flow;
}

zc::Maybe<facts::InitializationState> stateAt(const facts::InitializationFunction& function,
                                              const MirPoint& point, uint32_t local) {
  for (const auto& fact : function.facts) {
    if (fact.point == point && fact.key.place.local().ordinal() == local) return fact.state;
  }
  return zc::none;
}

}  // namespace

// An untouched parameter remains initialized around the loop.
ZC_TEST("Initialization fixpoint converges on a reducible SwitchInt loop") {
  const auto owner = tests::testDefinition(0);
  // bb1 -> bb2 (header); bb2 switches to bb3 (body) or bb4 (exit); bb3 -> bb2.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(3)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(2), switchIntTerminator(zc::mv(arms), blockId(4))));
  blocks.add(makeBlock(blockId(3), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(4), returnTerminator()));

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(makeLocal(1, mir::MirLocalKind::Parameter));
  auto function = makeFunctionWithLocals(owner, zc::mv(locals), zc::mv(blocks));

  zc::Vector<uint32_t> pathLocals;
  pathLocals.add(1);
  auto paths = makeMovePaths(owner, pathLocals.asPtr());

  zc::Vector<CfgEdge> edges;
  edges.add(CfgEdge{1, 0, 2});
  edges.add(CfgEdge{2, 0, 3});
  edges.add(CfgEdge{2, 1, 4});
  edges.add(CfgEdge{3, 0, 2});
  auto flow = makeFlow(owner, edges.asPtr());

  auto derived = facts::InitializationBuilder::deriveFunctionForTesting(function, flow, paths);
  ZC_REQUIRE(derived != zc::none);
  ZC_IF_SOME(result, derived) {
    ZC_EXPECT(result.facts.size() != 0);
    auto exit = stateAt(result, MirPoint::exit(blockId(4), MirExitKind::Return), 1);
    ZC_REQUIRE(exit != zc::none);
    ZC_IF_SOME(state, exit) { ZC_EXPECT(state == facts::InitializationState::initialized()); }
  }
}

// A local declared live in the preheader and initialized only on one arm of an
// acyclic SwitchInt diamond is fully initialized at the assigning block's exit
// but only maybe-initialized at the join.
ZC_TEST("Initialization emission is exact on an acyclic diamond") {
  const auto owner = tests::testDefinition(0);
  // bb1 switches to bb2 (init arm) or bb3 (bare arm); both Goto bb4; bb4 returns.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  zc::Vector<mir::MirStatement> entryStatements;
  entryStatements.add(storageLive(1));
  zc::Vector<mir::MirStatement> initStatements;
  initStatements.add(assignConstant(1, mir::MirInitializationKind::Initialize));
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeStmtBlock(blockId(1), zc::mv(entryStatements),
                           switchIntTerminator(zc::mv(arms), blockId(3))));
  blocks.add(makeStmtBlock(blockId(2), zc::mv(initStatements), gotoTerminator(blockId(4))));
  blocks.add(makeBlock(blockId(3), gotoTerminator(blockId(4))));
  blocks.add(makeBlock(blockId(4), returnTerminator()));

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(makeLocal(1, mir::MirLocalKind::UserLocal));
  auto function = makeFunctionWithLocals(owner, zc::mv(locals), zc::mv(blocks));

  zc::Vector<uint32_t> pathLocals;
  pathLocals.add(1);
  auto paths = makeMovePaths(owner, pathLocals.asPtr());

  zc::Vector<CfgEdge> edges;
  edges.add(CfgEdge{1, 0, 2});
  edges.add(CfgEdge{1, 1, 3});
  edges.add(CfgEdge{2, 0, 4});
  edges.add(CfgEdge{3, 0, 4});
  auto flow = makeFlow(owner, edges.asPtr());

  auto derived = facts::InitializationBuilder::deriveFunctionForTesting(function, flow, paths);
  ZC_REQUIRE(derived != zc::none);
  ZC_IF_SOME(result, derived) {
    // At the assigning block's exit the local must be fully initialized.
    auto initialized = stateAt(result, MirPoint::afterStatement(blockId(2), 0), 1);
    ZC_REQUIRE(initialized != zc::none);
    ZC_IF_SOME(state, initialized) {
      ZC_EXPECT(state == facts::InitializationState::initialized());
    }
    // At the return exit the join weakens must-initialized: the bare arm never
    // assigned the local, so it is maybe-initialized but not must-initialized.
    auto joined = stateAt(result, MirPoint::exit(blockId(4), MirExitKind::Return), 1);
    ZC_REQUIRE(joined != zc::none);
    ZC_IF_SOME(state, joined) {
      ZC_EXPECT(state.mayBeInitialized);
      ZC_EXPECT(!state.mustBeInitialized);
    }
  }
}

// A local initialized in the preheader but deinitialized inside the loop body
// is only maybe-initialized at the loop exit. The body's back edge weakens
// must-initialized at the header.
ZC_TEST("Initialization fixpoint reports maybe-initialized after a loop body deinitialize") {
  const auto owner = tests::testDefinition(0);
  // bb1 (preheader): StorageLive; Assign init; -> bb2. bb2 (header): switch to
  // bb3 (body) or bb4 (exit). bb3 (body): Deinitialize; -> bb2. bb4: return.
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(3)});
  zc::Vector<mir::MirStatement> preheaderStatements;
  preheaderStatements.add(storageLive(1));
  preheaderStatements.add(assignConstant(1, mir::MirInitializationKind::Initialize));
  zc::Vector<mir::MirStatement> bodyStatements;
  bodyStatements.add(deinitialize(1));
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeStmtBlock(blockId(1), zc::mv(preheaderStatements), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(2), switchIntTerminator(zc::mv(arms), blockId(4))));
  blocks.add(makeStmtBlock(blockId(3), zc::mv(bodyStatements), gotoTerminator(blockId(2))));
  blocks.add(makeBlock(blockId(4), returnTerminator()));

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(makeLocal(1, mir::MirLocalKind::UserLocal));
  auto function = makeFunctionWithLocals(owner, zc::mv(locals), zc::mv(blocks));

  zc::Vector<uint32_t> pathLocals;
  pathLocals.add(1);
  auto paths = makeMovePaths(owner, pathLocals.asPtr());

  zc::Vector<CfgEdge> edges;
  edges.add(CfgEdge{1, 0, 2});
  edges.add(CfgEdge{2, 0, 3});
  edges.add(CfgEdge{2, 1, 4});
  edges.add(CfgEdge{3, 0, 2});
  auto flow = makeFlow(owner, edges.asPtr());

  auto derived = facts::InitializationBuilder::deriveFunctionForTesting(function, flow, paths);
  ZC_REQUIRE(derived != zc::none);
  ZC_IF_SOME(result, derived) {
    auto exit = stateAt(result, MirPoint::exit(blockId(4), MirExitKind::Return), 1);
    ZC_REQUIRE(exit != zc::none);
    ZC_IF_SOME(state, exit) {
      ZC_EXPECT(state.mayBeInitialized);
      ZC_EXPECT(!state.mustBeInitialized);
    }
  }
}

ZC_TEST("Initialization joins a back edge into entry without changing the entry seed") {
  const auto owner = tests::testDefinition(0);
  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true), blockId(2)});
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(makeBlock(blockId(1), switchIntTerminator(zc::mv(arms), blockId(3))));
  zc::Vector<mir::MirStatement> body;
  body.add(deinitialize(1));
  blocks.add(makeStmtBlock(blockId(2), zc::mv(body), gotoTerminator(blockId(1))));
  blocks.add(makeBlock(blockId(3), returnTerminator()));

  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(makeLocal(1, mir::MirLocalKind::Parameter));
  auto function = makeFunctionWithLocals(owner, zc::mv(locals), zc::mv(blocks));
  constexpr uint32_t pathLocals[] = {1};
  auto paths = makeMovePaths(owner, zc::arrayPtr(pathLocals));
  constexpr CfgEdge edges[] = {{1, 0, 2}, {1, 1, 3}, {2, 0, 1}};
  auto flow = makeFlow(owner, zc::arrayPtr(edges));

  auto derived = facts::InitializationBuilder::deriveFunctionForTesting(function, flow, paths);
  const auto& result = ZC_REQUIRE_NONNULL(derived);
  const auto seed = stateAt(result, MirPoint::entry(), 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(seed) == facts::InitializationState::initialized());
  const auto header = stateAt(result, MirPoint::beforeTerminator(blockId(1)), 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(header) == (facts::InitializationState{true, true, false}));
  const auto exit = stateAt(result, MirPoint::exit(blockId(3), MirExitKind::Return), 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(exit) == (facts::InitializationState{true, true, false}));
}

namespace {

enum class LoopShape { Irreducible, Nested };

mir::MirPlace parameterPlace(const mir::MirLocalDeclaration& parameter) {
  return mir::MirPlace(parameter.id, parameter.type, {}, parameter.type);
}

mir::MirPlace dereferenced(const mir::MirPlace& reference, identity::SemanticTypeId referent) {
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::dereference(reference.resultType(), referent));
  return mir::MirPlace(reference.local(), reference.rootType(), zc::mv(projections), referent);
}

void replaceWithLoop(mir::MirFunction& function, LoopShape shape) {
  ZC_REQUIRE(function.locals.size() == 3);
  const auto scope = function.blocks[0].sourceScope;
  const auto span = function.sourceSpan;
  const auto flag = parameterPlace(function.locals[0]);
  const auto input = parameterPlace(function.locals[1]);
  const auto counter = parameterPlace(function.locals[2]);
  const auto carrierId = ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(4));
  function.locals.add(mir::MirLocalDeclaration{carrierId, mir::MirLocalKind::Temporary,
                                               input.resultType(), scope, span});
  const auto loan = parameterPlace(function.locals.back());
  const auto branch = [&](uint32_t whenTrue, uint32_t whenFalse) {
    zc::Vector<mir::MirSwitchIntArm> arms;
    arms.add(mir::MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                                  blockId(whenTrue)});
    return mir::MirTerminator::switchInt(mir::MirOperand::copy(flag.clone()), zc::mv(arms),
                                         blockId(whenFalse), span);
  };
  const auto jump = [&](uint32_t target) {
    return mir::MirTerminator::gotoTarget(blockId(target), span);
  };
  const auto returnLoanReferent = [&]() {
    return mir::MirTerminator::returnValue(
        mir::MirOperand::copy(dereferenced(loan, function.resultType)), span);
  };

  zc::Vector<mir::MirStatement> issue;
  issue.add(mir::MirStatement::storageLive(carrierId, span));
  issue.add(mir::MirStatement::borrowCreation(loan.clone(), mir::MirBorrowKind::Shared,
                                              dereferenced(input, function.resultType), span));
  zc::Vector<mir::MirStatement> loseCounter;
  loseCounter.add(mir::MirStatement::deinitialize(counter.clone(), span));

  function.blocks.clear();
  const auto append = [&](uint32_t id, zc::Vector<mir::MirStatement>&& statements,
                          mir::MirTerminator&& terminator) {
    function.blocks.add(
        mir::MirBasicBlock{blockId(id), scope, zc::mv(statements), zc::mv(terminator)});
  };
  if (shape == LoopShape::Irreducible) {
    // Both blocks in the cycle {2, 3} are successors of the entry.
    append(1, zc::mv(issue), branch(2, 3));
    append(2, zc::mv(loseCounter), jump(3));
    append(3, {}, branch(2, 4));
    append(4, {}, returnLoanReferent());
  } else {
    // The outer cycle {2, 3, 4} contains a self-loop at block 3.
    append(1, zc::mv(issue), jump(2));
    append(2, {}, branch(3, 5));
    append(3, {}, branch(3, 4));
    append(4, zc::mv(loseCounter), jump(2));
    append(5, {}, returnLoanReferent());
  }
}

template <typename T>
const T& requireVerified(const ir::IrOperationResult<T>& result) {
  ZC_REQUIRE(result.isVerified());
  return result.verifiedValue();
}

bool liveAt(const facts::VerifiedRegionMemberships& memberships, const facts::RegionKey& region,
            const facts::Point& point) {
  for (const auto& membership : memberships.memberships()) {
    if (membership.region == region && membership.point == point) return true;
  }
  return false;
}

void verifyLoopFixpoints(const mir::MirPipelineFixture& seed, LoopShape shape,
                         zc::ArrayPtr<const CfgEdge> expectedEdges) {
  auto handoff = seed.sessionRef().getOwnershipEventOverlayInput(seed.builtMir().module());
  auto& source = ZC_REQUIRE_NONNULL(handoff);
  const mir::BuiltMirInput input{source.hir, source.body, {}};
  auto built = mir::BuiltMirBuilder::build(input);
  ZC_REQUIRE(built.isVerified());
  auto candidate = zc::mv(built).takeVerified();
  auto& functions = mir::BuiltMirTestAccess::functions(candidate);
  ZC_REQUIRE(functions.size() == 1);
  auto& function = functions[0];
  replaceWithLoop(function, shape);
  ZC_REQUIRE(facts::isAdmittedFlowSubset(function));

  auto record = seed.builtMir().encodeFunctionRecord(function, source.body.semanticTypes);
  zc::Vector<zc::Array<uint8_t>> records;
  records.add(zc::mv(ZC_REQUIRE_NONNULL(record)));
  auto module = source.body.identities.module(source.hir.module());
  auto expanded = ZC_REQUIRE_NONNULL(module).key().encode();
  auto revision = mir::MirRevisionCodec::computeBuilt(
      source.hir.contextFingerprint(), expanded.asPtr(), source.hir.checkedFactsRevision(),
      source.hir.dispatchFactsRevision(), source.hir.borrowEvidenceRevision(), records.asPtr(),
      zc::ArrayPtr<const zc::Array<uint8_t>>());
  mir::BuiltMirTestAccess::setRevision(candidate, ZC_REQUIRE_NONNULL(revision));
  auto builtResult = mir::BuiltMirVerifier::verify(zc::mv(candidate), input);
  const auto& verifiedMir = requireVerified(builtResult);

  EventOverlayInput overlayInput{source.admitted, source.checked, source.hir, verifiedMir,
                                 zc::mv(source.body)};
  auto projected = EventOverlayBuilder::build(overlayInput);
  ZC_REQUIRE(projected.isVerified());
  auto overlayResult = EventOverlayVerifier::verify(zc::mv(projected).takeVerified(), overlayInput);
  const auto& overlay = requireVerified(overlayResult);
  auto pathsResult = facts::MovePathBuilder::build(verifiedMir, overlay);
  const auto& paths = requireVerified(pathsResult);
  auto loansResult = facts::LoanBuilder::build(paths, verifiedMir, overlay);
  const auto& loans = requireVerified(loansResult);
  auto referencesResult =
      facts::ReferenceDefinitionBuilder::build(paths, loans, verifiedMir, overlay);
  const auto& references = requireVerified(referencesResult);
  ZC_REQUIRE(loans.loans().size() == 1);

  const auto& verifiedFunction = verifiedMir.functions()[0];
  const auto loanRegion = facts::RegionKey::loanRegion(LoanKey{loans.loans()[0].issue});
  const auto inputRegion =
      facts::RegionKey::inputRegion(verifiedFunction.owner, facts::BorrowInputKey::parameter(1));
  const auto exit = MirPoint::exit(verifiedFunction.blocks.back().id, MirExitKind::Return);
  const auto firstFlow = facts::FlowBuilder::build(verifiedMir, overlay);
  const auto firstInit =
      facts::InitializationBuilder::build(verifiedMir, overlay, requireVerified(firstFlow), paths);
  const auto firstMembership = facts::RegionMembershipBuilder::build(requireVerified(firstFlow),
                                                                     loans, verifiedMir, overlay);
  const auto firstOutlives =
      facts::RegionOutlivesBuilder::build(requireVerified(firstMembership), verifiedMir, overlay);

  const auto flowResult = facts::FlowBuilder::build(verifiedMir, overlay);
  const auto& flow = requireVerified(flowResult);
  ZC_REQUIRE(flow.functions().size() == 1);
  const auto& graph = flow.functions()[0];
  const auto& firstGraph = requireVerified(firstFlow).functions()[0];
  ZC_EXPECT(graph.points == firstGraph.points);
  ZC_REQUIRE(graph.edges.size() == firstGraph.edges.size());
  for (size_t index = 0; index < graph.edges.size(); ++index) {
    ZC_EXPECT(graph.edges[index].from == firstGraph.edges[index].from);
    ZC_EXPECT(graph.edges[index].to == firstGraph.edges[index].to);
  }

  const auto initialized = facts::InitializationBuilder::build(verifiedMir, overlay, flow, paths);
  const auto& init = requireVerified(initialized).functions()[0];
  const auto& firstInitialization = requireVerified(firstInit).functions()[0];
  ZC_REQUIRE(init.facts.size() == firstInitialization.facts.size());
  for (size_t index = 0; index < init.facts.size(); ++index) {
    const auto& left = init.facts[index];
    const auto& right = firstInitialization.facts[index];
    ZC_EXPECT(left.point == right.point);
    ZC_EXPECT(left.key.place.local() == right.key.place.local());
    ZC_EXPECT(left.state == right.state);
    ZC_REQUIRE(left.lossCauses.size() == right.lossCauses.size());
    for (size_t cause = 0; cause < left.lossCauses.size(); ++cause) {
      ZC_EXPECT(left.lossCauses[cause].event == right.lossCauses[cause].event);
      ZC_EXPECT(left.lossCauses[cause].kind == right.lossCauses[cause].kind);
    }
  }
  const auto counter = stateAt(init, exit, 3);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(counter) == (facts::InitializationState{true, true, false}));

  const auto membershipResult =
      facts::RegionMembershipBuilder::build(flow, loans, verifiedMir, overlay);
  const auto& membership = requireVerified(membershipResult);
  const auto firstMemberships = requireVerified(firstMembership).memberships();
  ZC_REQUIRE(membership.memberships().size() == firstMemberships.size());
  for (size_t index = 0; index < firstMemberships.size(); ++index) {
    ZC_EXPECT(membership.memberships()[index].region == firstMemberships[index].region);
    ZC_EXPECT(membership.memberships()[index].point == firstMemberships[index].point);
  }
  for (const auto& edge : expectedEdges) {
    const auto point =
        facts::Point::cfg(MirPoint::edge(blockId(edge.from), edge.ordinal, blockId(edge.to)));
    ZC_EXPECT(flowHasEdgePoint(graph, blockId(edge.from), edge.ordinal, blockId(edge.to)));
    ZC_EXPECT(liveAt(membership, loanRegion, point));
  }
  ZC_EXPECT(liveAt(membership, inputRegion, facts::Point::cfg(exit)));
  ZC_EXPECT(!liveAt(membership, loanRegion, facts::Point::cfg(exit)));

  const auto outlivesResult = facts::RegionOutlivesBuilder::build(membership, verifiedMir, overlay);
  const auto outlives = requireVerified(outlivesResult).outlives();
  const auto firstRelations = requireVerified(firstOutlives).outlives();
  ZC_REQUIRE(outlives.size() == firstRelations.size());
  bool inputOutlivesLoan = false;
  for (size_t index = 0; index < outlives.size(); ++index) {
    ZC_EXPECT(outlives[index].from == firstRelations[index].from);
    ZC_EXPECT(outlives[index].to == firstRelations[index].to);
    if (outlives[index].from == inputRegion && outlives[index].to == loanRegion) {
      inputOutlivesLoan = true;
    }
  }
  ZC_EXPECT(inputOutlivesLoan);
  for (size_t run = 0; run < 2; ++run) {
    const auto borrow = facts::BorrowSourceVerifier::verify(
        verifiedMir, overlay, paths, loans, references, flow, overlayInput.body.semanticTypes);
    ZC_EXPECT(borrow.isVerified());
  }
}

}  // namespace

ZC_TEST("Ownership dataflow converges on irreducible and nested loops") {
  mir::MirPipelineFixture seed(
      "fn cycle(flag: bool, input: &i64, counter: i64) -> i64 { return 0; }"_zc);
  constexpr CfgEdge irreducible[] = {{1, 0, 2}, {1, 1, 3}, {2, 0, 3}, {3, 0, 2}, {3, 1, 4}};
  verifyLoopFixpoints(seed, LoopShape::Irreducible, zc::arrayPtr(irreducible));
  constexpr CfgEdge nested[] = {{1, 0, 2}, {2, 0, 3}, {2, 1, 5}, {3, 0, 3}, {3, 1, 4}, {4, 0, 2}};
  verifyLoopFixpoints(seed, LoopShape::Nested, zc::arrayPtr(nested));
}

}  // namespace zomlang::compiler::ownership
