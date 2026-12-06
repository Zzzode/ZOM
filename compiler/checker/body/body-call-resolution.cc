// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

zc::Maybe<identity::SemanticTypeId> referenceSourceType(
    const BodyCheckingInput& input, ast::NodeId source,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  auto local = ownerLocalReferenceType(input, source, nodeTypes);
  if (local != zc::none) return local;
  return callableParameterReferenceType(input, source);
}

zc::Maybe<ReferenceReborrowShape> referenceReborrowShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(node).payload.words[ast::kUnaryExpressionOpWord]);
  if (operation != ast::UnaryOperatorKind::Ref && operation != ast::UnaryOperatorKind::RefMut) {
    return zc::none;
  }
  const ast::NodeId dereference(tree.node(node).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(dereference) ||
      tree.node(dereference).kind != ast::SyntaxKind::UnaryExpression ||
      static_cast<ast::UnaryOperatorKind>(
          tree.node(dereference).payload.words[ast::kUnaryExpressionOpWord]) !=
          ast::UnaryOperatorKind::Deref) {
    return zc::none;
  }
  const ast::NodeId source(tree.node(dereference).payload.words[ast::kUnaryExpressionOperandWord]);
  auto sourceType = referenceSourceType(input, source, nodeTypes);
  if (sourceType == zc::none) return zc::none;
  ZC_IF_SOME(type, sourceType) {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>() ||
        !lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>()) {
      return zc::none;
    }
    const auto& reference =
        lookup.get<type::SemanticTypeLookup>().data().get<type::semantic::ReferenceTypeData>();
    const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                        ? type::semantic::Mutability::Const
                                        : type::semantic::Mutability::Mutable;
    if (reference.mutability != expectedMutability) return zc::none;
    return ReferenceReborrowShape{dereference, source, type, reference.referent};
  }
  ZC_UNREACHABLE
}

zc::Maybe<LocalBorrowShape> localBorrowShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(node).payload.words[ast::kUnaryExpressionOpWord]);
  if (operation != ast::UnaryOperatorKind::Ref && operation != ast::UnaryOperatorKind::RefMut) {
    return zc::none;
  }
  const ast::NodeId operand(tree.node(node).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto binding = resolvedOwnerLocal(input.boundModule.bindings(), operand);
  if (binding == zc::none) return zc::none;
  ZC_IF_SOME(initializer, ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(binding))) {
    if (tree.node(initializer).kind == ast::SyntaxKind::CallExpression &&
        ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                          initializer, &input.importedSignatures) == zc::none &&
        taskJoinInitializerType(input, initializer, nodeTypes) == zc::none) {
      // Borrow lowering requires an explicit storage type for ordinary
      // call-initialized locals.
      return zc::none;
    }
  }
  auto sourceType = ownerLocalReferenceType(input, operand, nodeTypes);
  if (sourceType == zc::none) return zc::none;
  const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                      ? type::semantic::Mutability::Const
                                      : type::semantic::Mutability::Mutable;
  auto canonical = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{expectedMutability, ZC_ASSERT_NONNULL(sourceType)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return LocalBorrowShape{operand, ZC_ASSERT_NONNULL(sourceType),
                          interned.get<type::SemanticTypeInterned>().id, expectedMutability};
}

/// \brief Carrier set admitted by the RFC 0056 monomorphization slices.
///
/// i32 and bool are the stage-4 direct-return/initializer scalar carriers;
/// i64 joins for the same emitted shapes because the LIR and LLVM rails derive
/// every integer width from the semantic carrier.
bool isMonoSliceCarrier(const type::semantic::TypeData& data) {
  if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  return kind == type::semantic::PrimitiveKind::I32 || kind == type::semantic::PrimitiveKind::I64 ||
         kind == type::semantic::PrimitiveKind::Bool;
}

zc::Maybe<const signature::CallableSignature&> sameModuleCallable(const BodyCheckingInput& input,
                                                                  identity::DefId callee) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != callee) continue;
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) return zc::none;
    return semanticSignature.payload.variant().get<signature::CallableSignature>();
  }
  return zc::none;
}

/// \brief Classify one captured read of an enclosing owner local. Returns the
/// admitted capture when the identifier resolves to an initialized, read-only
/// owner-local scalar (i32/bool) with an explicit declared type.
zc::Maybe<AdmittedScalarCapture> classifyCapturedScalar(const BodyCheckingInput& input,
                                                        ast::NodeId valueNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(valueNode) || tree.node(valueNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), valueNode);
  if (binding == zc::none) { return zc::none; }
  const auto targetBinding = ZC_ASSERT_NONNULL(binding);
  // A `let mut` local (including an implicitly mutable for-loop init) is
  // outside the Copy scalar slice.
  if (isMutableOwnerLocal(input.boundModule, valueNode)) { return zc::none; }
  const auto initializer = ownerLocalInitializer(input.boundModule, targetBinding);
  if (initializer == zc::none) { return zc::none; }
  // Only an explicitly annotated scalar local is admitted; inferring the
  // captured type keeps draining until the general capture layout lands.
  auto declared =
      ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                        ZC_ASSERT_NONNULL(initializer), &input.importedSignatures);
  if (declared == zc::none) { return zc::none; }
  const auto capturedType = ZC_ASSERT_NONNULL(declared);
  auto lookup = input.semanticTypes.get(capturedType);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::PrimitiveTypeData>()) { return zc::none; }
  const auto primitiveKind = typeData.get<type::semantic::PrimitiveTypeData>().kind;
  if (primitiveKind != type::semantic::PrimitiveKind::I32 &&
      primitiveKind != type::semantic::PrimitiveKind::Bool) {
    return zc::none;
  }
  return AdmittedScalarCapture{targetBinding, valueNode, capturedType};
}

/// \brief True for an integer arithmetic binary operator admitted in a B2
/// capturing closure body. Comparison and logical operators stay drained.
bool isIntegerArithmeticBinarySyntax(const ast::Tree& tree, ast::NodeId binary) {
  if (!tree.contains(binary) || tree.node(binary).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  auto kind = checker::OperatorKind::fromBinary(static_cast<ast::BinaryOperatorKind>(
      tree.node(binary).payload.words[ast::kBinaryExprOpWord]));
  if (kind == zc::none) { return false; }
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<checker::PrimitiveOperation>()) { return false; }
  switch (variant.get<checker::PrimitiveOperation>()) {
    case checker::PrimitiveOperation::Add:
    case checker::PrimitiveOperation::Sub:
    case checker::PrimitiveOperation::Mul:
    case checker::PrimitiveOperation::Div:
    case checker::PrimitiveOperation::Rem:
    case checker::PrimitiveOperation::Shl:
    case checker::PrimitiveOperation::Shr:
    case checker::PrimitiveOperation::UShr:
    case checker::PrimitiveOperation::BitAnd:
    case checker::PrimitiveOperation::BitOr:
    case checker::PrimitiveOperation::BitXor:
      return true;
    default:
      return false;
  }
}

/// \brief Classifies the flagged RFC 0058 B1/B2 capturing closure.
///
/// Returns the ordered (owner-local declaration preorder) inferred by-value
/// Copy scalar captures for a block-body `fn` expression in one of two
/// admitted shapes:
///
/// 1. Zero declared parameters. The sole body statement returns one captured
///    identifier (`return a;`) or one integer-arithmetic binary whose two
///    leaves are captured identifiers (`return a + b;`, `a + a` admitted with
///    one capture).
/// 2. One declared by-value i32 parameter. The sole body statement returns one
///    integer-arithmetic binary whose leaves are the closure's own declared
///    parameter and one captured identifier in either order (`return n + a;`);
///    exactly one capture is published.
///
/// Every other capture shape (two or more declared parameters, a parameter
/// capture mixed into a zero-parameter closure, the paren-arrow spelling, three
/// or more captures, captured references, moves, mutation, comparisons,
/// nested/non-identifier operands, explicit `use []`, mismatched result type)
/// returns none so the caller keeps the ZOM4099 capability drain.
zc::Maybe<zc::Vector<AdmittedScalarCapture>> admittedScalarCaptureSet(
    const BodyCheckingInput& input, const binder::AnonymousOwnerLocalKey& closureKey,
    ast::NodeId closureNode) {
  const auto& tree = input.boundModule.tree();
  const bool closureIsFunctionExpression =
      tree.node(closureNode).kind == ast::SyntaxKind::FunctionExpression;
  if (!tree.contains(closureNode) ||
      (tree.node(closureNode).kind != ast::SyntaxKind::FunctionExpression &&
       tree.node(closureNode).kind != ast::SyntaxKind::LambdaExpression)) {
    return zc::none;
  }
  const auto& closureExpr = tree.node(closureNode);
  // Generic parameters and an explicit capture clause are outside B2. A
  // paren-arrow lambda has no type-parameter or explicit-capture slot; its
  // raises slot uses the lambda word.
  if (closureIsFunctionExpression &&
      (tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionTypeParamsIdWord])) ||
       tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionCapturesIdWord])) ||
       tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionRaisesTyWord])))) {
    return zc::none;
  }
  if (!closureIsFunctionExpression &&
      tree.contains(ast::NodeId(closureExpr.payload.words[ast::kLambdaExpressionRaisesTyWord]))) {
    return zc::none;
  }
  ast::NodeId valueNode;
  if (closureIsFunctionExpression) {
    const ast::NodeId bodyNode(closureExpr.payload.words[ast::kFunctionExpressionBodyWord]);
    if (!tree.contains(bodyNode) || tree.node(bodyNode).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    const ast::NodeList statements{tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsFirstWord],
                                   tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(statements) || statements.size != 1) { return zc::none; }
    ast::NodeId soleStatement = tree.list(statements)[0];
    // A block statement list holds StatementListItem wrappers; unwrap one level.
    if (tree.contains(soleStatement) &&
        tree.node(soleStatement).kind == ast::SyntaxKind::StatementListItem) {
      soleStatement =
          ast::NodeId(tree.node(soleStatement).payload.words[ast::kStatementListItemItemWord]);
    }
    if (!tree.contains(soleStatement) ||
        tree.node(soleStatement).kind != ast::SyntaxKind::ReturnStmt) {
      return zc::none;
    }
    valueNode = ast::NodeId(tree.node(soleStatement).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(valueNode)) { return zc::none; }
  } else {
    // An expression-body paren-arrow lambda carries its sole yield in the
    // expression-body word with no block body word. The slice-2 expr-body
    // capture forms yield one captured identifier directly, combine two
    // captured identifiers in one integer arithmetic binary, or combine one
    // captured identifier with one integer literal. A binary whose operands
    // name two literals (no capture) or a declared parameter stays rejected.
    const ast::NodeId lambdaBlock(closureExpr.payload.words[ast::kLambdaExpressionBodyWord]);
    valueNode = ast::NodeId(closureExpr.payload.words[ast::kLambdaExpressionExprBodyWord]);
    if (tree.contains(lambdaBlock) || !tree.contains(valueNode)) { return zc::none; }
    if (tree.node(valueNode).kind == ast::SyntaxKind::BinaryExpr) {
      const ast::NodeId lambdaLeft(tree.node(valueNode).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId lambdaRight(tree.node(valueNode).payload.words[ast::kBinaryExprRhsWord]);
      const bool leftIsIdent =
          tree.contains(lambdaLeft) && tree.node(lambdaLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool rightIsIdent =
          tree.contains(lambdaRight) && tree.node(lambdaRight).kind == ast::SyntaxKind::IdentExpr;
      const bool leftIsIntLiteral =
          tree.contains(lambdaLeft) && tree.node(lambdaLeft).kind == ast::SyntaxKind::IntLiteral;
      const bool rightIsIntLiteral =
          tree.contains(lambdaRight) && tree.node(lambdaRight).kind == ast::SyntaxKind::IntLiteral;
      if (!isIntegerArithmeticBinarySyntax(tree, valueNode) ||
          !((leftIsIdent && rightIsIdent) || (leftIsIdent && rightIsIntLiteral) ||
            (leftIsIntLiteral && rightIsIdent))) {
        return zc::none;
      }
    } else if (tree.node(valueNode).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
  }
  // Resolve the closure definition and read its published callable signature
  // before classifying the body leaves so a leaf naming the closure's own
  // parameter is distinguishable from a capture.
  const auto closureDefId = input.boundModule.definitions().closureDefinitionAt(closureNode);
  if (closureDefId == zc::none) { return zc::none; }
  bool signatureAdmitted = false;
  identity::SemanticTypeId resultType{};
  identity::SemanticTypeId soleParameterType{};
  size_t signatureParameterCount = 0;
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != ZC_ASSERT_NONNULL(closureDefId)) { continue; }
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none || callable.raises != zc::none || callable.parameters.size() > 1) {
      return zc::none;
    }
    if (callable.parameters.size() == 1) {
      const auto& parameter = callable.parameters[0];
      if (parameter.mode != signature::ParameterMode::Value) { return zc::none; }
      soleParameterType = parameter.type;
    }
    signatureParameterCount = callable.parameters.size();
    resultType = callable.success;
    signatureAdmitted = true;
    break;
  }
  if (!signatureAdmitted) { return zc::none; }
  auto isI32 = [&](identity::SemanticTypeId type) {
    auto lookup = input.semanticTypes.get(type);
    return lookup.is<type::SemanticTypeLookup>() &&
           lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::PrimitiveTypeData>() &&
           lookup.get<type::SemanticTypeLookup>()
                   .data()
                   .get<type::semantic::PrimitiveTypeData>()
                   .kind == type::semantic::PrimitiveKind::I32;
  };
  if (signatureParameterCount == 1 &&
      (!isI32(soleParameterType) || soleParameterType != resultType || !isI32(resultType))) {
    return zc::none;
  }
  // A closure parameter has no materialized callable-parameter inventory; the
  // binder materializes it on the owner-local rail with a
  // DeclarationDefinitionSite at its FunctionParameterDecl. Build the set of
  // this closure's own parameter declaration nodes so a body leaf is
  // distinguishable from an enclosing-function parameter or a capture.
  zc::Vector<ast::NodeId> closureParameterNodes;
  if (signatureParameterCount == 1) {
    const uint32_t parameterListWord = closureIsFunctionExpression
                                           ? ast::kFunctionExpressionParamsIdWord
                                           : ast::kLambdaExpressionParamsIdWord;
    const ast::NodeId parameterListId(closureExpr.payload.words[parameterListWord]);
    if (!tree.contains(parameterListId) ||
        tree.node(parameterListId).kind != ast::SyntaxKind::FunctionParameterList) {
      return zc::none;
    }
    const ast::NodeList parameterNodes{
        tree.node(parameterListId).payload.words[ast::kFunctionParameterListParamsFirstWord],
        tree.node(parameterListId).payload.words[ast::kFunctionParameterListParamsSizeWord]};
    if (!tree.contains(parameterNodes) || parameterNodes.size != 1) { return zc::none; }
    closureParameterNodes.add(tree.list(parameterNodes)[0]);
  }
  // True when an identifier leaf resolves to this closure's own declared
  // parameter (and not to a parameter of an enclosing function).
  auto namesClosureParameter = [&](ast::NodeId leaf) -> bool {
    if (signatureParameterCount != 1) { return false; }
    auto binding = resolvedOwnerLocal(input.boundModule.bindings(), leaf);
    if (binding == zc::none) { return false; }
    for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != ZC_ASSERT_NONNULL(binding) ||
          !local.site.value().is<binder::DeclarationDefinitionSite>()) {
        continue;
      }
      const auto parameterNode = local.site.value().get<binder::DeclarationDefinitionSite>().node;
      return parameterNode == closureParameterNodes[0];
    }
    return false;
  };
  // Collect the body leaves: one identifier (zero-parameter closures only), or
  // the operands of an integer arithmetic binary. A binary operand is either an
  // identifier leaf (a capture or the declared parameter) or an integer literal
  // operand. The capture-plus-literal form is one identifier capture plus one
  // integer literal; identifier operands are gathered in leafNodes and literal
  // operands are counted in literalOperandCount.
  zc::Vector<ast::NodeId> leafNodes;
  bool bodyIsBinary = false;
  size_t literalOperandCount = 0;
  if (tree.node(valueNode).kind == ast::SyntaxKind::IdentExpr) {
    if (signatureParameterCount != 0) { return zc::none; }
    leafNodes.add(valueNode);
  } else if (tree.node(valueNode).kind == ast::SyntaxKind::BinaryExpr &&
             isIntegerArithmeticBinarySyntax(tree, valueNode)) {
    const ast::NodeId left(tree.node(valueNode).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(tree.node(valueNode).payload.words[ast::kBinaryExprRhsWord]);
    bodyIsBinary = true;
    for (const ast::NodeId operand : {left, right}) {
      if (!tree.contains(operand)) { return zc::none; }
      if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
        leafNodes.add(operand);
      } else if (tree.node(operand).kind == ast::SyntaxKind::IntLiteral) {
        ++literalOperandCount;
      } else {
        return zc::none;
      }
    }
  } else {
    return zc::none;
  }
  // Classify each leaf as either one captured enclosing scalar or, for the
  // one-parameter mixed form, the closure's own declared parameter. A
  // one-parameter closure admits exactly one parameter leaf and one capture
  // leaf (`return n + a;`); a zero-parameter closure admits only captures.
  zc::Vector<AdmittedScalarCapture> captured;
  size_t parameterLeafCount = 0;
  for (const auto leaf : leafNodes) {
    if (namesClosureParameter(leaf)) {
      ++parameterLeafCount;
      continue;
    }
    auto one = classifyCapturedScalar(input, leaf);
    if (one == zc::none) { return zc::none; }
    const auto& candidate = ZC_ASSERT_NONNULL(one);
    bool duplicate = false;
    for (const auto& existing : captured) {
      if (existing.binding == candidate.binding) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) { captured.add(zc::mv(ZC_ASSERT_NONNULL(one))); }
  }
  if (signatureParameterCount == 0) {
    if (parameterLeafCount != 0) { return zc::none; }
    if (literalOperandCount == 0) {
      // Identifier-only body: either one captured identifier or two captures of
      // an arithmetic binary.
      if (captured.size() < 1 || captured.size() > 2) { return zc::none; }
    } else {
      // Capture-plus-literal arithmetic: exactly one identifier capture and one
      // integer literal operand.
      if (literalOperandCount != 1 || leafNodes.size() != 1 || captured.size() != 1) {
        return zc::none;
      }
    }
  } else {
    if (literalOperandCount != 0 || parameterLeafCount != 1 || captured.size() != 1) {
      return zc::none;
    }
  }
  // The capture requirement inventory for this closure must name exactly the
  // classified bindings (one key+target-deduped row per capture).
  size_t requirementCount = 0;
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure != closureKey) { continue; }
    ++requirementCount;
    const auto& target = requirement.key.target.value();
    if (!target.is<binder::OwnerLocalBindingTarget>()) { return zc::none; }
    const auto requiredBinding = target.get<binder::OwnerLocalBindingTarget>().binding;
    bool known = false;
    for (const auto& entry : captured) {
      if (entry.binding == requiredBinding) {
        known = true;
        break;
      }
    }
    if (!known) { return zc::none; }
  }
  if (requirementCount != captured.size()) { return zc::none; }
  // Every captured scalar must have the closure's result type. A binary body is
  // integer arithmetic, so bool captures are admitted only for a bare return.
  for (const auto& entry : captured) {
    if (entry.type != resultType) { return zc::none; }
    if (bodyIsBinary && !isI32(entry.type)) { return zc::none; }
  }
  // Canonical field order: owner-local declaration preorder.
  basic::stableSort(captured.asPtr(), [](const auto& left, const auto& right) {
    return left.binding.index() < right.binding.index();
  });
  return captured;
}

/// \brief Resolves a non-capturing closure literal to its anonymous closure
/// definition and structural function type.
///
/// RFC 0057 slice 1 admits a lambda only when it is fully annotated, has no
/// `raises` clause and no generic parameters, and captures nothing: the body
/// inventory lists no capture requirement for the closure key the binder
/// attached at this lambda node. The anonymous-entity inventory maps the
/// lambda node to that key, and the definition inventory maps the node to the
/// closure DefId whose published signature supplies the function type.
zc::Maybe<ClosureValueShape> closureValueShape(const BodyCheckingInput& input, ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || (tree.node(node).kind != ast::SyntaxKind::LambdaExpression &&
                               tree.node(node).kind != ast::SyntaxKind::FunctionExpression)) {
    return zc::none;
  }
  const auto& closureExpr = tree.node(node);
  const bool isFunctionExpression = closureExpr.kind == ast::SyntaxKind::FunctionExpression;
  // A `fn` function expression may carry generic parameters or an explicit
  // capture clause, both outside slice 1. The paren-arrow lambda has neither
  // slot. Generic parameters also arrive through the published signature
  // below; rejecting present slots here keeps the later check a defense in
  // depth rather than the only gate.
  if (isFunctionExpression &&
      (tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionTypeParamsIdWord])) ||
       tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionCapturesIdWord])))) {
    return zc::none;
  }
  const auto raisesWord = isFunctionExpression ? ast::kFunctionExpressionRaisesTyWord
                                               : ast::kLambdaExpressionRaisesTyWord;
  if (tree.contains(ast::NodeId(closureExpr.payload.words[raisesWord]))) { return zc::none; }
  zc::Maybe<identity::DefId> closure;
  // RFC 0058 Part A: a closure is not a skeleton definition, so it has no row
  // in bindings().definitions(). Its content-addressed DefId lives on the
  // separate frozen closure-definition rail keyed at the closure expression
  // node.
  closure = input.boundModule.definitions().closureDefinitionAt(node);
  zc::Maybe<binder::AnonymousOwnerLocalKey> closureKey;
  for (const auto& entity : input.boundModule.definitions().anonymousEntities()) {
    if (entity.node != node) { continue; }
    if (closureKey != zc::none) { return zc::none; }
    closureKey = entity.key.clone();
  }
  if (closure == zc::none || closureKey == zc::none) { return zc::none; }
  const auto& closureKeyValue = ZC_ASSERT_NONNULL(closureKey);
  bool capturesOuter = false;
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure == closureKeyValue) {
      capturesOuter = true;
      break;
    }
  }
  if (capturesOuter) {
    // RFC 0058 B1/B2: a closure reading one or two enclosing Copy scalars is
    // admitted only behind the experimental capture gate. The by-value
    // environment is a synthetic leading HIR parameter, so the structural
    // function type built below stays zero-argument and the direct call keeps
    // its Source edge.
    if (!input.experimentalCaptures ||
        admittedScalarCaptureSet(input, closureKeyValue, node) == zc::none) {
      return zc::none;
    }
  }
  // Read the published callable signature: non-generic, no receiver/ABI, no
  // raises, no defaulted parameters.
  const auto closureId = ZC_ASSERT_NONNULL(closure);
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != closureId) { continue; }
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none || callable.raises != zc::none) {
      return zc::none;
    }
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault) { return zc::none; }
    }
    zc::Vector<identity::SemanticTypeId> parameterTypes;
    for (const auto& parameter : callable.parameters) { parameterTypes.add(parameter.type); }
    auto canonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::FunctionTypeData{
            zc::mv(parameterTypes), callable.success, zc::Maybe<identity::SemanticTypeId>{}}));
    if (!canonical.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
    return ClosureValueShape{closureId, interned.get<type::SemanticTypeInterned>().id};
  }
  return zc::none;
}

zc::Maybe<DirectCallableShape> directCallableShape(const BodyCheckingInput& input,
                                                   ast::NodeId calleeNode) {
  const auto callee = resolvedDefinition(input.boundModule.bindings(), calleeNode);
  if (callee == zc::none) {
    // RFC 0057 slice 1: a callee identifier that names no definition may name
    // an owner local initialized by an admitted non-capturing closure literal.
    // The local is an alias for reading; the call targets the anonymous
    // closure definition directly, so the ordinary direct-call emission path
    // applies unchanged. Function-typed *parameters* stay rejected: their
    // initializer is not a closure literal and the call would need the
    // indirect-call ABI from a later slice.
    //
    // RFC 0057 slice 1b value carrier: the local may instead be one link in a
    // bounded chain of whole-local copies whose origin is a closure literal
    // (`let f = fn ...; let g = f; g(42)`). The chain is read-only here: the
    // closure value ultimately named is the same anonymous definition.
    if (input.boundModule.tree().contains(calleeNode) &&
        input.boundModule.tree().node(calleeNode).kind == ast::SyntaxKind::IdentExpr) {
      const auto local = resolvedOwnerLocal(input.boundModule.bindings(), calleeNode);
      if (local != zc::none) {
        const auto initializer = ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(local));
        zc::Maybe<ast::NodeId> closureInitializer;
        if (initializer != zc::none) {
          // Follow the bounded alias chain of identifier initializers until
          // one names a closure literal. Every hop must resolve to a distinct
          // owner local, so a cycle or a non-identifier/non-closure origin
          // fails closed onto the capability drain.
          ast::NodeId current = ZC_ASSERT_NONNULL(initializer);
          zc::Vector<ast::NodeId> visited;
          for (uint32_t hops = 0;; ++hops) {
            if (!input.boundModule.tree().contains(current) ||
                hops > input.boundModule.definitions().ownerLocalBindings().size()) {
              break;
            }
            const auto currentKind = input.boundModule.tree().node(current).kind;
            if (currentKind == ast::SyntaxKind::FunctionExpression ||
                currentKind == ast::SyntaxKind::LambdaExpression) {
              closureInitializer = current;
              break;
            }
            if (currentKind != ast::SyntaxKind::IdentExpr) { break; }
            bool cycle = false;
            for (const auto seen : visited) {
              if (seen == current) { cycle = true; }
            }
            if (cycle) { break; }
            visited.add(current);
            const auto nextLocal = resolvedOwnerLocal(input.boundModule.bindings(), current);
            if (nextLocal == zc::none) { break; }
            const auto nextInitializer =
                ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(nextLocal));
            if (nextInitializer == zc::none) { break; }
            current = ZC_ASSERT_NONNULL(nextInitializer);
          }
        }
        if (closureInitializer != zc::none) {
          auto closureShape = closureValueShape(input, ZC_ASSERT_NONNULL(closureInitializer));
          if (closureShape != zc::none) {
            auto data = lookupTypeData(input, ZC_ASSERT_NONNULL(closureShape).functionType);
            if (data != zc::none) {
              const auto& typeData = ZC_ASSERT_NONNULL(data);
              if (typeData.is<type::semantic::FunctionTypeData>()) {
                const auto& function = typeData.get<type::semantic::FunctionTypeData>();
                if (function.raises == zc::none) {
                  zc::Vector<identity::SemanticTypeId> parameters;
                  for (const auto parameter : function.parameters) { parameters.add(parameter); }
                  return DirectCallableShape{
                      ZC_ASSERT_NONNULL(closureShape).closure,
                      ZC_ASSERT_NONNULL(closureShape).functionType, function.success,
                      zc::Maybe<identity::SemanticTypeId>{}, zc::mv(parameters)};
                }
              }
            }
          }
        }
      }
    }
    return zc::none;
  }

  zc::Maybe<identity::SemanticTypeId> success;
  zc::Maybe<identity::SemanticTypeId> raises;
  zc::Vector<identity::SemanticTypeId> parameters;
  // Fills `success`/`raises`/`parameters` from one signature. Returns false when
  // the signature is outside the admitted direct-call slice.
  auto readCallable = [&](const signature::SemanticSignature& semanticSignature) -> bool {
    if (success != zc::none ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return false;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none) {
      return false;
    }
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault) { return false; }
      parameters.add(parameter.type);
    }
    success = callable.success;
    raises = callable.raises;
    return true;
  };
  ZC_IF_SOME(definition, callee) {
    for (const auto& semanticSignature : input.signatureFacts.signatures()) {
      if (semanticSignature.definition != definition) continue;
      if (!readCallable(semanticSignature)) { return zc::none; }
    }
    // A callee defined in another module has no entry in this module's
    // signature facts; its verified signature is reachable through the
    // imported-signature view the session installed for this module.
    if (success == zc::none) {
      ZC_IF_SOME(imported, input.importedSignatures.lookupDefinition(definition)) {
        if (!readCallable(imported)) { return zc::none; }
      }
    }
  }
  if (success == zc::none) return zc::none;

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) canonicalParameters.add(parameter);
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), raises}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(definition, callee) {
    return DirectCallableShape{definition, interned.get<type::SemanticTypeInterned>().id,
                               ZC_ASSERT_NONNULL(success), raises, zc::mv(parameters)};
  }
  ZC_UNREACHABLE
}

zc::Maybe<DirectCallableShape> directCallShape(const BodyCheckingInput& input,
                                               ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode)) return zc::none;
  const auto& call = tree.node(callNode);
  if (call.kind != ast::SyntaxKind::CallExpression) return zc::none;
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(typeArguments) || !tree.contains(arguments) || !typeArguments.empty()) {
    return zc::none;
  }
  auto shape = directCallableShape(input, callee);
  if (shape == zc::none) return zc::none;
  ZC_IF_SOME(value, shape) {
    if (arguments.size != value.parameters.size()) return zc::none;
  }
  return shape;
}

zc::Maybe<const type::semantic::TypeData&> lookupTypeData(const BodyCheckingInput& input,
                                                          identity::SemanticTypeId id) {
  auto lookup = input.semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  return lookup.get<type::SemanticTypeLookup>().data();
}

zc::Maybe<identity::SemanticTypeId> internTypeData(const BodyCheckingInput& input,
                                                   type::semantic::TypeData&& data) {
  auto canonical = input.semanticTypes.canonicalizeClosed(zc::mv(data));
  if (!canonical.template is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.template is<type::SemanticTypeInterned>()) { return zc::none; }
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief Resolves one call to a generic free function under the RFC 0056
/// first-slice rules. `zc::none` means the shape stays on the capability
/// drain (ZOM4099); a rejection is a precise user diagnostic.
zc::Maybe<zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>>
resolveGenericDirectCall(const BodyCheckingInput& input, const BodyProductionSite& site,
                         uint32_t ownerOrdinal,
                         zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(site.node) || tree.node(site.node).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(site.node);
  const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(typeArguments) || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto callee = resolvedDefinition(input.boundModule.bindings(), calleeNode);
  if (callee == zc::none) { return zc::none; }
  const auto callablePtr = sameModuleCallable(input, ZC_ASSERT_NONNULL(callee));
  if (callablePtr == zc::none) { return zc::none; }
  const auto& callable = ZC_ASSERT_NONNULL(callablePtr);

  const bool isGeneric = callable.genericParameters.size() != 0;
  if (!isGeneric) {
    if (typeArguments.empty()) { return zc::none; }
    return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
        rejectExplicitArgumentsRequireGeneric(site, ownerOrdinal));
  }

  // Slice 1 admits only free, unbounded generic functions with no defaults,
  // no receiver, no ABI, and no defaulted value parameters.
  if (callable.receiver != zc::none || callable.abi != zc::none) { return zc::none; }
  for (const auto& generic : callable.genericParameters) {
    if (generic.defaultType != zc::none || generic.bounds.size() != 0 ||
        generic.markerBounds.size() != 0) {
      return zc::none;
    }
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault) { return zc::none; }
  }
  if (arguments.size != callable.parameters.size()) {
    return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
        rejectCallArgumentCount(site, ownerOrdinal, callable.parameters.size(), arguments.size));
  }

  // Index the callable's generic parameters by canonical key. Each slot starts
  // invalid until ground inference or an explicit argument fills it.
  zc::Vector<identity::SemanticTypeId> binding;
  binding.reserve(callable.genericParameters.size());
  for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
    binding.add(identity::SemanticTypeId{});
  }
  auto genericIndex = [&](const identity::GenericParameterKey& key) -> zc::Maybe<size_t> {
    for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
      if (callable.genericParameters[index].parameter == key) { return index; }
    }
    return zc::none;
  };

  // Every value parameter must be a bare generic parameter of the callee.
  zc::Vector<size_t> parameterGenericIndex;
  parameterGenericIndex.reserve(callable.parameters.size());
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    const auto parameterData = lookupTypeData(input, callable.parameters[index].type);
    if (parameterData == zc::none) { return zc::none; }
    const auto& parameterTypeData = ZC_ASSERT_NONNULL(parameterData);
    if (!parameterTypeData.is<type::semantic::TypeParameterTypeData>()) { return zc::none; }
    const auto& key = parameterTypeData.get<type::semantic::TypeParameterTypeData>().parameter;
    const auto generic = genericIndex(key);
    if (generic == zc::none) { return zc::none; }
    parameterGenericIndex.add(ZC_ASSERT_NONNULL(generic));
  }

  const auto argumentNodes = tree.list(arguments);
  const auto typeArgumentNodes = tree.list(typeArguments);
  const auto bindGround =
      [&](size_t generic,
          identity::SemanticTypeId ground) -> zc::Maybe<checked::CheckedFactsSourceRejected> {
    if (binding[generic].isValid()) {
      if (binding[generic] != ground) {
        return zc::Maybe<checked::CheckedFactsSourceRejected>(
            rejectCannotUnifyTypes(site, ownerOrdinal, binding[generic], ground));
      }
    } else {
      binding[generic] = ground;
    }
    return zc::none;
  };

  if (!typeArguments.empty()) {
    if (typeArguments.size != callable.genericParameters.size()) {
      return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
          rejectExplicitTypeArgumentCount(site, ownerOrdinal, callable.genericParameters.size(),
                                          typeArguments.size));
    }
    for (size_t index = 0; index < typeArguments.size; ++index) {
      const auto resolved =
          probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                          typeArgumentNodes[index], &input.importedSignatures);
      if (resolved == zc::none) { return zc::none; }
      // Carrier admission happens only after argument conformance in the call
      // arm, so literal narrowing (ZOM4077) and mismatch (ZOM4009) take
      // precedence over the ZOM4099 capability drain.
      binding[index] = ZC_ASSERT_NONNULL(resolved);
    }
  } else {
    for (size_t index = 0; index < argumentNodes.size(); ++index) {
      const auto produced = [&] -> zc::Maybe<identity::SemanticTypeId> {
        for (const auto& entry : nodeTypes) {
          if (entry.key == argumentNodes[index]) { return entry.value; }
        }
        // The scalar-literal pre-pass runs before parameter IdentifierReference
        // sites, so a parameter argument has no node-type fact there. Resolve
        // its declared type structurally to keep pre-pass inference consistent
        // with the main loop.
        if (tree.contains(argumentNodes[index]) &&
            tree.node(argumentNodes[index]).kind == ast::SyntaxKind::IdentExpr) {
          return callableParameterReferenceType(input, argumentNodes[index]);
        }
        return zc::none;
      }();
      if (produced == zc::none) { return zc::none; }
      ZC_IF_SOME(conflict, bindGround(parameterGenericIndex[index], ZC_ASSERT_NONNULL(produced))) {
        return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
            zc::mv(conflict));
      }
    }
  }

  // Every generic parameter must be determined.
  for (size_t index = 0; index < binding.size(); ++index) {
    if (!binding[index].isValid()) {
      const auto& key = callable.genericParameters[index].parameter;
      auto parametric = internTypeData(
          input, type::semantic::TypeData(type::semantic::TypeParameterTypeData{key.clone()}));
      if (parametric == zc::none) { return zc::none; }
      return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
          rejectCannotInferTypeParameter(site, ownerOrdinal, ZC_ASSERT_NONNULL(parametric)));
    }
  }

  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  zc::Vector<identity::GenericParameterKey> parameterKeys;
  zc::Vector<identity::SemanticTypeId> resolvedArguments;
  for (size_t index = 0; index < binding.size(); ++index) {
    parameterKeys.add(callable.genericParameters[index].parameter.clone());
    resolvedArguments.add(binding[index]);
    substitutions.add(type::semantic::TypeSubstitution{
        callable.genericParameters[index].parameter.clone(), binding[index]});
  }

  zc::Vector<identity::SemanticTypeId> substitutedParameters;
  bool carrierAdmitted = true;
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    auto result = type::semantic::substituteType(
        input.semanticTypes, callable.parameters[index].type, substitutions.asPtr());
    if (!result.template is<identity::SemanticTypeId>()) { return zc::none; }
    const auto substituted = result.template get<identity::SemanticTypeId>();
    const auto substitutedData = lookupTypeData(input, substituted);
    if (substitutedData == zc::none) { return zc::none; }
    if (!isMonoSliceCarrier(ZC_ASSERT_NONNULL(substitutedData))) { carrierAdmitted = false; }
    substitutedParameters.add(substituted);
  }
  auto substitutedSuccess =
      type::semantic::substituteType(input.semanticTypes, callable.success, substitutions.asPtr());
  if (!substitutedSuccess.template is<identity::SemanticTypeId>()) { return zc::none; }
  const auto successId = substitutedSuccess.template get<identity::SemanticTypeId>();
  {
    const auto successData = lookupTypeData(input, successId);
    if (successData == zc::none) { return zc::none; }
    if (!isMonoSliceCarrier(ZC_ASSERT_NONNULL(successData))) { carrierAdmitted = false; }
  }
  zc::Maybe<identity::SemanticTypeId> substitutedRaises;
  ZC_IF_SOME(raisesType, callable.raises) {
    auto result =
        type::semantic::substituteType(input.semanticTypes, raisesType, substitutions.asPtr());
    if (!result.template is<identity::SemanticTypeId>()) { return zc::none; }
    substitutedRaises = result.template get<identity::SemanticTypeId>();
  }
  zc::Vector<identity::SemanticTypeId> calleeParameterTypes;
  for (const auto& parameter : callable.parameters) { calleeParameterTypes.add(parameter.type); }
  const auto calleeType =
      internTypeData(input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                zc::mv(calleeParameterTypes), callable.success, callable.raises}));
  if (calleeType == zc::none) { return zc::none; }

  return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(GenericCallAdmission{
      ZC_ASSERT_NONNULL(callee), zc::mv(parameterKeys), zc::mv(resolvedArguments),
      ZC_ASSERT_NONNULL(calleeType), zc::mv(substitutedParameters), successId,
      zc::mv(substitutedRaises), carrierAdmitted});
}

bool isMethodCallCallee(const ast::Tree& tree, ast::NodeId member) {
  bool found = false;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::CallExpression) return;
    if (ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord]) == member) {
      found = true;
    }
  });
  return found;
}

/// \brief The generic function value type of an identifier that is the callee
/// of a direct generic call, or none. The callee node carries this
/// unsubstituted function type as its node fact; the call expression carries
/// the substitution evidence.
zc::Maybe<identity::SemanticTypeId> genericDirectCalleeType(const BodyCheckingInput& input,
                                                            ast::NodeId identifier) {
  const auto& tree = input.boundModule.tree();
  zc::Maybe<identity::SemanticTypeId> result;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (result != zc::none || syntax.kind != ast::SyntaxKind::CallExpression) { return; }
    if (ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord]) != identifier) { return; }
    const auto callee = resolvedDefinition(input.boundModule.bindings(), identifier);
    ZC_IF_SOME(definition, callee) {
      ZC_IF_SOME(callable, sameModuleCallable(input, definition)) {
        if (callable.genericParameters.size() == 0 || callable.receiver != zc::none) { return; }
        zc::Vector<identity::SemanticTypeId> parameters;
        for (const auto& parameter : callable.parameters) { parameters.add(parameter.type); }
        result = internTypeData(input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                           zc::mv(parameters), callable.success, callable.raises}));
      }
    }
  });
  return result;
}

/// RFC 0066 G2: the one narrow generic handle-method shape this slice opens.
///
/// A Move-self method call is admitted only when every guard holds at once:
/// the method declares no method-level type parameters, takes a Move receiver,
/// only ordinary value parameters with no defaults, and carries no raises or
/// ABI modifier, and the receiver nominal is instantiated with ground
/// arguments that zip one-to-one onto its declared parameters. Any deviation
/// keeps the existing ZOM4125 drain. The three body-checker classifiers must
/// apply this identical predicate so the admission cannot diverge across the
/// lowering shape, the shared-receiver classifier, and the diagnostic name
/// resolver.
struct NarrowMoveSelfGuard final {
  bool admitted;
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
};

NarrowMoveSelfGuard narrowMoveSelfGuard(const BodyCheckingInput& input,
                                        const signature::CallableSignature& callable,
                                        const signature::NominalSignature& nominalFacts,
                                        const type::semantic::NominalTypeData& subject) {
  if (callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
      callable.raises != zc::none || callable.abi != zc::none) {
    return NarrowMoveSelfGuard{false, {}};
  }
  ZC_IF_SOME(receiver, callable.receiver) {
    if (receiver.mode != signature::ReceiverMode::Move) { return NarrowMoveSelfGuard{false, {}}; }
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
      return NarrowMoveSelfGuard{false, {}};
    }
  }
  // The subject's arguments must be ground and positionally match the nominal's
  // declared type parameters. nominalTypeSubstitutions validates arity,
  // ordinal position, and parameter ownership; containsTypeParameter rejects a
  // non-ground argument so no partially monomorphized receiver slips through.
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!signature::nominalTypeSubstitutions(input.identities, subject.definition, nominalFacts,
                                           subject, substitutions)) {
    return NarrowMoveSelfGuard{false, {}};
  }
  for (const auto& argument : subject.arguments) {
    if (type::semantic::containsTypeParameter(input.semanticTypes, argument)) {
      return NarrowMoveSelfGuard{false, {}};
    }
  }
  return NarrowMoveSelfGuard{true, zc::mv(substitutions)};
}

/// \brief Resolves a nominal's signature from the module's own verified facts,
/// falling back to the imported-signature lookup view. A nominal imported by a
/// user package (for example the core `Task<i64>` handle) has no entry in the
/// local facts; its verified `SemanticSignature` rides the requester-scoped
/// imported view instead. Both surfaces carry the same payload type.
const signature::NominalSignature* lookupNominalSignature(const BodyCheckingInput& input,
                                                          identity::DefId nominalDefinition) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != nominalDefinition ||
        !semanticSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    return &semanticSignature.payload.variant().get<signature::NominalSignature>();
  }
  auto imported = input.importedSignatures.lookupDefinition(nominalDefinition);
  if (imported != zc::none &&
      ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::NominalSignature>()) {
    return &ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::NominalSignature>();
  }
  return nullptr;
}

/// \brief Resolves a member's callable signature whose member scope is owned by
/// `owner`, from local facts first and the imported lookup view second.
const signature::CallableSignature* lookupMemberCallable(const BodyCheckingInput& input,
                                                         identity::DefId member,
                                                         identity::DefId owner) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != member ||
        !semanticSignature.scope.variant().is<signature::MemberSignatureScope>() ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      continue;
    }
    if (semanticSignature.scope.variant().get<signature::MemberSignatureScope>().owner != owner) {
      continue;
    }
    return &semanticSignature.payload.variant().get<signature::CallableSignature>();
  }
  auto imported = input.importedSignatures.lookupDefinition(member);
  if (imported != zc::none &&
      ZC_ASSERT_NONNULL(imported).scope.variant().is<signature::MemberSignatureScope>() &&
      ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::CallableSignature>() &&
      ZC_ASSERT_NONNULL(imported).scope.variant().get<signature::MemberSignatureScope>().owner ==
          owner) {
    return &ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::CallableSignature>();
  }
  return nullptr;
}

/// \brief True when `candidate` is a method declaration carrying `memberName`.
/// A locally defined member is matched through the bound definition inventory;
/// an imported member is absent from that inventory but its canonical identity
/// record exposes the same declared name and definition kind.
bool memberIsNamedMethod(const BodyCheckingInput& input, identity::DefId candidate,
                         zc::StringPtr memberName) {
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition == candidate &&
        definition.record.kind() == identity::DefinitionKind::Method &&
        definition.record.name() == memberName) {
      return true;
    }
  }
  auto entry = input.identities.definition(candidate);
  return entry != zc::none &&
         ZC_ASSERT_NONNULL(entry).record().kind() == identity::DefinitionKind::Method &&
         ZC_ASSERT_NONNULL(entry).record().name() == memberName;
}

/// RFC 0066 G2: lowering shape for the one admitted generic handle-method call,
/// `receiver.moveMethod(...)` where `receiver` is an owner local of a ground
/// generic nominal (for example `Task<i64>::join`). The zero-generic
/// Shared/Mutable rail in `concreteMethodCallShape` is unchanged; this handles
/// only the narrow Move-self shape the guard admits. Unlike the borrowed rail
/// the receiver is passed by value, so its parameter type is the nominal itself
/// rather than a reference, and the declared success and parameter types are
/// rewritten with the ground arguments.
zc::Maybe<ConcreteMethodCallShape> concreteMoveSelfMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    const type::semantic::NominalTypeData& nominal) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  const auto* nominalFacts = lookupNominalSignature(input, nominal.definition);
  if (nominalFacts == nullptr) { return zc::none; }
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> selectedSuccess;
  zc::Vector<identity::SemanticTypeId> selectedParameters;
  for (const auto candidate : nominalFacts->members) {
    if (!memberIsNamedMethod(input, candidate, memberName)) { continue; }
    if (selected != zc::none) { return zc::none; }
    const auto* callable = lookupMemberCallable(input, candidate, nominal.definition);
    if (callable == nullptr) { continue; }
    auto guard = narrowMoveSelfGuard(input, *callable, *nominalFacts, nominal);
    if (!guard.admitted) { continue; }
    auto substitutedSuccess = type::semantic::substituteType(input.semanticTypes, callable->success,
                                                             guard.substitutions.asPtr());
    if (!substitutedSuccess.is<identity::SemanticTypeId>()) { continue; }
    zc::Vector<identity::SemanticTypeId> substitutedParameters;
    for (const auto& parameter : callable->parameters) {
      auto substituted = type::semantic::substituteType(input.semanticTypes, parameter.type,
                                                        guard.substitutions.asPtr());
      if (!substituted.is<identity::SemanticTypeId>()) { return zc::none; }
      substitutedParameters.add(substituted.get<identity::SemanticTypeId>());
    }
    selected = candidate;
    selectedSuccess = substitutedSuccess.get<identity::SemanticTypeId>();
    selectedParameters = zc::mv(substitutedParameters);
  }
  if (selected == zc::none || selectedSuccess == zc::none ||
      arguments.size != selectedParameters.size()) {
    return zc::none;
  }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) { return zc::none; }

  // A Move receiver is consumed by value: its parameter type is the ground
  // nominal itself, not a reference wrapping it.
  zc::Vector<identity::SemanticTypeId> receiverArguments;
  for (const auto argument : nominal.arguments) { receiverArguments.add(argument); }
  auto receiverParameter = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{nominal.definition, zc::mv(receiverArguments)}));
  if (!receiverParameter.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto internedReceiver = input.semanticTypes.intern(
      zc::mv(receiverParameter).get<type::semantic::CanonicalTypeData>());
  if (!internedReceiver.is<type::SemanticTypeInterned>()) return zc::none;

  zc::Maybe<identity::SemanticTypeId> noRaises;
  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : selectedParameters) { canonicalParameters.add(parameter); }
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(selectedSuccess), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto internedCallee =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!internedCallee.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   ZC_ASSERT_NONNULL(receiverSourceType),
                                   internedReceiver.get<type::SemanticTypeInterned>().id,
                                   internedCallee.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(selectedSuccess),
                                   signature::ReceiverMode::Move,
                                   zc::mv(selectedParameters),
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

zc::Maybe<ConcreteMethodCallShape> concreteMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::Maybe<ast::NodeId>* immutableReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const bool receiverLocalIsMutable = isMutableOwnerLocal(input.boundModule, receiverNode);
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) {
    // RFC 0066 G2: a ground generic nominal reaches the narrow Move-self
    // lowering shape; every other generic-method shape is declined and stays
    // on the ZOM4125 drain. Zero-argument nominals keep the Shared/Mutable rail.
    return concreteMoveSelfMethodCallShape(input, callNode, nodeTypes, nominal);
  }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> success;
  zc::Maybe<signature::ReceiverMode> receiverMode;
  zc::Vector<identity::SemanticTypeId> parameters;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        // The owner local's mutability must grant the method's receiver mode.
        // A shared receiver accepts either an immutable or mutable local (a
        // mutable place is always shareable); a mutable receiver requires a
        // `mut` local. The one genuine error -- mutable receiver on an
        // immutable `let` -- is reported as ZOM4024 by the caller once the rest
        // of the call resolves. A Move receiver consumes the local by value,
        // so it needs no borrow permission and is admitted alongside the
        // borrowed rails.
        ZC_IF_SOME(receiver, callable.receiver) {
          if (receiver.mode == signature::ReceiverMode::Mutable) {
            if (!receiverLocalIsMutable) {
              // The receiver is an immutable owner local. Record the receiver
              // identifier node so the caller emits ZOM4024 naming the binding
              // that cannot be mutably borrowed; owner locals have no DefId, so
              // the diagnostic carries the source identifier instead.
              if (immutableReceiver != nullptr) *immutableReceiver = receiverNode;
              return zc::none;
            }
          } else if (receiver.mode != signature::ReceiverMode::Shared &&
                     receiver.mode != signature::ReceiverMode::Move) {
            return zc::none;
          }
          receiverMode = receiver.mode;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value)
            return zc::none;
          parameters.add(parameter.type);
        }
        selected = candidate;
        success = callable.success;
      }
    }
  }
  if (selected == zc::none || success == zc::none || receiverMode == zc::none ||
      arguments.size != parameters.size()) {
    return zc::none;
  }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  zc::Maybe<identity::SemanticTypeId> receiverParameterType;
  if (ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Move) {
    // A Move receiver is consumed by value: its parameter is the owner local's
    // nominal type itself, not a reference wrapping it.
    receiverParameterType = ZC_ASSERT_NONNULL(receiverSourceType);
  } else {
    const auto receiverMutability =
        ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Mutable
            ? type::semantic::Mutability::Mutable
            : type::semantic::Mutability::Const;
    auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::ReferenceTypeData{
            receiverMutability, ZC_ASSERT_NONNULL(receiverSourceType)}));
    if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto receiverParameter = input.semanticTypes.intern(
        zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
    if (!receiverParameter.is<type::SemanticTypeInterned>()) return zc::none;
    receiverParameterType = receiverParameter.get<type::SemanticTypeInterned>().id;
  }

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) canonicalParameters.add(parameter);
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   ZC_ASSERT_NONNULL(receiverSourceType),
                                   ZC_ASSERT_NONNULL(receiverParameterType),
                                   interned.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(success),
                                   ZC_ASSERT_NONNULL(receiverMode),
                                   zc::mv(parameters),
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::SemanticTypeId> taskJoinInitializerType(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  if (input.intrinsicRoleRegistry == nullptr) { return zc::none; }
  // The imported join method carries a per-module DefId, so role ownership
  // cannot be compared by DefId across the module boundary. The task handle
  // nominal type (Task<i64>) is interned in the session-owned store and is
  // therefore stable: a move-self call whose receiver has that exact type is
  // the role-registered join, and every ordinary receiver method falls through
  // to its existing capability-drain stage.
  auto handleType = input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
  if (handleType == zc::none) { return zc::none; }
  auto shape = concreteMethodCallShape(input, callNode, nodeTypes, nullptr);
  if (shape == zc::none ||
      ZC_ASSERT_NONNULL(shape).receiverSourceType != ZC_ASSERT_NONNULL(handleType)) {
    return zc::none;
  }
  return ZC_ASSERT_NONNULL(shape).success;
}

/// \brief True when the given implementation authority declares a method with
/// the given name. Impl methods are module-scope definitions owned by the
/// implementation, so the match walks each definition's stable owner chain.
bool implDeclaresMethod(const BodyCheckingInput& input, identity::ImplId impl,
                        zc::StringPtr memberName) {
  auto implEntry = input.identities.implementation(impl);
  if (implEntry == zc::none) { return false; }
  const auto& implKey = ZC_ASSERT_NONNULL(implEntry).key();
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) { continue; }
      ZC_IF_SOME(ownerImplKey, owner.implKey()) {
        if (ownerImplKey == implKey) { return true; }
      }
    }
  }
  return false;
}

/// \brief Builds the receiver-call shape for an impl method selected from a
/// statically known concrete receiver type.
///
/// The impl's methods are module-scope definitions owned by the implementation
/// authority, not members of the nominal signature, so the impl key is matched
/// against each definition's stable owner chain. The method name must resolve
/// uniquely inside the impl. The receiver source type is the concrete type the
/// caller resolved, which is what the HIR/MIR receiver rail already lowers.
///
/// \param requireMutableLocal When set, a mutable receiver on an immutable
///   owner local is declined and reported through \p immutableReceiver so the
///   caller emits ZOM4024. A devirtualized call resolves its mutable-receiver
///   permission from the erasure site instead, so it passes false.
zc::Maybe<ConcreteMethodCallShape> implMethodCallShapeForImpl(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    identity::SemanticTypeId concreteType, identity::ImplId impl, bool requireMutableLocal,
    zc::Maybe<ast::NodeId>* immutableReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const bool receiverLocalIsMutable = isMutableOwnerLocal(input.boundModule, receiverNode);
  auto implEntry = input.identities.implementation(impl);
  if (implEntry == zc::none) { return zc::none; }
  const auto& implKey = ZC_ASSERT_NONNULL(implEntry).key();
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selectedMethod;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    bool ownedByImpl = false;
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) {
        ZC_IF_SOME(ownerImplKey, owner.implKey()) {
          if (ownerImplKey == implKey) { ownedByImpl = true; }
        }
      }
    }
    if (!ownedByImpl) { continue; }
    if (selectedMethod != zc::none) { return zc::none; }
    selectedMethod = definition.definition;
  }
  if (selectedMethod == zc::none) { return zc::none; }
  // An impl method's signature is module-scoped, so only the CallableSignature
  // payload is needed; its scope is not a MemberSignatureScope.
  zc::Maybe<signature::ReceiverMode> receiverMode;
  zc::Maybe<identity::SemanticTypeId> success;
  zc::Vector<identity::SemanticTypeId> parameters;
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != ZC_ASSERT_NONNULL(selectedMethod) ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      continue;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return zc::none;
    }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if (requireMutableLocal && receiverSignature.mode == signature::ReceiverMode::Mutable &&
        !receiverLocalIsMutable) {
      // A mutable receiver on an immutable owner local is the genuine
      // mutability error (ZOM4024), reported by the caller.
      if (immutableReceiver != nullptr) *immutableReceiver = receiverNode;
      return zc::none;
    }
    if (receiverSignature.mode != signature::ReceiverMode::Shared &&
        receiverSignature.mode != signature::ReceiverMode::Mutable) {
      return zc::none;
    }
    receiverMode = receiverSignature.mode;
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
        return zc::none;
      }
      parameters.add(parameter.type);
    }
    success = callable.success;
  }
  if (receiverMode == zc::none || success == zc::none || arguments.size != parameters.size()) {
    return zc::none;
  }
  // The binder records a deferred member for a dot-method call on a receiver
  // whose type is not known at bind time.
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) { return zc::none; }

  const auto receiverMutability =
      ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Mutable
          ? type::semantic::Mutability::Mutable
          : type::semantic::Mutability::Const;
  auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{receiverMutability, concreteType}));
  if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto receiverParameter = input.semanticTypes.intern(
      zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
  if (!receiverParameter.is<type::SemanticTypeInterned>()) { return zc::none; }

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) { canonicalParameters.add(parameter); }
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return ConcreteMethodCallShape{receiverNode,
                                 ZC_ASSERT_NONNULL(selectedMethod),
                                 concreteType,
                                 receiverParameter.get<type::SemanticTypeInterned>().id,
                                 interned.get<type::SemanticTypeInterned>().id,
                                 ZC_ASSERT_NONNULL(success),
                                 ZC_ASSERT_NONNULL(receiverMode),
                                 zc::mv(parameters),
                                 zc::Maybe<identity::ImplId>(impl),
                                 zc::Maybe<identity::DefId>()};
}

/// \brief Resolves a dot-method call on a dyn-trait owner local whose concrete
/// type is statically known from its initializer, devirtualizing the call to
/// the impl method.
///
/// The receiver local's declared type is an erasable existential (`dyn I`);
/// its initializer's node type is the concrete nominal. A unique impl of the
/// existential's principal interface for the concrete type selects the impl,
/// and the impl method matching the trait method name supplies the callable
/// signature. The returned shape mirrors `ConcreteMethodCallShape` with the
/// concrete receiver source type so the HIR builder can lower a regular
/// receiver call without an existential carrier.
zc::Maybe<ConcreteMethodCallShape> devirtualizedMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto receiverBinding = resolvedOwnerLocal(input.boundModule.bindings(), receiverNode);
  const auto declaredType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (declaredType == zc::none) { return zc::none; }
  auto existentialRef =
      erasableExistentialType(input.semanticTypes, ZC_ASSERT_NONNULL(declaredType));
  if (existentialRef == zc::none) { return zc::none; }
  const auto& existential = ZC_ASSERT_NONNULL(existentialRef);
  // The concrete type is the initializer's node type, not the declared
  // existential. The initializer must be a non-generic nominal.
  const auto initializer =
      ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(receiverBinding));
  if (initializer == zc::none) { return zc::none; }
  const auto initializerType = factEntry(nodeTypes, ZC_ASSERT_NONNULL(initializer));
  if (initializerType == zc::none) { return zc::none; }
  const auto concreteType = ZC_ASSERT_NONNULL(initializerType).value;
  auto concreteLookup = input.semanticTypes.get(concreteType);
  if (!concreteLookup.is<type::SemanticTypeLookup>() ||
      !concreteLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& concreteNominal =
      concreteLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (!concreteNominal.arguments.empty()) { return zc::none; }
  ZC_IF_SOME(impl, selectDynEraseImpl(input, concreteType, existential)) {
    return implMethodCallShapeForImpl(input, callNode, nodeTypes, concreteType, impl,
                                      /*requireMutableLocal=*/false, nullptr);
  }
  return zc::none;
}

/// \brief Resolves a dot-method call on a concrete receiver type to an
/// interface method supplied by `impl I for ConcreteType`.
///
/// A nominal's own members are searched first (`concreteMethodCallShape`), so
/// an inherent struct method always wins over an interface method of the same
/// name. This resolver covers the remaining case: the method exists only in an
/// impl block. The impl head whose self type is the receiver's concrete type
/// supplies the impl; the impl's methods are matched by name inside that
/// authority. Two impls of different interfaces declaring the same method name
/// leave the call genuinely ambiguous, so it declines rather than selecting one
/// arbitrarily and keeps the site on the capability rail.
zc::Maybe<ConcreteMethodCallShape> concreteImplMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::Maybe<ast::NodeId>* immutableReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  // The receiver rail borrows a place rooted at the owner local, which only a
  // nominal has an aggregate carrier for. A primitive self type (`impl I for
  // str`) has no such carrier in this slice, so it keeps its capability drain
  // rather than reaching an unlowered shape.
  if (!receiverData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  if (!receiverData.get<type::semantic::NominalTypeData>().arguments.empty()) { return zc::none; }
  const auto concreteType = ZC_ASSERT_NONNULL(receiverSourceType);
  // Count the impls of the receiver's concrete type that declare a method of
  // this name. An impl that declares nothing by that name cannot supply the
  // call; a second declaring impl makes the selection ambiguous.
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::ImplId> declaring;
  bool ambiguous = false;
  for (const auto& head : input.coherence.implHeads()) {
    if (head.selfType != concreteType || head.genericParameters.size() != 0) { continue; }
    if (!implDeclaresMethod(input, head.impl, memberName)) { continue; }
    if (declaring != zc::none) {
      ambiguous = true;
      break;
    }
    declaring = head.impl;
  }
  if (ambiguous || declaring == zc::none) { return zc::none; }
  return implMethodCallShapeForImpl(input, callNode, nodeTypes, concreteType,
                                    ZC_ASSERT_NONNULL(declaring), /*requireMutableLocal=*/true,
                                    immutableReceiver);
}

/// \brief Resolves a dot-method call on a dyn-trait receiver whose concrete
/// type is not statically known (a dyn parameter or a local erased from a
/// non-nominal source). The method is resolved from the existential's
/// principal interface definition rather than an impl, and the call dispatches
/// indirectly through a vtable at runtime.
zc::Maybe<ConcreteMethodCallShape> dynMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  // The receiver may be an owner-local binding or a callable parameter.
  // Devirtualized shapes (which require an owner-local initializer) are
  // tried first in the cascade; reaching here means the concrete type is
  // not statically known, so indirect dispatch through the vtable is the
  // only remaining strategy.
  const bool isOwnerLocal =
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) != zc::none;
  const bool isParameter =
      resolvedCallableParameter(input.boundModule.bindings(), receiverNode) != zc::none;
  if (!isOwnerLocal && !isParameter) { return zc::none; }
  zc::Maybe<identity::SemanticTypeId> declaredType;
  if (isOwnerLocal) {
    declaredType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  } else {
    declaredType = callableParameterReferenceType(input, receiverNode);
  }
  if (declaredType == zc::none) { return zc::none; }
  auto existentialRef =
      erasableExistentialType(input.semanticTypes, ZC_ASSERT_NONNULL(declaredType));
  if (existentialRef == zc::none) { return zc::none; }
  const auto& existential = ZC_ASSERT_NONNULL(existentialRef);
  const auto interfaceId = existential.principal.definition;
  // Resolve the interface's stable definition key so method ownership can be
  // compared against the enclosing owner chain.
  auto interfaceEntry = input.identities.definition(interfaceId);
  if (interfaceEntry == zc::none) { return zc::none; }
  const auto& interfaceKey = ZC_ASSERT_NONNULL(interfaceEntry).key();
  // Resolve the interface method by name from the interface definition's
  // members. The method's CallableSignature supplies the receiver mode,
  // parameters, and success type.
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selectedMethod;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    bool ownedByInterface = false;
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Definition) {
        ZC_IF_SOME(ownerDefKey, owner.definitionKey()) {
          if (ownerDefKey == interfaceKey) { ownedByInterface = true; }
        }
      }
    }
    if (!ownedByInterface) { continue; }
    if (selectedMethod != zc::none) { return zc::none; }
    selectedMethod = definition.definition;
  }
  if (selectedMethod == zc::none) { return zc::none; }
  zc::Maybe<signature::ReceiverMode> receiverMode;
  zc::Maybe<identity::SemanticTypeId> success;
  zc::Vector<identity::SemanticTypeId> parameters;
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != ZC_ASSERT_NONNULL(selectedMethod) ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      continue;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return zc::none;
    }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if (receiverSignature.mode != signature::ReceiverMode::Shared &&
        receiverSignature.mode != signature::ReceiverMode::Mutable) {
      return zc::none;
    }
    receiverMode = receiverSignature.mode;
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
        return zc::none;
      }
      parameters.add(parameter.type);
    }
    success = callable.success;
  }
  if (receiverMode == zc::none || success == zc::none || arguments.size != parameters.size()) {
    return zc::none;
  }
  // The binder records a deferred member for a dot-method call on a receiver
  // whose type is not known at bind time.
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) { return zc::none; }

  const auto receiverMutability =
      ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Mutable
          ? type::semantic::Mutability::Mutable
          : type::semantic::Mutability::Const;
  auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{receiverMutability, ZC_ASSERT_NONNULL(declaredType)}));
  if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto receiverParameter = input.semanticTypes.intern(
      zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
  if (!receiverParameter.is<type::SemanticTypeInterned>()) { return zc::none; }

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) { canonicalParameters.add(parameter); }
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return ConcreteMethodCallShape{receiverNode,
                                 ZC_ASSERT_NONNULL(selectedMethod),
                                 ZC_ASSERT_NONNULL(declaredType),
                                 receiverParameter.get<type::SemanticTypeInterned>().id,
                                 interned.get<type::SemanticTypeInterned>().id,
                                 ZC_ASSERT_NONNULL(success),
                                 ZC_ASSERT_NONNULL(receiverMode),
                                 zc::mv(parameters),
                                 zc::Maybe<identity::ImplId>(zc::none),
                                 zc::Maybe<identity::DefId>(interfaceId)};
}

/// \brief Resolves a zero-argument inherent method self-call
/// (`this.method()`) inside an inherent method body.
///
/// The implicit `this` receiver is already a reference parameter, so both the
/// receiver source and the callable receiver parameter are the enclosing
/// method's receiver reference type; lowering forwards the parameter directly
/// instead of borrowing an owner local. Only a shared enclosing receiver
/// calling a shared, non-generic, zero-parameter method is admitted; every
/// other self-call shape returns none and keeps its capability rejection.
zc::Maybe<ConcreteMethodCallShape> thisReceiverMethodCallShape(const BodyCheckingInput& input,
                                                               ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
      !arguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto receiver = enclosingMethodReceiver(input, receiverNode);
  if (receiver == zc::none || ZC_ASSERT_NONNULL(receiver).receiverMutable) { return zc::none; }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> success;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != ZC_ASSERT_NONNULL(receiver).ownerDefinition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != ZC_ASSERT_NONNULL(receiver).ownerDefinition ||
            callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
            callable.raises != zc::none || callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(targetReceiver, callable.receiver) {
          if (targetReceiver.mode != signature::ReceiverMode::Shared) { return zc::none; }
        }
        if (callable.parameters.size() != 0) { return zc::none; }
        selected = candidate;
        success = callable.success;
      }
    }
  }
  if (selected == zc::none || success == zc::none) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  zc::Vector<identity::SemanticTypeId> noParameters;
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(noParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    const auto receiverReferenceType = ZC_ASSERT_NONNULL(receiver).receiverReferenceType;
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   receiverReferenceType,
                                   receiverReferenceType,
                                   interned.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(success),
                                   signature::ReceiverMode::Shared,
                                   zc::Vector<identity::SemanticTypeId>{},
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

/// \brief Resolves a zero-argument self-call (`this.<method>()`) inside a
/// destructor body. The destruction place is a mutable reference to the owner
/// nominal; the target method's shared receiver is reached through a
/// mutable-to-shared reborrow recorded by the call's receiver adjustment.
///
/// RFC 0014 designs the destructor receiver as a DestructionPlace rather than
/// an ordinary callable receiver. The minimal slice admits the self-call by
/// resolving the owner nominal from the destructor's stable owners and treating
/// the place as mutable. The HIR builder dead-folds the call when the
/// destructor is never called.
zc::Maybe<ConcreteMethodCallShape> destructorSelfCallShape(const BodyCheckingInput& input,
                                                           ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
      !arguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto ownerDefinition = destructorOwnerDefinition(input, receiverNode);
  if (ownerDefinition == zc::none) { return zc::none; }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> success;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != ZC_ASSERT_NONNULL(ownerDefinition) ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != ZC_ASSERT_NONNULL(ownerDefinition) ||
            callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
            callable.raises != zc::none || callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(targetReceiver, callable.receiver) {
          if (targetReceiver.mode != signature::ReceiverMode::Shared) { return zc::none; }
        }
        if (callable.parameters.size() != 0) { return zc::none; }
        selected = candidate;
        success = callable.success;
      }
    }
  }
  if (selected == zc::none || success == zc::none) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ZC_ASSERT_NONNULL(ownerDefinition), {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto ownerType = interned.get<type::SemanticTypeInterned>().id;
  auto mutableReferenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, ownerType}));
  if (!mutableReferenceAdmitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto mutableReferenceInterned = input.semanticTypes.intern(
      zc::mv(mutableReferenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!mutableReferenceInterned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto ownerMutableReferenceType =
      mutableReferenceInterned.get<type::SemanticTypeInterned>().id;
  auto sharedReferenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, ownerType}));
  if (!sharedReferenceAdmitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto sharedReferenceInterned = input.semanticTypes.intern(
      zc::mv(sharedReferenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!sharedReferenceInterned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto ownerSharedReferenceType =
      sharedReferenceInterned.get<type::SemanticTypeInterned>().id;

  zc::Vector<identity::SemanticTypeId> noParameters;
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(noParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto functionInterned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!functionInterned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   ownerMutableReferenceType,
                                   ownerSharedReferenceType,
                                   functionInterned.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(success),
                                   signature::ReceiverMode::Shared,
                                   zc::Vector<identity::SemanticTypeId>{},
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::body::detail
