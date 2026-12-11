// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-node-table.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::hir {
namespace {

ZC_TEST("Recursive HIR retains empty callable bodies and empty branch blocks") {
  const mir::MirPipelineFixture fixture(R"zom(
fn empty() -> unit {}
fn branch(flag: bool) {
  if (flag) {} else {}
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_EXPECT(module.returns().size() == 0);
  size_t emptyBodies = 0;
  for (const auto& function : module.functions()) {
    const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
    if (body.statements.empty()) ++emptyBodies;
  }
  ZC_EXPECT(emptyBodies == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& branch = module.ifStatements()[0];
  const auto& thenBlock = ZC_REQUIRE_NONNULL(module.blocks(branch.thenBlock));
  const auto& elseBlock = ZC_REQUIRE_NONNULL(module.blocks(branch.elseBlock));
  ZC_EXPECT(thenBlock.node != elseBlock.node);
  ZC_EXPECT(thenBlock.statements.empty() && elseBlock.statements.empty());
  ZC_EXPECT(thenBlock.sourceSpan != elseBlock.sourceSpan);
}

ZC_TEST("Recursive HIR retains lexical if arms, labeled jumps, and a Unit return") {
  const mir::MirPipelineFixture fixture(R"zom(
fn probe(keepGoing: bool, stop: bool) {
  outside: while (keepGoing) {
    while (keepGoing) {
      if (stop) {
        return;
      } else {
        if (keepGoing) {
          continue outside;
        }
        break;
      }
    }
    break;
  }
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.ifStatements().size() == 2);
  ZC_REQUIRE(module.loopJumps().size() == 3);
  unsigned depthZero = 0;
  unsigned depthOne = 0;
  for (const auto& jump : module.loopJumps()) {
    if (jump.kind == HirLoopJumpKind::Continue && jump.targetDepth == 1) ++depthOne;
    if (jump.kind == HirLoopJumpKind::Break && jump.targetDepth == 0) ++depthZero;
  }
  ZC_EXPECT(depthZero == 2 && depthOne == 1);
  unsigned elseArms = 0;
  for (const auto& branch : module.ifStatements()) {
    ZC_EXPECT(module.blocks(branch.thenBlock) != zc::none);
    if (branch.elseBlock.isValid()) {
      ZC_EXPECT(module.blocks(branch.elseBlock) != zc::none);
      ++elseArms;
    }
  }
  ZC_EXPECT(elseArms == 1);
  ZC_REQUIRE(module.returns().size() != 0);
  ZC_EXPECT(!module.returns()[0].value.isValid());
  auto dump = module.dump();
  auto repeated = module.dump();
  ZC_REQUIRE(dump != zc::none && repeated != zc::none);
  const auto& text = ZC_ASSERT_NONNULL(dump);
  ZC_EXPECT(text == ZC_ASSERT_NONNULL(repeated));
  ZC_EXPECT(text.contains("if-statement h"_zc));
  ZC_EXPECT(text.contains("kind=continue target-depth=1"_zc));
  ZC_EXPECT(text.contains("value=unit"_zc));
}

ZC_TEST("Recursive HIR dumps evaluated field initialization and unconditional loop exits") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Pair { left: i32, right: i32 }
fn probe(base: i32, stop: bool) -> i32 {
  let pair: Pair = Pair { left: base + 1, right: base * 2 };
  for (;;) {
    if (stop) { return pair.left; }
    break;
  }
  return pair.right;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.aggregates().size() == 1);
  const auto& aggregate = module.aggregates()[0];
  ZC_EXPECT(aggregate.elements.empty());
  ZC_REQUIRE(aggregate.evaluatedElements.size() == 2);
  ZC_EXPECT(aggregate.evaluatedElements[0].field != aggregate.evaluatedElements[1].field);
  ZC_REQUIRE(module.loops().size() == 1);
  ZC_EXPECT(!module.loops()[0].condition.isValid());
  const auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(dump).contains("aggregate h"_zc));
  ZC_EXPECT(ZC_ASSERT_NONNULL(dump).contains("condition=always"_zc));
}

enum class Malformation {
  None,
  NonBooleanCondition,
  MissingCondition,
  NonBlockThenArm,
  AliasedArms,
  MissingThenArm,
  OutOfRangeJump,
  UnscopedJump,
  InvalidJumpKind,
  EmptyValueReturn,
};

zc::Vector<HirNodeId> statements(HirNodeId statement) {
  zc::Vector<HirNodeId> result;
  result.add(statement);
  return result;
}

struct ControlFlowCandidate final {
  explicit ControlFlowCandidate(const HirFunctionDeclaration& source, Malformation mutation) {
    const auto span = source.sourceSpan;
    const auto function = nodes.allocateNode({});
    const auto body = nodes.allocateNode({});
    branch = nodes.allocateNode({});
    const auto condition = nodes.allocateNode({});
    const auto thenBlock = nodes.allocateNode({});
    const auto elseBlock = nodes.allocateNode({});
    const auto outer = nodes.allocateNode({});
    const auto inner = nodes.allocateNode({});
    jump = nodes.allocateNode({});
    returned = nodes.allocateNode({});
    const auto value =
        mutation == Malformation::EmptyValueReturn ? HirNodeId{} : nodes.allocateNode({});
    auto bodyStatements = statements(branch);
    if (mutation == Malformation::UnscopedJump) bodyStatements.add(jump);
    zc::Vector<HirParameter> parameters;
    for (const auto& parameter : source.parameters) {
      parameters.add(HirParameter{parameter.key.clone(), parameter.type, parameter.sourceSpan});
    }
    const auto& flag = source.parameters[0];
    const auto& number = source.parameters[1];
    nodes.table.add(HirFunctionDeclaration{function, source.definition, source.resultType,
                                           zc::mv(parameters), zc::none, source.visibility.clone(),
                                           source.linkage, span, body, zc::none});
    nodes.table.add(HirBlockStatement{body, zc::mv(bodyStatements), span});
    auto branchCondition = mutation == Malformation::NonBooleanCondition ? value : condition;
    if (mutation == Malformation::MissingCondition) branchCondition = {};
    auto thenArm = mutation == Malformation::NonBlockThenArm ? outer : thenBlock;
    if (mutation == Malformation::MissingThenArm) thenArm = {};
    nodes.table.add(HirIfStatement{branch, branchCondition, thenArm,
                                   mutation == Malformation::AliasedArms ? thenBlock : elseBlock,
                                   span});
    nodes.table.add(HirParameterReferenceExpression{condition, flag.key.clone(), flag.type,
                                                    HirValueCategory::Place, span});
    if (value.isValid()) {
      nodes.table.add(HirParameterReferenceExpression{value, number.key.clone(), number.type,
                                                      HirValueCategory::Place, span});
    }
    nodes.table.add(HirBlockStatement{thenBlock, statements(outer), span});
    nodes.table.add(HirBlockStatement{elseBlock, statements(returned), span});
    nodes.table.add(HirLoopStatement{outer, condition, statements(inner), flag.type,
                                     HirValueCategory::Value, span, zc::none, zc::none});
    nodes.table.add(HirLoopStatement{inner, condition, statements(jump), flag.type,
                                     HirValueCategory::Value, span, zc::none, zc::none});
    const auto kind = mutation == Malformation::InvalidJumpKind ? static_cast<HirLoopJumpKind>(7)
                                                                : HirLoopJumpKind::Break;
    nodes.table.add(
        HirLoopJumpStatement{jump, kind, mutation == Malformation::OutOfRangeJump ? 2u : 1u, span});
    nodes.table.add(HirReturnStatement{returned, source.resultType, value, span});
  }

  detail::HirNodeBuilder nodes;
  HirNodeId branch;
  HirNodeId jump;
  HirNodeId returned;
};

ZC_TEST("HIR structural verification rejects malformed conditional and jump graphs") {
  const mir::MirPipelineFixture fixture(
      "fn pick(flag: bool, value: i32) -> i32 { return value; }"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  auto retained = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(retained);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto verify = [&](const ControlFlowCandidate& candidate) {
    return detail::verifyHirStructure(candidate.nodes, module.sourceFiles(), bound.tree(),
                                      module.module(), identities, types);
  };
  const auto& source = module.functions()[0];
  ZC_EXPECT(verify(ControlFlowCandidate(source, Malformation::None)) == zc::none);
  for (const auto mutation :
       {Malformation::NonBooleanCondition, Malformation::MissingCondition,
        Malformation::NonBlockThenArm, Malformation::AliasedArms, Malformation::MissingThenArm}) {
    const ControlFlowCandidate candidate(source, mutation);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(verify(candidate)) == candidate.branch.ordinal());
  }
  for (const auto mutation :
       {Malformation::OutOfRangeJump, Malformation::UnscopedJump, Malformation::InvalidJumpKind}) {
    const ControlFlowCandidate candidate(source, mutation);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(verify(candidate)) == candidate.jump.ordinal());
  }
  const ControlFlowCandidate candidate(source, Malformation::EmptyValueReturn);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(verify(candidate)) == candidate.returned.ordinal());
}

}  // namespace
}  // namespace zomlang::compiler::hir
