// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-shape.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/string-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/diagnostics/fact/source-diagnostic-draft-buffer.h"
#include "compiler/parser/parser.h"
#include "compiler/source/manager.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::hir::detail {
namespace {

struct ParsedCallable final {
  explicit ParsedCallable(zc::StringPtr text) {
    const auto buffer = sources.addMemBufferCopy(text.asBytes(), "hir-shape.zom");
    diagnostics::SourceDiagnosticDraftBuffer diagnostics(sources, buffer);
    parser::Parser parser(sources, diagnostics, options, strings, buffer);
    auto parsed = parser.parse();
    ZC_REQUIRE(!diagnostics.hasErrors(), text);
    tree = zc::mv(ZC_REQUIRE_NONNULL(parsed));
    const auto& source = tree.node(tree.root());
    const ast::NodeList statements{source.payload.words[ast::kSourceFileStatementsFirstWord],
                                   source.payload.words[ast::kSourceFileStatementsSizeWord]};
    ZC_REQUIRE(statements.size == 1);
    const auto functionId = ZC_REQUIRE_NONNULL(statementItem(tree, tree.list(statements)[0]));
    ZC_REQUIRE(tree.node(functionId).kind == ast::SyntaxKind::FunctionDecl);
    function = functionId;
  }

  zc::Maybe<FunctionReturnShape> classify() const {
    return functionReturnShape(tree, tree.node(function));
  }

  source::SourceManager sources;
  basic::LangOptions options;
  basic::StringPool strings;
  ast::Tree tree;
  ast::NodeId function;
};

ZC_TEST("HIR return shapes distinguish a bare for loop and accumulator loops") {
  const ParsedCallable bare(R"zom(
fn entry() -> i32 {
  for (let i = 0; i < 2; i = i + 1) {}
  return 41;
}
)zom"_zc);
  auto bareResult = bare.classify();
  const auto& bareShape = ZC_REQUIRE_NONNULL(bareResult);
  ZC_EXPECT(bareShape.isForLoop);
  ZC_EXPECT(bare.tree.node(bareShape.forLoopStatement).kind == ast::SyntaxKind::ForStmt);

  const ParsedCallable guarded(R"zom(
fn entry() -> i32 {
  mut sum = 0;
  for (let i = 0; i < 10; i = i + 1) {
    if (i == 5) { break; }
    sum = sum + i;
  }
  return sum;
}
)zom"_zc);
  auto guardedResult = guarded.classify();
  const auto& guardedShape = ZC_REQUIRE_NONNULL(guardedResult);
  ZC_EXPECT(guardedShape.isForLoopAccumulator);
  ZC_EXPECT(guardedShape.forLoopBodyWrites.size() == 1);
  ZC_EXPECT(guarded.tree.node(guardedShape.forLoopBodyBreakCondition).kind ==
            ast::SyntaxKind::BinaryExpr);
}

ZC_TEST("HIR nested accumulator shapes keep inner writes and labeled transfers") {
  const ParsedCallable breaking(R"zom(
fn entry() -> i32 {
  mut sum = 0;
  outer: for (let i = 0; i < 3; i = i + 1) {
    for (let j = 0; j < 3; j = j + 1) {
      sum = sum + 1;
      break outer;
    }
  }
  return sum;
}
)zom"_zc);
  auto breakingResult = breaking.classify();
  const auto& breakShape = ZC_REQUIRE_NONNULL(breakingResult);
  ZC_EXPECT(breakShape.isNestedForLoopAccumulator);
  ZC_EXPECT(breakShape.forLoopAccumulatorPatterns.size() == 1);
  ZC_EXPECT(breakShape.forLoopBodyWrites.size() == 1);
  ZC_EXPECT(breaking.tree.node(breakShape.forLoopLabeledStatement).kind ==
            ast::SyntaxKind::LabeledStatement);
  ZC_EXPECT(breaking.tree.node(breakShape.nestedForLoopInnerBreak).kind ==
            ast::SyntaxKind::BreakStmt);
  ZC_EXPECT(!breaking.tree.contains(breakShape.nestedForLoopInnerContinue));

  const ParsedCallable continuing(R"zom(
fn entry() -> i32 {
  mut sum = 0;
  outer: for (let i = 0; i < 3; i = i + 1) {
    for (let j = 0; j < 3; j = j + 1) {
      sum = sum + 1;
      continue outer;
    }
  }
  return sum;
}
)zom"_zc);
  auto continuingResult = continuing.classify();
  const auto& continueShape = ZC_REQUIRE_NONNULL(continuingResult);
  ZC_EXPECT(continueShape.isNestedForLoopAccumulator);
  ZC_EXPECT(continuing.tree.node(continueShape.nestedForLoopInnerContinue).kind ==
            ast::SyntaxKind::ContinueStatement);
  ZC_EXPECT(!continuing.tree.contains(continueShape.nestedForLoopInnerBreak));
}

ZC_TEST("HIR conditional return shapes retain computed conditions and leading bindings") {
  const ParsedCallable computed(R"zom(
fn entry(i: i32) -> i32 {
  if (i + 1 < 3) { return 40; } else { return 41; }
}
)zom"_zc);
  auto computedResult = computed.classify();
  const auto& computedShape = ZC_REQUIRE_NONNULL(computedResult);
  ZC_EXPECT(computedShape.isLeadingLocalConditional);
  ZC_EXPECT(computedShape.conditionLeftIsNestedArithmetic);
  ZC_EXPECT(computedShape.nestedArithmeticRightIsLiteral);

  const ParsedCallable called(R"zom(
fn entry(i: i32) -> i32 {
  if (test(i, 3)) { return 40; } else { return 41; }
}
)zom"_zc);
  auto calledResult = called.classify();
  const auto& calledShape = ZC_REQUIRE_NONNULL(calledResult);
  ZC_EXPECT(calledShape.conditionIsCall);
  ZC_EXPECT(called.tree.node(calledShape.condition).kind == ast::SyntaxKind::CallExpression);

  const ParsedCallable hoisted(R"zom(
fn entry(b: bool) -> i32 {
  match b {
    when true => { let x = 40; let y = x; return y + 1; }
    when false => { let x = 42; let y = x; return y - 1; }
  }
}
)zom"_zc);
  auto hoistedResult = hoisted.classify();
  const auto& hoistedShape = ZC_REQUIRE_NONNULL(hoistedResult);
  ZC_EXPECT(hoistedShape.isLeadingLocalConditional);
  ZC_EXPECT(hoistedShape.matchArmHasBindings);
  auto layoutResult = leadingLocalConditionalShape(hoisted.tree, hoistedShape.body);
  const auto& layout = ZC_REQUIRE_NONNULL(layoutResult);
  ZC_REQUIRE(layout.bindings.size() == 4);
  ZC_EXPECT(layout.bindings[1].initializerKind == SequentialInitializerKind::LocalReference);
  ZC_EXPECT(layout.bindings[1].referencedLocal == 0);
  ZC_EXPECT(layout.bindings[3].initializerKind == SequentialInitializerKind::LocalReference);
  ZC_EXPECT(layout.bindings[3].referencedLocal == 2);
}

ZC_TEST("HIR match shapes preserve every integer case and the final default arm") {
  const ParsedCallable input(R"zom(
fn entry(i: i32) -> i32 {
  match i {
    when 0 => { return 40; }
    when 1 => { return 41; }
    default => { return 42; }
  }
}
)zom"_zc);
  auto parsed = input.classify();
  const auto& shape = ZC_REQUIRE_NONNULL(parsed);
  ZC_EXPECT(shape.isMatchChainedEquality);
  ZC_EXPECT(shape.matchChainedLiterals.size() == 2);
  ZC_EXPECT(shape.matchChainedThenValues.size() == 2);
  ZC_EXPECT(shape.elseReturnValue == shape.matchChainedElseValue);
}

ZC_TEST("HIR sequential shape retains both tuple bindings and a normalized bool match") {
  const ParsedCallable input(R"zom(
fn entry() -> i32 {
  let (a, b) = (40, 41);
  let active = true;
  let n = match (active) { when true => 41; when false => 42; default => 43; };
  return n;
}
)zom"_zc);
  auto result = input.classify();
  const auto& shape = ZC_REQUIRE_NONNULL(result);
  ZC_EXPECT(shape.isSequentialLocalReturn);
  auto detailsResult = sequentialLocalShape(input.tree, shape.body);
  const auto& details = ZC_REQUIRE_NONNULL(detailsResult);
  ZC_REQUIRE(details.bindings.size() == 4);
  ZC_EXPECT(details.bindings[0].initializerKind == SequentialInitializerKind::Literal);
  ZC_EXPECT(details.bindings[1].initializerKind == SequentialInitializerKind::Literal);
  ZC_EXPECT(details.bindings[3].initializerKind == SequentialInitializerKind::Ternary);
  ZC_EXPECT(details.bindings[3].matchHasDefaultArm);
  ZC_EXPECT(details.bindings[3].ternaryConditionIsLocal);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(details.returnsLocal) == 3);
}

ZC_TEST("HIR sequential binding filtering remaps live operands and write indices") {
  const ParsedCallable input(R"zom(
fn entry() -> i32 {
  let dead = 99;
  let first = 40;
  mut count = first;
  let next = count + first;
  count = next;
  return count;
}
)zom"_zc);
  auto result = input.classify();
  const auto& shape = ZC_REQUIRE_NONNULL(result);
  auto detailsResult = sequentialLocalShape(input.tree, shape.body);
  const auto& details = ZC_REQUIRE_NONNULL(detailsResult);
  ZC_REQUIRE(details.bindings.size() == 4);
  const auto dead = deadSequentialBindings(input.tree, details);
  ZC_EXPECT(dead[0]);
  ZC_EXPECT(!dead[1]);
  ZC_EXPECT(!dead[2]);
  zc::Vector<ast::NodeId> erased;
  erased.add(details.bindings[0].initializer);
  const auto removed = erasureRelatedDeadBindings(input.tree, details, dead, erased);
  ZC_EXPECT(removed[0]);
  ZC_EXPECT(!removed[1]);
  ZC_EXPECT(!removed[2]);
  ZC_EXPECT(!removed[3]);
  const auto filtered = filterDeadSequentialBindings(details, removed);
  ZC_REQUIRE(filtered.bindings.size() == 3);
  ZC_EXPECT(filtered.bindings[1].referencedLocal == 0);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(filtered.bindings[2].leftOperand).referencedLocal == 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(filtered.bindings[2].rightOperand).referencedLocal == 0);
  ZC_REQUIRE(filtered.localWrites.size() == 1);
  ZC_EXPECT(filtered.localWrites[0].targetBinding == 1);
  ZC_EXPECT(filtered.localWrites[0].referencedBinding == 2);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(filtered.returnsLocal) == 1);
}

}  // namespace
}  // namespace zomlang::compiler::hir::detail
