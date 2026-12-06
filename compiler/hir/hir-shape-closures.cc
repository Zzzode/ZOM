// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

namespace {

zc::Maybe<FunctionReturnShape> closureAliasCallReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Closure-alias call shape: a leading `let f = fn(..) { .. };` (or
  // paren-arrow lambda) alias for a zero-capture closure followed by
  // `return f(args);`. The alias is read-only name resolution: it has no HIR
  // slot and no initializer node, so the lowered body is just a direct call to
  // the anonymous closure definition. Structural shape only; the checker gates
  // the zero-capture requirement, the full annotation, the argument types, and
  // the admitted carrier set.
  if (statements.size == 2) {
    auto aliasItem = statementItem(tree, tree.list(statements)[0]);
    if (aliasItem != zc::none) {
      ast::NodeId aliasLet;
      ZC_IF_SOME(item, aliasItem) { aliasLet = item; }
      auto aliasDeclarator = localDeclarator(tree, aliasLet);
      if (aliasDeclarator != zc::none && tree.node(aliasLet).kind == ast::SyntaxKind::LetStmt &&
          static_cast<ast::BindingDeclarationKind>(
              tree.node(aliasLet).payload.words[ast::kLetStmtKindWord]) ==
              ast::BindingDeclarationKind::Let) {
        ast::NodeId declarator;
        ZC_IF_SOME(item, aliasDeclarator) { declarator = item; }
        const ast::NodeId aliasPattern(
            tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
        const ast::NodeId aliasInitializer(
            tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
        if (tree.contains(aliasPattern) &&
            tree.node(aliasPattern).kind == ast::SyntaxKind::IdentifierPattern &&
            tree.contains(aliasInitializer) &&
            (tree.node(aliasInitializer).kind == ast::SyntaxKind::FunctionExpression ||
             tree.node(aliasInitializer).kind == ast::SyntaxKind::LambdaExpression) &&
            tree.node(value).kind == ast::SyntaxKind::CallExpression) {
          const ast::NodeId callCallee(
              tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
          const ast::NodeList callTypeArguments{
              tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
              tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
          if (tree.contains(callCallee) &&
              tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
              tree.contains(callTypeArguments) && callTypeArguments.empty() &&
              matchesLocalReference(tree, aliasPattern, callCallee)) {
            FunctionReturnShape shape{};
            shape.body = body;
            shape.returnStatement = returnNode;
            shape.value = value;
            shape.returnsClosureAliasCall = true;
            shape.closureAliasLet = aliasLet;
            shape.closureAliasPattern = aliasPattern;
            shape.closureAliasInitializer = aliasInitializer;
            return shape;
          }
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> capturingClosureAliasReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // RFC 0058 B1/B2 capturing-closure-alias shape: one or two leading
  // scalar-literal-initialized lets, a slotless `let f = fn() -> T { .. };`
  // alias for the closure, and a trailing zero-source-argument `return f();`:
  // `let x: T = <lit>; let f = fn() -> T { return x; }; return f();` or
  // `let a: T = <lit>; let b: T = <lit>; let f = fn() -> T { return a + b; };
  // return f();`. Structural only: the checker capture facts gate admission and
  // the builder reconciles each captured local, the zero source arguments, and
  // the one implicit by-value argument per capture. The closure alias stays
  // slotless.
  if (statements.size == 3 || statements.size == 4) {
    const size_t captureCount = statements.size - 2;
    const size_t aliasStatementIndex = captureCount;
    bool structureMatches = true;
    zc::Vector<FunctionReturnShape::CapturedScalarLocal> capturedLocalShapes;
    ast::NodeId aliasLet;
    ast::NodeId aliasPattern;
    ast::NodeId aliasInitializer;
    for (size_t index = 0; index <= aliasStatementIndex; ++index) {
      auto item = statementItem(tree, tree.list(statements)[index]);
      if (item == zc::none) {
        structureMatches = false;
        break;
      }
      ast::NodeId letNode;
      ZC_IF_SOME(value, item) { letNode = value; }
      auto declarator = localDeclarator(tree, letNode);
      if (declarator == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
          static_cast<ast::BindingDeclarationKind>(
              tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
              ast::BindingDeclarationKind::Let) {
        structureMatches = false;
        break;
      }
      ast::NodeId declaratorNode;
      ZC_IF_SOME(value, declarator) { declaratorNode = value; }
      const ast::NodeId pattern(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer)) {
        structureMatches = false;
        break;
      }
      if (index < aliasStatementIndex) {
        if (!isScalarLiteral(tree.node(initializer).kind)) {
          structureMatches = false;
          break;
        }
        capturedLocalShapes.add(
            FunctionReturnShape::CapturedScalarLocal{letNode, pattern, initializer});
      } else {
        if (tree.node(initializer).kind != ast::SyntaxKind::FunctionExpression &&
            tree.node(initializer).kind != ast::SyntaxKind::LambdaExpression) {
          structureMatches = false;
          break;
        }
        aliasLet = letNode;
        aliasPattern = pattern;
        aliasInitializer = initializer;
      }
    }
    if (structureMatches && tree.node(value).kind == ast::SyntaxKind::CallExpression) {
      const ast::NodeId callCallee(tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList callTypeArguments{
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
      const ast::NodeList callArguments{
          tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
          tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
      if (tree.contains(callCallee) && tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
          tree.contains(callTypeArguments) && callTypeArguments.empty() &&
          tree.contains(callArguments) && callArguments.empty() &&
          matchesLocalReference(tree, aliasPattern, callCallee)) {
        FunctionReturnShape captureShape{};
        captureShape.body = body;
        captureShape.returnStatement = returnNode;
        captureShape.value = value;
        captureShape.returnsCapturingClosureAliasCall = true;
        captureShape.capturedLocals = zc::mv(capturedLocalShapes);
        captureShape.closureAliasLet = aliasLet;
        captureShape.closureAliasPattern = aliasPattern;
        captureShape.closureAliasInitializer = aliasInitializer;
        return captureShape;
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> capturedClosureValueReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // RFC 0057 slice 2 captured closure-value shape: one or two leading
  // scalar-literal-initialized lets captured by value, then a
  // `let f = fn() -> T { .. };` origin, zero or more identifier-copy lets
  // (`let g = f;`), and a trailing zero-source-argument `return g();` through
  // the final pointer slot:
  // `let x: T = <lit>; let f = fn() -> T { return x; }; let g = f; return g();`.
  // Structural only; the checker capture facts and the builder gate admission.
  if (statements.size >= 3) {
    // Walk the let run backwards from the return: zero or more identifier
    // copies, exactly one function-expression origin, then one or two scalar
    // literal lets.
    bool structureMatches = true;
    size_t cursor = statements.size - 2;
    zc::Vector<FunctionReturnShape::ClosureValueCopy> capturedValueCopies;
    ast::NodeId capturedOriginLet;
    ast::NodeId capturedOriginPattern;
    ast::NodeId capturedOriginInitializer;
    while (cursor > 0) {
      auto item = statementItem(tree, tree.list(statements)[cursor]);
      if (item == zc::none) {
        structureMatches = false;
        break;
      }
      ast::NodeId letNode;
      ZC_IF_SOME(value, item) { letNode = value; }
      auto declarator = localDeclarator(tree, letNode);
      if (declarator == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt ||
          static_cast<ast::BindingDeclarationKind>(
              tree.node(letNode).payload.words[ast::kLetStmtKindWord]) !=
              ast::BindingDeclarationKind::Let) {
        structureMatches = false;
        break;
      }
      ast::NodeId declaratorNode;
      ZC_IF_SOME(value, declarator) { declaratorNode = value; }
      const ast::NodeId pattern(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(
          tree.node(declaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer)) {
        structureMatches = false;
        break;
      }
      if (tree.node(initializer).kind == ast::SyntaxKind::FunctionExpression ||
          tree.node(initializer).kind == ast::SyntaxKind::LambdaExpression) {
        capturedOriginLet = letNode;
        capturedOriginPattern = pattern;
        capturedOriginInitializer = initializer;
        break;
      }
      if (tree.node(initializer).kind != ast::SyntaxKind::IdentExpr) {
        structureMatches = false;
        break;
      }
      capturedValueCopies.add(FunctionReturnShape::ClosureValueCopy{letNode, pattern, initializer});
      --cursor;
    }
    if (structureMatches && tree.contains(capturedOriginInitializer)) {
      // Copies were collected from the final slot backwards; reverse to
      // origin-first order and validate each initializer names the previous
      // slot's pattern, starting at the origin pattern.
      zc::Vector<FunctionReturnShape::ClosureValueCopy> orderedCopies;
      for (size_t index = capturedValueCopies.size(); index > 0; --index) {
        orderedCopies.add(capturedValueCopies[index - 1]);
      }
      ast::NodeId expectedPattern = capturedOriginPattern;
      for (const auto& copy : orderedCopies) {
        if (!matchesLocalReference(tree, expectedPattern, copy.initializer)) {
          structureMatches = false;
          break;
        }
        expectedPattern = copy.pattern;
      }
      const size_t originIndex = cursor;
      zc::Vector<FunctionReturnShape::CapturedScalarLocal> capturedLocalShapes;
      if (structureMatches) {
        for (size_t index = 0; index < originIndex; ++index) {
          auto capturedItem = statementItem(tree, tree.list(statements)[index]);
          if (capturedItem == zc::none) {
            structureMatches = false;
            break;
          }
          ast::NodeId capturedLet;
          ZC_IF_SOME(value, capturedItem) { capturedLet = value; }
          auto capturedDeclarator = localDeclarator(tree, capturedLet);
          if (capturedDeclarator == zc::none ||
              tree.node(capturedLet).kind != ast::SyntaxKind::LetStmt ||
              static_cast<ast::BindingDeclarationKind>(
                  tree.node(capturedLet).payload.words[ast::kLetStmtKindWord]) !=
                  ast::BindingDeclarationKind::Let) {
            structureMatches = false;
            break;
          }
          ast::NodeId capturedDeclaratorNode;
          ZC_IF_SOME(value, capturedDeclarator) { capturedDeclaratorNode = value; }
          const ast::NodeId capturedPattern(
              tree.node(capturedDeclaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
          const ast::NodeId capturedInitializer(
              tree.node(capturedDeclaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
          if (!tree.contains(capturedPattern) ||
              tree.node(capturedPattern).kind != ast::SyntaxKind::IdentifierPattern ||
              !tree.contains(capturedInitializer) ||
              !isScalarLiteral(tree.node(capturedInitializer).kind)) {
            structureMatches = false;
            break;
          }
          capturedLocalShapes.add(FunctionReturnShape::CapturedScalarLocal{
              capturedLet, capturedPattern, capturedInitializer});
        }
      }
      if (structureMatches && capturedLocalShapes.size() >= 1 && capturedLocalShapes.size() <= 2 &&
          tree.node(value).kind == ast::SyntaxKind::CallExpression) {
        const ast::NodeId callCallee(
            tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
        const ast::NodeList callTypeArguments{
            tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
            tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
        const ast::NodeList callArguments{
            tree.node(value).payload.words[ast::kCallExpressionArgsFirstWord],
            tree.node(value).payload.words[ast::kCallExpressionArgsSizeWord]};
        const ast::NodeId finalPattern = orderedCopies.size() == 0
                                             ? capturedOriginPattern
                                             : orderedCopies[orderedCopies.size() - 1].pattern;
        // The environment-only forms pass zero source arguments; the mixed
        // one-parameter form passes one scalar-literal declared argument.
        zc::Vector<ast::NodeId> sourceArgumentShapes;
        bool sourceArgumentsMatch =
            tree.contains(callArguments) && (callArguments.empty() || callArguments.size == 1);
        if (sourceArgumentsMatch && callArguments.size == 1) {
          const ast::NodeId soleArgument = tree.list(callArguments)[0];
          if (!tree.contains(soleArgument) || !isScalarLiteral(tree.node(soleArgument).kind)) {
            sourceArgumentsMatch = false;
          } else {
            sourceArgumentShapes.add(soleArgument);
          }
        }
        if (sourceArgumentsMatch) {
          const uint32_t originParamsWord =
              tree.node(capturedOriginInitializer).kind == ast::SyntaxKind::LambdaExpression
                  ? ast::kLambdaExpressionParamsIdWord
                  : ast::kFunctionExpressionParamsIdWord;
          const ast::NodeId originParameterList(
              tree.node(capturedOriginInitializer).payload.words[originParamsWord]);
          if (!tree.contains(originParameterList) ||
              tree.node(originParameterList).kind != ast::SyntaxKind::FunctionParameterList) {
            sourceArgumentsMatch = false;
          } else {
            const ast::NodeList originParameters{
                tree.node(originParameterList)
                    .payload.words[ast::kFunctionParameterListParamsFirstWord],
                tree.node(originParameterList)
                    .payload.words[ast::kFunctionParameterListParamsSizeWord]};
            if (!tree.contains(originParameters) || originParameters.size != callArguments.size) {
              sourceArgumentsMatch = false;
            }
          }
        }
        if (tree.contains(callCallee) && tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
            tree.contains(callTypeArguments) && callTypeArguments.empty() && sourceArgumentsMatch &&
            matchesLocalReference(tree, finalPattern, callCallee)) {
          FunctionReturnShape capturedValueShape{};
          capturedValueShape.body = body;
          capturedValueShape.returnStatement = returnNode;
          capturedValueShape.value = value;
          capturedValueShape.returnsCapturingClosureValueCall = true;
          capturedValueShape.capturedLocals = zc::mv(capturedLocalShapes);
          capturedValueShape.closureValueCallArguments = zc::mv(sourceArgumentShapes);
          capturedValueShape.closureAliasLet = capturedOriginLet;
          capturedValueShape.closureAliasPattern = capturedOriginPattern;
          capturedValueShape.closureAliasInitializer = capturedOriginInitializer;
          capturedValueShape.closureValueCopies = zc::mv(orderedCopies);
          return capturedValueShape;
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> closureValueCopyChainReturnShape(const ReturnShapeInput& input) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Closure-value copy-chain call shape: a leading `let f = fn(..) { .. };`
  // origin for a zero-capture closure, one or more identifier-copy lets
  // (`let g = f;`), and a trailing `return g(args);` through the final slot.
  // Every chain statement materializes a HIR local (the origin holds the
  // closure address, each copy holds the previous slot), so the returned call
  // lowers through the function-address/indirect-call value path rather than
  // the slotless direct-call edge. Structural shape only; the checker gates
  // the zero-capture requirement, the alias chain, the argument types, and the
  // admitted carrier set.
  if (statements.size >= 3) {
    const size_t copyCount = statements.size - 2;
    auto originItem = statementItem(tree, tree.list(statements)[0]);
    bool chainMatches = false;
    zc::Vector<FunctionReturnShape::ClosureValueCopy> copyShapes;
    ast::NodeId chainLet;
    ast::NodeId chainPattern;
    ast::NodeId chainInitializer;
    if (originItem != zc::none) {
      ast::NodeId originLet;
      ZC_IF_SOME(item, originItem) { originLet = item; }
      const auto originDeclaratorMaybe = localDeclarator(tree, originLet);
      if (originDeclaratorMaybe != zc::none &&
          tree.node(originLet).kind == ast::SyntaxKind::LetStmt &&
          static_cast<ast::BindingDeclarationKind>(
              tree.node(originLet).payload.words[ast::kLetStmtKindWord]) ==
              ast::BindingDeclarationKind::Let) {
        ast::NodeId originDeclarator;
        ZC_IF_SOME(item, originDeclaratorMaybe) { originDeclarator = item; }
        const ast::NodeId originPattern(
            tree.node(originDeclarator).payload.words[ast::kVariableDeclaratorPatternWord]);
        const ast::NodeId originInitializer(
            tree.node(originDeclarator).payload.words[ast::kVariableDeclaratorInitWord]);
        if (tree.contains(originPattern) &&
            tree.node(originPattern).kind == ast::SyntaxKind::IdentifierPattern &&
            tree.contains(originInitializer) &&
            (tree.node(originInitializer).kind == ast::SyntaxKind::FunctionExpression ||
             tree.node(originInitializer).kind == ast::SyntaxKind::LambdaExpression)) {
          ast::NodeId previousPattern = originPattern;
          bool copiesMatch = true;
          for (size_t index = 0; index < copyCount; ++index) {
            auto copyItem = statementItem(tree, tree.list(statements)[index + 1]);
            if (copyItem == zc::none) {
              copiesMatch = false;
              break;
            }
            ast::NodeId copyLet;
            ZC_IF_SOME(item, copyItem) { copyLet = item; }
            auto copyDeclarator = localDeclarator(tree, copyLet);
            if (copyDeclarator == zc::none || tree.node(copyLet).kind != ast::SyntaxKind::LetStmt ||
                static_cast<ast::BindingDeclarationKind>(
                    tree.node(copyLet).payload.words[ast::kLetStmtKindWord]) !=
                    ast::BindingDeclarationKind::Let) {
              copiesMatch = false;
              break;
            }
            ast::NodeId copyDeclaratorNode;
            ZC_IF_SOME(item, copyDeclarator) { copyDeclaratorNode = item; }
            const ast::NodeId copyPattern(
                tree.node(copyDeclaratorNode).payload.words[ast::kVariableDeclaratorPatternWord]);
            const ast::NodeId copyInitializer(
                tree.node(copyDeclaratorNode).payload.words[ast::kVariableDeclaratorInitWord]);
            if (!tree.contains(copyPattern) ||
                tree.node(copyPattern).kind != ast::SyntaxKind::IdentifierPattern ||
                !tree.contains(copyInitializer) ||
                tree.node(copyInitializer).kind != ast::SyntaxKind::IdentExpr ||
                !matchesLocalReference(tree, previousPattern, copyInitializer)) {
              copiesMatch = false;
              break;
            }
            copyShapes.add(
                FunctionReturnShape::ClosureValueCopy{copyLet, copyPattern, copyInitializer});
            previousPattern = copyPattern;
          }
          if (copiesMatch && tree.node(value).kind == ast::SyntaxKind::CallExpression) {
            const ast::NodeId callCallee(
                tree.node(value).payload.words[ast::kCallExpressionCalleeWord]);
            const ast::NodeList callTypeArguments{
                tree.node(value).payload.words[ast::kCallExpressionTypeArgsFirstWord],
                tree.node(value).payload.words[ast::kCallExpressionTypeArgsSizeWord]};
            if (tree.contains(callCallee) &&
                tree.node(callCallee).kind == ast::SyntaxKind::IdentExpr &&
                tree.contains(callTypeArguments) && callTypeArguments.empty() &&
                matchesLocalReference(tree, previousPattern, callCallee)) {
              chainMatches = true;
              chainLet = originLet;
              chainPattern = originPattern;
              chainInitializer = originInitializer;
            }
          }
        }
      }
    }
    if (chainMatches) {
      FunctionReturnShape shape{};
      shape.body = body;
      shape.returnStatement = returnNode;
      shape.value = value;
      shape.returnsClosureValueCall = true;
      shape.closureAliasLet = chainLet;
      shape.closureAliasPattern = chainPattern;
      shape.closureAliasInitializer = chainInitializer;
      shape.closureValueCopies = zc::mv(copyShapes);
      return shape;
    }
  }
  return zc::none;
}

}  // namespace

zc::Maybe<FunctionReturnShape> closureCallReturnShape(const ReturnShapeInput& input) {
  if (auto shape = closureAliasCallReturnShape(input); shape != zc::none) return shape;
  if (auto shape = capturingClosureAliasReturnShape(input); shape != zc::none) return shape;
  if (auto shape = capturedClosureValueReturnShape(input); shape != zc::none) return shape;
  return closureValueCopyChainReturnShape(input);
}

// Recognizes the combined spawn-join body and returns its FunctionReturnShape.
// Tree-only structural check; the seed statement is optional:
//   [let seed = <initializer>;]
//   let handle = spawn <call>;
//   let answer = handle.join();
//   return answer;
// The zero-modifier call-form spawn contract, the spawn argument form (literal,
// parameter, or owner local), and the Move-self join contract are enforced by
// the checker facts and the HIR builder; here the coarse node kinds only claim
// the layout.
zc::Maybe<FunctionReturnShape> combinedTaskSpawnJoinShape(const ast::Tree& tree, ast::NodeId body,
                                                          const ast::NodeList& statements) {
  if (statements.size != 3 && statements.size != 4) return zc::none;
  const size_t base = statements.size == 4 ? 1 : 0;
  zc::Vector<ast::NodeId> letNodes;
  for (size_t index = 0; index < base + 2; ++index) {
    auto item = statementItem(tree, tree.list(statements)[index]);
    if (item == zc::none) { return zc::none; }
    ast::NodeId letStatement;
    ZC_IF_SOME(value, item) { letStatement = value; }
    if (tree.node(letStatement).kind != ast::SyntaxKind::LetStmt) { return zc::none; }
    auto declarator = localDeclarator(tree, letStatement);
    if (declarator == zc::none) { return zc::none; }
    letNodes.add(ZC_ASSERT_NONNULL(declarator));
  }
  auto returnItem = statementItem(tree, tree.list(statements)[base + 2]);
  if (returnItem == zc::none) { return zc::none; }
  ast::NodeId returnStatement;
  ZC_IF_SOME(value, returnItem) { returnStatement = value; }
  if (tree.node(returnStatement).kind != ast::SyntaxKind::ReturnStmt) { return zc::none; }
  const ast::NodeId returnValue(
      tree.node(returnStatement).payload.words[ast::kReturnStmtValueWord]);
  if (!tree.contains(returnValue) || tree.node(returnValue).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }

  const auto initializerOf = [&](ast::NodeId declarator) -> ast::NodeId {
    return ast::NodeId(tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
  };
  const ast::NodeId spawnInit = initializerOf(letNodes[base]);
  const ast::NodeId joinInit = initializerOf(letNodes[base + 1]);
  if (!tree.contains(spawnInit) || tree.node(spawnInit).kind != ast::SyntaxKind::SpawnExpression) {
    return zc::none;
  }
  if (!tree.contains(joinInit) || tree.node(joinInit).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  // The join initializer's callee must be a dot member access on the spawn
  // handle binding, and the trailing return must read the answer binding.
  const ast::NodeId joinCallee(tree.node(joinInit).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(joinCallee) ||
      tree.node(joinCallee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& joinMember = tree.node(joinCallee);
  if (static_cast<ast::MemberAccessKind>(
          joinMember.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId joinReceiver(joinMember.payload.words[ast::kMemberExpressionObjectWord]);
  const ast::NodeId handlePattern(
      tree.node(letNodes[base]).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId answerPattern(
      tree.node(letNodes[base + 1]).payload.words[ast::kVariableDeclaratorPatternWord]);
  if (!tree.contains(joinReceiver) || !matchesLocalReference(tree, handlePattern, joinReceiver) ||
      !matchesLocalReference(tree, answerPattern, returnValue)) {
    return zc::none;
  }

  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = returnStatement;
  shape.value = returnValue;
  shape.returnsLocal = true;
  shape.localReference = returnValue;
  shape.isCombinedTaskSpawnJoin = true;
  return shape;
}

}  // namespace zomlang::compiler::hir::detail
