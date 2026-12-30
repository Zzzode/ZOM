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

zc::Maybe<identity::DefId> returnValueOwner(const CheckerBoundModuleView& boundModule,
                                            ast::NodeId value) {
  const auto& tree = boundModule.tree();
  const auto parent = tree.parentOf(value);
  if (!tree.contains(parent)) { return zc::none; }
  const auto& syntax = tree.node(parent);
  if (syntax.kind != ast::SyntaxKind::ReturnStmt ||
      ast::NodeId(syntax.payload.words[ast::kReturnStmtValueWord]) != value) {
    return zc::none;
  }

  return enclosingBodyOwner(boundModule, value);
}

CheckOutcome BodyCheckingContext::checkNode(ast::NodeId node) {
  if (!syntaxTree.contains(node) || checkedNodes.contains(node.value)) return {};
  if (isExpression(syntaxTree.node(node).kind)) { return checkExpr(node, expectedChild(node)); }
  return checkStmt(node);
}

CheckOutcome BodyCheckingContext::checkChildren(ast::NodeId node, TypeHint expectedType) {
  const auto& syntax = syntaxTree.node(node);
  if (syntax.kind == ast::SyntaxKind::ConditionalExpr) {
    // Isolate assignment side effects in the two arms with a role intersection.
    return checkConditionalExprFlow(node, expectedType);
  }
  if (syntax.kind == ast::SyntaxKind::BinaryExpr) {
    const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
    const auto op =
        static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
    const auto arithmetic = scalarArithmeticOperation(op);
    const auto comparison = scalarComparisonOperation(op);
    const auto operation = arithmetic != zc::none ? arithmetic : comparison;
    const bool logicalOp =
        op == ast::BinaryOperatorKind::LogAnd || op == ast::BinaryOperatorKind::LogOr;
    // An operand that synthesizes a type can constrain an adjacent literal.
    // Otherwise the arithmetic result constraint flows into both operands.
    // Logical operators short-circuit and must be checked in source order so
    // assignment side effects in the right operand are isolated below.
    const bool rightFirst = !logicalOp && isScalarLiteral(syntaxTree.node(left).kind) &&
                            !isScalarLiteral(syntaxTree.node(right).kind);
    const auto first = rightFirst ? right : left;
    const auto second = rightFirst ? left : right;
    auto operandHint = arithmetic != zc::none ? expectedType : zc::none;
    auto allowedHint = [&](TypeHint hint) -> TypeHint {
      ZC_IF_SOME(type, hint) {
        ZC_IF_SOME(kind, primitiveKindOf(input.semanticTypes, type)) {
          if (operation != zc::none &&
              primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operation), kind)) {
            return type;
          }
        }
      }
      return zc::none;
    };
    if (auto outcome = checkExpr(first, allowedHint(operandHint)); !outcome.matched()) {
      return outcome;
    }
    if (operandHint == zc::none || !isScalarLiteral(syntaxTree.node(first).kind)) {
      operandHint = typeOf(first);
    }
    if (logicalOp) {
      // The right operand is conditionally evaluated by short-circuit. Join
      // the role map across the evaluated and skipped paths so an assignment
      // inside the right operand cannot leak unconditionally.
      const auto rhsPre = snapshotBindingRoles();
      if (auto outcome = checkExpr(second, allowedHint(operandHint)); !outcome.matched()) {
        return outcome;
      }
      intersectBindingRoles(rhsPre.asPtr());
      return {};
    }
    return checkExpr(second, allowedHint(operandHint));
  }
  if (syntax.kind == ast::SyntaxKind::ArrayLiteral) {
    const ast::NodeList elements{syntax.payload.words[ast::kArrayLiteralElemsFirstWord],
                                 syntax.payload.words[ast::kArrayLiteralElemsSizeWord]};
    TypeHint elementHint;
    ZC_IF_SOME(expected, expectedType) {
      ZC_IF_SOME(data, lookupTypeData(input, expected)) {
        if (data.is<type::semantic::FixedArrayTypeData>()) {
          elementHint = data.get<type::semantic::FixedArrayTypeData>().element;
        }
      }
    }
    for (const auto element : syntaxTree.list(elements)) {
      if (auto outcome = checkExpr(element, elementHint); !outcome.matched()) return outcome;
      if (elementHint == zc::none) elementHint = typeOf(element);
    }
    return {};
  }
  ast::NodeId methodCallee;
  if (syntax.kind == ast::SyntaxKind::CallExpression) {
    const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
    ZC_IF_SOME(site, siteFor(callee)) {
      if (site.production == BodyProductionKind::OwnerLocalMethodReference) methodCallee = callee;
    }
  }
  CheckOutcome result;
  ast::visitChildNodeIds(syntaxTree, syntax, [&](ast::NodeId child) {
    if (!result.matched() || checkedNodes.contains(child.value)) return;
    if (child == methodCallee) {
      // The call owns method selection and argument diagnostics. Check the
      // receiver now and publish the callee's member fact after selection.
      result = checkChildren(child);
    } else if (syntax.kind == ast::SyntaxKind::TupleLiteral && expectedType != zc::none) {
      const auto data = lookupTypeData(input, ZC_ASSERT_NONNULL(expectedType));
      TypeHint hint;
      if (data != zc::none && ZC_ASSERT_NONNULL(data).is<type::semantic::TupleTypeData>()) {
        const ast::NodeList elements{syntax.payload.words[ast::kTupleLiteralElemsFirstWord],
                                     syntax.payload.words[ast::kTupleLiteralElemsSizeWord]};
        const auto& types = ZC_ASSERT_NONNULL(data).get<type::semantic::TupleTypeData>().elements;
        const auto nodes = syntaxTree.list(elements);
        for (size_t index = 0; index < nodes.size() && index < types.size(); ++index) {
          if (nodes[index] == child) hint = types[index];
        }
      }
      result = checkExpr(child, hint);
    } else if (syntax.kind == ast::SyntaxKind::ConditionalExpr &&
               child != ast::NodeId(syntax.payload.words[ast::kConditionalExprCondWord])) {
      result = checkExpr(child, expectedType);
    } else if (syntax.kind == ast::SyntaxKind::UnaryExpression &&
               child == ast::NodeId(syntax.payload.words[ast::kUnaryExpressionOperandWord])) {
      const auto op =
          static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
      const auto hint = op == ast::UnaryOperatorKind::Plus || op == ast::UnaryOperatorKind::Minus ||
                                op == ast::UnaryOperatorKind::BitNot
                            ? expectedType
                            : zc::none;
      result = checkExpr(child, hint);
    } else {
      result = checkNode(child);
    }
  });
  return result;
}

CheckOutcome BodyCheckingContext::checkStmt(ast::NodeId node) {
  if (!syntaxTree.contains(node) || checkedNodes.contains(node.value)) return {};
  checkedNodes.insert(node.value);
  const auto kind = syntaxTree.node(node).kind;
  if (kind == ast::SyntaxKind::IdentifierPattern) {
    ZC_IF_SOME(site, siteFor(node)) {
      if (site.production == BodyProductionKind::LateLocalDeclaration) {
        const auto declarator = syntaxTree.parentOf(node);
        for (const auto& annotation : annotations) {
          if (annotation.declarator != declarator) continue;
          recordNodeType(node, annotation.type);
          return {};
        }
        return rejectUnsupported(site);
      }
    }
  }
  if (kind == ast::SyntaxKind::MatchStmt) {
    ZC_IF_SOME(site, siteFor(node)) {
      TypeHint unused;
      return checkMatch(site, zc::none, unused);
    }
  }
  if (kind == ast::SyntaxKind::IfStmt) return checkIfStatementFlow(node);
  if (kind == ast::SyntaxKind::WhileStmt || kind == ast::SyntaxKind::DoWhileStatement ||
      kind == ast::SyntaxKind::ForStmt) {
    return checkLoopFlow(node);
  }
  if (kind == ast::SyntaxKind::ForInStatement) return checkForIn(node);
  if (kind == ast::SyntaxKind::SuspendStatement ||
      (isPattern(kind) && kind != ast::SyntaxKind::IdentifierPattern &&
       kind != ast::SyntaxKind::TuplePattern)) {
    ZC_IF_SOME(site, siteFor(node)) { return rejectUnsupported(site); }
  }
  return checkChildren(node);
}

CheckOutcome BodyCheckingContext::checkReturn(const BodyProductionSite& site,
                                              const TypeHint& producedType) {
  auto callable = returnValueOwner(input.boundModule, site.node);
  ZC_IF_SOME(owner, callable) {
    const auto closure = enclosingClosure(input, site.node);
    auto expected = callableSuccess(input.signatureFacts,
                                    closure != zc::none ? ZC_ASSERT_NONNULL(closure) : owner);
    auto ownerPreorder = definitionPreorder(input.boundModule, owner);
    if (expected == zc::none || ownerPreorder == zc::none) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
          owner, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType)));
    }
    ZC_IF_SOME(expectedType, expected) {
      ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
        if (ZC_ASSERT_NONNULL(producedType) != expectedType) {
          const auto actual = ZC_ASSERT_NONNULL(producedType);
          const auto contractCallable = closure != zc::none ? ZC_ASSERT_NONNULL(closure) : owner;
          // Chapter 11.1-11.2: a raising callable also accepts a residual
          // error value, one residual-union branch, or a matching role-bearing
          // error union. The success-only equality and dyn-erasure path below
          // remain the contract for every other value.
          if (returnContractAccepts(contractCallable, actual, site.node)) return {};
          if (site.production != BodyProductionKind::DynUpcast) {
            ZC_IF_SOME(erasure, checkDynErase(site, site.node, actual, expectedType,
                                              checked::CoercionSite::Return)) {
              return zc::mv(erasure);
            }
          }
          return BodyCheckingResult(
              attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, expectedType, actual),
                                   input, factStoreBrands));
        }
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkWrite(const BodyProductionSite& site,
                                             const TypeHint& producedType) {
  const auto& assignment = input.boundModule.tree().node(site.node);
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(assignment.payload.words[ast::kAssignmentExprRhsWord]);
  const auto& targetType = producedType;
  auto valueType = nodeTypeFact(value);
  if (targetType == zc::none || valueType == zc::none) {
    if (site.production == BodyProductionKind::DereferenceWrite) { return rejectUnsupported(site); }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType)));
  }
  ZC_IF_SOME(targetTypeEntry, targetType) {
    ZC_IF_SOME(valueTypeEntry, valueType) {
      if (targetTypeEntry != valueTypeEntry.value) {
        if (site.production == BodyProductionKind::LocalWrite &&
            dynAssignmentTarget(input.boundModule, input.identities, input.semanticTypes, site.node,
                                &input.importedSignatures) == targetTypeEntry) {
          ZC_IF_SOME(erasure, checkDynErase(site, value, valueTypeEntry.value, targetTypeEntry,
                                            checked::CoercionSite::AssignmentRhs)) {
            return zc::mv(erasure);
          }
        }
        // A write value whose type differs from the target place is an
        // ordinary user type error (ZOM4009), covering local writes,
        // owner-local field writes, and receiver field writes.
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectTypeMismatch(site, ownerOrdinal, targetTypeEntry, valueTypeEntry.value),
                input, factStoreBrands));
          }
        }
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType)));
      }
    }
  }
  if (site.production == BodyProductionKind::LocalWrite &&
      syntaxTree.node(target).kind == ast::SyntaxKind::IdentExpr) {
    ZC_IF_SOME(definition, resolvedDefinition(input.boundModule.bindings(), target)) {
      auto definitionEntry = input.identities.definition(definition);
      bool immutableTarget = false;
      if (definitionEntry != zc::none) {
        ZC_IF_SOME(entry, definitionEntry) {
          if (entry.record().kind() == identity::DefinitionKind::Constant) {
            immutableTarget = true;
          } else if (entry.record().kind() == identity::DefinitionKind::Static) {
            ZC_IF_SOME(signatureValue, valueSignatureOf(input.signatureFacts,
                                                        &input.importedSignatures, definition)) {
              immutableTarget = signatureValue.mutability == signature::Mutability::Const;
            }
          }
        }
      }
      if (immutableTarget) {
        auto fieldName =
            identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(ast::IdentId(
                input.boundModule.tree().node(target).payload.words[ast::kIdentExprNameWord])));
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)), input,
                factStoreBrands));
          }
        }
        return rejectUnsupported(site);
      }
    }
  }
  const auto assignmentOperator = static_cast<ast::AssignmentOperatorKind>(
      assignment.payload.words[ast::kAssignmentExprOpWord]);
  ZC_IF_SOME(operation, primitiveCompoundOperation(assignmentOperator)) {
    const auto operandKind = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(targetType));
    if (operandKind == zc::none ||
        !primitiveBinaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
      return rejectUnsupported(site);
    }
  }
  // RFC 0055: a write to an immutable (let) owner local that is already
  // initialized on the straight-line path is ZOM4024. This runs after the
  // ZOM4009 type-equality block so a type mismatch outranks the mutability
  // error, matching the field-write path. A first initialization of an
  // initializer-less let (FirstInitialization) is not rejected here.
  if (site.production == BodyProductionKind::LocalWrite &&
      writeRegistry.classify(site.node) == LocalWriteClass::ImmutableReinit) {
    auto fieldName =
        identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(ast::IdentId(
            input.boundModule.tree().node(target).payload.words[ast::kIdentExprNameWord])));
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)), input,
            factStoreBrands));
      }
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType)));
  }
  if (site.production == BodyProductionKind::OwnerLocalFieldWrite ||
      site.production == BodyProductionKind::ReceiverFieldWrite ||
      site.production == BodyProductionKind::ArrayElementWrite) {
    auto targetPlace = factEntry(places.asPtr(), target);
    if (targetPlace == zc::none) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
          zc::none, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Place)));
    }
    ZC_IF_SOME(place, targetPlace) {
      if (!place.value.mutablePlace) {
        if (site.production == BodyProductionKind::OwnerLocalFieldWrite) {
          // ZOM4024: a write to a non-mut field through a mut owner local
          auto fieldName = identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
              ast::IdentId(input.boundModule.tree()
                               .node(target)
                               .payload.words[ast::kMemberExpressionPropertyWord])));
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)), input,
                  factStoreBrands));
            }
          }
        }
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Place)));
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkLocalWrite(const BodyProductionSite& site,
                                                  TypeHint& producedType) {
  const auto& assignment = input.boundModule.tree().node(site.node);
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  producedType = ownerLocalReferenceType(input, target, nodeTypes.asPtr());
  if (producedType == zc::none && syntaxTree.contains(target) &&
      syntaxTree.node(target).kind == ast::SyntaxKind::IdentExpr) {
    ZC_IF_SOME(definition, resolvedDefinition(input.boundModule.bindings(), target)) {
      ZC_IF_SOME(signatureValue,
                 valueSignatureOf(input.signatureFacts, &input.importedSignatures, definition)) {
        producedType = signatureValue.type;
        return {};
      }
    }
  }
  if (producedType == zc::none) { return rejectUnsupported(site); }
  return {};
}

CheckOutcome BodyCheckingContext::checkOwnerLocalFieldWrite(const BodyProductionSite& site,
                                                            TypeHint& producedType) {
  const auto& assignment = input.boundModule.tree().node(site.node);
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  auto targetType = nodeTypeFact(target);
  auto targetPlace = factEntry(places.asPtr(), target);
  if (targetType == zc::none || targetPlace == zc::none) { return rejectUnsupported(site); }
  ZC_IF_SOME(type, targetType) {
    ZC_IF_SOME(place, targetPlace) {
      if (place.value.type != type.value) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      if (!place.value.mutablePlace) {
        // ZOM4024: a write to a non-mut field through a mut owner local
        auto fieldName = identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
            ast::IdentId(input.boundModule.tree()
                             .node(target)
                             .payload.words[ast::kMemberExpressionPropertyWord])));
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)), input,
                factStoreBrands));
          }
        }
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      producedType = type.value;
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkReceiverFieldWrite(const BodyProductionSite& site,
                                                          TypeHint& producedType) {
  const auto& assignment = input.boundModule.tree().node(site.node);
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  auto targetShape = thisReceiverFieldShape(input, target);
  auto destructorTargetShape = targetShape != zc::none ? zc::Maybe<DestructorFieldShape>{zc::none}
                                                       : destructorFieldShape(input, target);
  if (targetShape == zc::none && destructorTargetShape == zc::none) {
    return rejectUnsupported(site);
  }
  if (targetShape != zc::none && !ZC_ASSERT_NONNULL(targetShape).receiverMutable) {
    // A field write through a shared receiver is the same mutation error
    // as writing an immutable variable, naming the implicit receiver.
    zc::Maybe<uint32_t> ownerOrdinal;
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ownerOrdinal = definitionPreorder(input.boundModule, owner);
    }
    if (ownerOrdinal == zc::none) { return rejectUnsupported(site); }
    return BodyCheckingResult(attachRecoveryLedger(
        rejectCannotMutateSharedReceiver(site, ZC_ASSERT_NONNULL(ownerOrdinal)), input,
        factStoreBrands));
  }
  auto targetType = nodeTypeFact(target);
  auto targetPlace = factEntry(places.asPtr(), target);
  if (targetType == zc::none || targetPlace == zc::none) {
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
        zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  ZC_IF_SOME(type, targetType) {
    ZC_IF_SOME(place, targetPlace) {
      if (place.value.type != type.value || !place.value.mutablePlace) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      producedType = type.value;
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkArrayElementWrite(const BodyProductionSite& site,
                                                         TypeHint& producedType) {
  const auto& assignment = input.boundModule.tree().node(site.node);
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  ZC_IF_SOME(place, factEntry(places.asPtr(), target)) { producedType = place.value.type; }
  return {};
}

CheckOutcome BodyCheckingContext::checkScopeValue(const BodyProductionSite& site,
                                                  TypeHint& producedType) {
  producedType = scopeValueType(input, site.node, nodeTypes.asPtr());
  return {};
}

CheckOutcome BodyCheckingContext::checkUnsafeBlock(const BodyProductionSite& site,
                                                   TypeHint& producedType) {
  const auto& unsafeBlock = input.boundModule.tree().node(site.node);
  const ast::NodeId body(unsafeBlock.payload.words[ast::kUnsafeBlockExprBodyWord]);
  if (!input.boundModule.tree().contains(body) ||
      input.boundModule.tree().node(body).kind != ast::SyntaxKind::BlockStmt) {
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  const auto tailExpression = syntaxTree.blockTailExpression(body);
  producedType = tailExpression ? typeOf(tailExpression)
                                : internPrimitiveKind(input, type::semantic::PrimitiveKind::Unit);
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
