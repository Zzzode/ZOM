// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape-internal.h"

namespace zomlang::compiler::hir::detail {

namespace {

// Returns true when the syntactic binary operator is one of the two logical
// short-circuit operators (`&&` / `||`). These produce bool and are admitted
// as conditional conditions alongside the relational comparisons.
bool isLogicalBinaryOperator(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, checker::OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<checker::PrimitiveOperation>()) return false;
    const auto operation = variant.get<checker::PrimitiveOperation>();
    return operation == checker::PrimitiveOperation::LogicalAnd ||
           operation == checker::PrimitiveOperation::LogicalOr;
  }
  return false;
}

}  // namespace

// Classifies one statement as the conditional-return shape: an `if` with block
// branches whose tails each return, either over a bare identifier condition or
// a relational comparison of identifier/scalar-literal operands. Returns none
// for every other statement.
zc::Maybe<FunctionReturnShape> conditionalReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                      ast::NodeId statement,
                                                      zc::Maybe<ast::NodeId> elseOverride) {
  if (!tree.contains(statement) || tree.node(statement).kind != ast::SyntaxKind::IfStmt) {
    return zc::none;
  }
  const auto& ifNode = tree.node(statement);
  const ast::NodeId thenStmt(ifNode.payload.words[ast::kIfStmtThenStmtWord]);
  const ast::NodeId elseStmt(ifNode.payload.words[ast::kIfStmtElseStmtWord]);
  // An if without an else is admitted when the caller supplies the trailing
  // value: `if (c) { return X; } return Y;` behaves exactly like
  // `if (c) { return X; } else { return Y; }`, so the trailing value stands in
  // for the else arm and every downstream carrier sees one shape. An explicit
  // else block always wins over a supplied override.
  const bool hasElseBranch =
      tree.contains(elseStmt) && tree.node(elseStmt).kind == ast::SyntaxKind::BlockStmt;
  if (!tree.contains(thenStmt) || tree.node(thenStmt).kind != ast::SyntaxKind::BlockStmt ||
      (!hasElseBranch && elseOverride == zc::none)) {
    return zc::none;
  }
  auto branchReturnValue = [&](ast::NodeId branch) -> zc::Maybe<ast::NodeId> {
    const auto& branchNode = tree.node(branch);
    const ast::NodeList branchStmts{branchNode.payload.words[ast::kBlockStmtStmtsFirstWord],
                                    branchNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(branchStmts) || branchStmts.empty()) return zc::none;
    auto tail = statementItem(tree, tree.list(branchStmts)[branchStmts.size - 1]);
    if (tail == zc::none) return zc::none;
    ast::NodeId tailStmt;
    ZC_IF_SOME(value, tail) { tailStmt = value; }
    if (tree.node(tailStmt).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
    const ast::NodeId returnValue(tree.node(tailStmt).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(returnValue)) return zc::none;
    return returnValue;
  };
  auto thenValue = branchReturnValue(thenStmt);
  auto elseValue = hasElseBranch ? branchReturnValue(elseStmt) : elseOverride;
  if (thenValue == zc::none || elseValue == zc::none) return zc::none;
  ast::NodeId thenNode;
  ast::NodeId elseNode;
  ZC_IF_SOME(value, thenValue) { thenNode = value; }
  ZC_IF_SOME(value, elseValue) { elseNode = value; }
  const ast::NodeId condition(ifNode.payload.words[ast::kIfStmtCondWord]);
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = statement;
  shape.value = statement;
  shape.isConditional = true;
  shape.condition = condition;
  shape.thenReturnValue = thenNode;
  shape.elseReturnValue = elseNode;
  // Detect the comparison or logical condition: a BinaryExpr for one of the
  // six relational operators or the two logical short-circuit operators whose
  // operands are each an IdentExpr parameter/local reference or a scalar
  // literal, with at least one identifier operand. A bare identifier condition
  // keeps the parameter-reference lowering.
  if (tree.contains(condition) && tree.node(condition).kind == ast::SyntaxKind::BinaryExpr &&
      (isRelationalBinaryOperator(static_cast<ast::BinaryOperatorKind>(
           tree.node(condition).payload.words[ast::kBinaryExprOpWord])) ||
       isLogicalBinaryOperator(static_cast<ast::BinaryOperatorKind>(
           tree.node(condition).payload.words[ast::kBinaryExprOpWord])))) {
    const ast::NodeId left(tree.node(condition).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(tree.node(condition).payload.words[ast::kBinaryExprRhsWord]);
    if (!tree.contains(left) || !tree.contains(right)) return zc::none;
    const bool leftIdent = tree.node(left).kind == ast::SyntaxKind::IdentExpr;
    const bool rightIdent = tree.node(right).kind == ast::SyntaxKind::IdentExpr;
    const bool leftLiteral = isScalarLiteral(tree.node(left).kind);
    const bool rightLiteral = isScalarLiteral(tree.node(right).kind);
    // Classify a one-level nested arithmetic operand: a BinaryExpr with an
    // arithmetic/bitwise operator whose two operands are each an IdentExpr or
    // a scalar literal. The HIR builder synthesizes a leading local binding for
    // the arithmetic result, then compares that local.
    auto classifyNestedArithmetic = [&](ast::NodeId operand, ast::NodeId& leafLeft,
                                        ast::NodeId& leafRight, bool& leafLeftIsLiteral,
                                        bool& leafRightIsLiteral) -> bool {
      if (tree.node(operand).kind != ast::SyntaxKind::BinaryExpr) return false;
      const auto op = static_cast<ast::BinaryOperatorKind>(
          tree.node(operand).payload.words[ast::kBinaryExprOpWord]);
      if (!isArithmeticBinaryOperator(op)) return false;
      const ast::NodeId innerLeft(tree.node(operand).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId innerRight(tree.node(operand).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return false;
      const bool innerLeftIdent = tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool innerRightIdent = tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr;
      const bool innerLeftLiteral = isScalarLiteral(tree.node(innerLeft).kind);
      const bool innerRightLiteral = isScalarLiteral(tree.node(innerRight).kind);
      if ((!innerLeftIdent && !innerLeftLiteral) || (!innerRightIdent && !innerRightLiteral)) {
        return false;
      }
      leafLeft = innerLeft;
      leafRight = innerRight;
      leafLeftIsLiteral = innerLeftLiteral;
      leafRightIsLiteral = innerRightLiteral;
      return true;
    };
    ast::NodeId nestedLeft;
    ast::NodeId nestedRight;
    bool nestedLeftIsLiteral = false;
    bool nestedRightIsLiteral = false;
    const bool leftIsNestedArithmetic =
        !leftIdent && !leftLiteral &&
        classifyNestedArithmetic(left, nestedLeft, nestedRight, nestedLeftIsLiteral,
                                 nestedRightIsLiteral);
    const bool rightIsNestedArithmetic =
        !rightIdent && !rightLiteral && !leftIsNestedArithmetic &&
        classifyNestedArithmetic(right, nestedLeft, nestedRight, nestedLeftIsLiteral,
                                 nestedRightIsLiteral);
    if ((!leftIdent && !leftLiteral && !leftIsNestedArithmetic) ||
        (!rightIdent && !rightLiteral && !rightIsNestedArithmetic)) {
      return zc::none;
    }
    shape.conditionIsEquality = true;
    shape.conditionLeft = left;
    shape.conditionRight = right;
    shape.conditionLeftIsLiteral = !leftIdent && !leftIsNestedArithmetic;
    shape.conditionRightIsLiteral = !rightIdent && !rightIsNestedArithmetic;
    if (leftIsNestedArithmetic || rightIsNestedArithmetic) {
      shape.conditionLeftIsNestedArithmetic = leftIsNestedArithmetic;
      shape.conditionRightIsNestedArithmetic = rightIsNestedArithmetic;
      shape.nestedArithmeticLeft = nestedLeft;
      shape.nestedArithmeticRight = nestedRight;
      shape.nestedArithmeticLeftIsLiteral = nestedLeftIsLiteral;
      shape.nestedArithmeticRightIsLiteral = nestedRightIsLiteral;
    }
  } else if (tree.contains(condition) &&
             tree.node(condition).kind == ast::SyntaxKind::UnaryExpression) {
    // Detect the unary `!x` condition: a UnaryExpression with the LogicalNot
    // operator whose operand is an IdentExpr parameter/local reference or a
    // scalar literal. The HIR builder desugars `!x` to `x == false`, reusing
    // the comparison condition path.
    const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
        tree.node(condition).payload.words[ast::kUnaryExpressionOpWord]);
    if (unaryOp == ast::UnaryOperatorKind::LogicalNot) {
      const ast::NodeId operand(
          tree.node(condition).payload.words[ast::kUnaryExpressionOperandWord]);
      if (tree.contains(operand)) {
        const bool operandIdent = tree.node(operand).kind == ast::SyntaxKind::IdentExpr;
        const bool operandLiteral = isScalarLiteral(tree.node(operand).kind);
        if (operandIdent || operandLiteral) {
          shape.conditionIsUnary = true;
          shape.conditionUnaryOperand = operand;
          shape.conditionUnaryOperandIsLiteral = operandLiteral;
        }
      }
    }
  } else if (tree.contains(condition) && tree.node(condition).kind == ast::SyntaxKind::IdentExpr) {
    // A bare bool identifier condition (a parameter or local reference). The
    // HIR builder desugars it to `c == true`, reusing the comparison path.
    shape.conditionIsBoolReference = true;
  } else if (tree.contains(condition) &&
             tree.node(condition).kind == ast::SyntaxKind::BoolLiteral) {
    // A bare bool literal condition. The builder desugars it to
    // `<literal> == true`, so `if (true)` takes the then-arm and `if (false)`
    // the else-arm through the ordinary constant fold.
    shape.conditionIsBoolLiteral = true;
  } else if (tree.contains(condition) &&
             tree.node(condition).kind == ast::SyntaxKind::CallExpression) {
    // A direct call condition: the callee is an IdentExpr naming a free
    // function and every argument is a scalar literal or an identifier. The
    // body checker verifies the call returns bool; the HIR builder resolves
    // the checked call fact and lowers the call result as the conditional
    // discriminant.
    const ast::NodeId callee(tree.node(condition).payload.words[ast::kCallExpressionCalleeWord]);
    if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    const ast::NodeList arguments{
        tree.node(condition).payload.words[ast::kCallExpressionArgsFirstWord],
        tree.node(condition).payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!tree.contains(arguments)) return zc::none;
    for (const auto argument : tree.list(arguments)) {
      if (!tree.contains(argument)) return zc::none;
      if (tree.node(argument).kind != ast::SyntaxKind::IdentExpr &&
          !isScalarLiteral(tree.node(argument).kind)) {
        return zc::none;
      }
    }
    shape.conditionIsCall = true;
  }
  // A condition none of the classifications above recognizes (most commonly a
  // bare `true` / `false` literal) carries no carrier downstream: the builder
  // requires exactly one condition flag to be set. Leaving it claimed would
  // reach that requirement as an invariant failure, so decline here and let the
  // definition drain as the per-definition capability code instead.
  if (!shape.conditionIsEquality && !shape.conditionIsUnary && !shape.conditionIsBoolReference &&
      !shape.conditionIsBoolLiteral && !shape.conditionIsCall) {
    return zc::none;
  }
  return shape;
}

namespace {

// One admitted arm value: a scalar literal, a bare identifier (parameter or
// local reference), or a one-level scalar arithmetic/comparison binary whose
// two leaf operands are each an identifier or a scalar literal. This is the
// value contract the leading-local conditional carrier resolves for its arms.
bool isLeadingLocalArmValue(const ast::Tree& tree, ast::NodeId armValue) {
  if (!tree.contains(armValue)) return false;
  if (isScalarLiteral(tree.node(armValue).kind)) return true;
  if (tree.node(armValue).kind == ast::SyntaxKind::IdentExpr) return true;
  if (tree.node(armValue).kind != ast::SyntaxKind::BinaryExpr) return false;
  const auto op = static_cast<ast::BinaryOperatorKind>(
      tree.node(armValue).payload.words[ast::kBinaryExprOpWord]);
  if (!isArithmeticBinaryOperator(op) && !isRelationalBinaryOperator(op)) return false;
  const ast::NodeId left(tree.node(armValue).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(armValue).payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return false;
  auto isLeaf = [&](ast::NodeId leaf) -> bool {
    return tree.node(leaf).kind == ast::SyntaxKind::IdentExpr ||
           isScalarLiteral(tree.node(leaf).kind);
  };
  return isLeaf(left) && isLeaf(right);
}

// One admitted match arm body: the arm's tail `return` and its leading `let`
// bindings. A multi-statement arm block is admitted only when every statement
// before the tail return is a `let id: T = <initializer>;` whose initializer is
// a scalar literal, a parameter reference, or a reference to an earlier binding
// in the same arm. Every other statement keeps the arm unsupported.
struct MatchArmBody final {
  ast::NodeId returnStatement;
  zc::Vector<SequentialLocalBinding> bindings;
};

// Classifies one match arm body. A bare `return` statement has no bindings; a
// block is admitted when its statements are K leading let bindings followed by
// one tail return. Returns none for any other shape.
zc::Maybe<MatchArmBody> matchArmBody(const ast::Tree& tree, ast::NodeId armBody) {
  if (!tree.contains(armBody)) return zc::none;
  if (tree.node(armBody).kind == ast::SyntaxKind::ReturnStmt) {
    return MatchArmBody{armBody, zc::Vector<SequentialLocalBinding>()};
  }
  if (tree.node(armBody).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const ast::NodeList stmts{tree.node(armBody).payload.words[ast::kBlockStmtStmtsFirstWord],
                            tree.node(armBody).payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(stmts) || stmts.size == 0) return zc::none;
  MatchArmBody body{};
  const size_t bindingCount = stmts.size - 1;
  for (size_t index = 0; index < bindingCount; ++index) {
    auto declaratorNode = localDeclarator(tree, tree.list(stmts)[index]);
    if (declaratorNode == zc::none) return zc::none;
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorNode) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    SequentialInitializerKind kind;
    size_t referencedLocal = 0;
    if (isScalarLiteral(tree.node(initializer).kind)) {
      kind = SequentialInitializerKind::Literal;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
      kind = SequentialInitializerKind::ParameterReference;
      for (size_t earlier = 0; earlier < index; ++earlier) {
        if (matchesLocalReference(tree, body.bindings[earlier].pattern, initializer)) {
          kind = SequentialInitializerKind::LocalReference;
          referencedLocal = earlier;
          break;
        }
      }
    } else {
      return zc::none;
    }
    body.bindings.add(SequentialLocalBinding{
        declarator, pattern, initializer, kind, referencedLocal, zc::none, zc::none, zc::none,
        zc::none, ast::NodeId(), false, 0, ast::NodeId(), ast::NodeId(), ast::NodeId()});
  }
  auto item = statementItem(tree, tree.list(stmts)[bindingCount]);
  if (item == zc::none) return zc::none;
  ast::NodeId tail;
  ZC_IF_SOME(value, item) { tail = value; }
  if (tree.node(tail).kind != ast::SyntaxKind::ReturnStmt) return zc::none;
  body.returnStatement = tail;
  return body;
}

// Classifies one statement as the match-return shape: a match whose
// scrutinee is a bare identifier (a bool, integer, or enum parameter
// reference) and whose arms each tail-return a scalar literal. A bool match
// has one arm for `true` and one for `false`, or one literal arm plus a
// `default` (wildcard) arm covering the remaining bool value; it reuses the
// conditional fields (`condition`, `thenReturnValue`, `elseReturnValue`) so
// the HIR builder lowers it through the bare-parameter conditional path. An
// integer match has one or more integer-literal arms plus a `default` arm
// covering the open integer domain; a single literal arm sets `isMatchEquality`
// and carries the pattern literal node so the HIR builder synthesizes
// `scrutinee == literal` through the equality conditional path, while two or
// more literal arms set `isMatchChainedEquality` and carry all literal nodes
// and return values for a chained conditional. An enum match has N (>= 2)
// unit-variant pattern arms on the closed enum domain; two arms route through
// the equality path and three or more through the chained path with the last
// arm as the else branch. Returns none for every other statement.
zc::Maybe<FunctionReturnShape> matchReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                ast::NodeId statement) {
  if (!tree.contains(statement) || tree.node(statement).kind != ast::SyntaxKind::MatchStmt) {
    return zc::none;
  }
  const auto& matchNode = tree.node(statement);
  const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchStmtScrutineeWord]);
  if (!tree.contains(scrutinee) || tree.node(scrutinee).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                           matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
  if (!tree.contains(arms) || arms.size < 2) return zc::none;
  zc::Maybe<ast::NodeId> trueValue;
  zc::Maybe<ast::NodeId> falseValue;
  zc::Maybe<ast::NodeId> defaultValue;
  bool sawDefault = false;
  zc::Vector<ast::NodeId> intLiteralNodes;
  zc::Vector<ast::NodeId> intLiteralValues;
  zc::Maybe<ast::NodeId> guardNode;
  bool sawEnumPattern = false;
  zc::Vector<ast::NodeId> enumPatternNodes;
  zc::Vector<ast::NodeId> enumReturnValues;
  // Destructure (tuple-variant) pattern tracking. When any arm carries a
  // tuple-variant pattern, every arm must be one; the IdentifierPattern node
  // inside each pattern's single-arg payload is recorded for the builder.
  bool sawDestructurePattern = false;
  zc::Vector<ast::NodeId> destructureBindings;
  // True when at least one arm body leads with `let` bindings. The match then
  // lowers through the leading-local conditional carrier, and every arm value
  // follows the leading-local arm contract. The decision is made before the
  // arm walk so both arms are classified by one symmetric rule.
  bool sawArmBindings = false;
  for (size_t index = 0; index < arms.size; ++index) {
    const ast::NodeId armId = tree.list(arms)[index];
    if (!tree.contains(armId)) return zc::none;
    auto probe =
        matchArmBody(tree, ast::NodeId(tree.node(armId).payload.words[ast::kMatchArmStmtBodyWord]));
    if (probe != zc::none && ZC_ASSERT_NONNULL(probe).bindings.size() != 0) {
      sawArmBindings = true;
    }
  }
  for (size_t index = 0; index < arms.size; ++index) {
    const ast::NodeId armId = tree.list(arms)[index];
    if (!tree.contains(armId)) return zc::none;
    const auto& arm = tree.node(armId);
    if (arm.kind != ast::SyntaxKind::MatchArmStmt) return zc::none;
    const ast::NodeId guard(arm.payload.words[ast::kMatchArmStmtGuardWord]);
    const bool hasGuard = tree.contains(guard);
    const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
    if (!tree.contains(pattern)) return zc::none;
    // A literal pattern carries its bool value explicitly or its integer
    // literal node; a wildcard (default) arm covers the remaining domain and
    // is assigned after both arms are read.
    bool isLiteral = false;
    bool literalValue = false;
    bool isIntLiteral = false;
    if (tree.node(pattern).kind == ast::SyntaxKind::LiteralPattern) {
      const ast::NodeId literal(tree.node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
      if (!tree.contains(literal)) return zc::none;
      if (tree.node(literal).kind == ast::SyntaxKind::BoolLiteral) {
        if (intLiteralNodes.size() > 0) return zc::none;
        isLiteral = true;
        literalValue = tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0;
      } else if (tree.node(literal).kind == ast::SyntaxKind::IntLiteral) {
        if (sawDefault) return zc::none;
        isIntLiteral = true;
        intLiteralNodes.add(literal);
      } else {
        return zc::none;
      }
    } else if (tree.node(pattern).kind == ast::SyntaxKind::WildcardPattern) {
      if (sawDefault) return zc::none;
      sawDefault = true;
    } else if (tree.node(pattern).kind == ast::SyntaxKind::EnumPattern) {
      // An enum variant pattern. Unit-variant patterns (e.g., `Color::Red`)
      // lower to the equality conditional path; the variant discriminant is
      // read from the checker's literal fact by the builder. Tuple-variant
      // patterns (e.g., `Result::Ok(v)`) carry payload bindings that require
      // downcast + field extraction; the IdentifierPattern inside the single
      // payload arg is recorded for the builder. Mixing unit and tuple
      // variants in one match is rejected.
      const uint32_t argsSize = tree.node(pattern).payload.words[ast::kEnumPatternArgsSizeWord];
      const bool isTupleVariant = argsSize != 0;
      if (isTupleVariant) {
        if (sawEnumPattern && !sawDestructurePattern) return zc::none;
        if (argsSize != 1) return zc::none;
        const ast::NodeList args{tree.node(pattern).payload.words[ast::kEnumPatternArgsFirstWord],
                                 argsSize};
        if (!tree.contains(args) || args.size != 1) return zc::none;
        const ast::NodeId binding = tree.list(args)[0];
        if (!tree.contains(binding) ||
            tree.node(binding).kind != ast::SyntaxKind::IdentifierPattern) {
          return zc::none;
        }
        sawDestructurePattern = true;
        destructureBindings.add(binding);
      } else {
        if (sawDestructurePattern) return zc::none;
      }
      if (intLiteralNodes.size() > 0 || sawDefault) return zc::none;
      sawEnumPattern = true;
      enumPatternNodes.add(pattern);
    } else {
      return zc::none;
    }
    // A guard is admitted only on the true arm of a bool match. The guard must
    // be a single binary expression whose one operand is a bare identifier and
    // whose other operand is a scalar literal. The HIR builder lowers the
    // match to a conjunctive condition (scrutinee AND guard) keeping the
    // four-block diamond CFG.
    if (hasGuard) {
      if (isIntLiteral || !isLiteral || !literalValue || guardNode != zc::none) { return zc::none; }
      if (tree.node(guard).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
      const ast::NodeId guardLeft(tree.node(guard).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId guardRight(tree.node(guard).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(guardLeft) || !tree.contains(guardRight)) return zc::none;
      const bool leftIdent = tree.node(guardLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool rightIdent = tree.node(guardRight).kind == ast::SyntaxKind::IdentExpr;
      if (leftIdent == rightIdent) return zc::none;
      const ast::NodeId guardLiteral = leftIdent ? guardRight : guardLeft;
      if (!isScalarLiteral(tree.node(guardLiteral).kind)) return zc::none;
      guardNode = guard;
    }
    const ast::NodeId armBody(arm.payload.words[ast::kMatchArmStmtBodyWord]);
    auto classifiedBody = matchArmBody(tree, armBody);
    if (classifiedBody == zc::none) return zc::none;
    MatchArmBody armBodyValue = zc::mv(classifiedBody).orDefault(MatchArmBody{});
    if (armBodyValue.bindings.size() != 0) {
      // A multi-statement arm hoists its leading let bindings to the
      // leading-local conditional carrier. That carrier resolves each binding
      // against the arm's own bindings and the function parameters, so the
      // hoist is admitted only for the bool-match shape (a guard left-folds
      // the scrutinee, which the hoisted bindings cannot precede).
      if (sawEnumPattern || sawDestructurePattern || isIntLiteral || hasGuard || !sawArmBindings) {
        return zc::none;
      }
    }
    const ast::NodeId returnStmt = armBodyValue.returnStatement;
    const ast::NodeId returnValue(tree.node(returnStmt).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(returnValue)) { return zc::none; }
    // Destructure arms return the pattern binding directly (an IdentExpr);
    // unit-variant and literal arms return scalar literals. Once any arm hoists
    // leading bindings, every arm is admitted by the leading-local arm
    // contract, which strictly contains the scalar-literal contract.
    const bool isDestructureArm = sawDestructurePattern;
    if (isDestructureArm) {
      if (tree.node(returnValue).kind != ast::SyntaxKind::IdentExpr) { return zc::none; }
    } else if (sawArmBindings) {
      if (!isLeadingLocalArmValue(tree, returnValue)) { return zc::none; }
    } else {
      if (!isScalarLiteral(tree.node(returnValue).kind)) { return zc::none; }
    }
    if (isIntLiteral) {
      intLiteralValues.add(returnValue);
    } else if (isLiteral) {
      if (literalValue) {
        if (trueValue != zc::none) return zc::none;
        trueValue = returnValue;
      } else {
        if (falseValue != zc::none) return zc::none;
        falseValue = returnValue;
      }
    } else if (sawEnumPattern) {
      enumReturnValues.add(returnValue);
    } else {
      defaultValue = returnValue;
    }
  }
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = statement;
  shape.value = statement;
  shape.isConditional = true;
  shape.isMatchReturn = true;
  shape.matchHasDefaultArm = sawDefault;
  shape.condition = scrutinee;
  shape.matchStatement = statement;
  shape.matchArmHasBindings = sawArmBindings;
  if (sawArmBindings) {
    // The hoisted form lowers through the leading-local conditional carrier,
    // which classifies a bare bool scrutinee as a bool reference.
    shape.conditionIsBoolReference = true;
  }
  if (sawEnumPattern) {
    // Enum match: N variant pattern arms on a closed enum domain. Two
    // arms lower to the equality conditional path; three or more lower to the
    // chained conditional path with the last arm as the else branch. The HIR
    // builder reads each variant discriminant from the checker's literal fact
    // on the EnumPattern node and synthesizes `scrutinee == discriminant`.
    // When the patterns are tuple-variants, the builder additionally
    // synthesizes downcast + field extraction and binds the payload.
    if (enumPatternNodes.size() < 2 || enumPatternNodes.size() != enumReturnValues.size()) {
      return zc::none;
    }
    if (sawDestructurePattern) {
      if (destructureBindings.size() != enumPatternNodes.size()) { return zc::none; }
      shape.isMatchEnumDestructure = true;
      for (size_t i = 0; i < destructureBindings.size(); ++i) {
        shape.matchDestructureBindings.add(destructureBindings[i]);
      }
    }
    if (enumPatternNodes.size() == 2) {
      shape.isMatchEnum = true;
      shape.isMatchEquality = true;
      shape.matchEqualityLiteral = enumPatternNodes[0];
      shape.conditionIsEquality = true;
      shape.conditionLeft = scrutinee;
      shape.conditionRight = enumPatternNodes[0];
      shape.conditionLeftIsLiteral = false;
      shape.conditionRightIsLiteral = true;
      shape.thenReturnValue = enumReturnValues[0];
      shape.elseReturnValue = enumReturnValues[1];
      return shape;
    }
    // N >= 3: chained conditional path. The first N-1 arms are the chained
    // equality comparisons; the Nth arm is the else branch.
    shape.isMatchEnum = true;
    shape.isMatchChainedEquality = true;
    const size_t chainedCount = enumPatternNodes.size() - 1;
    for (size_t i = 0; i < chainedCount; ++i) {
      shape.matchChainedLiterals.add(enumPatternNodes[i]);
      shape.matchChainedThenValues.add(enumReturnValues[i]);
    }
    shape.matchChainedElseValue = enumReturnValues[chainedCount];
    shape.thenReturnValue = shape.matchChainedThenValues[0];
    shape.elseReturnValue = shape.matchChainedElseValue;
    return shape;
  }
  if (intLiteralNodes.size() > 0) {
    if (!sawDefault || intLiteralValues.size() != intLiteralNodes.size() ||
        defaultValue == zc::none) {
      return zc::none;
    }
    ast::NodeId elseNode;
    ZC_IF_SOME(value, defaultValue) { elseNode = value; }
    if (intLiteralNodes.size() == 1) {
      // Single literal arm plus default: equality conditional path.
      shape.isMatchEquality = true;
      shape.matchEqualityLiteral = intLiteralNodes[0];
      shape.conditionIsEquality = true;
      shape.conditionLeft = scrutinee;
      shape.conditionRight = intLiteralNodes[0];
      shape.conditionLeftIsLiteral = false;
      shape.conditionRightIsLiteral = true;
      shape.thenReturnValue = intLiteralValues[0];
      shape.elseReturnValue = elseNode;
      return shape;
    }
    // Two or more literal arms plus default: chained conditional path.
    shape.isMatchChainedEquality = true;
    shape.matchChainedLiterals = zc::mv(intLiteralNodes);
    shape.matchChainedThenValues = zc::mv(intLiteralValues);
    shape.matchChainedElseValue = elseNode;
    // Populate the shared then/else slots so the conditional setup code can
    // resolve the return type; all arms share the function's return type.
    shape.thenReturnValue = shape.matchChainedThenValues[0];
    shape.elseReturnValue = elseNode;
    return shape;
  }
  // Assign the default arm to the missing bool value.
  if (sawDefault) {
    if (trueValue != zc::none && falseValue == zc::none) {
      falseValue = defaultValue;
    } else if (falseValue != zc::none && trueValue == zc::none) {
      trueValue = defaultValue;
    } else {
      return zc::none;
    }
  } else if (trueValue == zc::none || falseValue == zc::none) {
    return zc::none;
  }
  // A guard is admitted only when the default arm covers the remaining bool
  // domain, so the conjunctive condition (scrutinee AND guard) is semantically
  // exact: the false arm is the default, and the guard further constrains the
  // true arm. A guard without a default arm would leave the guard-false case
  // uncovered and is rejected here.
  if (guardNode != zc::none && !sawDefault) return zc::none;
  ast::NodeId trueNode;
  ast::NodeId falseNode;
  ZC_IF_SOME(value, trueValue) { trueNode = value; }
  ZC_IF_SOME(value, falseValue) { falseNode = value; }
  shape.thenReturnValue = trueNode;
  shape.elseReturnValue = falseNode;
  ZC_IF_SOME(guard, guardNode) {
    shape.hasMatchGuard = true;
    shape.matchGuard = guard;
  }
  return shape;
}

}  // namespace

zc::Maybe<LeadingLocalConditionalShape> leadingLocalConditionalShape(const ast::Tree& tree,
                                                                     ast::NodeId body) {
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!tree.contains(statements) || statements.size < 1) return zc::none;
  // The tail is the conditional. An early-return body ends with the trailing
  // `return <value>;` instead, so the conditional sits one statement earlier
  // and the leading bindings are everything before it.
  size_t conditionalIndex = statements.size - 1;
  {
    auto tailItemCandidate = statementItem(tree, tree.list(statements)[conditionalIndex]);
    if (tailItemCandidate != zc::none) {
      ast::NodeId tailNode;
      ZC_IF_SOME(value, tailItemCandidate) { tailNode = value; }
      if (tree.node(tailNode).kind == ast::SyntaxKind::ReturnStmt && conditionalIndex > 0) {
        auto earlier = statementItem(tree, tree.list(statements)[conditionalIndex - 1]);
        if (earlier != zc::none) {
          ast::NodeId earlierNode;
          ZC_IF_SOME(value, earlier) { earlierNode = value; }
          if (tree.node(earlierNode).kind == ast::SyntaxKind::IfStmt) {
            conditionalIndex = conditionalIndex - 1;
          }
        }
      }
    }
  }
  const size_t bindingCount = conditionalIndex;
  LeadingLocalConditionalShape shape{};
  shape.body = body;
  for (size_t index = 0; index < bindingCount; ++index) {
    auto declaratorNode = localDeclarator(tree, tree.list(statements)[index]);
    if (declaratorNode == zc::none) return zc::none;
    ast::NodeId declarator;
    ZC_IF_SOME(value, declaratorNode) { declarator = value; }
    const ast::NodeId pattern(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(
        tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    SequentialInitializerKind kind;
    size_t referencedLocal = 0;
    zc::Maybe<SequentialBinaryOperand> leftOperand;
    zc::Maybe<SequentialBinaryOperand> rightOperand;
    if (isScalarLiteral(tree.node(initializer).kind)) {
      kind = SequentialInitializerKind::Literal;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::IdentExpr) {
      kind = SequentialInitializerKind::ParameterReference;
      for (size_t earlier = 0; earlier < index; ++earlier) {
        if (matchesLocalReference(tree, shape.bindings[earlier].pattern, initializer)) {
          kind = SequentialInitializerKind::LocalReference;
          referencedLocal = earlier;
          break;
        }
      }
    } else if (tree.node(initializer).kind == ast::SyntaxKind::BinaryExpr &&
               isPrimitiveBinaryOperator(static_cast<ast::BinaryOperatorKind>(
                   tree.node(initializer).payload.words[ast::kBinaryExprOpWord]))) {
      // A primitive binary operation whose two leaf operands are each a scalar
      // literal, a parameter reference, or a reference to an earlier local.
      // Two-level nesting is unsupported (each leaf is never a binary).
      kind = SequentialInitializerKind::PrimitiveBinary;
      const ast::NodeId binaryLeft(tree.node(initializer).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(initializer).payload.words[ast::kBinaryExprRhsWord]);
      if (!tree.contains(binaryLeft) || !tree.contains(binaryRight)) return zc::none;
      auto classifyLeaf = [&](ast::NodeId operandNode) -> zc::Maybe<SequentialBinaryOperand> {
        if (isScalarLiteral(tree.node(operandNode).kind)) {
          return SequentialBinaryOperand{
              operandNode, SequentialBinaryOperandKind::Literal, 0, zc::none, zc::none, zc::none};
        }
        if (tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) return zc::none;
        for (size_t earlier = 0; earlier < index; ++earlier) {
          if (matchesLocalReference(tree, shape.bindings[earlier].pattern, operandNode)) {
            return SequentialBinaryOperand{operandNode, SequentialBinaryOperandKind::LocalReference,
                                           earlier,     zc::none,
                                           zc::none,    zc::none};
          }
        }
        return SequentialBinaryOperand{operandNode, SequentialBinaryOperandKind::ParameterReference,
                                       0,           zc::none,
                                       zc::none,    zc::none};
      };
      leftOperand = classifyLeaf(binaryLeft);
      rightOperand = classifyLeaf(binaryRight);
      if (leftOperand == zc::none || rightOperand == zc::none) return zc::none;
    } else if (tree.node(initializer).kind == ast::SyntaxKind::UnaryExpression) {
      // This leading-condition carrier can evaluate logical-not of a boolean
      // literal using the checked operand value.
      const auto unaryOp = static_cast<ast::UnaryOperatorKind>(
          tree.node(initializer).payload.words[ast::kUnaryExpressionOpWord]);
      const ast::NodeId unaryOperand(
          tree.node(initializer).payload.words[ast::kUnaryExpressionOperandWord]);
      if (unaryOp != ast::UnaryOperatorKind::LogicalNot || !tree.contains(unaryOperand) ||
          tree.node(unaryOperand).kind != ast::SyntaxKind::BoolLiteral) {
        return zc::none;
      }
      kind = SequentialInitializerKind::LiteralBooleanNot;
    } else {
      return zc::none;
    }
    shape.bindings.add(SequentialLocalBinding{
        declarator, pattern, initializer, kind, referencedLocal, zc::mv(leftOperand),
        zc::mv(rightOperand), zc::none, zc::none, ast::NodeId(), false, 0, ast::NodeId(),
        ast::NodeId(), ast::NodeId()});
  }
  auto tailItem = statementItem(tree, tree.list(statements)[conditionalIndex]);
  if (tailItem == zc::none) return zc::none;
  ast::NodeId tailStatement;
  ZC_IF_SOME(value, tailItem) { tailStatement = value; }
  // The tail is either an explicit-else `if` or a two-arm bool `match`. A
  // match whose arms lead with `let` bindings reuses this carrier: its
  // scrutinee is a bare bool reference and each arm value follows the
  // leading-local arm contract. The arms' own bindings hoist after the body's
  // leading bindings, in arm order, so every initializer resolves against the
  // bindings that precede it.
  ast::NodeId thenValue;
  ast::NodeId elseValue;
  if (tree.node(tailStatement).kind == ast::SyntaxKind::IfStmt) {
    // An early-return body ends with `return <value>;` after the conditional;
    // that value stands in for the missing else arm.
    zc::Maybe<ast::NodeId> elseOverride;
    if (conditionalIndex + 1 < statements.size) {
      auto trailingItem = statementItem(tree, tree.list(statements)[conditionalIndex + 1]);
      if (trailingItem != zc::none) {
        ast::NodeId trailingNode;
        ZC_IF_SOME(value, trailingItem) { trailingNode = value; }
        if (tree.node(trailingNode).kind == ast::SyntaxKind::ReturnStmt) {
          const ast::NodeId trailingValue(
              tree.node(trailingNode).payload.words[ast::kReturnStmtValueWord]);
          if (tree.contains(trailingValue)) { elseOverride = trailingValue; }
        }
      }
    }
    auto conditional = conditionalReturnShape(tree, body, tailStatement, elseOverride);
    if (conditional == zc::none) return zc::none;
    shape.elseOverride = elseOverride;
    const auto& conditionalValue = ZC_ASSERT_NONNULL(conditional);
    if (!conditionalValue.conditionIsEquality && !conditionalValue.conditionIsUnary &&
        !conditionalValue.conditionIsBoolReference && !conditionalValue.conditionIsBoolLiteral) {
      return zc::none;
    }
    thenValue = conditionalValue.thenReturnValue;
    elseValue = conditionalValue.elseReturnValue;
    // A branch block that leads with `let` bindings hoists them ahead of the
    // conditional, exactly as a multi-statement match arm does below. Each
    // branch numbers its own local references from the start of that branch, so
    // shift them by the hoisted prefix length.
    const ast::NodeId thenStmt(tree.node(tailStatement).payload.words[ast::kIfStmtThenStmtWord]);
    const ast::NodeId elseStmt(tree.node(tailStatement).payload.words[ast::kIfStmtElseStmtWord]);
    // An if without an else has no else block to hoist from; its fall-through
    // value is the trailing return, which carries no bindings.
    const bool hasElseBlock =
        tree.contains(elseStmt) && tree.node(elseStmt).kind == ast::SyntaxKind::BlockStmt;
    zc::Vector<ast::NodeId> branchNodes;
    branchNodes.add(thenStmt);
    if (hasElseBlock) { branchNodes.add(elseStmt); }
    for (const ast::NodeId branch : branchNodes) {
      auto branchBody = matchArmBody(tree, branch);
      if (branchBody == zc::none) return zc::none;
      const size_t branchStart = shape.bindings.size();
      for (auto& binding : ZC_ASSERT_NONNULL(branchBody).bindings) {
        SequentialLocalBinding rebased = binding;
        if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
          rebased.referencedLocal = binding.referencedLocal + branchStart;
        }
        shape.bindings.add(zc::mv(rebased));
      }
    }
    // With hoisted bindings present, each branch value is a scalar literal, a
    // bare identifier (parameter or hoisted local), or a one-level binary.
    if (shape.bindings.size() != 0 &&
        (!isLeadingLocalArmValue(tree, thenValue) || !isLeadingLocalArmValue(tree, elseValue))) {
      return zc::none;
    }
  } else if (tree.node(tailStatement).kind == ast::SyntaxKind::MatchStmt) {
    auto matchShape = matchReturnShape(tree, body, tailStatement);
    if (matchShape == zc::none) return zc::none;
    const auto& matchValue = ZC_ASSERT_NONNULL(matchShape);
    if (!matchValue.matchArmHasBindings || !matchValue.isMatchReturn ||
        matchValue.isMatchEquality || matchValue.isMatchChainedEquality || matchValue.isMatchEnum ||
        matchValue.hasMatchGuard) {
      return zc::none;
    }
    thenValue = matchValue.thenReturnValue;
    elseValue = matchValue.elseReturnValue;
    // Hoist each arm's leading bindings in source arm order.
    const ast::NodeList arms{tree.node(tailStatement).payload.words[ast::kMatchStmtArmsFirstWord],
                             tree.node(tailStatement).payload.words[ast::kMatchStmtArmsSizeWord]};
    if (!tree.contains(arms)) return zc::none;
    for (const auto armId : tree.list(arms)) {
      if (!tree.contains(armId) || tree.node(armId).kind != ast::SyntaxKind::MatchArmStmt) {
        return zc::none;
      }
      auto armBody = matchArmBody(
          tree, ast::NodeId(tree.node(armId).payload.words[ast::kMatchArmStmtBodyWord]));
      if (armBody == zc::none) return zc::none;
      // `matchArmBody` numbers each arm's local references from the start of
      // that arm, so shift them by the hoisted prefix length.
      const size_t armStart = shape.bindings.size();
      for (auto& binding : ZC_ASSERT_NONNULL(armBody).bindings) {
        SequentialLocalBinding rebased = binding;
        if (binding.initializerKind == SequentialInitializerKind::LocalReference) {
          rebased.referencedLocal = binding.referencedLocal + armStart;
        }
        shape.bindings.add(zc::mv(rebased));
      }
    }
  } else {
    return zc::none;
  }
  // Each arm value is a scalar literal, a bare identifier (parameter or local
  // reference), or a one-level binary with leaf operands.
  if (!isLeadingLocalArmValue(tree, thenValue) || !isLeadingLocalArmValue(tree, elseValue)) {
    return zc::none;
  }
  shape.tailStatement = tailStatement;
  return shape;
}

zc::Maybe<ClaimedReturnShape> conditionalBodyReturnShape(const ast::Tree& tree, ast::NodeId body,
                                                         const ast::NodeList& statements) {
  if (statements.size == 1) {
    auto conditionalItem = statementItem(tree, tree.list(statements)[0]);
    if (conditionalItem != zc::none) {
      ast::NodeId conditionalStmt;
      ZC_IF_SOME(value, conditionalItem) { conditionalStmt = value; }
      if (tree.node(conditionalStmt).kind == ast::SyntaxKind::IfStmt) {
        auto conditional = conditionalReturnShape(tree, body, conditionalStmt);
        if (conditional != zc::none &&
            (ZC_ASSERT_NONNULL(conditional).conditionLeftIsNestedArithmetic ||
             ZC_ASSERT_NONNULL(conditional).conditionRightIsNestedArithmetic)) {
          // A sole-if with a nested arithmetic comparison operand is routed
          // through the leading-local conditional path: the builder
          // synthesizes one arithmetic binding, then compares that local.
          ZC_ASSERT_NONNULL(conditional).isLeadingLocalConditional = true;
        }
        if (conditional != zc::none && ZC_ASSERT_NONNULL(conditional).conditionIsBoolLiteral) {
          // A sole-if whose condition is a bare bool literal is carried by the
          // leading-local conditional path too: only that path desugars the
          // literal to `<literal> == true`, and the plain conditional path
          // models a condition as a parameter reference.
          ZC_ASSERT_NONNULL(conditional).isLeadingLocalConditional = true;
        }
        return ClaimedReturnShape{zc::mv(conditional)};
      }
      if (tree.node(conditionalStmt).kind == ast::SyntaxKind::MatchStmt) {
        auto matchShape = matchReturnShape(tree, body, conditionalStmt);
        if (matchShape != zc::none && ZC_ASSERT_NONNULL(matchShape).matchArmHasBindings) {
          // An arm leading with `let` bindings reuses the leading-local
          // conditional carrier so those bindings lower as ordinary
          // function-level locals ahead of the synthesized conditional.
          ZC_ASSERT_NONNULL(matchShape).isLeadingLocalConditional = true;
        }
        return ClaimedReturnShape{zc::mv(matchShape)};
      }
    }
  }
  // Leading scalar-local bindings followed by one conditional tail (an
  // explicit-else `if` or a bool `match` whose arms lead with bindings). The
  // conditional shape carries the condition/arm nodes; the leading bindings
  // are derived on demand via leadingLocalConditionalShape.
  {
    auto leading = leadingLocalConditionalShape(tree, body);
    if (leading != zc::none) {
      ast::NodeId tailStatement;
      zc::Maybe<ast::NodeId> elseOverride;
      ZC_IF_SOME(value, leading) {
        tailStatement = value.tailStatement;
        elseOverride = value.elseOverride;
      }
      if (tree.node(tailStatement).kind == ast::SyntaxKind::MatchStmt) {
        auto matchShape = matchReturnShape(tree, body, tailStatement);
        if (matchShape != zc::none) {
          ZC_ASSERT_NONNULL(matchShape).isLeadingLocalConditional = true;
          return ClaimedReturnShape{zc::mv(matchShape)};
        }
      } else {
        auto conditional = conditionalReturnShape(tree, body, tailStatement, elseOverride);
        if (conditional != zc::none) {
          ZC_ASSERT_NONNULL(conditional).isLeadingLocalConditional = true;
          return ClaimedReturnShape{zc::mv(conditional)};
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<FunctionReturnShape> conditionalWriteReturnShape(const ReturnShapeInput& input,
                                                           ast::NodeId middleStmt) {
  const auto& [tree, body, statements, returnNode, value] = input;
  // Conditional-local-write diamond: an initializer-less local binding, a
  // statement-level if/else whose two arms each assign that binding once,
  // and a trailing return of the binding. Bounded structurally here: one
  // declarator with an identifier pattern and a type annotation but no
  // initializer; each arm is a single plain AssignmentExpr whose
  // identifier LHS is the binding; the condition is a bare identifier or a
  // binary comparison. The bounded diamond classification (both writes are
  // Initialize) and mutability are checker decisions.
  const auto& ifNode = tree.node(middleStmt);
  const ast::NodeId ifCond(ifNode.payload.words[ast::kIfStmtCondWord]);
  const ast::NodeId ifThen(ifNode.payload.words[ast::kIfStmtThenStmtWord]);
  const ast::NodeId ifElse(ifNode.payload.words[ast::kIfStmtElseStmtWord]);
  if (!tree.contains(ifCond) || !tree.contains(ifThen) || !tree.contains(ifElse) ||
      tree.node(ifThen).kind != ast::SyntaxKind::BlockStmt ||
      tree.node(ifElse).kind != ast::SyntaxKind::BlockStmt) {
    return zc::none;
  }
  const auto condKind = tree.node(ifCond).kind;
  if (condKind != ast::SyntaxKind::IdentExpr && condKind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  auto leadingItem = statementItem(tree, tree.list(statements)[0]);
  ast::NodeId letNode;
  ZC_IF_SOME(item, leadingItem) { letNode = item; }
  if (leadingItem == zc::none || tree.node(letNode).kind != ast::SyntaxKind::LetStmt) {
    return zc::none;
  }
  const ast::NodeId declarations(tree.node(letNode).payload.words[ast::kLetStmtDeclarationsWord]);
  if (!tree.contains(declarations) ||
      tree.node(declarations).kind != ast::SyntaxKind::VariableDeclaratorList) {
    return zc::none;
  }
  const ast::NodeList declarators{
      tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
      tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
  if (!tree.contains(declarators) || declarators.size != 1) return zc::none;
  const auto declarator = tree.list(declarators)[0];
  if (!tree.contains(declarator) ||
      tree.node(declarator).kind != ast::SyntaxKind::VariableDeclarator) {
    return zc::none;
  }
  const ast::NodeId pattern(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
  const ast::NodeId declaredType(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorTyWord]);
  const ast::NodeId initializer(
      tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
  // The binding must be an identifier pattern with a type annotation. It
  // may be late-initialized (no initializer, so each arm performs the first
  // write) or already initialized (so each arm overwrites). An unannotated
  // binding has no closed declared type for the diamond, so it stays
  // unclaimed.
  if (!tree.contains(pattern) || tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
      !tree.contains(declaredType)) {
    return zc::none;
  }
  const bool overwrites = tree.contains(initializer);
  if (overwrites && !isScalarLiteral(tree.node(initializer).kind)) { return zc::none; }
  const auto targetName = tree.node(pattern).payload.words[ast::kIdentifierPatternNameWord];
  // Inspect one arm block. An empty block is a missing arm (the target is
  // not initialized on that path, the error-preserving ZOM4093 case). A
  // non-empty arm must be exactly one plain assignment to `targetName`.
  struct ArmInfo {
    bool present = false;
    bool missing = false;
    ast::NodeId assignment{};
  };
  auto armAssignment = [&](ast::NodeId blockNode) -> zc::Maybe<ArmInfo> {
    const auto& block = tree.node(blockNode);
    const ast::NodeList armStatements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                      block.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(armStatements)) return zc::none;
    if (armStatements.size == 0) return ArmInfo{false, true, ast::NodeId{}};
    // A present arm is exactly one plain assignment to the target; the
    // checker rejects arm re-writes (ZOM4024) before this recognizer runs.
    if (armStatements.size != 1) return zc::none;
    auto item = statementItem(tree, tree.list(armStatements)[0]);
    ast::NodeId stmt;
    ZC_IF_SOME(value, item) { stmt = value; }
    if (item == zc::none || tree.node(stmt).kind != ast::SyntaxKind::ExpressionStatement) {
      return zc::none;
    }
    const ast::NodeId assignment(
        tree.node(stmt).payload.words[ast::kExpressionStatementExpressionWord]);
    if (!tree.contains(assignment) ||
        tree.node(assignment).kind != ast::SyntaxKind::AssignmentExpr ||
        static_cast<ast::AssignmentOperatorKind>(
            tree.node(assignment).payload.words[ast::kAssignmentExprOpWord]) !=
            ast::AssignmentOperatorKind::Assign) {
      return zc::none;
    }
    const ast::NodeId lhs(tree.node(assignment).payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId rhs(tree.node(assignment).payload.words[ast::kAssignmentExprRhsWord]);
    if (!tree.contains(lhs) || tree.node(lhs).kind != ast::SyntaxKind::IdentExpr ||
        !tree.contains(rhs) ||
        tree.node(lhs).payload.words[ast::kIdentExprNameWord] != targetName) {
      return zc::none;
    }
    return ArmInfo{true, false, assignment};
  };
  auto thenInfo = armAssignment(ifThen);
  auto elseInfo = armAssignment(ifElse);
  if (thenInfo == zc::none || elseInfo == zc::none) return zc::none;
  const ArmInfo& thenArm = ZC_ASSERT_NONNULL(thenInfo);
  const ArmInfo& elseArm = ZC_ASSERT_NONNULL(elseInfo);
  // At least one arm must initialize the target.
  if (!thenArm.present && !elseArm.present) return zc::none;
  if (tree.node(value).kind != ast::SyntaxKind::IdentExpr ||
      tree.node(value).payload.words[ast::kIdentExprNameWord] != targetName) {
    return zc::none;
  }
  FunctionReturnShape shape{};
  shape.body = body;
  shape.returnStatement = returnNode;
  shape.value = value;
  shape.localPattern = pattern;
  shape.localInitializer = overwrites ? zc::Maybe<ast::NodeId>(initializer) : zc::none;
  shape.returnsLocal = true;
  shape.localReference = value;
  shape.isConditionalLocalWrite = true;
  shape.conditionalLocalWriteOverwrites = overwrites;
  shape.conditionalStatement = middleStmt;
  shape.conditionalCondition = ifCond;
  shape.thenArmMissing = thenArm.missing;
  shape.elseArmMissing = elseArm.missing;
  if (thenArm.present) {
    shape.thenAssignment = thenArm.assignment;
    shape.thenValue =
        ast::NodeId(tree.node(thenArm.assignment).payload.words[ast::kAssignmentExprRhsWord]);
  }
  if (elseArm.present) {
    shape.elseAssignment = elseArm.assignment;
    shape.elseValue =
        ast::NodeId(tree.node(elseArm.assignment).payload.words[ast::kAssignmentExprRhsWord]);
  }
  return shape;
}

}  // namespace zomlang::compiler::hir::detail
