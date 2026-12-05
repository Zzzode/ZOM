// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/hir/build/hir-build-context.h"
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
struct ClosureSequentialBindingAnchor {
  ast::NodeId declarator;
  ast::NodeId pattern;
  ast::NodeId initializer;
  ast::NodeId bindLeft;
  ast::NodeId bindRight;
};

/// Structural nodes of a sequential-local block: one or more leading let
/// bindings, each with a binary identifier initializer, followed by a binary
/// return. Closure-local only, so the shared functionReturnShape classifier
/// stays unchanged; both the block-body function expression and the block-body
/// lambda reach it through their own body word. Every field stays defaulted
/// when the layout does not match, and the `matched` flag tells the caller to
/// ignore the result.
struct ClosureSequentialProbe {
  bool matched = false;
  ast::NodeId body;
  ast::NodeId returnStatement;
  ast::NodeId returnValue;
  zc::Vector<ClosureSequentialBindingAnchor> bindings;
};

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
  const auto& closureTree = bound.tree();
  for (const auto& closure : bound.definitions().closureDefinitions()) {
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
    const bool closureIsFunctionExpression =
        closureSyntaxKind == ast::SyntaxKind::FunctionExpression;
    const bool closureIsExpressionLambda = closureSyntaxKind == ast::SyntaxKind::LambdaExpression;
    if (!closureIsFunctionExpression && !closureIsExpressionLambda) {
      return rejectClosureCapability();
    }
    const auto closureSignature = lookupSignature(closure.definition);
    if (closureSignature == zc::none) {
      // No signature means the checker never admitted the closure; the body
      // stage owns the drain. No HIR function is produced.
      continue;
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
    if (closureParameterCount > kMaxScalarClosureParameters ||
        closureCallable.receiver != zc::none || closureCallable.raises != zc::none ||
        closureCallable.abi != zc::none) {
      return rejectClosureCapability();
    }
    // RFC 0058 B1/B2: a block-body function expression with one or two
    // verified Copy scalar captures lowers to a function with one synthetic
    // by-value environment parameter per capture. One capture returns its
    // environment parameter directly; two captures return one integer
    // arithmetic binary over the two parameters. The mixed slice-2 form
    // combines one declared by-value i32 parameter with one capture: the
    // body is one arithmetic binary over the declared parameter and the
    // environment parameter. The capture facts are the only gate; the
    // experimental flag never reaches HIR.
    auto orderedCaptureFacts = sortedClosureCaptureFacts(facts.captures(), closure.closureKey);
    const bool isCapturingClosure = orderedCaptureFacts.size() != 0;
    if (orderedCaptureFacts.size() > 2) { return rejectClosureCapability(); }
    for (const auto* captureFact : orderedCaptureFacts) {
      // Copy captures are legal on both spellings; the block-body
      // function-expression and, for the bounded expression-body slice, the
      // paren-arrow lambda. Source-shape reconciliation below constrains the
      // actual body form per spelling.
      if (captureFact->mode != checker::checked::CaptureMode::Copy ||
          captureFact->origin != checker::checked::CaptureOrigin::Inferred ||
          captureFact->capturedType != closureCallable.success ||
          (!closureIsFunctionExpression && !closureIsExpressionLambda)) {
        return rejectClosureCapability();
      }
    }
    // The only admitted parameter-plus-capture combination is exactly one
    // declared scalar parameter plus one capture; any other mix keeps the
    // capability drain.
    const bool mixedParameterCapture = parameterClosure && isCapturingClosure &&
                                       closureParameterCount == 1 &&
                                       orderedCaptureFacts.size() == 1;
    if (parameterClosure && isCapturingClosure && !mixedParameterCapture) {
      return rejectClosureCapability();
    }
    // For a capturing closure, the body leaves in source return order, each
    // tagged with its canonical capture slot. One capture has one ident leaf;
    // two captures have the binary's two ident leaves; the mixed form has the
    // binary's two ident leaves split across one capture slot and the
    // declared parameter.
    struct CapturingLeaf {
      ast::NodeId node;
      size_t factSlot;
      bool declaredParameter = false;
    };
    zc::Vector<CapturingLeaf> capturingLeaves;
    // RFC 0057 slice 2 capture-plus-literal form: a zero-parameter,
    // one-capture closure whose arithmetic binary combines the captured slot
    // with one integer literal operand. When set, captureLiteralNode names
    // the literal operand and the single capturing leaf names the identifier
    // operand; the closure still carries one environment parameter.
    bool captureLiteralArithmetic = false;
    ast::NodeId captureLiteralNode;
    // RFC 0057 slice 2 two-parameter arithmetic closure: a non-capturing
    // closure whose sole body value is one integer arithmetic binary over
    // two distinct declared parameters. When set, the two indices name the
    // parameters in source operand order and the closure body lowers to a
    // parameter-binary ComparisonReturn instead of a bare parameter return.
    bool parameterArithmetic = false;
    size_t parameterArithmeticLeftIndex = 0;
    size_t parameterArithmeticRightIndex = 0;
    // RFC 0057 slice 2 parameter-plus-literal form: a non-capturing closure
    // whose sole body value is one integer arithmetic binary combining one
    // identifier operand with one integer literal operand. The closure may
    // declare up to kMaxScalarClosureParameters; the identifier names any one
    // declared parameter and every other parameter is unused. When set,
    // parameterLiteralLeafNode names the identifier operand (resolved to its
    // declared-parameter index) and parameterLiteralNode names the constant
    // operand; the closure body lowers to a parameter-binary
    // ComparisonReturn with one published-parameter arm and one constant arm.
    bool parameterLiteralArithmetic = false;
    ast::NodeId parameterLiteralNode;
    ast::NodeId parameterLiteralLeafNode;
    size_t parameterLiteralParameterIndex = 0;
    // RFC 0057 slice 2 parameter unary form: a non-capturing closure whose
    // sole body value is one primitive unary operation over one declared
    // parameter (e.g. `(n) -> i32 => -n`, or a wider closure whose operand
    // names one parameter and leaves the rest unused). The builder desugars
    // the unary to a flat parameter-plus-synthetic-constant binary, so the
    // resulting shape is one parameter-reference arm and one constant arm.
    bool parameterUnaryClosure = false;
    ast::NodeId parameterUnaryNode;
    ast::NodeId parameterUnaryOperandNode;
    // RFC 0057 slice 2 one-level nested form: the left body-binary operand is
    // itself a primitive binary over the two declared parameters, while the
    // right outer operand is an integer literal. The inner binary
    // materializes to a nested conditional arm (a body temporary); only
    // integer arithmetic at depth exactly one with the nested binary on the
    // left is admitted.
    bool parameterNestedClosure = false;
    ast::NodeId parameterNestedOuterNode;
    ast::NodeId parameterNestedInnerNode;
    // True when the one-level nested binary is the outer binary's left
    // operand (the right operand is the integer literal); false for the
    // mirrored literal-left, nested-right form.
    bool parameterNestedInnerOnLeft = false;
    size_t parameterNestedLeftIndex = 0;
    size_t parameterNestedRightIndex = 0;
    // RFC 0059 nested parameter-outer form: a three-parameter closure whose
    // one-level inner binary combines two declared parameters and whose
    // outer operand is a third declared parameter identifier (not a
    // literal). The outer parameter may repeat an inner one.
    bool parameterNestedParameterOuter = false;
    size_t parameterNestedOuterIndex = 0;
    // Generalized sequential-local block form: one or more leading let
    // bindings whose initializers are primitive binaries over declared
    // parameters and earlier locals, followed by a trailing return binary
    // over one binding local and either an integer literal or a declared
    // parameter. Both block spellings emit the shared SequentialLocalReturn
    // shape; the probe holds every binding anchor and the construction block
    // classifies each operand against the parameters and earlier locals.
    bool parameterSequentialClosure = false;
    ClosureSequentialProbe closureSequentialProbe;
    // Return-level classification, derived at detection and consumed by the
    // construction block.
    size_t sequentialReturnLocalBindingIndex = 0;
    ast::NodeId sequentialReturnLocalNode;
    bool sequentialReturnOtherIsParameter = false;
    ast::NodeId sequentialReturnOtherNode;
    bool sequentialReturnOtherOnLeft = false;
    // Source anchors and spans. The lambda spelling has no source block or
    // return: hirBodyAnchor/hirReturnAnchor stay sentinel and their spans
    // reuse the closure source span, while the value anchors the body
    // expression. The function-expression spelling anchors the real block
    // and return derived by functionReturnShape.
    ast::NodeId hirBodyAnchor;
    ast::NodeId hirReturnAnchor;
    ast::NodeId closureValue;
    size_t returnedClosureParameter = 0;
    ir::CompactSpan closureBodySpan = compactSpan(closure.source);
    ir::CompactSpan closureReturnSpan = compactSpan(closure.source);
    ir::CompactSpan closureValueSpan = compactSpan(closure.source);
    if (isCapturingClosure && !closureIsFunctionExpression) {
      // Capturing expression-body paren-arrow lambda with no source block or
      // return. It admits: one capture yielded directly (one capture,
      // identifier body), two captures combined arithmetically (two
      // captures, binary body), or the mixed form (one declared parameter
      // plus one capture combined arithmetically, binary body). The
      // capture-plus-literal expression body stays on a later slice.
      // Body/return anchors stay sentinel and their spans reuse the closure
      // source span.
      if (orderedCaptureFacts.size() != 1 && orderedCaptureFacts.size() != 2) {
        return rejectClosureCapability();
      }
      if (mixedParameterCapture && orderedCaptureFacts.size() != 1) {
        return rejectClosureCapability();
      }
      const ast::NodeId lambdaBlock(
          closureTree.node(closure.node).payload.words[ast::kLambdaExpressionBodyWord]);
      const ast::NodeId lambdaBody(
          closureTree.node(closure.node).payload.words[ast::kLambdaExpressionExprBodyWord]);
      if (closureTree.contains(lambdaBlock) || !closureTree.contains(lambdaBody)) {
        return rejectClosureCapability();
      }
      auto lambdaValueSpan = compactRange(closureTree.node(lambdaBody).range);
      if (lambdaValueSpan == zc::none) { return rejectClosureCapability(); }
      // Recognize the one declared parameter of a mixed lambda structurally
      // through its own lambda FunctionParameterDecl on the owner-local rail.
      auto lambdaNamesDeclaredParameter = [&](ast::NodeId leaf) -> bool {
        if (!mixedParameterCapture) { return false; }
        auto parameterBinding = resolvedOwnerLocal(bound.bindings(), leaf);
        if (parameterBinding == zc::none) { return false; }
        const ast::NodeId lambdaParameterListId(
            closureTree.node(closure.node).payload.words[ast::kLambdaExpressionParamsIdWord]);
        if (!closureTree.contains(lambdaParameterListId)) { return false; }
        const ast::NodeList lambdaParameterNodes{
            closureTree.node(lambdaParameterListId)
                .payload.words[ast::kFunctionParameterListParamsFirstWord],
            closureTree.node(lambdaParameterListId)
                .payload.words[ast::kFunctionParameterListParamsSizeWord]};
        if (!closureTree.contains(lambdaParameterNodes) || lambdaParameterNodes.size != 1) {
          return false;
        }
        const ast::NodeId lambdaParameterDecl = closureTree.list(lambdaParameterNodes)[0];
        for (const auto& local : bound.definitions().ownerLocalBindings()) {
          if (local.binding != ZC_ASSERT_NONNULL(parameterBinding) ||
              !local.site.value().is<binder::DeclarationDefinitionSite>()) {
            continue;
          }
          return local.site.value().get<binder::DeclarationDefinitionSite>().node ==
                 lambdaParameterDecl;
        }
        return false;
      };
      if (!mixedParameterCapture && orderedCaptureFacts.size() == 1) {
        if (closureTree.node(lambdaBody).kind == ast::SyntaxKind::IdentExpr) {
          if (orderedCaptureFacts[0]->place.node != lambdaBody) {
            return rejectClosureCapability();
          }
          capturingLeaves.add(CapturingLeaf{lambdaBody, 0, /*declaredParameter=*/false});
        } else if (closureTree.node(lambdaBody).kind == ast::SyntaxKind::BinaryExpr) {
          // Capture-plus-literal arithmetic expression body: one identifier
          // operand is the capture place and the other is an integer literal
          // folded to a constant arm inside the closure body.
          const ast::NodeId lambdaLeft(
              closureTree.node(lambdaBody).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId lambdaRight(
              closureTree.node(lambdaBody).payload.words[ast::kBinaryExprRhsWord]);
          const bool leftIdent = closureTree.contains(lambdaLeft) &&
                                 closureTree.node(lambdaLeft).kind == ast::SyntaxKind::IdentExpr;
          const bool rightIdent = closureTree.contains(lambdaRight) &&
                                  closureTree.node(lambdaRight).kind == ast::SyntaxKind::IdentExpr;
          const bool leftLiteral = closureTree.contains(lambdaLeft) &&
                                   closureTree.node(lambdaLeft).kind == ast::SyntaxKind::IntLiteral;
          const bool rightLiteral =
              closureTree.contains(lambdaRight) &&
              closureTree.node(lambdaRight).kind == ast::SyntaxKind::IntLiteral;
          ast::NodeId lambdaIdentLeaf{};
          ast::NodeId lambdaLiteralNode{};
          if (leftIdent && rightLiteral) {
            lambdaIdentLeaf = lambdaLeft;
            lambdaLiteralNode = lambdaRight;
          } else if (leftLiteral && rightIdent) {
            lambdaLiteralNode = lambdaLeft;
            lambdaIdentLeaf = lambdaRight;
          } else {
            return rejectClosureCapability();
          }
          if (orderedCaptureFacts[0]->place.node != lambdaIdentLeaf) {
            return rejectClosureCapability();
          }
          captureLiteralArithmetic = true;
          captureLiteralNode = lambdaLiteralNode;
          capturingLeaves.add(CapturingLeaf{lambdaIdentLeaf, 0, /*declaredParameter=*/false});
        } else {
          return rejectClosureCapability();
        }
      } else {
        // Binary body: two captures (two canonical capture places in order)
        // or the mixed form (one declared parameter plus one capture).
        const ast::NodeId lambdaLeft(
            closureTree.node(lambdaBody).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId lambdaRight(
            closureTree.node(lambdaBody).payload.words[ast::kBinaryExprRhsWord]);
        if (closureTree.node(lambdaBody).kind != ast::SyntaxKind::BinaryExpr ||
            !closureTree.contains(lambdaLeft) ||
            closureTree.node(lambdaLeft).kind != ast::SyntaxKind::IdentExpr ||
            !closureTree.contains(lambdaRight) ||
            closureTree.node(lambdaRight).kind != ast::SyntaxKind::IdentExpr) {
          return rejectClosureCapability();
        }
        size_t lambdaDeclaredLeaves = 0;
        for (const ast::NodeId leaf : {lambdaLeft, lambdaRight}) {
          if (lambdaNamesDeclaredParameter(leaf)) {
            ++lambdaDeclaredLeaves;
            capturingLeaves.add(CapturingLeaf{leaf, 0, /*declaredParameter=*/true});
            continue;
          }
          zc::Maybe<size_t> leafSlot;
          for (size_t factSlot = 0; factSlot < orderedCaptureFacts.size(); ++factSlot) {
            if (orderedCaptureFacts[factSlot]->place.node == leaf) { leafSlot = factSlot; }
          }
          if (leafSlot == zc::none) { return rejectClosureCapability(); }
          size_t slot = 0;
          ZC_IF_SOME(value, leafSlot) { slot = value; }
          for (const auto& existing : capturingLeaves) {
            if (!existing.declaredParameter && existing.factSlot == slot) {
              return rejectClosureCapability();
            }
          }
          capturingLeaves.add(CapturingLeaf{leaf, slot, /*declaredParameter=*/false});
        }
        if (mixedParameterCapture) {
          if (lambdaDeclaredLeaves != 1 || capturingLeaves.size() != 2) {
            return rejectClosureCapability();
          }
        } else if (lambdaDeclaredLeaves != 0 || capturingLeaves.size() != 2 ||
                   orderedCaptureFacts[0]->place.node != lambdaLeft ||
                   orderedCaptureFacts[1]->place.node != lambdaRight) {
          return rejectClosureCapability();
        }
      }
      closureValue = lambdaBody;
      closureValueSpan = ZC_ASSERT_NONNULL(lambdaValueSpan);
    } else if (isCapturingClosure) {
      // Capturing form: a block-body `fn` whose sole statement returns either
      // the captured owner-local identifier (one capture) or one integer
      // arithmetic binary whose two leaves are the captured identifiers (two
      // captures). Each leaf is the corresponding fact's place node.
      auto closureBodyShape = functionReturnShape(closureTree, closureTree.node(closure.node));
      if (closureBodyShape == zc::none) { return rejectClosureCapability(); }
      const FunctionReturnShape& closureShape = ZC_ASSERT_NONNULL(closureBodyShape);
      const auto& closureBlock = closureTree.node(closureShape.body);
      const ast::NodeList closureStatements{
          closureBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
          closureBlock.payload.words[ast::kBlockStmtStmtsSizeWord]};
      const ast::NodeId declaredReturnValue(
          closureTree.node(closureShape.returnStatement).payload.words[ast::kReturnStmtValueWord]);
      if (!closureTree.contains(closureStatements) || closureStatements.size != 1 ||
          !closureTree.contains(closureShape.returnStatement) ||
          !closureTree.contains(closureShape.value) ||
          closureTree.node(closureShape.returnStatement).kind != ast::SyntaxKind::ReturnStmt ||
          declaredReturnValue != closureShape.value) {
        return rejectClosureCapability();
      }
      auto soleItem = statementItem(closureTree, closureTree.list(closureStatements)[0]);
      if (soleItem == zc::none || ZC_ASSERT_NONNULL(soleItem) != closureShape.returnStatement) {
        return rejectClosureCapability();
      }
      // Reconcile the body leaves with the canonical capture facts: every
      // leaf names one fact's place node, and every fact is named once. In
      // the mixed form one leaf instead names the declared parameter.
      auto namesDeclaredClosureParameter = [&](ast::NodeId leaf) -> bool {
        if (!mixedParameterCapture) { return false; }
        auto parameterBinding = resolvedOwnerLocal(bound.bindings(), leaf);
        if (parameterBinding == zc::none) { return false; }
        const ast::NodeId closureParameterListId(
            closureTree.node(closure.node).payload.words[ast::kFunctionExpressionParamsIdWord]);
        if (!closureTree.contains(closureParameterListId)) { return false; }
        const ast::NodeList closureParameterNodes{
            closureTree.node(closureParameterListId)
                .payload.words[ast::kFunctionParameterListParamsFirstWord],
            closureTree.node(closureParameterListId)
                .payload.words[ast::kFunctionParameterListParamsSizeWord]};
        if (!closureTree.contains(closureParameterNodes) || closureParameterNodes.size != 1) {
          return false;
        }
        const ast::NodeId parameterDeclNode = closureTree.list(closureParameterNodes)[0];
        for (const auto& local : bound.definitions().ownerLocalBindings()) {
          if (local.binding != ZC_ASSERT_NONNULL(parameterBinding) ||
              !local.site.value().is<binder::DeclarationDefinitionSite>()) {
            continue;
          }
          return local.site.value().get<binder::DeclarationDefinitionSite>().node ==
                 parameterDeclNode;
        }
        return false;
      };
      zc::Vector<ast::NodeId> leafNodes;
      const bool expectsBinary = orderedCaptureFacts.size() == 2 || mixedParameterCapture;
      if (orderedCaptureFacts.size() == 1 && !mixedParameterCapture &&
          closureTree.node(closureShape.value).kind == ast::SyntaxKind::IdentExpr) {
        leafNodes.add(closureShape.value);
      } else if ((expectsBinary || (orderedCaptureFacts.size() == 1 && !parameterClosure)) &&
                 closureTree.node(closureShape.value).kind == ast::SyntaxKind::BinaryExpr) {
        const ast::NodeId left(
            closureTree.node(closureShape.value).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId right(
            closureTree.node(closureShape.value).payload.words[ast::kBinaryExprRhsWord]);
        if (!closureTree.contains(left) || !closureTree.contains(right)) {
          return rejectClosureCapability();
        }
        const bool leftIdent = closureTree.node(left).kind == ast::SyntaxKind::IdentExpr;
        const bool rightIdent = closureTree.node(right).kind == ast::SyntaxKind::IdentExpr;
        const bool leftIntLiteral = closureTree.node(left).kind == ast::SyntaxKind::IntLiteral;
        const bool rightIntLiteral = closureTree.node(right).kind == ast::SyntaxKind::IntLiteral;
        if (leftIdent && rightIdent) {
          leafNodes.add(left);
          leafNodes.add(right);
        } else if (((leftIdent && rightIntLiteral) || (leftIntLiteral && rightIdent)) &&
                   orderedCaptureFacts.size() == 1 && !parameterClosure && !mixedParameterCapture) {
          // Capture-plus-literal arithmetic: one identifier capture operand
          // and one integer literal operand. The literal operand is recorded
          // separately and reconciled with a checked literal fact at arm
          // construction.
          captureLiteralArithmetic = true;
          if (leftIdent && rightIntLiteral) {
            leafNodes.add(left);
            captureLiteralNode = right;
          } else {
            captureLiteralNode = left;
            leafNodes.add(right);
          }
        } else {
          return rejectClosureCapability();
        }
      } else {
        return rejectClosureCapability();
      }
      size_t matchedParameterLeaves = 0;
      for (const auto leaf : leafNodes) {
        zc::Maybe<size_t> leafSlot;
        for (size_t factSlot = 0; factSlot < orderedCaptureFacts.size(); ++factSlot) {
          if (orderedCaptureFacts[factSlot]->place.node == leaf) {
            if (leafSlot != zc::none) { return rejectClosureCapability(); }
            leafSlot = factSlot;
          }
        }
        if (leafSlot == zc::none) {
          // The mixed form admits exactly one leaf naming the declared
          // parameter in place of the second capture fact.
          if (!namesDeclaredClosureParameter(leaf)) { return rejectClosureCapability(); }
          ++matchedParameterLeaves;
          capturingLeaves.add(CapturingLeaf{leaf, 0, /*declaredParameter=*/true});
          continue;
        }
        size_t slot = 0;
        ZC_IF_SOME(value, leafSlot) { slot = value; }
        for (const auto& existing : capturingLeaves) {
          if (!existing.declaredParameter && existing.factSlot == slot) {
            return rejectClosureCapability();
          }
        }
        capturingLeaves.add(CapturingLeaf{leaf, slot});
      }
      if (matchedParameterLeaves != (mixedParameterCapture ? 1u : 0u) ||
          capturingLeaves.size() != leafNodes.size()) {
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
      closureValue = closureShape.value;
      closureBodySpan = ZC_ASSERT_NONNULL(bodySpan);
      closureReturnSpan = ZC_ASSERT_NONNULL(returnSpan);
      closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
    } else if (parameterClosure) {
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
              parameterSequentialClosure = true;
              closureSequentialProbe = zc::mv(fnSequentialProbe);
              sequentialReturnLocalBindingIndex = classification.localBindingIndex;
              sequentialReturnLocalNode = classification.localNode;
              sequentialReturnOtherIsParameter = classification.otherIsParameter;
              sequentialReturnOtherNode = classification.otherNode;
              sequentialReturnOtherOnLeft = classification.otherOnLeft;
            }
          }
        }
        if (parameterSequentialClosure) {
          parameterClosureValue = closureSequentialProbe.returnValue;
          parameterClosureBody = closureSequentialProbe.body;
          parameterClosureReturn = closureSequentialProbe.returnStatement;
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
          auto sequentialProbe = probeClosureSequentialBlock(closureTree, closure.node,
                                                             ast::kLambdaExpressionBodyWord);
          if (sequentialProbe.matched) {
            auto classification = classifyClosureSequentialReturn(closureTree, sequentialProbe,
                                                                  closureParameterCount);
            if (classification.valid) {
              parameterSequentialClosure = true;
              closureSequentialProbe = zc::mv(sequentialProbe);
              sequentialReturnLocalBindingIndex = classification.localBindingIndex;
              sequentialReturnLocalNode = classification.localNode;
              sequentialReturnOtherIsParameter = classification.otherIsParameter;
              sequentialReturnOtherNode = classification.otherNode;
              sequentialReturnOtherOnLeft = classification.otherOnLeft;
              parameterClosureValue = closureSequentialProbe.returnValue;
              parameterClosureBody = closureSequentialProbe.body;
              parameterClosureReturn = closureSequentialProbe.returnStatement;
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
            const bool rightInner =
                closureTree.contains(nestedRight) &&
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
      if (!parameterSequentialClosure) {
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
          parameterUnaryClosure = true;
          parameterUnaryNode = parameterClosureValue;
          parameterUnaryOperandNode = unaryOperand;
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
          const bool rightIsIdent =
              closureTree.node(binaryRight).kind == ast::SyntaxKind::IdentExpr;
          const bool leftIsLiteral =
              closureTree.node(binaryLeft).kind == ast::SyntaxKind::IntLiteral;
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
              parameterNestedClosure = true;
              parameterNestedInnerOnLeft = innerOnLeft;
              parameterNestedOuterNode = parameterClosureValue;
              parameterNestedInnerNode = innerNode;
              parameterBodyLeaves.add(innerLeft);
              parameterBodyLeaves.add(innerRight);
            } else if (innerLeavesAreParams && outerOtherIsParameter &&
                       closureParameterCount == 3) {
              // RFC 0059 three-parameter nested arm: the inner binary
              // combines two declared parameters and the outer operand names
              // a third declared parameter (which may repeat an inner one).
              parameterNestedParameterOuter = true;
              parameterNestedInnerOnLeft = innerOnLeft;
              parameterNestedOuterNode = parameterClosureValue;
              parameterNestedInnerNode = innerNode;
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
            parameterLiteralArithmetic = true;
            parameterLiteralNode = leftIsLiteral ? binaryLeft : binaryRight;
            parameterLiteralLeafNode = leftIsIdent ? binaryLeft : binaryRight;
            parameterBodyLeaves.add(parameterLiteralLeafNode);
          } else {
            return rejectClosureCapability();
          }
        }
        const ast::NodeId closureParameterListId(
            closureTree.node(closure.node).payload.words[parameterListWord]);
        if (!closureTree.contains(closureParameterListId) ||
            closureTree.node(closureParameterListId).kind !=
                ast::SyntaxKind::FunctionParameterList) {
          return rejectClosureCapability();
        }
        const ast::NodeList closureParameterNodes{
            closureTree.node(closureParameterListId)
                .payload.words[ast::kFunctionParameterListParamsFirstWord],
            closureTree.node(closureParameterListId)
                .payload.words[ast::kFunctionParameterListParamsSizeWord]};
        if (closureParameterNodes.size != closureParameterCount) {
          return rejectClosureCapability();
        }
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
        if (parameterNestedClosure) {
          // The two leaves are the inner binary's distinct declared
          // parameters; the nested shape branch below builds the inner and
          // outer condition arms, so the flat parameter-arithmetic flags stay
          // clear.
          if (resolvedParameterIndices.size() != 2 ||
              resolvedParameterIndices[0] == resolvedParameterIndices[1]) {
            return rejectClosureCapability();
          }
          parameterNestedLeftIndex = resolvedParameterIndices[0];
          parameterNestedRightIndex = resolvedParameterIndices[1];
        } else if (parameterNestedParameterOuter) {
          // Three leaves in source order: the inner binary's two parameter
          // leaves followed by the outer parameter leaf. Repeats are legal
          // (MIR and LIR read the same parameter local more than once), so no
          // distinctness check is applied.
          if (resolvedParameterIndices.size() != 3) { return rejectClosureCapability(); }
          parameterNestedLeftIndex = resolvedParameterIndices[0];
          parameterNestedRightIndex = resolvedParameterIndices[1];
          parameterNestedOuterIndex = resolvedParameterIndices[2];
        } else if (parameterLiteralArithmetic) {
          // The sole identifier leaf resolves to one declared parameter at
          // any ordinary position; the arm below indexes the published
          // parameter by this resolved index, and the constant operand is
          // reconciled to a checked literal fact at arm construction.
          if (parameterBodyLeaves.size() != 1) { return rejectClosureCapability(); }
          parameterLiteralParameterIndex = resolvedParameterIndices[0];
        } else if (parameterUnaryClosure) {
          // The sole unary operand resolves to one declared parameter at any
          // ordinary position; the arm below indexes the published parameter
          // by this resolved index.
          if (parameterBodyLeaves.size() != 1) { return rejectClosureCapability(); }
          returnedClosureParameter = resolvedParameterIndices[0];
        } else if (parameterBodyLeaves.size() == 1) {
          returnedClosureParameter = resolvedParameterIndices[0];
        } else {
          parameterArithmetic = true;
          parameterArithmeticLeftIndex = resolvedParameterIndices[0];
          parameterArithmeticRightIndex = resolvedParameterIndices[1];
        }
      }
      auto valueSpan = compactRange(closureTree.node(parameterClosureValue).range);
      if (valueSpan == zc::none) { return rejectClosureCapability(); }
      closureValue = parameterClosureValue;
      closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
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
      const ast::NodeList closureStatements{
          closureBlock.payload.words[ast::kBlockStmtStmtsFirstWord],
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
      closureValue = closureShape.value;
      closureBodySpan = ZC_ASSERT_NONNULL(bodySpan);
      closureReturnSpan = ZC_ASSERT_NONNULL(returnSpan);
      closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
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
      closureValue = lambdaBody;
      closureValueSpan = ZC_ASSERT_NONNULL(valueSpan);
    }
    // Build the parameter list and body shape. A capturing closure carries
    // one synthetic by-value environment parameter per capture, keyed from
    // its own DefinitionKey at ordinary positions 0..N-1 in canonical
    // capture order; an RFC 0057 slice 1b parameterized closure carries its
    // published user parameters; any other non-capturing closure carries
    // none.
    zc::Vector<HirParameter> closureParameters;
    zc::Maybe<PendingFunctionShape> closureBodyShapeVariant =
        [&]() -> zc::Maybe<PendingFunctionShape> {
      if (mixedParameterCapture) {
        // The declared parameter keeps its published key at ordinary
        // position zero; the synthetic by-value environment parameter for
        // the one capture follows at ordinary position one.
        const auto& declaredParameter = closureCallable.parameters[0];
        if (declaredParameter.type != closureCallable.success) { return zc::none; }
        closureParameters.add(HirParameter{declaredParameter.parameter.clone(),
                                           declaredParameter.type, compactSpan(closure.source)});
        auto environmentRecord = identity::CallableParameterIdentityRecord::from(
            closure.key.clone(), identity::CallableParameterPosition::ordinary(1));
        identity::CallableParameterKey environmentKey =
            identity::CallableParameterKey::compute(environmentRecord);
        closureParameters.add(HirParameter{environmentKey.clone(),
                                           orderedCaptureFacts[0]->capturedType,
                                           compactSpan(closure.source)});
        auto binaryCallIndex = facts.calls().indexOf(closureValue);
        if (binaryCallIndex == zc::none) { return zc::none; }
        size_t binaryCallSlot = 0;
        ZC_IF_SOME(value, binaryCallIndex) { binaryCallSlot = value; }
        const auto& binaryInvocation = facts.calls().entries()[binaryCallSlot].value.invocation;
        if (!binaryInvocation.selected.variant().is<checker::checked::PrimitiveCallable>() ||
            binaryInvocation.arguments.size() != 2 ||
            binaryInvocation.arguments[0].sourceNode != capturingLeaves[0].node ||
            binaryInvocation.arguments[1].sourceNode != capturingLeaves[1].node ||
            binaryInvocation.receiver != zc::none || binaryInvocation.substitutions != zc::none ||
            binaryInvocation.witnesses != zc::none || binaryInvocation.raises != zc::none ||
            binaryInvocation.successType != closureCallable.success ||
            binaryInvocation.resultType != closureCallable.success) {
          return zc::none;
        }
        const auto binaryOperation = binaryInvocation.selected.variant()
                                         .get<checker::checked::PrimitiveCallable>()
                                         .operation;
        if (!isScalarArithmeticOperation(binaryOperation)) { return zc::none; }
        auto buildMixedArm = [&](const CapturingLeaf& leaf) -> zc::Maybe<PendingConditionalArm> {
          auto leafSpan = compactRange(closureTree.node(leaf.node).range);
          if (leafSpan == zc::none) { return zc::none; }
          auto reference = HirParameterReferenceExpression{
              HirNodeId(),
              leaf.declaredParameter ? declaredParameter.parameter.clone() : environmentKey.clone(),
              closureCallable.success, HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
          return PendingConditionalArm{zc::none,
                                       zc::mv(reference),
                                       zc::none,
                                       closureCallable.success,
                                       ZC_ASSERT_NONNULL(leafSpan),
                                       zc::none,
                                       leaf.node};
        };
        auto leftArm = buildMixedArm(capturingLeaves[0]);
        auto rightArm = buildMixedArm(capturingLeaves[1]);
        if (leftArm == zc::none || rightArm == zc::none) { return zc::none; }
        return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
            zc::mv(ZC_ASSERT_NONNULL(leftArm)), zc::mv(ZC_ASSERT_NONNULL(rightArm)),
            closureCallable.success, closureCallable.success, binaryOperation, closureValueSpan,
            false, closureValue}}};
      }
      if (parameterClosure) {
        for (const auto& publishedParameter : closureCallable.parameters) {
          closureParameters.add(HirParameter{publishedParameter.parameter.clone(),
                                             publishedParameter.type, compactSpan(closure.source)});
        }
        if (parameterSequentialClosure) {
          // Generalized sequential-local lowering. Each leading binding is a
          // primitive binary whose two identifier operands resolve to either
          // an earlier binding local or a declared parameter; the trailing
          // return binary combines one binding local with a literal or the
          // third parameter. Every call/literal fact is reconciled per node,
          // so any structural or fact mismatch returns none and the
          // definition keeps its capability drain instead of emitting a shape
          // the verifier cannot accept.
          const size_t sequentialBindingCount = closureSequentialProbe.bindings.size();
          const uint32_t sequentialParameterListWord = closureIsFunctionExpression
                                                           ? ast::kFunctionExpressionParamsIdWord
                                                           : ast::kLambdaExpressionParamsIdWord;
          const ast::NodeId fnParameterListId(
              closureTree.node(closure.node).payload.words[sequentialParameterListWord]);
          const ast::NodeList fnParameterNodes{
              closureTree.node(fnParameterListId)
                  .payload.words[ast::kFunctionParameterListParamsFirstWord],
              closureTree.node(fnParameterListId)
                  .payload.words[ast::kFunctionParameterListParamsSizeWord]};
          auto resolveParameterIndex = [&](ast::NodeId leaf) -> zc::Maybe<size_t> {
            zc::Maybe<size_t> resolved;
            ZC_IF_SOME(parameterBinding, resolvedOwnerLocal(bound.bindings(), leaf)) {
              for (size_t parameterIndex = 0; parameterIndex < closureParameterCount;
                   ++parameterIndex) {
                const ast::NodeId parameterNode =
                    closureTree.list(fnParameterNodes)[parameterIndex];
                for (const auto& local : bound.definitions().ownerLocalBindings()) {
                  if (local.binding != parameterBinding) { continue; }
                  if (local.node == parameterNode &&
                      local.site.value().is<binder::DeclarationDefinitionSite>()) {
                    resolved = parameterIndex;
                  }
                  break;
                }
                if (resolved != zc::none) { break; }
              }
            }
            return resolved;
          };
          const auto& operandType = closureCallable.success;
          // Classify one binary operand at binding `bindingIndex`: an
          // identifier matching an earlier binding pattern lowers to a
          // LocalReference indexed by that binding, otherwise it must resolve
          // to a declared parameter. A self, forward, or outer reference
          // resolves to neither and drains the capability.
          auto resolveBindingOperand =
              [&](ast::NodeId operandNode,
                  size_t bindingIndex) -> zc::Maybe<PendingSequentialBinaryOperand> {
            auto operandSpan = compactRange(closureTree.node(operandNode).range);
            if (operandSpan == zc::none) { return zc::none; }
            for (size_t earlier = 0; earlier < bindingIndex; ++earlier) {
              if (matchesLocalReference(
                      closureTree, closureSequentialProbe.bindings[earlier].pattern, operandNode)) {
                return PendingSequentialBinaryOperand{
                    SequentialBinaryOperandKind::LocalReference,
                    operandType,
                    ZC_ASSERT_NONNULL(operandSpan),
                    zc::Maybe<checker::checked::CanonicalConstValue>(),
                    zc::Maybe<identity::CallableParameterKey>(),
                    /*referencedLocal=*/earlier,
                    zc::Maybe<checker::PrimitiveOperation>(),
                    zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                    zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                    operandNode};
              }
            }
            auto parameterIndex = resolveParameterIndex(operandNode);
            if (parameterIndex == zc::none) { return zc::none; }
            size_t parameterSlot = 0;
            ZC_IF_SOME(value, parameterIndex) { parameterSlot = value; }
            return PendingSequentialBinaryOperand{
                SequentialBinaryOperandKind::ParameterReference,
                operandType,
                ZC_ASSERT_NONNULL(operandSpan),
                zc::Maybe<checker::checked::CanonicalConstValue>(),
                closureCallable.parameters[parameterSlot].parameter.clone(),
                0,
                zc::Maybe<checker::PrimitiveOperation>(),
                zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                operandNode};
          };
          zc::Vector<PendingSequentialBinding> pendingBindings;
          for (size_t bindingIndex = 0; bindingIndex < sequentialBindingCount; ++bindingIndex) {
            const auto& anchor = closureSequentialProbe.bindings[bindingIndex];
            auto callIndex = facts.calls().indexOf(anchor.initializer);
            if (callIndex == zc::none) { return zc::none; }
            size_t callSlot = 0;
            ZC_IF_SOME(value, callIndex) { callSlot = value; }
            const auto& invocation = facts.calls().entries()[callSlot].value.invocation;
            const auto selected = invocation.selected.variant();
            if (!selected.is<checker::checked::PrimitiveCallable>() ||
                invocation.arguments.size() != 2 ||
                invocation.arguments[0].sourceNode != anchor.bindLeft ||
                invocation.arguments[1].sourceNode != anchor.bindRight ||
                invocation.receiver != zc::none || invocation.substitutions != zc::none ||
                invocation.witnesses != zc::none || invocation.raises != zc::none ||
                invocation.successType != closureCallable.success) {
              return zc::none;
            }
            const auto operation = selected.get<checker::checked::PrimitiveCallable>().operation;
            if (!isScalarArithmeticOperation(operation)) { return zc::none; }
            auto patternSpan = compactRange(closureTree.node(anchor.pattern).range);
            auto initSpan = compactRange(closureTree.node(anchor.initializer).range);
            if (patternSpan == zc::none || initSpan == zc::none) { return zc::none; }
            auto leftOperand = resolveBindingOperand(anchor.bindLeft, bindingIndex);
            auto rightOperand = resolveBindingOperand(anchor.bindRight, bindingIndex);
            if (leftOperand == zc::none || rightOperand == zc::none) { return zc::none; }
            pendingBindings.add(
                PendingSequentialBinding{closureCallable.success,
                                         ZC_ASSERT_NONNULL(patternSpan),
                                         ZC_ASSERT_NONNULL(initSpan),
                                         SequentialInitializerKind::PrimitiveBinary,
                                         zc::Maybe<checker::checked::CanonicalConstValue>(),
                                         zc::Maybe<HirNominalAggregateExpression>(),
                                         zc::Maybe<HirDirectCallExpression>(),
                                         zc::Maybe<identity::CallableParameterKey>(),
                                         0,
                                         operation,
                                         operandType,
                                         zc::mv(ZC_ASSERT_NONNULL(leftOperand)),
                                         zc::mv(ZC_ASSERT_NONNULL(rightOperand)),
                                         /*isUnaryDesugar=*/false,
                                         zc::Maybe<identity::CallableParameterKey>(),
                                         /*ternaryConditionIsLocal=*/false,
                                         /*ternaryConditionLocal=*/0,
                                         /*ternaryConditionIsLiteral=*/false,
                                         closureCallable.success,
                                         zc::Maybe<checker::checked::CanonicalConstValue>(),
                                         zc::Maybe<checker::checked::CanonicalConstValue>(),
                                         zc::Maybe<checker::checked::CanonicalConstValue>(),
                                         zc::Maybe<ir::CompactSpan>(),
                                         zc::Maybe<ir::CompactSpan>(),
                                         zc::Maybe<ir::CompactSpan>(),
                                         /*isMatchExpr=*/false,
                                         /*matchHasDefaultArm=*/false,
                                         anchor.declarator,
                                         anchor.initializer});
          }
          // Reconcile the trailing return binary fact.
          auto returnCallIndex = facts.calls().indexOf(closureSequentialProbe.returnValue);
          if (returnCallIndex == zc::none) { return zc::none; }
          size_t returnCallSlot = 0;
          ZC_IF_SOME(value, returnCallIndex) { returnCallSlot = value; }
          const auto& returnInvocation = facts.calls().entries()[returnCallSlot].value.invocation;
          const auto returnSelected = returnInvocation.selected.variant();
          const ast::NodeId returnCallLeft(closureTree.node(closureSequentialProbe.returnValue)
                                               .payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId returnCallRight(closureTree.node(closureSequentialProbe.returnValue)
                                                .payload.words[ast::kBinaryExprRhsWord]);
          if (!returnSelected.is<checker::checked::PrimitiveCallable>() ||
              returnInvocation.arguments.size() != 2 ||
              returnInvocation.arguments[0].sourceNode != returnCallLeft ||
              returnInvocation.arguments[1].sourceNode != returnCallRight ||
              returnInvocation.receiver != zc::none || returnInvocation.substitutions != zc::none ||
              returnInvocation.witnesses != zc::none || returnInvocation.raises != zc::none ||
              returnInvocation.successType != closureCallable.success) {
            return zc::none;
          }
          const auto returnOperation =
              returnSelected.get<checker::checked::PrimitiveCallable>().operation;
          if (!isScalarArithmeticOperation(returnOperation)) { return zc::none; }
          auto localSpan = compactRange(closureTree.node(sequentialReturnLocalNode).range);
          auto otherSpan = compactRange(closureTree.node(sequentialReturnOtherNode).range);
          auto returnValueSpanSequential =
              compactRange(closureTree.node(closureSequentialProbe.returnValue).range);
          if (localSpan == zc::none || otherSpan == zc::none ||
              returnValueSpanSequential == zc::none) {
            return zc::none;
          }
          auto returnLocalOperand =
              PendingSequentialBinaryOperand{SequentialBinaryOperandKind::LocalReference,
                                             operandType,
                                             ZC_ASSERT_NONNULL(localSpan),
                                             zc::Maybe<checker::checked::CanonicalConstValue>(),
                                             zc::Maybe<identity::CallableParameterKey>(),
                                             /*referencedLocal=*/sequentialReturnLocalBindingIndex,
                                             zc::Maybe<checker::PrimitiveOperation>(),
                                             zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                             zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                             sequentialReturnLocalNode};
          // The non-local trailing operand is the integer literal or the third
          // declared parameter classified at detection.
          auto returnOtherOperand = [&]() -> PendingSequentialBinaryOperand {
            if (sequentialReturnOtherIsParameter) {
              auto otherIndex = resolveParameterIndex(sequentialReturnOtherNode);
              size_t otherSlot = 0;
              ZC_IF_SOME(value, otherIndex) { otherSlot = value; }
              return PendingSequentialBinaryOperand{
                  SequentialBinaryOperandKind::ParameterReference,
                  operandType,
                  ZC_ASSERT_NONNULL(otherSpan),
                  zc::Maybe<checker::checked::CanonicalConstValue>(),
                  closureCallable.parameters[otherSlot].parameter.clone(),
                  0,
                  zc::Maybe<checker::PrimitiveOperation>(),
                  zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                  zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                  sequentialReturnOtherNode};
            }
            auto literalIndex = facts.literals().indexOf(sequentialReturnOtherNode);
            size_t literalSlot = 0;
            ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
            const auto& literalFact = facts.literals().entries()[literalSlot].value;
            return PendingSequentialBinaryOperand{SequentialBinaryOperandKind::Literal,
                                                  operandType,
                                                  ZC_ASSERT_NONNULL(otherSpan),
                                                  literalFact.literal.clone(),
                                                  zc::Maybe<identity::CallableParameterKey>(),
                                                  0,
                                                  zc::Maybe<checker::PrimitiveOperation>(),
                                                  zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                                  zc::Maybe<PendingSequentialBinaryLeafOperand>(),
                                                  sequentialReturnOtherNode};
          }();
          auto trailingLeft =
              sequentialReturnOtherOnLeft ? zc::mv(returnOtherOperand) : zc::mv(returnLocalOperand);
          auto trailingRight =
              sequentialReturnOtherOnLeft ? zc::mv(returnLocalOperand) : zc::mv(returnOtherOperand);
          auto returnBinary =
              PendingSequentialBinding{closureCallable.success,
                                       ZC_ASSERT_NONNULL(returnValueSpanSequential),
                                       ZC_ASSERT_NONNULL(returnValueSpanSequential),
                                       SequentialInitializerKind::PrimitiveBinary,
                                       zc::Maybe<checker::checked::CanonicalConstValue>(),
                                       zc::Maybe<HirNominalAggregateExpression>(),
                                       zc::Maybe<HirDirectCallExpression>(),
                                       zc::Maybe<identity::CallableParameterKey>(),
                                       0,
                                       returnOperation,
                                       operandType,
                                       zc::mv(trailingLeft),
                                       zc::mv(trailingRight),
                                       /*isUnaryDesugar=*/false,
                                       zc::Maybe<identity::CallableParameterKey>(),
                                       /*ternaryConditionIsLocal=*/false,
                                       /*ternaryConditionLocal=*/0,
                                       /*ternaryConditionIsLiteral=*/false,
                                       closureCallable.success,
                                       zc::Maybe<checker::checked::CanonicalConstValue>(),
                                       zc::Maybe<checker::checked::CanonicalConstValue>(),
                                       zc::Maybe<checker::checked::CanonicalConstValue>(),
                                       zc::Maybe<ir::CompactSpan>(),
                                       zc::Maybe<ir::CompactSpan>(),
                                       zc::Maybe<ir::CompactSpan>(),
                                       /*isMatchExpr=*/false,
                                       /*matchHasDefaultArm=*/false,
                                       /*declaratorNode=*/ast::NodeId(),
                                       closureSequentialProbe.returnValue};
          PendingSequentialLocalReturn sequential{
              zc::mv(pendingBindings),
              zc::Vector<PendingSequentialLocalWrite>(),
              zc::Maybe<PendingSequentialBinding>(zc::mv(returnBinary)),
              closureCallable.success,
              zc::Maybe<identity::CallableParameterKey>(),
              /*returnLocal=*/0,
              ZC_ASSERT_NONNULL(returnValueSpanSequential),
              zc::Maybe<checker::checked::CanonicalConstValue>(),
              zc::Vector<SequentialLocalBinding>()};
          return PendingFunctionShape{SequentialLocalReturn{zc::mv(sequential)}};
        }
        if (parameterUnaryClosure) {
          // One declared parameter combined with a synthetic constant in one
          // desugared binary. The unary call fact keys on the unary
          // expression node and carries the one parameter argument; the
          // desugar supplies the equivalent integer binary operation and the
          // synthetic constant (zero for Neg/UnaryPlus, -1 for BitNot), which
          // has no source node or literal fact.
          auto unaryCallIndex = facts.calls().indexOf(parameterUnaryNode);
          if (unaryCallIndex == zc::none) { return zc::none; }
          size_t unaryCallSlot = 0;
          ZC_IF_SOME(value, unaryCallIndex) { unaryCallSlot = value; }
          const auto& unaryInvocation = facts.calls().entries()[unaryCallSlot].value.invocation;
          if (!unaryInvocation.selected.variant().is<checker::checked::PrimitiveCallable>() ||
              unaryInvocation.arguments.size() != 1 ||
              unaryInvocation.arguments[0].sourceNode != parameterUnaryOperandNode ||
              unaryInvocation.receiver != zc::none || unaryInvocation.substitutions != zc::none ||
              unaryInvocation.witnesses != zc::none || unaryInvocation.raises != zc::none ||
              unaryInvocation.successType != closureCallable.success ||
              unaryInvocation.resultType != closureCallable.success) {
            return zc::none;
          }
          const auto unaryOperation = unaryInvocation.selected.variant()
                                          .get<checker::checked::PrimitiveCallable>()
                                          .operation;
          if (!isScalarUnaryOperation(unaryOperation)) { return zc::none; }
          auto unaryKind = primitiveKindOf(checkedTypes, closureCallable.success);
          if (unaryKind == zc::none) { return zc::none; }
          // The closure carrier is integer scalar only. LogicalNot is the
          // sole boolean unary operator and desugars to a boolean equality;
          // bool-typed closures are a separate carrier wall, so it keeps the
          // capability drain instead of entering the integer unary slice.
          if (ZC_ASSERT_NONNULL(unaryKind) == type::semantic::PrimitiveKind::Bool) {
            return zc::none;
          }
          auto unaryDesugar = desugarPrimitiveUnary(unaryOperation, ZC_ASSERT_NONNULL(unaryKind));
          if (unaryDesugar == zc::none) { return zc::none; }
          const auto& publishedParameter = closureCallable.parameters[returnedClosureParameter];
          if (publishedParameter.type != closureCallable.success) { return zc::none; }
          auto operandSpan = compactRange(closureTree.node(parameterUnaryOperandNode).range);
          if (operandSpan == zc::none) { return zc::none; }
          auto parameterArm = PendingConditionalArm{
              zc::none,
              HirParameterReferenceExpression{HirNodeId(), publishedParameter.parameter.clone(),
                                              closureCallable.success, HirValueCategory::Place,
                                              ZC_ASSERT_NONNULL(operandSpan)},
              zc::none,
              closureCallable.success,
              ZC_ASSERT_NONNULL(operandSpan),
              zc::none,
              parameterUnaryOperandNode};
          auto syntheticArm =
              PendingConditionalArm{ZC_ASSERT_NONNULL(unaryDesugar).syntheticValue.clone(),
                                    zc::none, zc::none, closureCallable.success, closureValueSpan};
          if (ZC_ASSERT_NONNULL(unaryDesugar).syntheticOnLeft) {
            return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
                zc::mv(syntheticArm), zc::mv(parameterArm), closureCallable.success,
                closureCallable.success, ZC_ASSERT_NONNULL(unaryDesugar).binaryOperation,
                closureValueSpan, true, parameterUnaryNode}}};
          }
          return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
              zc::mv(parameterArm), zc::mv(syntheticArm), closureCallable.success,
              closureCallable.success, ZC_ASSERT_NONNULL(unaryDesugar).binaryOperation,
              closureValueSpan, true, parameterUnaryNode}}};
        }
        if (parameterNestedClosure) {
          // One-level nested arithmetic: the inner binary combines the two
          // declared parameters and lowers to a nested conditional arm (a
          // body temporary), while the outer binary combines that arm with
          // one integer literal. Both call facts are reconciled here.
          const ast::NodeId innerLeft(
              closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId innerRight(
              closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprRhsWord]);
          const ast::NodeId outerOtherNode(
              closureTree.node(parameterNestedOuterNode)
                  .payload.words[parameterNestedInnerOnLeft ? ast::kBinaryExprRhsWord
                                                            : ast::kBinaryExprLhsWord]);
          auto innerCallIndex = facts.calls().indexOf(parameterNestedInnerNode);
          auto outerCallIndex = facts.calls().indexOf(parameterNestedOuterNode);
          auto outerLiteralIndex = facts.literals().indexOf(outerOtherNode);
          if (innerCallIndex == zc::none || outerCallIndex == zc::none ||
              outerLiteralIndex == zc::none) {
            return zc::none;
          }
          size_t innerCallSlot = 0;
          size_t outerCallSlot = 0;
          size_t outerLiteralSlot = 0;
          ZC_IF_SOME(value, innerCallIndex) { innerCallSlot = value; }
          ZC_IF_SOME(value, outerCallIndex) { outerCallSlot = value; }
          ZC_IF_SOME(value, outerLiteralIndex) { outerLiteralSlot = value; }
          const auto& innerInvocation = facts.calls().entries()[innerCallSlot].value.invocation;
          const auto& outerInvocation = facts.calls().entries()[outerCallSlot].value.invocation;
          const auto& outerLiteralFact = facts.literals().entries()[outerLiteralSlot].value;
          const auto innerSelected = innerInvocation.selected.variant();
          const auto outerSelected = outerInvocation.selected.variant();
          if (!innerSelected.is<checker::checked::PrimitiveCallable>() ||
              !outerSelected.is<checker::checked::PrimitiveCallable>() ||
              innerInvocation.arguments.size() != 2 || outerInvocation.arguments.size() != 2 ||
              innerInvocation.arguments[0].sourceNode != innerLeft ||
              innerInvocation.arguments[1].sourceNode != innerRight ||
              outerInvocation.receiver != zc::none || innerInvocation.receiver != zc::none ||
              innerInvocation.substitutions != zc::none ||
              outerInvocation.substitutions != zc::none || innerInvocation.witnesses != zc::none ||
              outerInvocation.witnesses != zc::none || innerInvocation.raises != zc::none ||
              outerInvocation.raises != zc::none ||
              innerInvocation.successType != closureCallable.success ||
              outerInvocation.successType != closureCallable.success ||
              innerInvocation.resultType != closureCallable.success ||
              outerInvocation.resultType != closureCallable.success ||
              outerLiteralFact.node != outerOtherNode ||
              outerLiteralFact.type != closureCallable.success) {
            return zc::none;
          }
          const auto innerOperation =
              innerSelected.get<checker::checked::PrimitiveCallable>().operation;
          const auto outerOperation =
              outerSelected.get<checker::checked::PrimitiveCallable>().operation;
          if (!isScalarArithmeticOperation(innerOperation) ||
              !isScalarArithmeticOperation(outerOperation)) {
            return zc::none;
          }
          auto buildInnerParameterArm =
              [&](ast::NodeId leaf, size_t parameterIndex) -> zc::Maybe<PendingConditionalArm> {
            const auto& published = closureCallable.parameters[parameterIndex];
            if (published.type != closureCallable.success) { return zc::none; }
            auto leafSpan = compactRange(closureTree.node(leaf).range);
            if (leafSpan == zc::none) { return zc::none; }
            auto reference = HirParameterReferenceExpression{
                HirNodeId(), published.parameter.clone(), closureCallable.success,
                HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
            return PendingConditionalArm{zc::none,
                                         zc::mv(reference),
                                         zc::none,
                                         closureCallable.success,
                                         ZC_ASSERT_NONNULL(leafSpan),
                                         zc::none,
                                         leaf};
          };
          auto innerLeftArm = buildInnerParameterArm(innerLeft, parameterNestedLeftIndex);
          auto innerRightArm = buildInnerParameterArm(innerRight, parameterNestedRightIndex);
          if (innerLeftArm == zc::none || innerRightArm == zc::none) { return zc::none; }
          auto innerSpan = compactRange(closureTree.node(parameterNestedInnerNode).range);
          if (innerSpan == zc::none) { return zc::none; }
          auto innerBinary = PendingConditionalArmBinary{
              zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerLeftArm))),
              zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerRightArm))),
              closureCallable.success, innerOperation, parameterNestedInnerNode};
          auto outerLiteralSpan = compactRange(closureTree.node(outerOtherNode).range);
          if (outerLiteralSpan == zc::none) { return zc::none; }
          auto nestedArm = PendingConditionalArm{zc::none,
                                                 zc::none,
                                                 zc::none,
                                                 closureCallable.success,
                                                 ZC_ASSERT_NONNULL(innerSpan),
                                                 zc::mv(innerBinary),
                                                 parameterNestedInnerNode};
          auto literalArm = PendingConditionalArm{
              outerLiteralFact.literal.clone(),    zc::none, zc::none,      closureCallable.success,
              ZC_ASSERT_NONNULL(outerLiteralSpan), zc::none, outerOtherNode};
          if (parameterNestedInnerOnLeft) {
            return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
                zc::mv(nestedArm), zc::mv(literalArm), closureCallable.success,
                closureCallable.success, outerOperation, closureValueSpan, false,
                parameterNestedOuterNode}}};
          }
          return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
              zc::mv(literalArm), zc::mv(nestedArm), closureCallable.success,
              closureCallable.success, outerOperation, closureValueSpan, false,
              parameterNestedOuterNode}}};
        }
        if (parameterNestedParameterOuter) {
          // RFC 0059 one-level nested arithmetic over three declared
          // parameters: the inner binary combines two parameters into a body
          // temporary, and the outer binary combines that arm with a third
          // declared parameter identifier. There is no literal fact; both
          // primitive call facts and every parameter leaf are reconciled
          // here. Repeated parameter reads are legal.
          const ast::NodeId innerLeft(
              closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId innerRight(
              closureTree.node(parameterNestedInnerNode).payload.words[ast::kBinaryExprRhsWord]);
          const ast::NodeId outerOtherNode(
              closureTree.node(parameterNestedOuterNode)
                  .payload.words[parameterNestedInnerOnLeft ? ast::kBinaryExprRhsWord
                                                            : ast::kBinaryExprLhsWord]);
          auto innerCallIndex = facts.calls().indexOf(parameterNestedInnerNode);
          auto outerCallIndex = facts.calls().indexOf(parameterNestedOuterNode);
          if (innerCallIndex == zc::none || outerCallIndex == zc::none) { return zc::none; }
          size_t innerCallSlot = 0;
          size_t outerCallSlot = 0;
          ZC_IF_SOME(value, innerCallIndex) { innerCallSlot = value; }
          ZC_IF_SOME(value, outerCallIndex) { outerCallSlot = value; }
          const auto& innerInvocation = facts.calls().entries()[innerCallSlot].value.invocation;
          const auto& outerInvocation = facts.calls().entries()[outerCallSlot].value.invocation;
          const auto innerSelected = innerInvocation.selected.variant();
          const auto outerSelected = outerInvocation.selected.variant();
          // The outer invocation combines the inner binary node and the outer
          // parameter identifier, one on each side per the orientation.
          const auto outerNamesInnerAndParameter = [&]() {
            if (outerInvocation.arguments.size() != 2) { return false; }
            bool sawInner = false;
            bool sawOuterParameter = false;
            for (const auto& argument : outerInvocation.arguments) {
              if (argument.sourceNode == parameterNestedInnerNode) { sawInner = true; }
              if (argument.sourceNode == outerOtherNode) { sawOuterParameter = true; }
            }
            return sawInner && sawOuterParameter;
          };
          if (!innerSelected.is<checker::checked::PrimitiveCallable>() ||
              !outerSelected.is<checker::checked::PrimitiveCallable>() ||
              innerInvocation.arguments.size() != 2 || outerInvocation.arguments.size() != 2 ||
              innerInvocation.arguments[0].sourceNode != innerLeft ||
              innerInvocation.arguments[1].sourceNode != innerRight ||
              !outerNamesInnerAndParameter() || outerInvocation.receiver != zc::none ||
              innerInvocation.receiver != zc::none || innerInvocation.substitutions != zc::none ||
              outerInvocation.substitutions != zc::none || innerInvocation.witnesses != zc::none ||
              outerInvocation.witnesses != zc::none || innerInvocation.raises != zc::none ||
              outerInvocation.raises != zc::none ||
              innerInvocation.successType != closureCallable.success ||
              outerInvocation.successType != closureCallable.success ||
              innerInvocation.resultType != closureCallable.success ||
              outerInvocation.resultType != closureCallable.success) {
            return zc::none;
          }
          const auto innerOperation =
              innerSelected.get<checker::checked::PrimitiveCallable>().operation;
          const auto outerOperation =
              outerSelected.get<checker::checked::PrimitiveCallable>().operation;
          if (!isScalarArithmeticOperation(innerOperation) ||
              !isScalarArithmeticOperation(outerOperation)) {
            return zc::none;
          }
          auto buildParameterArm = [&](ast::NodeId leaf,
                                       size_t parameterIndex) -> zc::Maybe<PendingConditionalArm> {
            const auto& published = closureCallable.parameters[parameterIndex];
            if (published.type != closureCallable.success) { return zc::none; }
            auto leafSpan = compactRange(closureTree.node(leaf).range);
            if (leafSpan == zc::none) { return zc::none; }
            auto reference = HirParameterReferenceExpression{
                HirNodeId(), published.parameter.clone(), closureCallable.success,
                HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
            return PendingConditionalArm{zc::none,
                                         zc::mv(reference),
                                         zc::none,
                                         closureCallable.success,
                                         ZC_ASSERT_NONNULL(leafSpan),
                                         zc::none,
                                         leaf};
          };
          auto innerLeftArm = buildParameterArm(innerLeft, parameterNestedLeftIndex);
          auto innerRightArm = buildParameterArm(innerRight, parameterNestedRightIndex);
          auto outerArm = buildParameterArm(outerOtherNode, parameterNestedOuterIndex);
          if (innerLeftArm == zc::none || innerRightArm == zc::none || outerArm == zc::none) {
            return zc::none;
          }
          auto innerSpan = compactRange(closureTree.node(parameterNestedInnerNode).range);
          if (innerSpan == zc::none) { return zc::none; }
          auto innerBinary = PendingConditionalArmBinary{
              zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerLeftArm))),
              zc::heap<PendingConditionalArm>(zc::mv(ZC_ASSERT_NONNULL(innerRightArm))),
              closureCallable.success, innerOperation, parameterNestedInnerNode};
          auto nestedArm = PendingConditionalArm{zc::none,
                                                 zc::none,
                                                 zc::none,
                                                 closureCallable.success,
                                                 ZC_ASSERT_NONNULL(innerSpan),
                                                 zc::mv(innerBinary),
                                                 parameterNestedInnerNode};
          if (parameterNestedInnerOnLeft) {
            return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
                zc::mv(nestedArm), zc::mv(ZC_ASSERT_NONNULL(outerArm)), closureCallable.success,
                closureCallable.success, outerOperation, closureValueSpan, false,
                parameterNestedOuterNode}}};
          }
          return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
              zc::mv(ZC_ASSERT_NONNULL(outerArm)), zc::mv(nestedArm), closureCallable.success,
              closureCallable.success, outerOperation, closureValueSpan, false,
              parameterNestedOuterNode}}};
        }
        if (parameterArithmetic) {
          // Two declared parameters combined in one arithmetic or
          // relational binary. Both arms reference a published parameter
          // key; the operation and argument source nodes reconcile with
          // the checker primitive call fact. A relational comparison has
          // integer/boolean operand type but a boolean result type, so the
          // arm carrier is the operand type while the condition result is
          // the closure success type.
          const ast::NodeId binaryLeft(
              closureTree.node(closureValue).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId binaryRight(
              closureTree.node(closureValue).payload.words[ast::kBinaryExprRhsWord]);
          auto parameterBinaryCallIndex = facts.calls().indexOf(closureValue);
          if (parameterBinaryCallIndex == zc::none) { return zc::none; }
          size_t parameterBinaryCallSlot = 0;
          ZC_IF_SOME(value, parameterBinaryCallIndex) { parameterBinaryCallSlot = value; }
          const auto& parameterBinaryInvocation =
              facts.calls().entries()[parameterBinaryCallSlot].value.invocation;
          if (!parameterBinaryInvocation.selected.variant()
                   .is<checker::checked::PrimitiveCallable>() ||
              parameterBinaryInvocation.arguments.size() != 2 ||
              parameterBinaryInvocation.arguments[0].sourceNode != binaryLeft ||
              parameterBinaryInvocation.arguments[1].sourceNode != binaryRight ||
              parameterBinaryInvocation.receiver != zc::none ||
              parameterBinaryInvocation.substitutions != zc::none ||
              parameterBinaryInvocation.witnesses != zc::none ||
              parameterBinaryInvocation.raises != zc::none ||
              parameterBinaryInvocation.successType != closureCallable.success ||
              parameterBinaryInvocation.resultType != closureCallable.success) {
            return zc::none;
          }
          const auto parameterBinaryOperation = parameterBinaryInvocation.selected.variant()
                                                    .get<checker::checked::PrimitiveCallable>()
                                                    .operation;
          if (!isScalarArithmeticOperation(parameterBinaryOperation) &&
              !isScalarComparisonOperation(parameterBinaryOperation)) {
            return zc::none;
          }
          const identity::SemanticTypeId operandType =
              parameterBinaryInvocation.arguments[0].sourceType;
          if (parameterBinaryInvocation.arguments[1].sourceType != operandType) { return zc::none; }
          auto buildParameterArm = [&](size_t parameterIndex,
                                       ast::NodeId leaf) -> zc::Maybe<PendingConditionalArm> {
            const auto& publishedParameter = closureCallable.parameters[parameterIndex];
            if (publishedParameter.type != operandType) { return zc::none; }
            auto leafSpan = compactRange(closureTree.node(leaf).range);
            if (leafSpan == zc::none) { return zc::none; }
            auto reference = HirParameterReferenceExpression{
                HirNodeId(), publishedParameter.parameter.clone(), operandType,
                HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
            return PendingConditionalArm{zc::none,    zc::mv(reference),           zc::none,
                                         operandType, ZC_ASSERT_NONNULL(leafSpan), zc::none,
                                         leaf};
          };
          auto leftArm = buildParameterArm(parameterArithmeticLeftIndex, binaryLeft);
          auto rightArm = buildParameterArm(parameterArithmeticRightIndex, binaryRight);
          if (leftArm == zc::none || rightArm == zc::none) { return zc::none; }
          return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
              zc::mv(ZC_ASSERT_NONNULL(leftArm)), zc::mv(ZC_ASSERT_NONNULL(rightArm)), operandType,
              closureCallable.success, parameterBinaryOperation, closureValueSpan, false,
              closureValue}}};
        }
        if (parameterLiteralArithmetic) {
          // One declared parameter combined with one integer literal in one
          // arithmetic binary. The parameter arm references the sole
          // published parameter key; the other arm is a constant reconciled
          // with a checked literal fact. The arms are emitted in source
          // operand order; the operation and argument nodes reconcile with
          // the checker primitive call fact.
          const ast::NodeId binaryLeft(
              closureTree.node(closureValue).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId binaryRight(
              closureTree.node(closureValue).payload.words[ast::kBinaryExprRhsWord]);
          auto parameterLiteralCallIndex = facts.calls().indexOf(closureValue);
          if (parameterLiteralCallIndex == zc::none) { return zc::none; }
          size_t parameterLiteralCallSlot = 0;
          ZC_IF_SOME(value, parameterLiteralCallIndex) { parameterLiteralCallSlot = value; }
          const auto& parameterLiteralInvocation =
              facts.calls().entries()[parameterLiteralCallSlot].value.invocation;
          if (!parameterLiteralInvocation.selected.variant()
                   .is<checker::checked::PrimitiveCallable>() ||
              parameterLiteralInvocation.arguments.size() != 2 ||
              parameterLiteralInvocation.arguments[0].sourceNode != binaryLeft ||
              parameterLiteralInvocation.arguments[1].sourceNode != binaryRight ||
              parameterLiteralInvocation.receiver != zc::none ||
              parameterLiteralInvocation.substitutions != zc::none ||
              parameterLiteralInvocation.witnesses != zc::none ||
              parameterLiteralInvocation.raises != zc::none ||
              parameterLiteralInvocation.successType != closureCallable.success ||
              parameterLiteralInvocation.resultType != closureCallable.success) {
            return zc::none;
          }
          const auto parameterLiteralOperation = parameterLiteralInvocation.selected.variant()
                                                     .get<checker::checked::PrimitiveCallable>()
                                                     .operation;
          if (!isScalarArithmeticOperation(parameterLiteralOperation)) { return zc::none; }
          auto parameterLiteralFactIndex = facts.literals().indexOf(parameterLiteralNode);
          if (parameterLiteralFactIndex == zc::none) { return zc::none; }
          size_t parameterLiteralFactSlot = 0;
          ZC_IF_SOME(value, parameterLiteralFactIndex) { parameterLiteralFactSlot = value; }
          const auto& constantFact = facts.literals().entries()[parameterLiteralFactSlot].value;
          auto constantSpan = compactRange(closureTree.node(parameterLiteralNode).range);
          if (constantFact.node != parameterLiteralNode ||
              constantFact.type != closureCallable.success || constantSpan == zc::none ||
              !spanMatches(constantFact.sourceSpan, ZC_ASSERT_NONNULL(constantSpan))) {
            return zc::none;
          }
          const auto& publishedParameter =
              closureCallable.parameters[parameterLiteralParameterIndex];
          if (publishedParameter.type != closureCallable.success) { return zc::none; }
          auto buildParameterLiteralArm =
              [&](ast::NodeId operand) -> zc::Maybe<PendingConditionalArm> {
            auto operandSpan = compactRange(closureTree.node(operand).range);
            if (operandSpan == zc::none) { return zc::none; }
            if (operand == parameterLiteralLeafNode) {
              auto reference = HirParameterReferenceExpression{
                  HirNodeId(), publishedParameter.parameter.clone(), closureCallable.success,
                  HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)};
              return PendingConditionalArm{zc::none,
                                           zc::mv(reference),
                                           zc::none,
                                           closureCallable.success,
                                           ZC_ASSERT_NONNULL(operandSpan),
                                           zc::none,
                                           operand};
            }
            return PendingConditionalArm{constantFact.literal.clone(),
                                         zc::none,
                                         zc::none,
                                         closureCallable.success,
                                         ZC_ASSERT_NONNULL(constantSpan),
                                         zc::none,
                                         parameterLiteralNode};
          };
          auto parameterLiteralLeftArm = buildParameterLiteralArm(binaryLeft);
          auto parameterLiteralRightArm = buildParameterLiteralArm(binaryRight);
          if (parameterLiteralLeftArm == zc::none || parameterLiteralRightArm == zc::none) {
            return zc::none;
          }
          return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
              zc::mv(ZC_ASSERT_NONNULL(parameterLiteralLeftArm)),
              zc::mv(ZC_ASSERT_NONNULL(parameterLiteralRightArm)), closureCallable.success,
              closureCallable.success, parameterLiteralOperation, closureValueSpan, false,
              closureValue}}};
        }
        const auto& returnedParameter = closureCallable.parameters[returnedClosureParameter];
        // The sole statement returns this parameter, so the checker
        // guarantees its type is the success type; re-check here as defense
        // in depth.
        if (returnedParameter.type != closureCallable.success) { return zc::none; }
        return PendingFunctionShape{ParameterReferenceReturn{HirParameterReferenceExpression{
            HirNodeId(), returnedParameter.parameter.clone(), closureCallable.success,
            HirValueCategory::Place, closureValueSpan}}};
      }
      if (!isCapturingClosure) {
        auto closureLiteralIndex = facts.literals().indexOf(closureValue);
        if (closureLiteralIndex == zc::none) { return zc::none; }
        size_t closureLiteralSlot = 0;
        ZC_IF_SOME(index, closureLiteralIndex) { closureLiteralSlot = index; }
        const auto& closureLiteralFact = facts.literals().entries()[closureLiteralSlot].value;
        if (closureLiteralFact.node != closureValue ||
            closureLiteralFact.type != closureCallable.success ||
            !spanMatches(closureLiteralFact.sourceSpan, closureValueSpan)) {
          return zc::none;
        }
        return PendingFunctionShape{ScalarLiteralReturn{closureLiteralFact.literal.clone()}};
      }
      // One synthetic by-value environment parameter per capture, keyed from
      // the closure DefinitionKey at ordinary positions 0..N-1 in canonical
      // capture order.
      zc::Vector<identity::CallableParameterKey> environmentKeys;
      for (size_t position = 0; position < orderedCaptureFacts.size(); ++position) {
        auto environmentRecord = identity::CallableParameterIdentityRecord::from(
            closure.key.clone(), identity::CallableParameterPosition::ordinary(position));
        identity::CallableParameterKey environmentKey =
            identity::CallableParameterKey::compute(environmentRecord);
        closureParameters.add(HirParameter{environmentKey.clone(),
                                           orderedCaptureFacts[position]->capturedType,
                                           compactSpan(closure.source)});
        environmentKeys.add(zc::mv(environmentKey));
      }
      if (captureLiteralArithmetic) {
        // One capture plus one integer literal in one arithmetic binary. The
        // binary combines the sole synthetic environment parameter with a
        // constant operand; the arms are emitted in source operand order.
        const ast::NodeId binaryLeft(
            closureTree.node(closureValue).payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId binaryRight(
            closureTree.node(closureValue).payload.words[ast::kBinaryExprRhsWord]);
        auto captureBinaryCallIndex = facts.calls().indexOf(closureValue);
        if (captureBinaryCallIndex == zc::none) { return zc::none; }
        size_t captureBinaryCallSlot = 0;
        ZC_IF_SOME(value, captureBinaryCallIndex) { captureBinaryCallSlot = value; }
        const auto& captureBinaryInvocation =
            facts.calls().entries()[captureBinaryCallSlot].value.invocation;
        if (!captureBinaryInvocation.selected.variant().is<checker::checked::PrimitiveCallable>() ||
            captureBinaryInvocation.arguments.size() != 2 ||
            captureBinaryInvocation.arguments[0].sourceNode != binaryLeft ||
            captureBinaryInvocation.arguments[1].sourceNode != binaryRight ||
            captureBinaryInvocation.receiver != zc::none ||
            captureBinaryInvocation.substitutions != zc::none ||
            captureBinaryInvocation.witnesses != zc::none ||
            captureBinaryInvocation.raises != zc::none ||
            captureBinaryInvocation.successType != closureCallable.success ||
            captureBinaryInvocation.resultType != closureCallable.success) {
          return zc::none;
        }
        const auto captureBinaryOperation = captureBinaryInvocation.selected.variant()
                                                .get<checker::checked::PrimitiveCallable>()
                                                .operation;
        if (!isScalarArithmeticOperation(captureBinaryOperation)) { return zc::none; }
        auto literalIndex = facts.literals().indexOf(captureLiteralNode);
        if (literalIndex == zc::none) { return zc::none; }
        size_t literalSlot = 0;
        ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
        const auto& captureLiteralFact = facts.literals().entries()[literalSlot].value;
        auto literalSpan = compactRange(closureTree.node(captureLiteralNode).range);
        if (captureLiteralFact.node != captureLiteralNode ||
            captureLiteralFact.type != closureCallable.success || literalSpan == zc::none ||
            !spanMatches(captureLiteralFact.sourceSpan, ZC_ASSERT_NONNULL(literalSpan))) {
          return zc::none;
        }
        const ast::NodeId captureLeafNode = capturingLeaves[0].node;
        auto buildCaptureArm = [&](ast::NodeId operand) -> zc::Maybe<PendingConditionalArm> {
          auto operandSpan = compactRange(closureTree.node(operand).range);
          if (operandSpan == zc::none) { return zc::none; }
          if (operand == captureLeafNode) {
            auto reference = HirParameterReferenceExpression{
                HirNodeId(), environmentKeys[capturingLeaves[0].factSlot].clone(),
                closureCallable.success, HirValueCategory::Place, ZC_ASSERT_NONNULL(operandSpan)};
            return PendingConditionalArm{zc::none,
                                         zc::mv(reference),
                                         zc::none,
                                         closureCallable.success,
                                         ZC_ASSERT_NONNULL(operandSpan),
                                         zc::none,
                                         operand};
          }
          return PendingConditionalArm{captureLiteralFact.literal.clone(),
                                       zc::none,
                                       zc::none,
                                       closureCallable.success,
                                       ZC_ASSERT_NONNULL(literalSpan),
                                       zc::none,
                                       captureLiteralNode};
        };
        auto captureLeftArm = buildCaptureArm(binaryLeft);
        auto captureRightArm = buildCaptureArm(binaryRight);
        if (captureLeftArm == zc::none || captureRightArm == zc::none) { return zc::none; }
        return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
            zc::mv(ZC_ASSERT_NONNULL(captureLeftArm)), zc::mv(ZC_ASSERT_NONNULL(captureRightArm)),
            closureCallable.success, closureCallable.success, captureBinaryOperation,
            closureValueSpan, false, closureValue}}};
      }
      if (orderedCaptureFacts.size() == 1) {
        const ast::NodeId leafNode = capturingLeaves[0].node;
        auto leafSpan = compactRange(closureTree.node(leafNode).range);
        if (leafSpan == zc::none) { return zc::none; }
        return PendingFunctionShape{ParameterReferenceReturn{HirParameterReferenceExpression{
            HirNodeId(), environmentKeys[0].clone(), closureCallable.success,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)}}};
      }
      // Two captures: one integer arithmetic binary over the two synthetic
      // environment parameters, riding the parameter-binary comparison shape.
      auto binaryCallIndex = facts.calls().indexOf(closureValue);
      if (binaryCallIndex == zc::none) { return zc::none; }
      size_t binaryCallSlot = 0;
      ZC_IF_SOME(value, binaryCallIndex) { binaryCallSlot = value; }
      const auto& binaryInvocation = facts.calls().entries()[binaryCallSlot].value.invocation;
      if (!binaryInvocation.selected.variant().is<checker::checked::PrimitiveCallable>() ||
          binaryInvocation.arguments.size() != 2 ||
          binaryInvocation.arguments[0].sourceNode != capturingLeaves[0].node ||
          binaryInvocation.arguments[1].sourceNode != capturingLeaves[1].node ||
          binaryInvocation.receiver != zc::none || binaryInvocation.substitutions != zc::none ||
          binaryInvocation.witnesses != zc::none || binaryInvocation.raises != zc::none ||
          binaryInvocation.successType != closureCallable.success ||
          binaryInvocation.resultType != closureCallable.success) {
        return zc::none;
      }
      const auto binaryOperation =
          binaryInvocation.selected.variant().get<checker::checked::PrimitiveCallable>().operation;
      if (!isScalarArithmeticOperation(binaryOperation)) { return zc::none; }
      auto buildArm = [&](const CapturingLeaf& leaf) -> zc::Maybe<PendingConditionalArm> {
        auto leafSpan = compactRange(closureTree.node(leaf.node).range);
        if (leafSpan == zc::none) { return zc::none; }
        auto reference = HirParameterReferenceExpression{
            HirNodeId(), environmentKeys[leaf.factSlot].clone(), closureCallable.success,
            HirValueCategory::Place, ZC_ASSERT_NONNULL(leafSpan)};
        return PendingConditionalArm{zc::none,
                                     zc::mv(reference),
                                     zc::none,
                                     closureCallable.success,
                                     ZC_ASSERT_NONNULL(leafSpan),
                                     zc::none,
                                     leaf.node};
      };
      auto leftArm = buildArm(capturingLeaves[0]);
      auto rightArm = buildArm(capturingLeaves[1]);
      if (leftArm == zc::none || rightArm == zc::none) { return zc::none; }
      return PendingFunctionShape{ComparisonReturn{PendingEqualityCondition{
          zc::mv(ZC_ASSERT_NONNULL(leftArm)), zc::mv(ZC_ASSERT_NONNULL(rightArm)),
          closureCallable.success, closureCallable.success, binaryOperation, closureValueSpan,
          false, closureValue}}};
    }();
    if (closureBodyShapeVariant == zc::none) { return rejectClosureCapability(); }
    zc::Array<uint8_t> closureOrderingKey = closure.key.encode();
    pendingFunctions.add(PendingFunctionDeclaration{
        closure.definition, closure.node, closureCallable.success, zc::mv(closureParameters),
        zc::none, HirVisibility::module(module), HirLinkage::Internal, compactSpan(closure.source),
        closureBodySpan, closureReturnSpan, closureValueSpan, zc::mv(closureOrderingKey),
        hirBodyAnchor, hirReturnAnchor, closureValue, zc::none,
        zc::mv(ZC_ASSERT_NONNULL(closureBodyShapeVariant))});
  }
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail
