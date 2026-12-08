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

CheckOutcome BodyCheckingContext::checkNode(ast::NodeId node) {
  if (!syntaxTree.contains(node) || checkedNodes.contains(node.value)) return {};
  if (isExpression(syntaxTree.node(node).kind)) { return checkExpr(node, expectedChild(node)); }
  return checkStmt(node);
}

CheckOutcome BodyCheckingContext::checkChildren(ast::NodeId node, TypeHint expectedType) {
  const auto& syntax = syntaxTree.node(node);
  if (syntax.kind == ast::SyntaxKind::BinaryExpr) {
    const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
    const auto op =
        static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
    const auto arithmetic = scalarArithmeticOperation(op);
    const auto comparison = scalarComparisonOperation(op);
    const auto operation = arithmetic != zc::none ? arithmetic : comparison;
    // An operand that synthesizes a type can constrain an adjacent literal.
    // Otherwise the arithmetic result constraint flows into both operands.
    const bool rightFirst = isScalarLiteral(syntaxTree.node(left).kind) &&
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
    return checkExpr(second, allowedHint(operandHint));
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
  if (kind == ast::SyntaxKind::MatchStmt) bindMatchPatterns(node);
  if (kind == ast::SyntaxKind::SuspendStatement ||
      (isPattern(kind) && kind != ast::SyntaxKind::IdentifierPattern &&
       kind != ast::SyntaxKind::TuplePattern)) {
    ZC_IF_SOME(site, siteFor(node)) { return rejectUnsupported(site); }
  }
  return checkChildren(node);
}

void BodyCheckingContext::bindMatchPatterns(ast::NodeId node) {
  const auto& matchNode = input.boundModule.tree().node(node);
  if (matchNode.kind != ast::SyntaxKind::MatchStmt) return;
  const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                           matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
  if (!input.boundModule.tree().contains(arms)) return;
  for (size_t armIndex = 0; armIndex < arms.size; ++armIndex) {
    const ast::NodeId armId = input.boundModule.tree().list(arms)[armIndex];
    if (!input.boundModule.tree().contains(armId)) continue;
    const auto& arm = input.boundModule.tree().node(armId);
    if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
    const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
    if (!input.boundModule.tree().contains(pattern) ||
        input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::EnumPattern) {
      continue;
    }
    const uint32_t argsSize =
        input.boundModule.tree().node(pattern).payload.words[ast::kEnumPatternArgsSizeWord];
    if (argsSize == 0) continue;
    auto resolution = resolveEnumPatternVariant(input, pattern);
    ZC_IF_SOME(value, resolution.shape) {
      if (value.payload.size() != argsSize) continue;
      const ast::NodeList args{
          input.boundModule.tree().node(pattern).payload.words[ast::kEnumPatternArgsFirstWord],
          argsSize};
      if (!input.boundModule.tree().contains(args)) continue;
      for (size_t argIndex = 0; argIndex < args.size; ++argIndex) {
        const ast::NodeId bindingNode = input.boundModule.tree().list(args)[argIndex];
        if (input.boundModule.tree().contains(bindingNode) &&
            input.boundModule.tree().node(bindingNode).kind == ast::SyntaxKind::IdentifierPattern) {
          recordNodeType(bindingNode, value.payload[argIndex]);
        }
      }
    }
  }
}

CheckOutcome BodyCheckingContext::checkReturn(const BodyProductionSite& site,
                                              const TypeHint& producedType) {
  auto callable = returnValueOwner(input.boundModule, site.node);
  ZC_IF_SOME(owner, callable) {
    auto expected = callableSuccess(input.signatureFacts, owner);
    auto ownerPreorder = definitionPreorder(input.boundModule, owner);
    if (expected == zc::none || ownerPreorder == zc::none) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
          owner, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType)));
    }
    ZC_IF_SOME(expectedType, expected) {
      ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
        if (ZC_ASSERT_NONNULL(producedType) != expectedType) {
          // A concrete return value coerces to an erasable dyn return type
          // via a concrete-to-dyn DynErase, mirroring the annotated
          // initializer decision. The adjustment is attached after the
          // witness store is frozen. This selects the implementation.
          bool returnErased = false;
          if (producedType != zc::none && site.production != BodyProductionKind::DynUpcast) {
            auto returnExistential = erasableExistentialType(input.semanticTypes, expectedType);
            ZC_IF_SOME(existential, returnExistential) {
              ZC_IF_SOME(impl,
                         selectDynEraseImpl(input, ZC_ASSERT_NONNULL(producedType), existential)) {
                zc::Vector<checked::AssociatedTypeBindingData> bindings;
                for (const auto& binding : existential.associatedBindings) {
                  bindings.add(
                      checked::AssociatedTypeBindingData{binding.associated, binding.type});
                }
                dynErases.add(SelectedDynErase{site.node, ZC_ASSERT_NONNULL(producedType),
                                               expectedType, existential.principal.definition, impl,
                                               zc::mv(bindings), checked::CoercionSite::Return});
                returnErased = true;
              }
            }
            if (!returnErased && returnExistential != zc::none) {
              // An erasable existential with no selected impl is either a
              // genuine missing obligation (no impl exists -> ZOM4018) or
              // an impl that the non-generic erasure slice cannot lower
              // yet (generic concrete or generic impl -> ZOM4124).
              const auto& existentialValue = ZC_ASSERT_NONNULL(returnExistential);
              if (hasImplForErasureOutsideSlice(input, ZC_ASSERT_NONNULL(producedType),
                                                existentialValue)) {
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectGenericErasureUnsupported(site, ownerOrdinal,
                                                    ZC_ASSERT_NONNULL(producedType),
                                                    existentialValue.principal.definition),
                    input, factStoreBrands));
              }
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectTraitNotImplemented(site, ownerOrdinal, ZC_ASSERT_NONNULL(producedType),
                                            existentialValue.principal.definition),
                  input, factStoreBrands));
            }
          }
          if (!returnErased) {
            return BodyCheckingResult(
                attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, expectedType,
                                                        ZC_ASSERT_NONNULL(producedType)),
                                     input, factStoreBrands));
          }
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
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType)));
  }
  ZC_IF_SOME(targetTypeEntry, targetType) {
    ZC_IF_SOME(valueTypeEntry, valueType) {
      if (targetTypeEntry != valueTypeEntry.value) {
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

CheckOutcome BodyCheckingContext::checkRawPointerWrite(const BodyProductionSite& site,
                                                       TypeHint& producedType) {
  const auto& assignment = input.boundModule.tree().node(site.node);
  const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId operand(
      input.boundModule.tree().node(target).payload.words[ast::kUnaryExpressionOperandWord]);
  auto pointerType = callableParameterReferenceType(input, operand);
  if (pointerType == zc::none) { return rejectUnsupported(site); }
  ZC_IF_SOME(type, pointerType) {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<type::semantic::RawPointerTypeData>()) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    const auto& rawPointer = data.get<type::semantic::RawPointerTypeData>();
    if (rawPointer.mutability != type::semantic::Mutability::Mutable) {
      zc::Maybe<uint32_t> ownerOrdinal;
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ownerOrdinal = definitionPreorder(input.boundModule, owner);
      }
      if (ownerOrdinal == zc::none) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      auto operandName =
          identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(ast::IdentId(
              input.boundModule.tree().node(operand).payload.words[ast::kIdentExprNameWord])));
      return BodyCheckingResult(
          attachRecoveryLedger(rejectCannotMutateImmutableVariable(
                                   site, ZC_ASSERT_NONNULL(ownerOrdinal), zc::mv(operandName)),
                               input, factStoreBrands));
    }
    // The unsafe-operation fact is produced by the ReferenceDereference
    // production on the deref node; the write site only needs to
    // contribute its node-type fact (the pointee type) so the
    // assignment type-match check and the enclosing unsafe-block
    // tail-expression lookup can resolve it.
    producedType = rawPointer.pointee;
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
  const auto& blockNode = input.boundModule.tree().node(body);
  const ast::NodeList statements{blockNode.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 blockNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
  if (!input.boundModule.tree().contains(statements) || statements.empty()) {
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  ast::NodeId tailStatement = input.boundModule.tree().list(statements)[statements.size - 1];
  if (input.boundModule.tree().node(tailStatement).kind == ast::SyntaxKind::StatementListItem) {
    tailStatement = ast::NodeId(input.boundModule.tree()
                                    .node(tailStatement)
                                    .payload.words[ast::kStatementListItemItemWord]);
  }
  if (!input.boundModule.tree().contains(tailStatement) ||
      input.boundModule.tree().node(tailStatement).kind != ast::SyntaxKind::ExpressionStatement) {
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  const ast::NodeId tailExpression(input.boundModule.tree()
                                       .node(tailStatement)
                                       .payload.words[ast::kExpressionStatementExpressionWord]);
  auto tailType = nodeTypeFact(tailExpression);
  if (tailType == zc::none) {
    // An unsafe block tail whose expression type is produced by a later
    // production stage is legal source the body slice cannot lower yet.
    // Drain it as ZOM4099/ZOM4125 rather than a missing-fact invariant.
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(value, tailType) { producedType = value.value; }
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
