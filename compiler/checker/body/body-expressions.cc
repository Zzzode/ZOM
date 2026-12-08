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
#include "compiler/checker/facts/constant-evaluation.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

TypeHint BodyCheckingContext::expectedChild(ast::NodeId node) const {
  const auto parent = syntaxTree.parentOf(node);
  if (!syntaxTree.contains(parent)) return zc::none;
  const auto& syntax = syntaxTree.node(parent);
  switch (syntax.kind) {
    case ast::SyntaxKind::VariableDeclarator:
      return ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                               input.semanticTypes, node,
                                               &input.importedSignatures);
    case ast::SyntaxKind::ReturnStmt:
      ZC_IF_SOME(owner, returnValueOwner(input.boundModule, node)) {
        return callableSuccess(input.signatureFacts, owner);
      }
      break;
    case ast::SyntaxKind::AssignmentExpr:
      if (node == ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord])) {
        return typeOf(ast::NodeId(syntax.payload.words[ast::kAssignmentExprLhsWord]));
      }
      break;
    case ast::SyntaxKind::CastExpression:
      if (node == ast::NodeId(syntax.payload.words[ast::kCastExpressionExprWord]) &&
          isScalarLiteral(syntaxTree.node(node).kind) &&
          syntaxTree.node(node).kind != ast::SyntaxKind::FloatLiteralExpr) {
        const ast::NodeId target(syntax.payload.words[ast::kCastExpressionTyWord]);
        return probeSourceType(input.boundModule, input.identities, input.semanticTypes, target,
                               &input.importedSignatures);
      }
      break;
    case ast::SyntaxKind::ArrayLiteral:
      ZC_IF_SOME(type, ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                         input.semanticTypes, parent,
                                                         &input.importedSignatures)) {
        ZC_IF_SOME(data, lookupTypeData(input, type)) {
          if (data.is<type::semantic::FixedArrayTypeData>()) {
            return data.get<type::semantic::FixedArrayTypeData>().element;
          }
        }
      }
      break;
    case ast::SyntaxKind::ObjectProperty: {
      const auto aggregate = syntaxTree.parentOf(parent);
      if (!syntaxTree.contains(aggregate) ||
          syntaxTree.node(aggregate).kind != ast::SyntaxKind::StructLiteralExpr ||
          syntax.payload.words[ast::kObjectPropertyShortFormWord] != 0) {
        break;
      }
      const ast::NodeId typeSyntax(
          syntaxTree.node(aggregate).payload.words[ast::kStructLiteralExprTyWord]);
      ZC_IF_SOME(type, probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                       typeSyntax, &input.importedSignatures)) {
        ZC_IF_SOME(data, lookupTypeData(input, type)) {
          if (data.is<type::semantic::NominalTypeData>()) {
            const auto name =
                syntaxTree.ident(ast::IdentId(syntax.payload.words[ast::kObjectPropertyNameWord]));
            ZC_IF_SOME(field, nominalFieldShape(input, data.get<type::semantic::NominalTypeData>(),
                                                name)) {
              return field.type;
            }
          }
        }
      }
      break;
    }
    case ast::SyntaxKind::CallExpression: {
      const ast::NodeList arguments{syntax.payload.words[ast::kCallExpressionArgsFirstWord],
                                    syntax.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!syntaxTree.contains(arguments)) break;
      const auto nodes = syntaxTree.list(arguments);
      for (size_t index = 0; index < nodes.size(); ++index) {
        if (nodes[index] != node) continue;
        ZC_IF_SOME(callable, directCallShape(input, parent)) {
          if (index < callable.parameters.size()) return callable.parameters[index];
          break;
        }
        ZC_IF_SOME(callable, concreteMethodCallShape(input, parent, nodeTypes.asPtr())) {
          if (index < callable.parameters.size()) return callable.parameters[index];
          break;
        }
        if (dynMethodCallShape(input, parent, nodeTypes.asPtr()) == zc::none) {
          ZC_IF_SOME(callable,
                     resolveExtendedDynMethodCallShape(input, parent, nodeTypes.asPtr())) {
            if (callable.parameters.size() == nodes.size()) return callable.parameters[index];
            break;
          }
        }
        ZC_IF_SOME(call, siteFor(parent)) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, parent)) {
            ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
              ZC_IF_SOME(resolution,
                         resolveGenericDirectCall(input, call, ordinal, nodeTypes.asPtr())) {
                if (resolution.is<GenericCallAdmission>()) {
                  const auto& parameters = resolution.get<GenericCallAdmission>().parameters;
                  if (index < parameters.size()) return parameters[index];
                }
              }
            }
          }
        }
        ZC_IF_SOME(construction, enumVariantConstructionShape(input, parent)) {
          if (index < construction.payload.size()) return construction.payload[index];
        }
        break;
      }
      break;
    }
    default:
      break;
  }
  return zc::none;
}

CheckOutcome BodyCheckingContext::rejectUnsupported(const BodyProductionSite& site) const {
  ZC_IF_SOME(failure, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
    return zc::mv(failure);
  }
  return BodyCheckingResult(rejectInvariant(
      signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
      zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
}

CheckOutcome BodyCheckingContext::checkExpr(ast::NodeId node, TypeHint expectedType) {
  if (!syntaxTree.contains(node) || checkedNodes.contains(node.value)) return {};
  checkedNodes.insert(node.value);
  const auto& syntax = syntaxTree.node(node);
  auto site = siteFor(node);
  if (site == zc::none) {
    if (syntax.kind == ast::SyntaxKind::SpawnExpression &&
        callFormSpawnInnerCall(syntaxTree, node) != zc::none) {
      ZC_IF_SOME(type, taskSpawnIntrinsicHandleType(input)) { recordNodeType(node, type); }
    }
    return checkChildren(node);
  }
  const auto& current = ZC_ASSERT_NONNULL(site);
  if (current.production != BodyProductionKind::Unsupported) {
    if (auto outcome = checkChildren(node, expectedType); !outcome.matched()) { return outcome; }
  }
  TypeHint producedType;
  if (auto outcome = synthesize(current, expectedType, producedType); !outcome.matched()) {
    return outcome;
  }
  if (producedType == zc::none) return rejectUnsupported(current);
  if (current.production == BodyProductionKind::ConcreteMethodCall) {
    const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
    if (auto outcome = checkNode(callee); !outcome.matched()) { return outcome; }
  }
  if (syntax.kind == ast::SyntaxKind::AssignmentExpr) {
    if (auto outcome = checkWrite(current, producedType); !outcome.matched()) { return outcome; }
  }
  if (auto outcome = checkReturn(current, producedType); !outcome.matched()) { return outcome; }
  recordNodeType(node, ZC_ASSERT_NONNULL(producedType));
  return {};
}

CheckOutcome BodyCheckingContext::checkLiteral(const BodyProductionSite& site,
                                               TypeHint expectedType, TypeHint& producedType) {
  auto emitted = scalar_literal::FactEmitter::emit(scalar_literal::FactEmissionInput{
      context, module, syntaxTree, site.node, site.key, parsedModule.source(), input.identities,
      input.semanticTypes, expectedType});
  if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
    return BodyCheckingResult(zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>());
  }
  if (emitted.is<checked::CheckedFactsSourceRejected>()) {
    return BodyCheckingResult(attachRecoveryLedger(
        zc::mv(emitted).get<checked::CheckedFactsSourceRejected>(), input, factStoreBrands));
  }
  auto facts = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
  producedType = facts.nodeType.value;
  literals.add(zc::mv(facts.literal));
  return {};
}

CheckOutcome BodyCheckingContext::synthesize(const BodyProductionSite& site, TypeHint expectedType,
                                             TypeHint& producedType) {
  if (site.production == BodyProductionKind::Unsupported)
    return checkUnsupported(site, producedType);
  switch (syntaxTree.node(site.node).kind) {
    case ast::SyntaxKind::IdentExpr:
      return checkIdentifierReference(site, producedType);
    case ast::SyntaxKind::CallExpression:
      if (site.production == BodyProductionKind::ConcreteMethodCall) {
        return checkConcreteMethodCall(site, producedType);
      }
      if (site.production == BodyProductionKind::EnumVariantConstruction) {
        return checkEnumVariantConstruction(site, producedType);
      }
      return checkDirectCall(site, producedType);
    case ast::SyntaxKind::IndexExpression:
      return checkReadIndex(site, producedType);
    case ast::SyntaxKind::BinaryExpr:
      return checkPrimitiveBinaryOperation(site, producedType);
    case ast::SyntaxKind::UnaryExpression:
      if (site.production == BodyProductionKind::ReferenceDereference) {
        return checkReferenceDereference(site, producedType);
      }
      if (site.production == BodyProductionKind::ReferenceReborrow) {
        return checkReferenceReborrow(site, producedType);
      }
      if (site.production == BodyProductionKind::LocalBorrow) {
        return checkLocalBorrow(site, producedType);
      }
      return checkPrimitiveUnaryOperation(site, producedType);
    case ast::SyntaxKind::PostfixExpression:
      if (site.production == BodyProductionKind::ErrorOperator) {
        return checkErrorOperator(site, producedType);
      }
      return checkPostfixIncrement(site, producedType);
    case ast::SyntaxKind::CastExpression:
      if (site.production == BodyProductionKind::DynUpcast) {
        return checkDynUpcast(site, producedType);
      }
      return checkIntegerCast(site, producedType);
    case ast::SyntaxKind::ConditionalExpr:
      return checkConditionalExpression(site, producedType);
    case ast::SyntaxKind::MatchExpr:
      return checkMatchExpression(site, producedType);
    case ast::SyntaxKind::AssignmentExpr:
      switch (site.production) {
        case BodyProductionKind::LocalWrite:
          return checkLocalWrite(site, producedType);
        case BodyProductionKind::OwnerLocalFieldWrite:
          return checkOwnerLocalFieldWrite(site, producedType);
        case BodyProductionKind::ReceiverFieldWrite:
          return checkReceiverFieldWrite(site, producedType);
        case BodyProductionKind::RawPointerWrite:
          return checkRawPointerWrite(site, producedType);
        case BodyProductionKind::ArrayElementWrite:
          return checkArrayElementWrite(site, producedType);
        default:
          return rejectUnsupported(site);
      }
    case ast::SyntaxKind::MemberExpression:
      if (site.production == BodyProductionKind::StaticLength) {
        const auto& member = syntaxTree.node(site.node);
        const auto source =
            typeOf(ast::NodeId(member.payload.words[ast::kMemberExpressionObjectWord]));
        ZC_IF_SOME(sourceType, source) {
          ZC_IF_SOME(data, lookupTypeData(input, sourceType)) {
            if (data.is<type::semantic::FixedArrayTypeData>() ||
                data.primitiveKind() == type::semantic::PrimitiveKind::Str) {
              producedType = internPrimitiveKind(input, type::semantic::PrimitiveKind::I32);
            }
          }
        }
        return {};
      }
      if (site.production == BodyProductionKind::EnumVariantValue) {
        return checkEnumVariantValue(site, producedType);
      }
      if (site.production == BodyProductionKind::OwnerLocalMethodReference) {
        return checkOwnerLocalMethodReference(site, producedType);
      }
      return checkOwnerLocalFieldReference(site, producedType);
    case ast::SyntaxKind::StructLiteralExpr:
      return checkStructLiteral(site, producedType);
    case ast::SyntaxKind::ArrayLiteral:
      return checkArrayLiteral(site, producedType);
    case ast::SyntaxKind::TupleLiteral:
      return checkTupleLiteral(site, producedType);
    case ast::SyntaxKind::UnsafeBlockExpr:
      return checkUnsafeBlock(site, producedType);
    case ast::SyntaxKind::LambdaExpression:
    case ast::SyntaxKind::FunctionExpression:
      return checkClosureValue(site, producedType);
    case ast::SyntaxKind::ScopeExpression:
      return checkScopeValue(site, producedType);
    default:
      if (isScalarLiteral(syntaxTree.node(site.node).kind)) {
        return checkLiteral(site, expectedType, producedType);
      }
      return rejectUnsupported(site);
  }
}

CheckOutcome BodyCheckingContext::checkIdentifierReference(const BodyProductionSite& site,
                                                           TypeHint& producedType) {
  auto shape = directCallableShape(input, site.node);
  ZC_IF_SOME(value, shape) { producedType = value.calleeType; }
  if (producedType == zc::none) {
    producedType = ownerLocalReferenceType(input, site.node, nodeTypes.asPtr());
  }
  if (producedType == zc::none) { producedType = callableParameterReferenceType(input, site.node); }
  // When this reference is itself an owner local's initializer, the local's
  // declared annotation is authoritative and the initializer must match it.
  // `ownerLocalReferenceType` reports a local's type as its initializer's
  // type, so without this check `let x: bool = a` with an i32 `a` binds a
  // bool local to an i32 and the mismatch is never reported. The
  // primitive-binary path already performs the same comparison for
  // `let x: bool = a + b`; this extends it to a bare reference.
  ZC_IF_SOME(produced, producedType) {
    ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                           input.semanticTypes, site.node,
                                                           &input.importedSignatures)) {
      if (declared != produced) {
        // A concrete initializer assigned to an annotated dyn
        // existential is a concrete-to-dyn coercion, not a mismatch,
        // when a unique applicable impl exists. The initializer node
        // keeps its concrete type; the local binds to the declared
        // existential at the definition-type decision point below.
        auto existentialRef = erasableExistentialType(input.semanticTypes, declared);
        bool erased = false;
        ZC_IF_SOME(existential, existentialRef) {
          ZC_IF_SOME(impl, selectDynEraseImpl(input, produced, existential)) {
            zc::Vector<checked::AssociatedTypeBindingData> bindings;
            for (const auto& binding : existential.associatedBindings) {
              bindings.add(checked::AssociatedTypeBindingData{binding.associated, binding.type});
            }
            dynErases.add(SelectedDynErase{site.node, produced, declared,
                                           existential.principal.definition, impl, zc::mv(bindings),
                                           checked::CoercionSite::AnnotatedInitializer});
            erased = true;
          }
        }
        if (!erased) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              // An erasable existential with no selected impl is either a
              // genuine missing obligation (no impl exists -> ZOM4018) or
              // an impl that the non-generic erasure slice cannot lower
              // yet (generic concrete or generic impl -> ZOM4124). Every
              // other declared/produced disagreement is ZOM4009.
              if (existentialRef != zc::none) {
                const auto& existentialValue = ZC_ASSERT_NONNULL(existentialRef);
                if (hasImplForErasureOutsideSlice(input, produced, existentialValue)) {
                  return BodyCheckingResult(attachRecoveryLedger(
                      rejectGenericErasureUnsupported(site, ownerOrdinal, produced,
                                                      existentialValue.principal.definition),
                      input, factStoreBrands));
                }
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectTraitNotImplemented(site, ownerOrdinal, produced,
                                              existentialValue.principal.definition),
                    input, factStoreBrands));
              }
              return BodyCheckingResult(
                  attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, declared, produced),
                                       input, factStoreBrands));
            }
          }
        }
      }
    }
  }
  if (producedType == zc::none) {
    // RFC 0056: the callee identifier of a generic direct call carries
    // the unsubstituted generic function type as its node fact; the
    // call-expression site carries the substitution evidence.
    producedType = genericDirectCalleeType(input, site.node);
  }
  if (producedType == zc::none) return rejectUnsupported(site);
  return {};
}

CheckOutcome BodyCheckingContext::checkPrimitiveBinaryOperation(const BodyProductionSite& site,
                                                                TypeHint& producedType) {
  auto shape = primitiveBinaryOperationShape(input, site.node, nodeTypes.asPtr());
  if (shape == zc::none) {
    const auto& syntax = input.boundModule.tree().node(site.node);
    if (static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]) ==
        ast::BinaryOperatorKind::Add) {
      const ast::NodeId lhs(syntax.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId rhs(syntax.payload.words[ast::kBinaryExprRhsWord]);
      const auto left = typeOf(lhs);
      const auto right = typeOf(rhs);
      if (left != zc::none && left == right &&
          primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(left)) ==
              type::semantic::PrimitiveKind::Str) {
        if (syntaxTree.node(lhs).kind != ast::SyntaxKind::StringLiteralExpr ||
            syntaxTree.node(rhs).kind != ast::SyntaxKind::StringLiteralExpr) {
          return rejectUnsupported(site);
        }
        const auto type = ZC_ASSERT_NONNULL(left);
        shape = PrimitiveBinaryOperationShape{lhs, rhs, type, type, PrimitiveOperation::Add};
      }
    }
  }
  if (shape == zc::none) {
    // The shape validator refuses both forms this slice cannot lower yet
    // and operations the operator is not defined for. Only the second is
    // a user error; report it as ZOM4029 for a comparison or ZOM4028 for
    // an arithmetic operation instead of a compiler invariant. Everything
    // else keeps the existing fail-closed rejection.
    auto invalidOperands = invalidBinaryOperandTypes(input, site.node, nodeTypes.asPtr());
    ZC_IF_SOME(operands, invalidOperands) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectInvalidBinaryOperands(site, ownerOrdinal, operands), input, factStoreBrands));
        }
      }
    }
    // A binary whose operands are well-typed but whose result disagrees
    // with the annotation of the local it initializes (`let x: bool = a + b`)
    // is likewise a user error, and the same mismatch as the
    // bare-identifier form, so it reports ZOM4009.
    auto initializerMismatch = binaryInitializerTypeMismatch(input, site.node, nodeTypes.asPtr());
    ZC_IF_SOME(mismatch, initializerMismatch) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectTypeMismatch(site, ownerOrdinal, mismatch.declaredType, mismatch.producedType),
              input, factStoreBrands));
        }
      }
    }
    // An operator the checker does not implement yet is specified language
    // syntax, not a compiler invariant, so it reports ZOM4103.
    ZC_IF_SOME(operation, unsupportedBinaryOperator(input, site.node)) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(
              attachRecoveryLedger(rejectUnsupportedBinaryOperator(site, ownerOrdinal, operation),
                                   input, factStoreBrands));
        }
      }
    }
    // A supported operator with no operand the local-binary slice can
    // resolve (e.g. a module-level function used as a value, `g + 1`) is a
    // capability gap, not an invariant: drain it as ZOM4099.
    if (primitiveBinaryLacksReferenceOperand(input, site.node, nodeTypes.asPtr())) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input, factStoreBrands));
        }
      }
    }
    // A well-typed binary whose shape the lowering slice cannot emit
    // (e.g. an arithmetic operation in a condition position) is a
    // capability gap, not an invariant. Drain it as ZOM4099/ZOM4125
    // rather than a missing-fact invariant.
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(value, shape) {
    if (syntaxTree.node(value.leftNode).kind == ast::SyntaxKind::IntLiteral &&
        syntaxTree.node(value.rightNode).kind == ast::SyntaxKind::IntLiteral) {
      ZC_IF_SOME(literal, factEntry(literals.asPtr(), value.rightNode)) {
        if (constant_evaluation::hasInvalidIntegerDivisor(value.operation, literal.value.literal)) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectConstantArithmeticFailure(site, ordinal, value.operation), input,
                  factStoreBrands));
            }
          }
        }
      }
    }
    producedType = value.resultType;
    zc::Maybe<checked::CheckedArgumentFact> noReceiver;
    zc::Maybe<signature::ReceiverMode> noReceiverMode;
    zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
    zc::Vector<checked::CheckedArgumentFact> arguments;
    zc::Maybe<checked::CoercionAdjustment> noLeftAdjustment;
    zc::Maybe<checked::CoercionAdjustment> noRightAdjustment;
    arguments.add(checked::CheckedArgumentFact{value.leftNode, value.operandType, value.operandType,
                                               zc::mv(noLeftAdjustment)});
    arguments.add(checked::CheckedArgumentFact{value.rightNode, value.operandType,
                                               value.operandType, zc::mv(noRightAdjustment)});
    zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
    zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
    zc::Maybe<identity::SemanticTypeId> noRaises;
    calls.add(checked::CallFactMap::Entry{
        site.node,
        checked::TypedCallFact{
            site.node,
            checked::CheckedCallEnvelope{
                checked::SelectedCallable(checked::PrimitiveCallable{value.operation}),
                value.operandType, zc::mv(noReceiver), zc::mv(noReceiverMode),
                zc::mv(noReceiverAdjustment), zc::mv(arguments), value.resultType, value.resultType,
                zc::mv(noSubstitutions), zc::mv(noWitnesses), zc::mv(noRaises)},
            site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkPrimitiveUnaryOperation(const BodyProductionSite& site,
                                                               TypeHint& producedType) {
  auto shape = primitiveUnaryOperationShape(input, site.node, nodeTypes.asPtr());
  if (shape == zc::none) {
    // The shape validator refuses both forms this slice cannot lower yet
    // and operands the operator is not defined for. Only the second is a
    // user error; report it as ZOM4132 instead of a compiler invariant.
    // Everything else keeps the existing fail-closed rejection.
    auto invalidOperands = invalidUnaryOperandTypes(input, site.node, nodeTypes.asPtr());
    ZC_IF_SOME(operands, invalidOperands) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectInvalidUnaryOperands(site, ownerOrdinal, operands), input, factStoreBrands));
        }
      }
    }
    // A primitive unary operator whose operand type cannot be resolved
    // (e.g. a bare literal with no reference anchor) is a capability
    // gap, not a type error. Drain it as ZOM4099/ZOM4125 rather than a
    // missing-fact invariant.
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(value, shape) {
    producedType = value.resultType;
    zc::Maybe<checked::CheckedArgumentFact> noReceiver;
    zc::Maybe<signature::ReceiverMode> noReceiverMode;
    zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
    zc::Vector<checked::CheckedArgumentFact> arguments;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    arguments.add(checked::CheckedArgumentFact{value.operandNode, value.operandType,
                                               value.operandType, zc::mv(noAdjustment)});
    zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
    zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
    zc::Maybe<identity::SemanticTypeId> noRaises;
    calls.add(checked::CallFactMap::Entry{
        site.node,
        checked::TypedCallFact{
            site.node,
            checked::CheckedCallEnvelope{
                checked::SelectedCallable(checked::PrimitiveCallable{value.operation}),
                value.operandType, zc::mv(noReceiver), zc::mv(noReceiverMode),
                zc::mv(noReceiverAdjustment), zc::mv(arguments), value.resultType, value.resultType,
                zc::mv(noSubstitutions), zc::mv(noWitnesses), zc::mv(noRaises)},
            site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkPostfixIncrement(const BodyProductionSite& site,
                                                        TypeHint& producedType) {
  // A postfix increment/decrement on a mutable owner local or callable
  // parameter reference. The HIR builder desugars the write to
  // `x = x + 1` (or `x = x - 1`), reusing the binary-write path. The
  // call fact records the primitive operation for downstream
  // verification; the result type is the operand type. A non-numeric
  // operand is a type error (ZOM4031); a numeric parameter that the
  // HIR builder cannot write yet stays a capability-gap drain.
  const auto& postfix = input.boundModule.tree().node(site.node);
  const auto postfixOperator =
      static_cast<ast::PostfixOperatorKind>(postfix.payload.words[ast::kPostfixExpressionOpWord]);
  const ast::NodeId operand(postfix.payload.words[ast::kPostfixExpressionOperandWord]);
  auto operandType = ownerLocalReferenceType(input, operand, nodeTypes.asPtr());
  if (operandType == zc::none) { operandType = callableParameterReferenceType(input, operand); }
  if (operandType == zc::none) {
    // A postfix increment/decrement whose operand type cannot be
    // resolved is legal source the body slice cannot lower yet. Drain
    // it as ZOM4099/ZOM4125 rather than a missing-fact invariant.
    return rejectUnsupported(site);
  }
  if (integerPrimitiveKind(input.semanticTypes, ZC_ASSERT_NONNULL(operandType)) == zc::none) {
    // The operand is not an integer primitive. Float operands are a
    // capability gap (the desugaring uses integer literal 1, not 1.0)
    // and keep the drain. Non-numeric operands (bool, char, str, unit,
    // aggregate) are a type error: report ZOM4031.
    const auto kind = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(operandType));
    const bool isFloat =
        kind != zc::none && (ZC_ASSERT_NONNULL(kind) == type::semantic::PrimitiveKind::F32 ||
                             ZC_ASSERT_NONNULL(kind) == type::semantic::PrimitiveKind::F64);
    if (isFloat) { return rejectUnsupported(site); }
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectPostfixUpdateRequiresNumeric(site, ownerOrdinal, ZC_ASSERT_NONNULL(operandType)),
            input, factStoreBrands));
      }
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  // An integer operand on a parameter (not a mutable owner local) is a
  // capability gap: the HIR binary-write path cannot write to
  // parameters yet. Drain as ZOM4099 rather than admitting a write the
  // backend cannot lower.
  if (!isMutableOwnerLocal(input.boundModule, operand)) { return rejectUnsupported(site); }
  ZC_IF_SOME(value, operandType) {
    producedType = value;
    const auto primitiveOperation = postfixOperator == ast::PostfixOperatorKind::Increment
                                        ? PrimitiveOperation::PostIncrement
                                        : PrimitiveOperation::PostDecrement;
    zc::Maybe<checked::CheckedArgumentFact> noReceiver;
    zc::Maybe<signature::ReceiverMode> noReceiverMode;
    zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
    zc::Vector<checked::CheckedArgumentFact> arguments;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    arguments.add(checked::CheckedArgumentFact{operand, value, value, zc::mv(noAdjustment)});
    zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
    zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
    zc::Maybe<identity::SemanticTypeId> noRaises;
    calls.add(checked::CallFactMap::Entry{
        site.node,
        checked::TypedCallFact{
            site.node,
            checked::CheckedCallEnvelope{
                checked::SelectedCallable(checked::PrimitiveCallable{primitiveOperation}), value,
                zc::mv(noReceiver), zc::mv(noReceiverMode), zc::mv(noReceiverAdjustment),
                zc::mv(arguments), value, value, zc::mv(noSubstitutions), zc::mv(noWitnesses),
                zc::mv(noRaises)},
            site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkIntegerCast(const BodyProductionSite& site,
                                                   TypeHint& producedType) {
  // An integer `as` cast over a scalar literal inner expression. The
  // literal adopts the cast target type, so the cast is a widening or
  // identity conversion that lowers to a no-op. The cast fact records
  // the source/target/result types for downstream verification.
  const auto& castNode = input.boundModule.tree().node(site.node);
  const ast::NodeId castExpr(castNode.payload.words[ast::kCastExpressionExprWord]);
  const ast::NodeId castTy(castNode.payload.words[ast::kCastExpressionTyWord]);
  auto targetType = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                    castTy, &input.importedSignatures);
  auto sourceType = nodeTypeFact(castExpr);
  if (targetType == zc::none || sourceType == zc::none) { return rejectUnsupported(site); }
  const auto source = ZC_ASSERT_NONNULL(sourceType).value;
  const auto target = ZC_ASSERT_NONNULL(targetType);
  auto sourceKind = integerPrimitiveKind(input.semanticTypes, source);
  auto targetKind = integerPrimitiveKind(input.semanticTypes, target);
  const auto primitive = primitiveKindOf(input.semanticTypes, source);
  const bool floatSource = primitive == type::semantic::PrimitiveKind::F32 ||
                           primitive == type::semantic::PrimitiveKind::F64;
  if (floatSource && (syntaxTree.node(castExpr).kind != ast::SyntaxKind::FloatLiteralExpr ||
                      castNode.payload.words[ast::kCastExpressionModeWord] != 0)) {
    return rejectUnsupported(site);
  }
  if (sourceKind == zc::none && !floatSource) {
    // A non-integer scalar source (bool, string, char) cast to an integer
    // primitive is a genuine type error (ZOM4013), not a compiler
    // invariant. The admission gate already validated the target type.
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectInvalidCast(site, ownerOrdinal, source, target), input, factStoreBrands));
      }
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  if (targetKind == zc::none) {
    // The admission gate (line ~7141) already validated that the target
    // resolves to an integer primitive. Reaching here with a non-integer
    // target is a compiler bug, not a user error.
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  const auto castKind = floatSource ? checked::CastKind::FloatToIntegerSaturating
                        : ZC_ASSERT_NONNULL(sourceKind) <= ZC_ASSERT_NONNULL(targetKind)
                            ? checked::CastKind::IntegerWiden
                            : checked::CastKind::IntegerNarrowChecked;
  producedType = target;
  zc::Maybe<identity::ImplId> noImpl;
  zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
  zc::Vector<identity::DefId> noDynPath;
  casts.add(checked::CastFactMap::Entry{
      site.node,
      checked::CheckedCastFact{site.node, checked::CastMode::Guaranteed, castKind, source, target,
                               target, zc::mv(noImpl), zc::mv(noWitnesses), zc::mv(noDynPath),
                               checked::UnsafeRequirement::None, site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  return {};
}

CheckOutcome BodyCheckingContext::checkDynUpcast(const BodyProductionSite& site,
                                                 TypeHint& producedType) {
  const auto& cast = syntaxTree.node(site.node);
  const ast::NodeId operand(cast.payload.words[ast::kCastExpressionExprWord]);
  const ast::NodeId annotation(cast.payload.words[ast::kCastExpressionTyWord]);
  const auto sourceType = typeOf(operand);
  const auto targetType = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                          annotation, &input.importedSignatures);
  if (sourceType == zc::none || targetType == zc::none) return rejectUnsupported(site);
  const auto source = ZC_ASSERT_NONNULL(sourceType);
  const auto target = ZC_ASSERT_NONNULL(targetType);
  const auto sourceExistential = existentialType(input.semanticTypes, source);
  const auto targetExistential = existentialType(input.semanticTypes, target);
  if (sourceExistential == zc::none || targetExistential == zc::none) {
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(path, resolveDynUpcastPath(input, ZC_ASSERT_NONNULL(sourceExistential),
                                        ZC_ASSERT_NONNULL(targetExistential))) {
    producedType = target;
    casts.add(checked::CastFactMap::Entry{
        site.node,
        checked::CheckedCastFact{site.node, checked::CastMode::Guaranteed,
                                 checked::CastKind::DynUpcast, source, target, target, zc::none,
                                 zc::none, zc::mv(path), checked::UnsafeRequirement::None,
                                 site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    return {};
  }
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      return BodyCheckingResult(attachRecoveryLedger(
          rejectInvalidDynUpcast(site, ownerOrdinal, source, target), input, factStoreBrands));
    }
  }
  return BodyCheckingResult(rejectInvariant(
      signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
      site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
}

CheckOutcome BodyCheckingContext::checkConditionalExpression(const BodyProductionSite& site,
                                                             TypeHint& producedType) {
  // A ternary conditional expression `cond ? then : else`. The condition
  // is a bool literal or reference; both branches are scalar literals of
  // the same type. The result type is the branch type.
  const auto& condNode = input.boundModule.tree().node(site.node);
  const ast::NodeId condExpr(condNode.payload.words[ast::kConditionalExprCondWord]);
  const ast::NodeId thenExpr(condNode.payload.words[ast::kConditionalExprThenExprWord]);
  const ast::NodeId elseExpr(condNode.payload.words[ast::kConditionalExprElseExprWord]);
  auto condType = nodeTypeFact(condExpr);
  auto thenType = nodeTypeFact(thenExpr);
  auto elseType = nodeTypeFact(elseExpr);
  if (condType == zc::none || thenType == zc::none || elseType == zc::none) {
    return rejectUnsupported(site);
  }
  const auto cond = ZC_ASSERT_NONNULL(condType).value;
  const auto then = ZC_ASSERT_NONNULL(thenType).value;
  const auto elseTy = ZC_ASSERT_NONNULL(elseType).value;
  auto condKind = primitiveKindOf(input.semanticTypes, cond);
  if (condKind == zc::none || ZC_ASSERT_NONNULL(condKind) != type::semantic::PrimitiveKind::Bool) {
    // A ternary whose condition is not bool (e.g. an integer reference)
    // is a type error: the condition must have type bool. Report it as
    // ZOM4045 instead of a compiler invariant.
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectConditionMustBeBool(site, ownerOrdinal, cond), input, factStoreBrands));
      }
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  if (then != elseTy) {
    // A ternary whose two branches carry different types is a type
    // error. Report it as ZOM4009 instead of a compiler invariant.
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectTypeMismatch(site, ownerOrdinal, elseTy, then), input, factStoreBrands));
      }
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  producedType = then;
  return {};
}

CheckOutcome BodyCheckingContext::checkMatchExpression(const BodyProductionSite& site,
                                                       TypeHint& producedType) {
  // A boolean match expression. The scrutinee is bool; all arm bodies
  // are scalar literals of the same type. The result type is the arm
  // body type.
  const auto& matchNode = input.boundModule.tree().node(site.node);
  const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchExprScrutineeWord]);
  const ast::NodeList arms{matchNode.payload.words[ast::kMatchExprArmsFirstWord],
                           matchNode.payload.words[ast::kMatchExprArmsSizeWord]};
  auto scrutineeType = nodeTypeFact(scrutinee);
  if (scrutineeType == zc::none) { return rejectUnsupported(site); }
  auto scrutineeKind = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(scrutineeType).value);
  if (scrutineeKind == zc::none ||
      ZC_ASSERT_NONNULL(scrutineeKind) != type::semantic::PrimitiveKind::Bool) {
    // A match expression whose scrutinee is not bool (e.g. an integer or
    // enum reference) with bool literal patterns is a type error: the
    // scrutinee type must match the pattern type. The surface admission
    // confirms every arm carries a bool literal pattern, so the pattern
    // type is always bool. Report it as ZOM4133 instead of a compiler
    // invariant.
    auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
    ZC_IF_SOME(patternType, boolType) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectMatchScrutineePatternMismatch(
                  site, ownerOrdinal, ZC_ASSERT_NONNULL(scrutineeType).value, patternType),
              input, factStoreBrands));
        }
      }
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
        site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  zc::Maybe<identity::SemanticTypeId> firstArmType;
  for (size_t index = 0; index < arms.size; ++index) {
    const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
    const auto& arm = input.boundModule.tree().node(armId);
    const ast::NodeId body(arm.payload.words[ast::kMatchArmExprBodyWord]);
    auto bodyType = nodeTypeFact(body);
    if (bodyType == zc::none) { return rejectUnsupported(site); }
    if (firstArmType == zc::none) {
      firstArmType = ZC_ASSERT_NONNULL(bodyType).value;
    } else if (ZC_ASSERT_NONNULL(firstArmType) != ZC_ASSERT_NONNULL(bodyType).value) {
      // A match expression whose arms carry different types is a type
      // error. Report it as ZOM4009 instead of a compiler invariant.
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectTypeMismatch(site, ownerOrdinal, ZC_ASSERT_NONNULL(firstArmType),
                                 ZC_ASSERT_NONNULL(bodyType).value),
              input, factStoreBrands));
        }
      }
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
  }
  producedType = ZC_ASSERT_NONNULL(firstArmType);
  return {};
}

CheckOutcome BodyCheckingContext::checkReferenceDereference(const BodyProductionSite& site,
                                                            TypeHint& producedType) {
  const auto& syntax = input.boundModule.tree().node(site.node);
  const ast::NodeId source(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  auto sourceType = referenceSourceType(input, source, nodeTypes.asPtr());
  if (sourceType == zc::none) { return rejectUnsupported(site); }
  ZC_IF_SOME(type, sourceType) {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::ReferenceTypeData>()) {
      producedType = data.get<type::semantic::ReferenceTypeData>().referent;
    } else if (data.is<type::semantic::RawPointerTypeData>()) {
      const auto& rawPointer = data.get<type::semantic::RawPointerTypeData>();
      // A raw-pointer dereference is an unsafe operation. Find the
      // nearest enclosing unsafe block (if any) to decide whether the
      // operation is acknowledged.
      const auto enclosingNode = input.boundModule.tree().enclosingUnsafeBlock(site.node);
      const bool acknowledged = static_cast<bool>(enclosingNode);
      zc::Maybe<ast::NodeId> enclosing;
      if (acknowledged) { enclosing = enclosingNode; }
      unsafeOperations.add(checked::UnsafeOperationFactMap::Entry{
          site.node,
          checked::UnsafeScopeFact{site.node, checked::UnsafeOperation::RawDereference,
                                   zc::mv(enclosing), acknowledged},
          zc::Array<uint8_t>()});
      producedType = rawPointer.pointee;
    } else {
      // A dereference whose source is neither a reference nor a raw
      // pointer is an ordinary user type error (ZOM4030), not a
      // compiler invariant.
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectDereferenceNonReference(site, ownerOrdinal, type), input, factStoreBrands));
        }
      }
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkReferenceReborrow(const BodyProductionSite& site,
                                                         TypeHint& producedType) {
  auto shape = referenceReborrowShape(input, site.node, nodeTypes.asPtr());
  if (shape == zc::none) {
    // A plain `&param` or `&mut param` borrow is legal source the body
    // slice cannot lower yet (only the `&*x` reborrow shape is admitted).
    // Drain it as ZOM4099/ZOM4125 rather than a missing-fact invariant.
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(value, shape) { producedType = value.sourceType; }
  return {};
}

CheckOutcome BodyCheckingContext::checkLocalBorrow(const BodyProductionSite& site,
                                                   TypeHint& producedType) {
  auto shape = localBorrowShape(input, site.node, nodeTypes.asPtr());
  if (shape == zc::none) {
    // A borrow of an owner local whose initializer type cannot be
    // resolved at the borrow's stage is legal source the body slice
    // cannot lower yet. Drain it as ZOM4099/ZOM4125 rather than a
    // missing-fact invariant.
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(value, shape) { producedType = value.type; }
  return {};
}

CheckOutcome BodyCheckingContext::checkClosureValue(const BodyProductionSite& site,
                                                    TypeHint& producedType) {
  // RFC 0057 slice 1: a non-capturing annotated closure literal produces
  // its structural function type. A generic/raising/capturing lambda
  // fails the shape and drains as a capability.
  auto shape = closureValueShape(input, site.node);
  if (shape == zc::none) { return rejectUnsupported(site); }
  ZC_IF_SOME(value, shape) { producedType = value.functionType; }
  return {};
}

CheckOutcome BodyCheckingContext::checkUnsupported(const BodyProductionSite& site,
                                                   TypeHint& producedType) {
  // A binary operator the checker does not implement yet reaches here as
  // Unsupported, because body admission classifies only the six relational,
  // twelve arithmetic, and two logical short-circuit operators. `===` and
  // `!==` are specified language syntax, so report ZOM4103 rather than a
  // compiler invariant. Every other unsupported node keeps its existing
  // rejection.
  ZC_IF_SOME(operation, unsupportedBinaryOperator(input, site.node)) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(
            attachRecoveryLedger(rejectUnsupportedBinaryOperator(site, ownerOrdinal, operation),
                                 input, factStoreBrands));
      }
    }
  }
  // The enclosing member or call checks the projection or dispatch. Here
  // the implicit receiver contributes its type.
  if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::ThisExpr) {
    const auto& tree = input.boundModule.tree();
    const auto member = tree.parentOf(site.node);
    if (tree.contains(member) && tree.node(member).kind == ast::SyntaxKind::MemberExpression) {
      const auto& syntax = tree.node(member);
      const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
      if (object == site.node) {
        const auto access = static_cast<ast::MemberAccessKind>(
            syntax.payload.words[ast::kMemberExpressionAccessWord]);
        if (access == ast::MemberAccessKind::Dot) {
          ZC_IF_SOME(field, thisReceiverFieldShape(input, member)) {
            producedType = field.receiverReferenceType;
            return {};
          }
          ZC_IF_SOME(field, destructorFieldShape(input, member)) {
            producedType = field.receiverReferenceType;
            return {};
          }
        }
        const auto call = tree.parentOf(member);
        if (tree.contains(call) && tree.node(call).kind == ast::SyntaxKind::CallExpression &&
            ast::NodeId(tree.node(call).payload.words[ast::kCallExpressionCalleeWord]) == member) {
          ZC_IF_SOME(receiver, enclosingMethodReceiver(input, site.node)) {
            producedType = receiver.receiverReferenceType;
            return {};
          }
          ZC_IF_SOME(method, destructorSelfCallShape(input, call)) {
            producedType = method.receiverSourceType;
            return {};
          }
        }
      }
    }
  }
  return rejectUnsupported(site);
}

}  // namespace zomlang::compiler::checker::body::detail
