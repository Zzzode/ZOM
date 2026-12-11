// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/collect-closure-shape.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

namespace {

/// Closure-local single-return block probe. The shared functionReturnShape
/// classifier claims only flat identifier/literal/unary binary returns and
/// declines a nested BinaryExpr operand; the module, method, and destructor
/// rails consume that classifier and must keep their current admission. The
/// closure rail admits its one-level nested family through its own XOR-binary
/// gate, so derive the block, return, and value anchors directly here without
/// widening the shared classifier. Only the three structural node ids are
/// populated; every specialized FunctionReturnShape flag stays false.
zc::Maybe<FunctionReturnShape> probeClosureBlockSingleReturn(const ast::Tree& tree,
                                                             ast::NodeId closureNode,
                                                             uint32_t bodyWord) {
  const ast::NodeId blockNode(tree.node(closureNode).payload.words[bodyWord]);
  if (!tree.contains(blockNode) || tree.node(blockNode).kind != ast::SyntaxKind::BlockStmt) {
    return zc::none;
  }
  const ast::NodeList statements{tree.node(blockNode).payload.words[ast::kBlockStmtStmtsFirstWord],
                                 tree.node(blockNode).payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size != 1) { return zc::none; }
  auto soleItem = statementItem(tree, tree.list(statements)[0]);
  if (soleItem == zc::none) { return zc::none; }
  ast::NodeId returnNode;
  ZC_IF_SOME(item, soleItem) { returnNode = item; }
  if (!tree.contains(returnNode) || tree.node(returnNode).kind != ast::SyntaxKind::ReturnStmt) {
    return zc::none;
  }
  const ast::NodeId valueNode(tree.node(returnNode).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(valueNode)) { return zc::none; }
  FunctionReturnShape shape{};
  shape.body = blockNode;
  shape.returnStatement = returnNode;
  shape.value = valueNode;
  return shape;
}

/// One leading let binding in a sequential-local block: its declarator,
/// pattern, binary initializer, and the two identifier operands.
ClosureSequentialProbe probeClosureSequentialBlock(const ast::Tree& tree, ast::NodeId closureNode,
                                                   uint32_t bodyWord) {
  ClosureSequentialProbe probe;
  const ast::NodeId blockNode(tree.node(closureNode).payload.words[bodyWord]);
  if (!tree.contains(blockNode) || tree.node(blockNode).kind != ast::SyntaxKind::BlockStmt) {
    return probe;
  }
  const ast::NodeList statements{tree.node(blockNode).payload.words[ast::kBlockStmtStmtsFirstWord],
                                 tree.node(blockNode).payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size < 2) { return probe; }
  const size_t bindingCount = static_cast<size_t>(statements.size) - 1;
  const auto lastItem = statementItem(tree, tree.list(statements)[bindingCount]);
  if (lastItem == zc::none) { return probe; }
  ast::NodeId returnNode;
  ZC_IF_SOME(item, lastItem) { returnNode = item; }
  if (!tree.contains(returnNode) || tree.node(returnNode).kind != ast::SyntaxKind::ReturnStmt) {
    return probe;
  }
  const ast::NodeId returnValue(tree.node(returnNode).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(returnValue) || tree.node(returnValue).kind != ast::SyntaxKind::BinaryExpr) {
    return probe;
  }
  // Every leading statement must be a let whose initializer is a binary over
  // two identifiers. A plain write, a non-binary initializer, or any other
  // statement leaves the probe unmatched so the existing drains apply.
  for (size_t index = 0; index < bindingCount; ++index) {
    const auto declaratorMaybe = localDeclarator(tree, tree.list(statements)[index]);
    if (declaratorMaybe == zc::none) { return probe; }
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorMaybe) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer) || tree.node(initializer).kind != ast::SyntaxKind::BinaryExpr) {
      return probe;
    }
    const ast::NodeId bindLeft(tree.node(initializer).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId bindRight(tree.node(initializer).payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(bindLeft) || !tree.contains(bindRight) ||
        tree.node(bindLeft).kind != ast::SyntaxKind::IdentExpr ||
        tree.node(bindRight).kind != ast::SyntaxKind::IdentExpr) {
      return probe;
    }
    probe.bindings.add(
        ClosureSequentialBindingAnchor{declarator, pattern, initializer, bindLeft, bindRight});
  }
  probe.matched = true;
  probe.body = blockNode;
  probe.returnStatement = returnNode;
  probe.returnValue = returnValue;
  return probe;
}

/// Return-level classification of a probed sequential block: exactly one
/// operand of the trailing binary names one of the binding locals, while the
/// other operand is an integer literal or (only at three-parameter arity,
/// matching D176) a declared parameter reference. `valid` stays false for every
/// other orientation so the caller keeps its capability drain.
struct ClosureSequentialReturnClassification {
  bool valid = false;
  size_t localBindingIndex = 0;
  ast::NodeId localNode;
  bool otherIsParameter = false;
  ast::NodeId otherNode;
  bool otherOnLeft = false;
};

ClosureSequentialReturnClassification classifyClosureSequentialReturn(
    const ast::Tree& tree, const ClosureSequentialProbe& probe, size_t parameterCount) {
  ClosureSequentialReturnClassification result;
  if (!probe.matched || probe.bindings.empty()) { return result; }
  const ast::NodeId retLeft(tree.node(probe.returnValue).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId retRight(tree.node(probe.returnValue).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(retLeft) || !tree.contains(retRight)) { return result; }
  auto bindingIndexOf = [&](ast::NodeId node) -> zc::Maybe<size_t> {
    if (tree.node(node).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
    for (size_t index = 0; index < probe.bindings.size(); ++index) {
      if (matchesLocalReference(tree, probe.bindings[index].pattern, node)) { return index; }
    }
    return zc::none;
  };
  const auto leftLocal = bindingIndexOf(retLeft);
  const auto rightLocal = bindingIndexOf(retRight);
  // Exactly one operand names a binding local; local-local and no-local returns
  // stay outside the slice.
  if ((leftLocal == zc::none) == (rightLocal == zc::none)) { return result; }
  const bool localOnLeft = leftLocal != zc::none;
  const ast::NodeId localNode = localOnLeft ? retLeft : retRight;
  const ast::NodeId otherNode = localOnLeft ? retRight : retLeft;
  size_t localBindingIndex = 0;
  ZC_IF_SOME(value, localOnLeft ? leftLocal : rightLocal) { localBindingIndex = value; }
  bool otherIsParameter = false;
  if (tree.node(otherNode).kind == ast::SyntaxKind::IntLiteral) {
    otherIsParameter = false;
  } else if (parameterCount == 3 && tree.node(otherNode).kind == ast::SyntaxKind::IdentExpr &&
             bindingIndexOf(otherNode) == zc::none) {
    // A non-local identifier at three-parameter arity is the third declared
    // parameter; the construction block resolves the owner-local binding and
    // rejects an outer local.
    otherIsParameter = true;
  } else {
    return result;
  }
  result.valid = true;
  result.localBindingIndex = localBindingIndex;
  result.localNode = localNode;
  result.otherIsParameter = otherIsParameter;
  result.otherNode = otherNode;
  result.otherOnLeft = !localOnLeft;
  return result;
}

}  // namespace

HirFactCollection HirBuildContext::collectClosureBodies() {
  // Keep the physical signature of a scalar closure only when its caller
  // was collected as one scalar shape. All recursive callers use the same
  // environment ABI, including when their closure has a simple body.
  zc::HashMap<identity::DefId, size_t> scalarCallers;
  for (size_t index = 0; index < pendingFunctions.size(); ++index) {
    const auto& function = pendingFunctions[index];
    if (function.recursiveBody) continue;
    const auto& shape = function.shape;
    if (shape.is<ClosureValueCallReturn>()) {
      scalarCallers.upsert(shape.get<ClosureValueCallReturn>().closureAddress.closure, index);
    } else if (shape.is<DirectCallReturn>()) {
      scalarCallers.upsert(shape.get<DirectCallReturn>().call.callee, index);
    }
  }
  for (const auto& closure : bound.definitions().closureDefinitions()) {
    ZC_IF_SOME(caller, scalarCallers.find(closure.definition)) {
      auto collected = collectScalarClosure(closure);
      if (collected.is<CollectedHirFacts>()) continue;
      auto failure = zc::mv(collected).get<HirBuildResult>();
      if (!isUnsupportedBody(failure)) return failure;
      pendingFunctions[caller].recursiveBody = true;
    }
    auto collected = collectRecursiveClosure(closure);
    if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
  }
  return CollectedHirFacts{};
}

HirFactCollection HirBuildContext::collectScalarClosure(
    const binder::MaterializedClosureDefinitionEntry& closure) {
  const auto& closureTree = bound.tree();
  const auto rejectClosureCapability = [&](ast::NodeId construct = {}) {
    if (closureTree.contains(construct)) {
      ZC_IF_SOME(span, compactRange(closureTree.node(construct).range)) {
        return rejectHirCapability<HirModuleCandidate>(
            closure.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(span));
      }
    }
    return rejectHirCapability<HirModuleCandidate>(closure.definition, registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   closure.source.clone());
  };
  if (!closureTree.contains(closure.node)) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         closure.node.value + 2);
  }
  // Both admitted spellings lower here: the block-body function
  // expression (source block and return anchors) and the
  // expression-body paren-arrow lambda whose body is one scalar literal
  // (no source block or return; synthetic anchors). A block-body lambda
  // and any other expression body keep the capability drain.
  const auto closureSyntaxKind = closureTree.node(closure.node).kind;
  const bool closureIsFunctionExpression = closureSyntaxKind == ast::SyntaxKind::FunctionExpression;
  const bool closureIsExpressionLambda = closureSyntaxKind == ast::SyntaxKind::LambdaExpression;
  if (!closureIsFunctionExpression && !closureIsExpressionLambda) {
    return rejectClosureCapability();
  }
  const auto closureSignature = lookupSignature(closure.definition);
  if (closureSignature == zc::none) {
    // No signature means the checker never admitted the closure; the body
    // stage owns the drain. No HIR function is produced.
    return rejectClosureCapability();
  }
  if (ZC_ASSERT_NONNULL(closureSignature).definitionKind != identity::DefinitionKind::Closure ||
      !ZC_ASSERT_NONNULL(closureSignature)
           .payload.variant()
           .is<checker::signature::CallableSignature>()) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries,
                                         closure.node.value + 2);
  }
  const auto& closureCallable = ZC_ASSERT_NONNULL(closureSignature)
                                    .payload.variant()
                                    .get<checker::signature::CallableSignature>();
  // RFC 0057 slice 1b / RFC 0059: a non-capturing closure with up to
  // kMaxScalarClosureParameters ordinary integer value parameters lowers
  // to a parameterized function whose sole statement returns one of those
  // parameters. Both admitted spellings qualify: the block-body `fn`
  // expression returns the parameter through a source block and return, and
  // the expression-body paren-arrow lambda names it as its sole
  // expression. The parameter count ceiling matches the scalar call ladder
  // width (lir::kMaxCallArguments, mirrored by
  // hir::kMaxScalarClosureParameters); wider closures keep the capability
  // drain. A block-body lambda and any other expression body keep their
  // existing gates, as do capturing closures.
  const size_t closureParameterCount = closureCallable.parameters.size();
  const bool parameterClosure =
      closureParameterCount >= 1 && closureParameterCount <= kMaxScalarClosureParameters;
  if (closureParameterCount > kMaxScalarClosureParameters || closureCallable.receiver != zc::none ||
      closureCallable.raises != zc::none || closureCallable.abi != zc::none) {
    return rejectClosureCapability();
  }
  ScalarClosureShape scalar{parameterClosure, closureIsFunctionExpression, closureParameterCount};
  ast::NodeId hirBodyAnchor;
  ast::NodeId hirReturnAnchor;
  scalar.closureValueSpan = compactSpan(closure.source);
  ir::CompactSpan closureBodySpan = compactSpan(closure.source);
  ir::CompactSpan closureReturnSpan = compactSpan(closure.source);
  if (parameterClosure) {
    // The sole body value is an identifier that must resolve on the
    // owner-local CallableParameter rail to one of this closure's declared
    // parameters, materialized at that parameter's declaration site. The
    // block-body `fn` spelling reaches it through one return statement; the
    // expression-body lambda reaches it as its sole expression and anchors
    // no source block or return.
    const auto parameterListWord = closureIsFunctionExpression
                                       ? ast::kFunctionExpressionParamsIdWord
                                       : ast::kLambdaExpressionParamsIdWord;
    ast::NodeId parameterClosureValue;
    ast::NodeId parameterClosureBody;
    ast::NodeId parameterClosureReturn;
    // True when a block-body spelling (function expression or block-body
    // paren-arrow lambda) supplied real block and return anchors, so the
    // HIR materialization attributes the body and return to source nodes
    // instead of reusing the closure source span.
    bool closureHasBlockAnchors = false;
    // Body leaves in source order: one for a bare parameter return or two
    // for a two-parameter arithmetic binary. Each must resolve to one of
    // this closure's declared parameters below.
    zc::Vector<ast::NodeId> parameterBodyLeaves;
    if (closureIsFunctionExpression) {
      auto closureBodyShape = functionReturnShape(closureTree, closureTree.node(closure.node));
      if (closureBodyShape == zc::none) {
        // The shared classifier declines nested BinaryExpr returns; probe
        // the single-return block locally so the closure nested family can
        // reach the XOR-binary gate without widening the shared classifier.
        closureBodyShape = probeClosureBlockSingleReturn(closureTree, closure.node,
                                                         ast::kFunctionExpressionBodyWord);
      }
      if (closureBodyShape == zc::none) { return rejectClosureCapability(); }
      const FunctionReturnShape& closureShape = ZC_ASSERT_NONNULL(closureBodyShape);
      const auto& closureBlock = closureTree.node(closureShape.body);
      const ast::NodeList closureStatements{
          closureBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
          closureBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
      // Generalized sequential-local block: one or more leading let
      // bindings whose initializers are binary identifiers, followed by a
      // binary return over one binding local and a literal or (at
      // three-parameter arity) a declared parameter. The closure-local
      // probe runs before the single-return gate so a multi-statement
      // layout is not rejected outright; any structural or return
      // mismatch leaves the flag clear and falls through to the existing
      // single-return drain.
      if (closureParameterCount == 2 || closureParameterCount == 3) {
        auto fnSequentialProbe = probeClosureSequentialBlock(closureTree, closure.node,
                                                             ast::kFunctionExpressionBodyWord);
        if (fnSequentialProbe.matched) {
          auto classification = classifyClosureSequentialReturn(closureTree, fnSequentialProbe,
                                                                closureParameterCount);
          if (classification.valid) {
            scalar.parameterSequentialClosure = true;
            scalar.closureSequentialProbe = zc::mv(fnSequentialProbe);
            scalar.sequentialReturnLocalBindingIndex = classification.localBindingIndex;
            scalar.sequentialReturnLocalNode = classification.localNode;
            scalar.sequentialReturnOtherIsParameter = classification.otherIsParameter;
            scalar.sequentialReturnOtherNode = classification.otherNode;
            scalar.sequentialReturnOtherOnLeft = classification.otherOnLeft;
          }
        }
      }
      if (scalar.parameterSequentialClosure) {
        parameterClosureValue = scalar.closureSequentialProbe.returnValue;
        parameterClosureBody = scalar.closureSequentialProbe.body;
        parameterClosureReturn = scalar.closureSequentialProbe.returnStatement;
      } else {
        const ast::NodeId declaredReturnValue(closureTree.node(closureShape.returnStatement)
                                                  .payload.words[ast::kReturnStmtValueWord]);
        if (!closureTree.contains(closureStatements) || closureStatements.size != 1 ||
            !closureTree.contains(closureShape.returnStatement) ||
            !closureTree.contains(closureShape.value) ||
            closureTree.node(closureShape.returnStatement).kind != ast::SyntaxKind::ReturnStmt ||
            declaredReturnValue != closureShape.value ||
            (closureTree.node(closureShape.value).kind != ast::SyntaxKind::IdentExpr &&
             closureTree.node(closureShape.value).kind != ast::SyntaxKind::BinaryExpr &&
             closureTree.node(closureShape.value).kind != ast::SyntaxKind::UnaryExpression)) {
          return rejectClosureCapability();
        }
        auto soleItem = statementItem(closureTree, closureTree.list(closureStatements)[0]);
        if (soleItem == zc::none || ZC_ASSERT_NONNULL(soleItem) != closureShape.returnStatement) {
          return rejectClosureCapability();
        }
        parameterClosureValue = closureShape.value;
        parameterClosureBody = closureShape.body;
        parameterClosureReturn = closureShape.returnStatement;
      }
      closureHasBlockAnchors = true;
    } else {
      const ast::NodeId lambdaBlock(
          closureTree.node(closure.node).payload.words[ast::kLambdaExpressionBodyWord]);
      const ast::NodeId lambdaBody(
          closureTree.node(closure.node).payload.words[ast::kLambdaExpressionExprBodyWord]);
      if (closureTree.contains(lambdaBlock)) {
        // Generalized sequential-local block takes priority: one or more
        // let bindings with binary identifier initializers and a binary
        // return over one binding local (literal or third parameter). A
        // non-matching layout falls through to the single-return nested
        // binary probe below.
        auto sequentialProbe =
            probeClosureSequentialBlock(closureTree, closure.node, ast::kLambdaExpressionBodyWord);
        if (sequentialProbe.matched) {
          auto classification =
              classifyClosureSequentialReturn(closureTree, sequentialProbe, closureParameterCount);
          if (classification.valid) {
            scalar.parameterSequentialClosure = true;
            scalar.closureSequentialProbe = zc::mv(sequentialProbe);
            scalar.sequentialReturnLocalBindingIndex = classification.localBindingIndex;
            scalar.sequentialReturnLocalNode = classification.localNode;
            scalar.sequentialReturnOtherIsParameter = classification.otherIsParameter;
            scalar.sequentialReturnOtherNode = classification.otherNode;
            scalar.sequentialReturnOtherOnLeft = classification.otherOnLeft;
            parameterClosureValue = scalar.closureSequentialProbe.returnValue;
            parameterClosureBody = scalar.closureSequentialProbe.body;
            parameterClosureReturn = scalar.closureSequentialProbe.returnStatement;
            closureHasBlockAnchors = true;
          } else {
            return rejectClosureCapability();
          }
        } else {
          // Block-body paren-arrow lambda. Only the one-level nested binary
          // family is admitted in this slice: probe the single-return block
          // locally, then require the XOR-nested precondition that exactly
          // one outer operand is itself a BinaryExpr. A flat binary, an
          // identifier, or a unary block lambda therefore keeps its existing
          // capability drain; the precise leaf and count validation happens
          // in the shared XOR-binary gate below.
          auto blockShape = probeClosureBlockSingleReturn(closureTree, closure.node,
                                                          ast::kLambdaExpressionBodyWord);
          if (blockShape == zc::none) { return rejectClosureCapability(); }
          const ast::NodeId nestedValue = ZC_ASSERT_NONNULL(blockShape).value;
          if (closureTree.node(nestedValue).kind != ast::SyntaxKind::BinaryExpr) {
            return rejectClosureCapability();
          }
          const ast::NodeId nestedLeft(
              closureTree.node(nestedValue).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId nestedRight(
              closureTree.node(nestedValue).payload.words[ast::kBinaryExprRhsWord]);
          const bool leftInner = closureTree.contains(nestedLeft) &&
                                 closureTree.node(nestedLeft).kind == ast::SyntaxKind::BinaryExpr;
          const bool rightInner = closureTree.contains(nestedRight) &&
                                  closureTree.node(nestedRight).kind == ast::SyntaxKind::BinaryExpr;
          if (leftInner == rightInner) { return rejectClosureCapability(); }
          const FunctionReturnShape& probed = ZC_ASSERT_NONNULL(blockShape);
          parameterClosureValue = probed.value;
          parameterClosureBody = probed.body;
          parameterClosureReturn = probed.returnStatement;
          closureHasBlockAnchors = true;
        }
      } else if (!closureTree.contains(lambdaBody) ||
                 (closureTree.node(lambdaBody).kind != ast::SyntaxKind::IdentExpr &&
                  closureTree.node(lambdaBody).kind != ast::SyntaxKind::BinaryExpr &&
                  closureTree.node(lambdaBody).kind != ast::SyntaxKind::UnaryExpression)) {
        return rejectClosureCapability();
      } else {
        parameterClosureValue = lambdaBody;
      }
    }
    if (!scalar.parameterSequentialClosure) {
      // Split the body value into one identifier leaf or the operands of an
      // arithmetic binary. Every flat arm is admitted for up to
      // kMaxScalarClosureParameters declared parameters; any parameter not
      // named by the body is simply unused. A bare identifier, a primitive
      // unary over one identifier, a two-identifier binary (distinct or
      // repeated parameters), and a parameter-plus-literal binary are all
      // admitted. A two-literal binary, more than the cap of declared
      // parameters, and any other operand shape keep the capability drain.
      // The operation legality is reconciled with the checker primitive
      // call fact at arm construction, not from the syntax kind.
      if (closureTree.node(parameterClosureValue).kind == ast::SyntaxKind::UnaryExpression) {
        // A primitive unary over one declared parameter. The operand must
        // be the one parameter identifier; the operation and its desugared
        // binary form are reconciled against the checker unary call fact at
        // shape construction below. The operand may name any declared
        // parameter position (the other parameters are unused); the
        // resolved-index leaf guard below rejects an operand that does not
        // resolve to a declared parameter.
        if (closureParameterCount < 1 || closureParameterCount > kMaxScalarClosureParameters) {
          return rejectClosureCapability();
        }
        const ast::NodeId unaryOperand(closureTree.node(parameterClosureValue)
                                           .payload.words[ast::kUnaryExpressionOperandWord]);
        if (!closureTree.contains(unaryOperand) ||
            closureTree.node(unaryOperand).kind != ast::SyntaxKind::IdentExpr) {
          return rejectClosureCapability();
        }
        scalar.parameterUnaryClosure = true;
        scalar.parameterUnaryNode = parameterClosureValue;
        scalar.parameterUnaryOperandNode = unaryOperand;
        parameterBodyLeaves.add(unaryOperand);
      } else if (closureTree.node(parameterClosureValue).kind == ast::SyntaxKind::IdentExpr) {
        if (closureParameterCount < 1 || closureParameterCount > kMaxScalarClosureParameters) {
          return rejectClosureCapability();
        }
        parameterBodyLeaves.add(parameterClosureValue);
      } else {
        const ast::NodeId binaryLeft(
            closureTree.node(parameterClosureValue).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId binaryRight(
            closureTree.node(parameterClosureValue).payload.words[ast::kBinaryExprRhsWord]);
        if (!closureTree.contains(binaryLeft) || !closureTree.contains(binaryRight)) {
          return rejectClosureCapability();
        }
        const bool leftIsIdent = closureTree.node(binaryLeft).kind == ast::SyntaxKind::IdentExpr;
        const bool rightIsIdent = closureTree.node(binaryRight).kind == ast::SyntaxKind::IdentExpr;
        const bool leftIsLiteral = closureTree.node(binaryLeft).kind == ast::SyntaxKind::IntLiteral;
        const bool rightIsLiteral =
            closureTree.node(binaryRight).kind == ast::SyntaxKind::IntLiteral;
        // One-level nested form: exactly one outer operand is itself a
        // binary whose two leaves are identifier parameters, while the
        // other outer operand is an integer literal. Either operand order
        // is admitted; the inner operands must not nest further (depth
        // exactly one).
        const bool leftIsInnerBinary =
            closureTree.node(binaryLeft).kind == ast::SyntaxKind::BinaryExpr;
        const bool rightIsInnerBinary =
            closureTree.node(binaryRight).kind == ast::SyntaxKind::BinaryExpr;
        if (leftIsInnerBinary && rightIsInnerBinary) {
          return rejectClosureCapability(parameterClosureValue);
        }
        if (leftIsInnerBinary || rightIsInnerBinary) {
          const bool innerOnLeft = leftIsInnerBinary;
          const ast::NodeId innerNode = innerOnLeft ? binaryLeft : binaryRight;
          const ast::NodeId outerOtherNode = innerOnLeft ? binaryRight : binaryLeft;
          const ast::NodeId innerLeft(
              closureTree.node(innerNode).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId innerRight(
              closureTree.node(innerNode).payload.words[ast::kBinaryExprRhsWord]);
          const bool innerLeavesAreParams =
              closureTree.contains(innerLeft) && closureTree.contains(innerRight) &&
              closureTree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr &&
              closureTree.node(innerRight).kind == ast::SyntaxKind::IdentExpr;
          const bool outerOtherIsLiteral =
              closureTree.node(outerOtherNode).kind == ast::SyntaxKind::IntLiteral;
          const bool outerOtherIsParameter =
              closureTree.node(outerOtherNode).kind == ast::SyntaxKind::IdentExpr;
          if (innerLeavesAreParams && outerOtherIsLiteral && closureParameterCount == 2) {
            // Two-parameter nested arm: the inner binary combines the two
            // declared parameters and the outer operand is an integer
            // literal.
            scalar.parameterNestedClosure = true;
            scalar.parameterNestedInnerOnLeft = innerOnLeft;
            scalar.parameterNestedOuterNode = parameterClosureValue;
            scalar.parameterNestedInnerNode = innerNode;
            parameterBodyLeaves.add(innerLeft);
            parameterBodyLeaves.add(innerRight);
          } else if (innerLeavesAreParams && outerOtherIsParameter && closureParameterCount == 3) {
            // RFC 0059 three-parameter nested arm: the inner binary
            // combines two declared parameters and the outer operand names
            // a third declared parameter (which may repeat an inner one).
            scalar.parameterNestedParameterOuter = true;
            scalar.parameterNestedInnerOnLeft = innerOnLeft;
            scalar.parameterNestedOuterNode = parameterClosureValue;
            scalar.parameterNestedInnerNode = innerNode;
            parameterBodyLeaves.add(innerLeft);
            parameterBodyLeaves.add(innerRight);
            parameterBodyLeaves.add(outerOtherNode);
          } else {
            return rejectClosureCapability();
          }
        } else if (leftIsIdent && rightIsIdent) {
          // A two-identifier binary is admitted for any parameter closure
          // up to the scalar cap: the sole parameter may repeat (n + n) or
          // the two leaves name two distinct or repeated declared
          // parameters, with any further declared parameters unused. The
          // count ceiling is the enclosing parameter-closure bound.
          if (closureParameterCount < 1 || closureParameterCount > kMaxScalarClosureParameters) {
            return rejectClosureCapability();
          }
          parameterBodyLeaves.add(binaryLeft);
          parameterBodyLeaves.add(binaryRight);
        } else if (closureParameterCount >= 1 &&
                   closureParameterCount <= kMaxScalarClosureParameters &&
                   ((leftIsIdent && rightIsLiteral) || (leftIsLiteral && rightIsIdent))) {
          // A parameter-plus-literal binary is admitted for any parameter
          // closure up to the scalar cap; the identifier may name any
          // declared parameter position (the remaining declared parameters
          // are unused). The index resolution below reconciles the sole
          // leaf to its declared parameter and the constant operand to a
          // checked literal fact.
          scalar.parameterLiteralArithmetic = true;
          scalar.parameterLiteralNode = leftIsLiteral ? binaryLeft : binaryRight;
          scalar.parameterLiteralLeafNode = leftIsIdent ? binaryLeft : binaryRight;
          parameterBodyLeaves.add(scalar.parameterLiteralLeafNode);
        } else {
          return rejectClosureCapability();
        }
      }
      const ast::NodeId closureParameterListId(
          closureTree.node(closure.node).payload.words[parameterListWord]);
      if (!closureTree.contains(closureParameterListId) ||
          closureTree.node(closureParameterListId).kind != ast::SyntaxKind::FunctionParameterList) {
        return rejectClosureCapability();
      }
      const ast::NodeList closureParameterNodes{
          closureTree.node(closureParameterListId)
              .payload.words[ast::kFunctionParameterListParamsFirstWord],
          closureTree.node(closureParameterListId)
              .payload.words[ast::kFunctionParameterListParamsSizeWord]};
      if (closureParameterNodes.size != closureParameterCount) { return rejectClosureCapability(); }
      // Resolve each body leaf to a distinct declared parameter index.
      zc::Vector<size_t> resolvedParameterIndices;
      for (const ast::NodeId leaf : parameterBodyLeaves) {
        zc::Maybe<size_t> resolvedIndex;
        ZC_IF_SOME(parameterBinding, resolvedOwnerLocal(bound.bindings(), leaf)) {
          for (size_t parameterIndex = 0; parameterIndex < closureParameterCount;
               ++parameterIndex) {
            const ast::NodeId parameterNode =
                closureTree.list(closureParameterNodes)[parameterIndex];
            for (const auto& local : bound.definitions().ownerLocalBindings()) {
              if (local.binding != parameterBinding) { continue; }
              if (local.node == parameterNode &&
                  local.site.value().is<binder::DeclarationDefinitionSite>()) {
                resolvedIndex = parameterIndex;
              }
              break;
            }
            if (resolvedIndex != zc::none) { break; }
          }
        }
        if (resolvedIndex == zc::none) { return rejectClosureCapability(); }
        size_t leafIndex = 0;
        ZC_IF_SOME(value, resolvedIndex) { leafIndex = value; }
        // The flat two-parameter arithmetic binary admits a repeated
        // operand: both leaves may resolve to the same declared parameter,
        // in which case MIR reads that one parameter local twice. The
        // nested-closure branch below still requires two distinct leaves
        // and rejects a repeat on its own.
        resolvedParameterIndices.add(leafIndex);
      }
      if (resolvedParameterIndices.size() != parameterBodyLeaves.size()) {
        return rejectClosureCapability();
      }
      if (scalar.parameterNestedClosure) {
        // The two leaves are the inner binary's distinct declared
        // parameters; the nested shape branch below builds the inner and
        // outer condition arms, so the flat parameter-arithmetic flags stay
        // clear.
        if (resolvedParameterIndices.size() != 2 ||
            resolvedParameterIndices[0] == resolvedParameterIndices[1]) {
          return rejectClosureCapability();
        }
        scalar.parameterNestedLeftIndex = resolvedParameterIndices[0];
        scalar.parameterNestedRightIndex = resolvedParameterIndices[1];
      } else if (scalar.parameterNestedParameterOuter) {
        // Three leaves in source order: the inner binary's two parameter
        // leaves followed by the outer parameter leaf. Repeats are legal
        // (MIR and LIR read the same parameter local more than once), so no
        // distinctness check is applied.
        if (resolvedParameterIndices.size() != 3) { return rejectClosureCapability(); }
        scalar.parameterNestedLeftIndex = resolvedParameterIndices[0];
        scalar.parameterNestedRightIndex = resolvedParameterIndices[1];
        scalar.parameterNestedOuterIndex = resolvedParameterIndices[2];
      } else if (scalar.parameterLiteralArithmetic) {
        // The sole identifier leaf resolves to one declared parameter at
        // any ordinary position; the arm below indexes the published
        // parameter by this resolved index, and the constant operand is
        // reconciled to a checked literal fact at arm construction.
        if (parameterBodyLeaves.size() != 1) { return rejectClosureCapability(); }
        scalar.parameterLiteralParameterIndex = resolvedParameterIndices[0];
      } else if (scalar.parameterUnaryClosure) {
        // The sole unary operand resolves to one declared parameter at any
        // ordinary position; the arm below indexes the published parameter
        // by this resolved index.
        if (parameterBodyLeaves.size() != 1) { return rejectClosureCapability(); }
        scalar.returnedClosureParameter = resolvedParameterIndices[0];
      } else if (parameterBodyLeaves.size() == 1) {
        scalar.returnedClosureParameter = resolvedParameterIndices[0];
      } else {
        scalar.parameterArithmetic = true;
        scalar.parameterArithmeticLeftIndex = resolvedParameterIndices[0];
        scalar.parameterArithmeticRightIndex = resolvedParameterIndices[1];
      }
    }
    auto valueSpan = compactRange(closureTree.node(parameterClosureValue).range);
    if (valueSpan == zc::none) { return rejectClosureCapability(); }
    scalar.closureValue = parameterClosureValue;
    scalar.closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
    if (closureHasBlockAnchors) {
      auto bodySpan = compactRange(closureTree.node(parameterClosureBody).range);
      auto returnSpan = compactRange(closureTree.node(parameterClosureReturn).range);
      if (bodySpan == zc::none || returnSpan == zc::none) { return rejectClosureCapability(); }
      hirBodyAnchor = parameterClosureBody;
      hirReturnAnchor = parameterClosureReturn;
      closureBodySpan = ZC_ASSERT_NONNULL(bodySpan);
      closureReturnSpan = ZC_ASSERT_NONNULL(returnSpan);
    }
  } else if (closureIsFunctionExpression) {
    // Non-capturing zero-parameter block-body function expression: the
    // sole statement returns a scalar literal.
    auto closureBodyShape = functionReturnShape(closureTree, closureTree.node(closure.node));
    if (closureBodyShape == zc::none) { return rejectClosureCapability(); }
    const FunctionReturnShape& closureShape = ZC_ASSERT_NONNULL(closureBodyShape);
    const auto& closureBlock = closureTree.node(closureShape.body);
    const ast::NodeList closureStatements{closureBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
                                          closureBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
    const ast::NodeId declaredReturnValue(
        closureTree.node(closureShape.returnStatement).payload.words[ast::kReturnStmtValueWord]);
    if (!closureTree.contains(closureStatements) || closureStatements.size != 1 ||
        !closureTree.contains(closureShape.returnStatement) ||
        !closureTree.contains(closureShape.value) ||
        closureTree.node(closureShape.returnStatement).kind != ast::SyntaxKind::ReturnStmt ||
        declaredReturnValue != closureShape.value ||
        !isScalarLiteral(closureTree.node(closureShape.value).kind)) {
      return rejectClosureCapability();
    }
    auto soleItem = statementItem(closureTree, closureTree.list(closureStatements)[0]);
    if (soleItem == zc::none || ZC_ASSERT_NONNULL(soleItem) != closureShape.returnStatement) {
      return rejectClosureCapability();
    }
    auto bodySpan = compactRange(closureTree.node(closureShape.body).range);
    auto returnSpan = compactRange(closureTree.node(closureShape.returnStatement).range);
    auto valueSpan = compactRange(closureTree.node(closureShape.value).range);
    if (bodySpan == zc::none || returnSpan == zc::none || valueSpan == zc::none) {
      return rejectClosureCapability();
    }
    hirBodyAnchor = closureShape.body;
    hirReturnAnchor = closureShape.returnStatement;
    scalar.closureValue = closureShape.value;
    closureBodySpan = ZC_ASSERT_NONNULL(bodySpan);
    closureReturnSpan = ZC_ASSERT_NONNULL(returnSpan);
    scalar.closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
  } else {
    // A LambdaExpression carries two mutually exclusive body words:
    // BodyWord for a block body and ExprBodyWord for an expression body.
    // The admitted expression-body form has no block and its value is the
    // ExprBodyWord expression.
    const ast::NodeId lambdaBlock(
        closureTree.node(closure.node).payload.words[ast::kLambdaExpressionBodyWord]);
    const ast::NodeId lambdaBody(
        closureTree.node(closure.node).payload.words[ast::kLambdaExpressionExprBodyWord]);
    if (closureTree.contains(lambdaBlock) || !closureTree.contains(lambdaBody) ||
        !isScalarLiteral(closureTree.node(lambdaBody).kind)) {
      return rejectClosureCapability();
    }
    auto valueSpan = compactRange(closureTree.node(lambdaBody).range);
    if (valueSpan == zc::none) { return rejectClosureCapability(); }
    hirBodyAnchor = ast::NodeId();
    hirReturnAnchor = ast::NodeId();
    scalar.closureValue = lambdaBody;
    scalar.closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
  }
  zc::Vector<HirParameter> closureParameters;
  auto closureBodyShapeVariant =
      scalar.materialize(*this, closure, closureCallable, closureParameters);
  if (closureBodyShapeVariant == zc::none) { return rejectClosureCapability(); }
  zc::Array<uint8_t> closureOrderingKey = closure.key.encode();
  pendingFunctions.add(PendingFunctionDeclaration{
      closure.definition, closure.node, closureCallable.success, zc::mv(closureParameters),
      zc::none, HirVisibility::module(module), HirLinkage::Internal, compactSpan(closure.source),
      closureBodySpan, closureReturnSpan, scalar.closureValueSpan, zc::mv(closureOrderingKey),
      hirBodyAnchor, hirReturnAnchor, scalar.closureValue, zc::none,
      zc::mv(ZC_ASSERT_NONNULL(closureBodyShapeVariant))});
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
