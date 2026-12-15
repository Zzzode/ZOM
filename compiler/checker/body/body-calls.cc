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

namespace {

// The checked operand type carries these value arguments into dispatch.
bool isComposedArgument(const ast::Node& syntax) {
  switch (syntax.kind) {
    case ast::SyntaxKind::UnaryExpression:
    case ast::SyntaxKind::BinaryExpr:
    case ast::SyntaxKind::CastExpression:
    case ast::SyntaxKind::ConditionalExpr:
    case ast::SyntaxKind::CallExpression:
    case ast::SyntaxKind::IndexExpression:
    case ast::SyntaxKind::MemberExpression:
    case ast::SyntaxKind::StructLiteralExpr:
    case ast::SyntaxKind::TupleLiteral:
    case ast::SyntaxKind::ArrayLiteral:
    case ast::SyntaxKind::MatchExpr:
    case ast::SyntaxKind::LambdaExpression:
    case ast::SyntaxKind::FunctionExpression:
    case ast::SyntaxKind::ScopeExpression:
    case ast::SyntaxKind::UnsafeBlockExpr:
      return true;
    default:
      return false;
  }
}

bool isPointerCarrier(const BodyCheckingInput& input, identity::SemanticTypeId type) {
  ZC_IF_SOME(data, lookupTypeData(input, type)) {
    return data.is<type::semantic::ReferenceTypeData>() ||
           data.is<type::semantic::RawPointerTypeData>();
  }
  return false;
}

bool isOrdinaryScalarParameter(const type::SemanticTypeStore& types,
                               identity::SemanticTypeId parameterType) {
  using type::semantic::PrimitiveKind;
  const auto kind = primitiveKindOf(types, parameterType);
  if (kind == zc::none) return false;
  switch (ZC_ASSERT_NONNULL(kind)) {
    case PrimitiveKind::I8:
    case PrimitiveKind::I16:
    case PrimitiveKind::I32:
    case PrimitiveKind::I64:
    case PrimitiveKind::U8:
    case PrimitiveKind::U16:
    case PrimitiveKind::U32:
    case PrimitiveKind::U64:
    case PrimitiveKind::Isize:
    case PrimitiveKind::Usize:
    case PrimitiveKind::F32:
    case PrimitiveKind::F64:
    case PrimitiveKind::Bool:
    case PrimitiveKind::Char:
      return true;
    default:
      return false;
  }
}

}  // namespace

zc::Maybe<ConcreteMethodCallShape> BodyCheckingContext::unwrittenDynMethodCallShape(
    ast::NodeId callNode) const {
  auto shape = devirtualizedMethodCallShape(input, callNode, nodeTypes.asPtr());
  ZC_IF_SOME(method, shape) {
    if (!isMutableOwnerLocal(input.boundModule, method.receiverNode)) return shape;
    const auto receiver = resolvedOwnerLocal(input.boundModule.bindings(), method.receiverNode);
    for (const auto& site : productionSites) {
      const auto& syntax = syntaxTree.node(site.node);
      if (syntax.kind != ast::SyntaxKind::AssignmentExpr) continue;
      const ast::NodeId lhs(syntax.payload.words[ast::kAssignmentExprLhsWord]);
      if (resolvedOwnerLocal(input.boundModule.bindings(), lhs) == receiver) return zc::none;
    }
  }
  return shape;
}

CheckOutcome BodyCheckingContext::checkExtendedDynMethodCall(const BodyProductionSite& site,
                                                             ast::NodeId callNode,
                                                             const ConcreteMethodCallShape& shape) {
  const auto actual = syntaxTree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord];
  const auto expected = shape.parameters.size();
  const bool immutableReceiver =
      shape.receiverMode == signature::ReceiverMode::Mutable &&
      resolvedOwnerLocal(input.boundModule.bindings(), shape.receiverNode) != zc::none &&
      !isMutableOwnerLocal(input.boundModule, shape.receiverNode);
  if (actual == expected && !immutableReceiver) return {};
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, callNode)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      if (actual != expected) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectCallArgumentCount(site, ownerOrdinal, expected, actual), input, factStoreBrands));
      }
      const auto& receiver = syntaxTree.node(shape.receiverNode);
      auto name = identity::SemanticIdentifier::fromSource(
          syntaxTree.ident(ast::IdentId(receiver.payload.words[ast::kIdentExprNameWord])));
      return BodyCheckingResult(attachRecoveryLedger(
          rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(name)), input,
          factStoreBrands));
    }
  }
  return BodyCheckingResult(rejectInvariant(
      signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
      site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
}

CheckOutcome BodyCheckingContext::checkConcreteMethodCall(const BodyProductionSite& site,
                                                          TypeHint& producedType) {
  zc::Maybe<ast::NodeId> immutableReceiver;
  auto shape = concreteMethodCallShape(input, site.node, nodeTypes.asPtr(), &immutableReceiver);
  if (shape == zc::none) {
    // A zero-argument self-call through the implicit `this` receiver is
    // the same typed call shape with the enclosing receiver reference
    // forwarded directly.
    shape = thisReceiverMethodCallShape(input, site.node);
  }
  if (shape == zc::none) {
    // A zero-argument self-call inside a destructor body resolves
    // through the destruction-place mutable reference.
    shape = destructorSelfCallShape(input, site.node);
  }
  if (shape == zc::none) {
    // A dot-method call on a dyn-trait local whose concrete type is
    // statically known from its initializer devirtualizes to the impl
    // method.
    shape = unwrittenDynMethodCallShape(site.node);
  }
  if (shape == zc::none) {
    // A dot-method call on a dyn-trait receiver whose concrete type is
    // not statically known (a dyn parameter or a non-nominal erase)
    // dispatches indirectly through a vtable at runtime.
    shape = dynMethodCallShape(input, site.node, nodeTypes.asPtr());
  }
  bool extendedDynCall = false;
  if (shape == zc::none) {
    shape = resolveExtendedDynMethodCallShape(input, site.node, nodeTypes.asPtr());
    ZC_IF_SOME(value, shape) {
      if (auto outcome = checkExtendedDynMethodCall(site, site.node, value); !outcome.matched()) {
        return outcome;
      }
      extendedDynCall = true;
    }
  }
  if (shape == zc::none) {
    // A dot-method call on a concrete receiver whose method is supplied
    // by `impl I for T` rather than by the nominal's own members.
    shape = concreteImplMethodCallShape(input, site.node, nodeTypes.asPtr(), &immutableReceiver);
  }
  if (shape == zc::none) {
    // Phase E4: a generic method on a closed concrete nominal receiver
    // (`x.m<T>(...)` or inferred `x.m(...)`). The dedicated resolver owns
    // inference, bound solving, and the precise generic diagnostics; a
    // non-generic or unsupported shape returns none and keeps the drain.
    ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
        auto genericResolution = resolveGenericMethodCall(input, site.node, site, ownerOrdinal,
                                                          nodeTypes.asPtr(), &immutableReceiver);
        ZC_IF_SOME(result, genericResolution) {
          if (result.template is<checked::CheckedFactsSourceRejected>()) {
            return BodyCheckingResult(attachRecoveryLedger(
                zc::mv(result).template get<checked::CheckedFactsSourceRejected>(), input,
                factStoreBrands));
          }
          shape = zc::Maybe<ConcreteMethodCallShape>(
              zc::mv(result).template get<ConcreteMethodCallShape>());
        }
      }
    }
  }
  if (shape == zc::none) {
    // A mutable-receiver method invoked on an immutable `let` local is a
    // genuine mutability error (ZOM4024), distinct from a method the
    // lowering does not implement yet (ZOM4125).
    if (immutableReceiver != zc::none) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          auto receiverName =
              identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                  ast::IdentId(input.boundModule.tree()
                                   .node(ZC_ASSERT_NONNULL(immutableReceiver))
                                   .payload.words[ast::kIdentExprNameWord])));
          return BodyCheckingResult(attachRecoveryLedger(
              rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(receiverName)), input,
              factStoreBrands));
        }
      }
    }
    // A wrong argument count is ZOM4036, while an unknown or unlowered
    // method drains ZOM4125. An interface-qualified call (`I::m(recv)`)
    // names its target statically and has no receiver-call lowering, so
    // it drains with the method name it spells.
    const auto& fallbackTree = input.boundModule.tree();
    const ast::NodeList fallbackArguments{
        fallbackTree.node(site.node).payload.words[ast::kCallExpressionArgsFirstWord],
        fallbackTree.node(site.node).payload.words[ast::kCallExpressionArgsSizeWord]};
    auto methodName = receiverMethodCallName(input, nodeTypes.asPtr(), site.node);
    ZC_IF_SOME(resolved, methodName) {
      if (resolved.methodResolved && fallbackTree.contains(fallbackArguments) &&
          fallbackArguments.size != resolved.parameterCount) {
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectCallArgumentCount(site, ownerOrdinal, resolved.parameterCount,
                                        fallbackArguments.size),
                input, factStoreBrands));
          }
        }
      }
      return BodyCheckingResult(rejectMethodCallCapability(
          site, input, factStoreBrands, zc::mv(ZC_ASSERT_NONNULL(methodName).name)));
    }
    if (auto spelled = memberCallName(input, site.node); spelled != zc::none) {
      return BodyCheckingResult(
          rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(spelled)));
    }
    return BodyCheckingResult(rejectMethodCallCapability(
        site, input, factStoreBrands,
        unsupportedSharedReceiverInherentMethodCall(input, nodeTypes.asPtr(), site.node)));
  }
  ZC_IF_SOME(value, shape) {
    const auto& call = input.boundModule.tree().node(site.node);
    const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                  call.payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!input.boundModule.tree().contains(arguments) ||
        arguments.size != value.parameters.size()) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    zc::Vector<checked::CheckedArgumentFact> checkedArguments;
    for (size_t index = 0; index < input.boundModule.tree().list(arguments).size(); ++index) {
      const auto argument = input.boundModule.tree().list(arguments)[index];
      auto argumentType = nodeTypeFact(argument);
      auto literal = factEntry(literals.asPtr(), argument);
      // A field-projection argument on the receiver local
      // (`cell.echo(cell.value)`) is admitted structurally: its node-type
      // fact is produced at a later production stage, so the field type
      // is resolved from the binding rather than looked up. The two
      // `cell` identifiers are distinct AST nodes, so the match is by
      // owner-local binding, not by NodeId.
      const auto& argumentTree = input.boundModule.tree();
      const auto ownerLocalReceiver =
          resolvedOwnerLocal(input.boundModule.bindings(), value.receiverNode);
      const bool isReceiverFieldArgument =
          !extendedDynCall && ownerLocalReceiver != zc::none && argumentTree.contains(argument) &&
          argumentTree.node(argument).kind == ast::SyntaxKind::MemberExpression &&
          resolvedOwnerLocal(
              input.boundModule.bindings(),
              ast::NodeId(
                  argumentTree.node(argument).payload.words[ast::kMemberExpressionObjectWord])) ==
              ownerLocalReceiver;
      if (isReceiverFieldArgument) {
        auto fieldShape = ownerLocalFieldShape(input, argument, nodeTypes.asPtr());
        if (fieldShape == zc::none) {
          return BodyCheckingResult(rejectInvariant(
              signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
              zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
        }
        if (ZC_ASSERT_NONNULL(fieldShape).fieldType != value.parameters[index]) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectTypeMismatch(site, ownerOrdinal, value.parameters[index],
                                     ZC_ASSERT_NONNULL(fieldShape).fieldType),
                  input, factStoreBrands));
            }
          }
          return BodyCheckingResult(rejectInvariant(
              signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
              zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
        }
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(
            checked::CheckedArgumentFact{argument, ZC_ASSERT_NONNULL(fieldShape).fieldType,
                                         value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      const bool pointerReference =
          argumentType != zc::none && argumentTree.contains(argument) &&
          argumentTree.node(argument).kind == ast::SyntaxKind::IdentExpr &&
          isPointerCarrier(input, ZC_ASSERT_NONNULL(argumentType).value);
      if (argumentTree.contains(argument) &&
          (isComposedArgument(argumentTree.node(argument)) || pointerReference ||
           (extendedDynCall && !isScalarLiteral(argumentTree.node(argument).kind)))) {
        if (argumentType == zc::none) return rejectUnsupported(site);
        if (ZC_ASSERT_NONNULL(argumentType).value != value.parameters[index]) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectTypeMismatch(site, ownerOrdinal, value.parameters[index],
                                     ZC_ASSERT_NONNULL(argumentType).value),
                  input, factStoreBrands));
            }
          }
          return BodyCheckingResult(rejectInvariant(
              signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
              zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
        }
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(
            checked::CheckedArgumentFact{argument, ZC_ASSERT_NONNULL(argumentType).value,
                                         value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      if (value.genericSubstitution != zc::none && argumentTree.contains(argument) &&
          argumentTree.node(argument).kind == ast::SyntaxKind::IdentExpr) {
        // Phase E4: a scalar local/parameter argument to an admitted generic
        // method is checked against the ground substituted parameter type and
        // lowered as an ordinary operand. The mono carrier gate below decides
        // whether the instantiation reaches codegen.
        identity::SemanticTypeId effectiveType;
        if (argumentType != zc::none) {
          effectiveType = ZC_ASSERT_NONNULL(argumentType).value;
        } else {
          ZC_IF_SOME(localType, ownerLocalReferenceType(input, argument, nodeTypes.asPtr())) {
            effectiveType = localType;
          }
          if (!effectiveType.isValid()) {
            ZC_IF_SOME(parameterType, callableParameterReferenceType(input, argument)) {
              effectiveType = parameterType;
            }
          }
        }
        if (!effectiveType.isValid()) return rejectUnsupported(site);
        if (effectiveType != value.parameters[index]) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectTypeMismatch(site, ownerOrdinal, value.parameters[index], effectiveType),
                  input, factStoreBrands));
            }
          }
          return BodyCheckingResult(rejectInvariant(
              signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
              zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
        }
        zc::Maybe<checked::CoercionAdjustment> noGenericAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, effectiveType, value.parameters[index], zc::mv(noGenericAdjustment)});
        continue;
      }
      if (!input.boundModule.tree().contains(argument) ||
          !isScalarLiteral(input.boundModule.tree().node(argument).kind) ||
          argumentType == zc::none || literal == zc::none) {
        // A non-literal (for example an identifier) argument names a
        // well-typed call the receiver-call lowering does not admit yet;
        // report the method capability code rather than an invariant.
        if (input.boundModule.tree().contains(argument) &&
            !isScalarLiteral(input.boundModule.tree().node(argument).kind)) {
          auto calleeName = receiverMethodCallName(input, nodeTypes.asPtr(), site.node);
          if (calleeName != zc::none) {
            return BodyCheckingResult(rejectMethodCallCapability(
                site, input, factStoreBrands, zc::mv(ZC_ASSERT_NONNULL(calleeName).name)));
          }
        }
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
            zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      ZC_IF_SOME(type, argumentType) {
        ZC_IF_SOME(literalFact, literal) {
          if (type.value != value.parameters[index]) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectTypeMismatch(site, ownerOrdinal, value.parameters[index], type.value),
                    input, factStoreBrands));
              }
            }
            return BodyCheckingResult(rejectInvariant(
                signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
                zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
          }
          if (literalFact.value.node != argument || literalFact.value.type != type.value) {
            return BodyCheckingResult(rejectInvariant(
                signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
                zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
          }
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          checkedArguments.add(checked::CheckedArgumentFact{
              argument, type.value, value.parameters[index], zc::mv(noAdjustment)});
        }
      }
    }
    if (value.genericSubstitution != zc::none && !value.genericCarrierAdmitted) {
      // A type-correct generic method whose substituted carrier set is outside
      // the scalar mono slice reaches the drain only after argument
      // conformance above, so narrowing and mismatch diagnostics keep
      // precedence.
      return rejectUnsupported(site);
    }
    if (value.genericSubstitution != zc::none &&
        (value.genericBounds == GenericBoundsDisposition::MissingInterface ||
         value.genericBounds == GenericBoundsDisposition::MissingMarker)) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          auto failure = rejectTraitNotImplemented(site, ownerOrdinal, value.genericMissingSubject,
                                                   value.genericMissingBound);
          return BodyCheckingResult(attachRecoveryLedger(zc::mv(failure), input, factStoreBrands));
        }
      }
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
          zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    if (value.genericSubstitution != zc::none &&
        value.genericBounds == GenericBoundsDisposition::Unsupported) {
      return rejectUnsupported(site);
    }
    zc::Maybe<checked::CoercionAdjustment> noReceiverCoercion;
    zc::Maybe<checked::CheckedArgumentFact> receiver;
    receiver =
        checked::CheckedArgumentFact{value.receiverNode, value.receiverSourceType,
                                     value.receiverParameterType, zc::mv(noReceiverCoercion)};
    zc::Maybe<signature::ReceiverMode> receiverMode = value.receiverMode;
    const bool receiverIsThis =
        input.boundModule.tree().contains(value.receiverNode) &&
        input.boundModule.tree().node(value.receiverNode).kind == ast::SyntaxKind::ThisExpr;
    zc::Vector<checked::ReceiverAdjustmentStep> adjustmentSteps;
    if (receiverIsThis && value.receiverMode == signature::ReceiverMode::Shared &&
        value.receiverSourceType == value.receiverParameterType) {
      // `this` is already a shared receiver parameter; the self-call
      // forwards it directly rather than borrowing an owner local.
      adjustmentSteps.add(checked::ReceiverAdjustmentStep::ReborrowShared);
    } else if (value.receiverMode == signature::ReceiverMode::Move) {
      // RFC 0066 step-6 B2: the Move-self call consumes the owner
      // local by value. This is the producer of MoveValue (0x07). The
      // HIR/MIR rail lowers the return-position carrier on an
      // aggregate-initialized owner local; every other Move position
      // stays a capability drain.
      adjustmentSteps.add(checked::ReceiverAdjustmentStep::MoveValue);
    } else {
      adjustmentSteps.add(value.receiverMode == signature::ReceiverMode::Mutable
                              ? checked::ReceiverAdjustmentStep::BorrowMutable
                              : checked::ReceiverAdjustmentStep::BorrowShared);
    }
    zc::Maybe<checked::ReceiverAdjustment> receiverAdjustment;
    receiverAdjustment =
        checked::ReceiverAdjustment{value.receiverSourceType, value.receiverParameterType,
                                    zc::mv(adjustmentSteps), site.key.sourceSpan.clone()};
    zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
    zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
    producedType = value.success;
    // A raising concrete method has the same `success | raises` result role as a
    // raising free call. The checker publishes the role fact here; downstream
    // lowering still fails closed for method receivers until D2/D3.
    zc::Maybe<identity::SemanticTypeId> raisingResultType;
    ZC_IF_SOME(raises, value.raises) {
      raisingResultType = canonicalErrorUnionType(input, value.success, raises);
      if (raisingResultType == zc::none) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      producedType = ZC_ASSERT_NONNULL(raisingResultType);
    }
    const identity::SemanticTypeId resultType =
        raisingResultType != zc::none ? ZC_ASSERT_NONNULL(raisingResultType) : value.success;
    // A dyn-trait call whose concrete type is not statically known
    // selects the interface method for indirect dispatch; a
    // devirtualized dyn-trait call selects the impl method; a direct
    // concrete-method call selects the inherent method.
    checked::SelectedCallable selectedCallable =
        value.dynInterface != zc::none ? checked::SelectedCallable(checked::DynMethodCallable{
                                             ZC_ASSERT_NONNULL(value.dynInterface), value.method})
        : value.devirtualizedImpl != zc::none
            ? checked::SelectedCallable(checked::ImplMethodCallable{
                  ZC_ASSERT_NONNULL(value.devirtualizedImpl), value.method})
            : checked::SelectedCallable(checked::ConcreteMethodCallable{value.method});
    if (value.genericSubstitution != zc::none) {
      // Freeze the method-level substitution and solved witness records with
      // the same pending-call channel as generic free functions; the finalizer
      // patches the canonical ids into this envelope by call index.
      auto substitutionData = zc::mv(ZC_ASSERT_NONNULL(value.genericSubstitution));
      auto encodedKey = checked::CheckedFactsCanonicalCodec::encodeSubstitution(
          substitutionData, input.identities, input.semanticTypes);
      if (encodedKey == zc::none) {
        return BodyCheckingResult(
            rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module,
                            site.key.schemaPreorder));
      }
      pendingGenericCalls.add(
          PendingGenericCall{calls.size(),
                             {zc::mv(substitutionData), zc::mv(ZC_ASSERT_NONNULL(encodedKey))},
                             zc::mv(value.genericWitnesses)});
    }
    calls.add(checked::CallFactMap::Entry{
        site.node,
        checked::TypedCallFact{
            site.node,
            checked::CheckedCallEnvelope{
                zc::mv(selectedCallable), value.calleeType, zc::mv(receiver), zc::mv(receiverMode),
                zc::mv(receiverAdjustment), zc::mv(checkedArguments), value.success, resultType,
                zc::mv(noSubstitutions), zc::mv(noWitnesses), value.raises},
            site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    ZC_IF_SOME(raises, value.raises) {
      ZC_IF_SOME(unionType, raisingResultType) {
        errorUnionShapes.add(checked::ErrorUnionShapeFactMap::Entry{
            site.node,
            checked::ErrorUnionShapeFact{site.node, unionType, value.success, raises,
                                         checked::ErrorUnionShapeOrigin::RaisingCall,
                                         site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkDirectCall(const BodyProductionSite& site,
                                                  TypeHint& producedType) {
  auto shape = directCallShape(input, site.node);
  // RFC 0056: false for a generic call whose substituted carrier set is
  // outside the first slice. The ordinary argument loop still runs so
  // narrowing and mismatch diagnostics take precedence; the capability
  // drain follows conformance.
  bool genericCarrierAdmitted = true;
  zc::Maybe<checked::SubstitutionData> substitution;
  checked::WitnessArgumentsData genericWitnesses;
  GenericBoundsDisposition genericBounds = GenericBoundsDisposition::Unbounded;
  identity::DefId genericMissingBound;
  identity::SemanticTypeId genericMissingSubject;
  zc::Maybe<uint32_t> genericCallOwnerOrdinal;
  if (shape == zc::none) {
    // RFC 0056: try admitting a free generic direct call and solving its
    // declared bounds before falling through to the arity check and capability
    // drain.
    ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
        auto resolution = resolveGenericDirectCall(input, site, ownerOrdinal, nodeTypes.asPtr());
        ZC_IF_SOME(result, resolution) {
          if (result.template is<checked::CheckedFactsSourceRejected>()) {
            return BodyCheckingResult(attachRecoveryLedger(
                zc::mv(result).template get<checked::CheckedFactsSourceRejected>(), input,
                factStoreBrands));
          }
          auto admitted = zc::mv(result).template get<GenericCallAdmission>();
          genericCarrierAdmitted = admitted.carrierAdmitted;
          genericWitnesses = zc::mv(admitted.witnesses);
          genericBounds = admitted.boundsDisposition;
          genericMissingBound = admitted.missingBound;
          genericMissingSubject = admitted.missingSubject;
          genericCallOwnerOrdinal = ownerOrdinal;
          shape = zc::Maybe<DirectCallableShape>(
              DirectCallableShape{admitted.callee, admitted.calleeType, admitted.success,
                                  zc::mv(admitted.raises), zc::mv(admitted.parameters)});
          substitution = zc::mv(admitted.substitution);
        }
      }
    }
  }
  if (shape == zc::none) {
    ZC_IF_SOME(outcome, checkIndirectCall(site, producedType)) { return zc::mv(outcome); }
    // A resolved callee supplied with the wrong number of arguments is a
    // user error (ZOM4036); every other unresolved direct call is legal
    // source the body slice cannot lower yet (generic callee, receiver
    // placement, ABI restriction, higher-order callee). Drain it as a
    // capability rejection rather than a missing-fact invariant.
    const auto& tree = input.boundModule.tree();
    if (tree.contains(site.node) && tree.node(site.node).kind == ast::SyntaxKind::CallExpression) {
      const auto& failedCall = tree.node(site.node);
      const ast::NodeId callee(failedCall.payload.words[ast::kCallExpressionCalleeWord]);
      const ast::NodeList failedTypeArguments{
          failedCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
          failedCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
      const ast::NodeList failedArguments{
          failedCall.payload.words[ast::kCallExpressionArgsFirstWord],
          failedCall.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (tree.contains(callee) && tree.contains(failedTypeArguments) &&
          failedTypeArguments.empty() && tree.contains(failedArguments)) {
        auto resolved = directCallableShape(input, callee);
        ZC_IF_SOME(callable, resolved) {
          if (failedArguments.size != callable.parameters.size()) {
            if (closureInitializer(input, callee) != zc::none) {
              return rejectClosureArity(site, callable, tree.list(failedArguments));
            }
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectCallArgumentCount(site, ownerOrdinal, callable.parameters.size(),
                                            failedArguments.size),
                    input, factStoreBrands));
              }
            }
          }
        }
      }
    }
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(value, shape) {
    const auto& call = input.boundModule.tree().node(site.node);
    const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                  call.payload.words[ast::kCallExpressionArgsSizeWord]};
    if (!input.boundModule.tree().contains(arguments) ||
        arguments.size != value.parameters.size()) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    producedType = value.success;
    // A raising call produces the error-union type `success | raises`
    // as its result. The union is canonicalized (flattened, sorted,
    // deduplicated) so downstream consumers see a single closed type.
    zc::Maybe<identity::SemanticTypeId> raisingResultType;
    ZC_IF_SOME(raises, value.raises) {
      raisingResultType = canonicalErrorUnionType(input, value.success, raises);
      if (raisingResultType == zc::none) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      ZC_IF_SOME(unionType, raisingResultType) { producedType = unionType; }
    }
    zc::Maybe<checked::CheckedArgumentFact> noReceiver;
    zc::Maybe<signature::ReceiverMode> noReceiverMode;
    zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
    zc::Vector<checked::CheckedArgumentFact> checkedArguments;
    const auto argumentNodes = input.boundModule.tree().list(arguments);
    // RFC 0066 G3c: resolve the callee's intrinsic role once. A
    // task_spawn intrinsic's first parameter is a same-module,
    // non-capturing entry function whose first-class function value has
    // no ordinary direct-call argument carrier. The node-keyed
    // TaskSpawnFact independently records the entry DefId, so the entry
    // argument is admitted through its declared function type instead of
    // draining the whole call as an unsupported construct.
    const auto directCallIntrinsicRole = callableIntrinsicRole(input.signatureFacts, value.callee);
    const bool keywordSpawn = isCallFormSpawnInnerCall(input.boundModule.tree(), site.node);
    const bool ordinaryCall = directCallIntrinsicRole == zc::none && !keywordSpawn;
    for (size_t index = 0; index < argumentNodes.size(); ++index) {
      const auto argument = argumentNodes[index];
      auto argumentType = nodeTypeFact(argument);
      auto literal = factEntry(literals.asPtr(), argument);
      const bool acceptsScalarOwnerLocal =
          ordinaryCall && value.raises == zc::none &&
          isOrdinaryScalarParameter(input.semanticTypes, value.parameters[index]);
      const bool isLiteralArgument = input.boundModule.tree().contains(argument) &&
                                     isScalarLiteral(input.boundModule.tree().node(argument).kind);
      const bool isParameterArgument =
          input.boundModule.tree().contains(argument) &&
          input.boundModule.tree().node(argument).kind == ast::SyntaxKind::IdentExpr &&
          resolvedCallableParameter(input.boundModule.bindings(), argument) != zc::none;
      const bool isIdentifierArgument =
          input.boundModule.tree().contains(argument) &&
          input.boundModule.tree().node(argument).kind == ast::SyntaxKind::IdentExpr;
      const bool isLocalOrGlobalArgument =
          isIdentifierArgument && !isLiteralArgument && !isParameterArgument;
      const auto argumentSite = siteFor(argument);
      const bool isDynUpcastArgument =
          argumentSite != zc::none &&
          ZC_ASSERT_NONNULL(argumentSite).production == BodyProductionKind::DynUpcast;
      // A receiver-field place (`this.<field>`) read inside a method body
      // and passed by value as a direct-call argument. Its member and
      // place facts root at the receiver parameter with one field
      // projection. The node-type fact is produced by the
      // OwnerLocalFieldReference rail in a later stage, so when it is not
      // published yet the argument type is resolved directly from the
      // field shape, mirroring the deferred owner-local carrier.
      auto receiverFieldShape =
          (input.boundModule.tree().contains(argument) &&
           input.boundModule.tree().node(argument).kind == ast::SyntaxKind::MemberExpression)
              ? thisReceiverFieldShape(input, argument)
              : zc::Maybe<ThisReceiverFieldShape>{zc::none};
      const bool isReceiverFieldArgument = receiverFieldShape != zc::none;
      zc::Maybe<identity::SemanticTypeId> receiverFieldType;
      if (isReceiverFieldArgument && argumentType == zc::none) {
        receiverFieldType = ZC_ASSERT_NONNULL(receiverFieldShape).fieldType;
      }
      // A reference to an aggregate- or scalar-initialized owner local is
      // scheduled after this direct-call site (a deferred local reference
      // at stage 2), so its node-type fact does not exist yet. Resolve its
      // type from the binding (the declared annotation or the already-
      // typed initializer) for the by-value aggregate, scalar-local, and
      // stored-existential argument carriers.
      zc::Maybe<identity::SemanticTypeId> deferredLocalType;
      if (isLocalOrGlobalArgument && argumentType == zc::none) {
        deferredLocalType = ownerLocalReferenceType(input, argument, nodeTypes.asPtr());
        // RFC 0060 R2 W6: the i64 owner-local value argument of the entry
        // call nested in a keyword spawn resolves through the same
        // unprojected-place task carrier as the intrinsic value argument;
        // its node-type fact is still pending at this stage, so the
        // deferred resolution is kept rather than reset.
        const bool isKeywordSpawnI64Local =
            deferredLocalType != zc::none && keywordSpawn &&
            isI64Type(input.semanticTypes, ZC_ASSERT_NONNULL(deferredLocalType));
        if (deferredLocalType != zc::none &&
            (isByValueNominalLocalArgument(input, argument, ZC_ASSERT_NONNULL(deferredLocalType)) ||
             isScalarOwnerLocalArgument(input, argument, ZC_ASSERT_NONNULL(deferredLocalType)) ||
             isExistentialOwnerLocalArgument(input, argument,
                                             ZC_ASSERT_NONNULL(deferredLocalType)) ||
             (ordinaryCall && isPointerCarrier(input, ZC_ASSERT_NONNULL(deferredLocalType))) ||
             (acceptsScalarOwnerLocal && deferredLocalType == value.parameters[index]) ||
             isKeywordSpawnI64Local)) {
          argumentType = zc::Maybe<const checked::NodeTypeMap::Entry&>{};
        } else {
          deferredLocalType = zc::none;
        }
      }
      // An enum variant value argument (`Color::Red`) is a
      // MemberExpression with Qualified access. Its node-type fact may
      // already exist (stage 0) or be pending (stage 1, processed after
      // this call site). Resolve its type from the variant shape so the
      // argument carrier admits it either way.
      zc::Maybe<identity::SemanticTypeId> enumVariantType;
      if (input.boundModule.tree().contains(argument) &&
          input.boundModule.tree().node(argument).kind == ast::SyntaxKind::MemberExpression) {
        auto variantShape = enumVariantValueShape(input, argument);
        ZC_IF_SOME(shape, variantShape) { enumVariantType = shape.enumType; }
      }
      const bool hasArgumentType = argumentType != zc::none || deferredLocalType != zc::none ||
                                   receiverFieldType != zc::none || enumVariantType != zc::none;
      const auto argumentTypeId =
          argumentType != zc::none
              ? ZC_ASSERT_NONNULL(argumentType).value
              : (deferredLocalType != zc::none
                     ? ZC_ASSERT_NONNULL(deferredLocalType)
                     : (receiverFieldType != zc::none
                            ? ZC_ASSERT_NONNULL(receiverFieldType)
                            : (enumVariantType != zc::none ? ZC_ASSERT_NONNULL(enumVariantType)
                                                           : identity::SemanticTypeId{})));
      // The task_spawn entry argument is a same-module function value
      // named by an identifier. Its function type already matches the
      // declared entry parameter and the TaskSpawnFact carries the entry
      // DefId, so admit it as an ordinary argument fact rather than
      // routing it through the unlowered-identifier capability drain.
      const bool isTaskSpawnEntryArgument =
          directCallIntrinsicRole != zc::none &&
          ZC_ASSERT_NONNULL(directCallIntrinsicRole) == ast::CoreIntrinsicRole::TaskSpawn &&
          index == 0 && isIdentifierArgument && hasArgumentType &&
          argumentTypeId == value.parameters[index];
      if (isTaskSpawnEntryArgument) {
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      // The task_spawn value argument is an i64 read of an unprojected
      // place: an owner local or a callable parameter. The role contract
      // pins the carrier to i64 and the task MIR/LIR lowering admits a
      // Copy/Move place, so admit it as an ordinary argument fact instead
      // of routing it through the general direct-call local check. A
      // projected, non-identifier, or non-i64 place stays fail-closed.
      const bool isOwnerLocalIdentifier =
          isIdentifierArgument &&
          resolvedOwnerLocal(input.boundModule.bindings(), argument) != zc::none;
      const bool isTaskSpawnValueArgument =
          directCallIntrinsicRole != zc::none &&
          ZC_ASSERT_NONNULL(directCallIntrinsicRole) == ast::CoreIntrinsicRole::TaskSpawn &&
          index == 1 && isIdentifierArgument && hasArgumentType &&
          argumentTypeId == value.parameters[index] &&
          isI64Type(input.semanticTypes, argumentTypeId) &&
          (isParameterArgument || isOwnerLocalIdentifier);
      if (isTaskSpawnValueArgument) {
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      // RFC 0060 R2 W6: the single value argument of the ordinary entry
      // call nested in a keyword spawn (`spawn f(seed)`) is lowered by
      // the task-spawn HIR/MIR/LIR rail as an unprojected Copy/Move
      // place, exactly like the two-argument intrinsic's value carrier.
      const bool isKeywordSpawnValueArgument =
          directCallIntrinsicRole == zc::none && keywordSpawn && index == 0 &&
          isIdentifierArgument && hasArgumentType && argumentTypeId == value.parameters[index] &&
          isI64Type(input.semanticTypes, argumentTypeId) &&
          (isParameterArgument || isOwnerLocalIdentifier);
      if (isKeywordSpawnValueArgument) {
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      const auto argumentData = hasArgumentType ? lookupTypeData(input, argumentTypeId) : zc::none;
      const bool compositeArgument =
          ordinaryCall && argumentData != zc::none &&
          (ZC_ASSERT_NONNULL(argumentData).is<type::semantic::TupleTypeData>() ||
           ZC_ASSERT_NONNULL(argumentData).is<type::semantic::FixedArrayTypeData>() ||
           ZC_ASSERT_NONNULL(argumentData).is<type::semantic::FunctionTypeData>());
      if (isLocalOrGlobalArgument && hasArgumentType && argumentTypeId == value.parameters[index] &&
          !compositeArgument && !(acceptsScalarOwnerLocal && isOwnerLocalIdentifier) &&
          !(ordinaryCall && isOwnerLocalIdentifier && isPointerCarrier(input, argumentTypeId)) &&
          !isByValueNominalLocalArgument(input, argument, argumentTypeId) &&
          !isScalarOwnerLocalArgument(input, argument, argumentTypeId) &&
          !isExistentialOwnerLocalArgument(input, argument, argumentTypeId)) {
        return rejectUnsupported(site);
      }
      const bool isTypedValueArgument = ordinaryCall && argumentType != zc::none &&
                                        syntaxTree.contains(argument) &&
                                        isComposedArgument(syntaxTree.node(argument));
      if ((!isLiteralArgument && !isParameterArgument && !isReceiverFieldArgument &&
           !isDynUpcastArgument && !(isLocalOrGlobalArgument && hasArgumentType) &&
           enumVariantType == zc::none && !isTypedValueArgument) ||
          !hasArgumentType || (isLiteralArgument && literal == zc::none)) {
        return rejectUnsupported(site);
      }
      if (deferredLocalType != zc::none) {
        // The by-value aggregate argument's node-type fact is produced by
        // a later stage; its type was resolved from the binding above. A
        // parameter type disagreement is either a concrete-to-dyn
        // DynErase or an ordinary type error.
        if (argumentTypeId != value.parameters[index]) {
          ZC_IF_SOME(erasure, checkDynErase(site, argument, argumentTypeId, value.parameters[index],
                                            checked::CoercionSite::Argument,
                                            /*diagnoseMissingImpl=*/false)) {
            if (!erasure.matched()) return zc::mv(erasure);
          } else {
            ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(callOwnerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectTypeMismatch(site, callOwnerOrdinal, value.parameters[index],
                                       argumentTypeId),
                    input, factStoreBrands));
              }
            }
            return BodyCheckingResult(rejectInvariant(
                signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
                zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
          }
        }
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      if (receiverFieldType != zc::none) {
        // The receiver-field node-type fact is produced in a later stage;
        // its type was resolved from the field shape above. This slice
        // admits an exact-type scalar copy out of the receiver place, so a
        // parameter disagreement is an ordinary type error rather than a
        // coercion.
        if (argumentTypeId != value.parameters[index]) {
          ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(callOwnerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
              return BodyCheckingResult(
                  attachRecoveryLedger(rejectTypeMismatch(site, callOwnerOrdinal,
                                                          value.parameters[index], argumentTypeId),
                                       input, factStoreBrands));
            }
          }
          return BodyCheckingResult(rejectInvariant(
              signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
              zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
        }
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
        continue;
      }
      ZC_IF_SOME(type, argumentType) {
        if (type.value != value.parameters[index]) {
          zc::Maybe<CheckOutcome> erasure;
          if (!isDynUpcastArgument && argumentSite != zc::none) {
            erasure = checkDynErase(ZC_ASSERT_NONNULL(argumentSite), argument, type.value,
                                    value.parameters[index], checked::CoercionSite::Argument);
          }
          ZC_IF_SOME(outcome, erasure) {
            if (!outcome.matched()) return zc::mv(outcome);
          } else {
            ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(callOwnerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectTypeMismatch(site, callOwnerOrdinal, value.parameters[index], type.value),
                    input, factStoreBrands));
              }
            }
            return BodyCheckingResult(rejectInvariant(
                signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
                zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
          }
        }
        if (isLiteralArgument) {
          ZC_IF_SOME(literalFact, literal) {
            if (literalFact.value.node != argument || literalFact.value.type != type.value) {
              return BodyCheckingResult(rejectInvariant(
                  signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
                  zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
            }
          }
        }
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        checkedArguments.add(checked::CheckedArgumentFact{
            argument, type.value, value.parameters[index], zc::mv(noAdjustment)});
      }
    }
    if (!genericCarrierAdmitted) {
      // A type-correct generic call whose substituted carrier set is
      // outside the RFC 0056 first slice (e.g. identity<u8>) reaches
      // here only after ordinary argument conformance, so narrowing
      // (ZOM4077) and mismatch (ZOM4009) already took precedence.
      return rejectUnsupported(site);
    }
    if (genericBounds == GenericBoundsDisposition::MissingInterface ||
        genericBounds == GenericBoundsDisposition::MissingMarker) {
      // A supported interface or explicit marker constraint is unsatisfied.
      // Value-argument conformance already ran, so ZOM4009/ZOM4077/ZOM4036
      // keep their precedence; the obligation reports ZOM4018 rather than the
      // generic capability drain.
      if (genericCallOwnerOrdinal == zc::none) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
            zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      auto failure = rejectTraitNotImplemented(site, ZC_ASSERT_NONNULL(genericCallOwnerOrdinal),
                                               genericMissingSubject, genericMissingBound);
      return BodyCheckingResult(attachRecoveryLedger(zc::mv(failure), input, factStoreBrands));
    }
    if (genericBounds == GenericBoundsDisposition::Unsupported) {
      // Complex constraints, generic or conditional impls, non-explicit marker
      // proofs, and cross-module satisfaction stay fail-closed.
      return rejectUnsupported(site);
    }
    if (directCallIntrinsicRole == ast::CoreIntrinsicRole::TaskJoin) {
      const auto parent = syntaxTree.parentOf(site.node);
      if (syntaxTree.contains(parent) &&
          syntaxTree.node(parent).kind == ast::SyntaxKind::BinaryExpr) {
        // The task carrier supports a standalone join result. A binary
        // expression containing a join cannot publish a task fact.
        ZC_IF_SOME(binary, siteFor(parent)) { return rejectUnsupported(binary); }
      }
    }
    zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
    zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
    const identity::SemanticTypeId resultType =
        raisingResultType != zc::none ? ZC_ASSERT_NONNULL(raisingResultType) : value.success;
    ZC_IF_SOME(data, substitution) {
      auto key = checked::CheckedFactsCanonicalCodec::encodeSubstitution(data, input.identities,
                                                                         input.semanticTypes);
      if (key == zc::none) {
        return BodyCheckingResult(
            rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module,
                            site.key.schemaPreorder));
      }
      pendingGenericCalls.add(PendingGenericCall{
          calls.size(), {zc::mv(data), zc::mv(ZC_ASSERT_NONNULL(key))}, zc::mv(genericWitnesses)});
    }
    calls.add(checked::CallFactMap::Entry{
        site.node,
        checked::TypedCallFact{
            site.node,
            checked::CheckedCallEnvelope{
                checked::SelectedCallable(checked::DirectCallable{value.callee}), value.calleeType,
                zc::mv(noReceiver), zc::mv(noReceiverMode), zc::mv(noReceiverAdjustment),
                zc::mv(checkedArguments), value.success, resultType, zc::mv(noSubstitutions),
                zc::mv(noWitnesses), value.raises},
            site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    if (isExternCdecl(input.signatureFacts, value.callee)) {
      const auto enclosing = syntaxTree.enclosingUnsafeBlock(site.node);
      unsafeOperations.add(checked::UnsafeOperationFactMap::Entry{
          site.node,
          checked::UnsafeScopeFact{site.node, checked::UnsafeOperation::ExternCall,
                                   enclosing ? zc::Maybe<ast::NodeId>(enclosing) : zc::none,
                                   static_cast<bool>(enclosing)},
          zc::Array<uint8_t>()});
    }
    // A raising call produces an ErrorUnionShapeFact so the error
    // operator checker can validate `?!` and `!!` against the call's
    // success and residual types.
    ZC_IF_SOME(raises, value.raises) {
      ZC_IF_SOME(unionType, raisingResultType) {
        errorUnionShapes.add(checked::ErrorUnionShapeFactMap::Entry{
            site.node,
            checked::ErrorUnionShapeFact{site.node, unionType, value.success, raises,
                                         checked::ErrorUnionShapeOrigin::RaisingCall,
                                         site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkOwnerLocalMethodReference(const BodyProductionSite& site,
                                                                 TypeHint& producedType) {
  const auto& tree = input.boundModule.tree();
  auto callNode = tree.parentOf(site.node);
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression ||
      ast::NodeId(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]) != site.node) {
    callNode = ast::NodeId();
  }
  zc::Maybe<ast::NodeId> immutableReceiver;
  auto shape = concreteMethodCallShape(input, callNode, nodeTypes.asPtr(), &immutableReceiver);
  if (shape == zc::none) { shape = thisReceiverMethodCallShape(input, callNode); }
  if (shape == zc::none) { shape = destructorSelfCallShape(input, callNode); }
  if (shape == zc::none) { shape = unwrittenDynMethodCallShape(callNode); }
  if (shape == zc::none) { shape = dynMethodCallShape(input, callNode, nodeTypes.asPtr()); }
  if (shape == zc::none) {
    shape = resolveExtendedDynMethodCallShape(input, callNode, nodeTypes.asPtr());
    ZC_IF_SOME(value, shape) {
      if (auto outcome = checkExtendedDynMethodCall(site, callNode, value); !outcome.matched()) {
        return outcome;
      }
    }
  }
  if (shape == zc::none) {
    shape = concreteImplMethodCallShape(input, callNode, nodeTypes.asPtr(), &immutableReceiver);
  }
  if (shape == zc::none) {
    // Phase E4: the callee-member production must resolve the same generic
    // method shape as the call production so its MemberFact carries the
    // substituted callee type instead of draining ZOM4125.
    ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, callNode)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
        auto genericResolution = resolveGenericMethodCall(input, callNode, site, ownerOrdinal,
                                                          nodeTypes.asPtr(), &immutableReceiver);
        ZC_IF_SOME(result, genericResolution) {
          if (result.template is<checked::CheckedFactsSourceRejected>()) {
            return BodyCheckingResult(attachRecoveryLedger(
                zc::mv(result).template get<checked::CheckedFactsSourceRejected>(), input,
                factStoreBrands));
          }
          shape = zc::Maybe<ConcreteMethodCallShape>(
              zc::mv(result).template get<ConcreteMethodCallShape>());
        }
      }
    }
  }
  if (shape == zc::none) {
    if (immutableReceiver != zc::none) {
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, callNode)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          auto receiverName =
              identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                  ast::IdentId(input.boundModule.tree()
                                   .node(ZC_ASSERT_NONNULL(immutableReceiver))
                                   .payload.words[ast::kIdentExprNameWord])));
          return BodyCheckingResult(attachRecoveryLedger(
              rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(receiverName)), input,
              factStoreBrands));
        }
      }
    }
    // Resolve the callee name without the lowering shape's gates so a
    // wrong argument count is ZOM4036 and an unknown or unlowered method
    // drains ZOM4125 instead of an invariant.
    const auto& referenceTree = input.boundModule.tree();
    const ast::NodeList referenceArguments{
        referenceTree.node(callNode).payload.words[ast::kCallExpressionArgsFirstWord],
        referenceTree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord]};
    auto referenceName = receiverMethodCallName(input, nodeTypes.asPtr(), callNode);
    ZC_IF_SOME(resolved, referenceName) {
      if (resolved.methodResolved && referenceTree.contains(referenceArguments) &&
          referenceArguments.size != resolved.parameterCount) {
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, callNode)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectCallArgumentCount(site, ownerOrdinal, resolved.parameterCount,
                                        referenceArguments.size),
                input, factStoreBrands));
          }
        }
      }
      return BodyCheckingResult(rejectMethodCallCapability(
          site, input, factStoreBrands, zc::mv(ZC_ASSERT_NONNULL(referenceName).name)));
    }
    if (auto spelled = memberCallName(input, callNode); spelled != zc::none) {
      return BodyCheckingResult(
          rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(spelled)));
    }
    return BodyCheckingResult(rejectMethodCallCapability(
        site, input, factStoreBrands,
        unsupportedSharedReceiverInherentMethodCall(input, nodeTypes.asPtr(), callNode)));
  }
  ZC_IF_SOME(value, shape) {
    producedType = value.calleeType;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    members.add(checked::MemberFactMap::Entry{
        site.node,
        checked::CheckedMemberFact{site.node, value.receiverSourceType, value.method,
                                   value.calleeType, zc::mv(noAdjustment)},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkErrorOperator(const BodyProductionSite& site,
                                                     TypeHint& producedType) {
  const auto& postfix = input.boundModule.tree().node(site.node);
  const auto operation =
      static_cast<ast::PostfixOperatorKind>(postfix.payload.words[ast::kPostfixExpressionOpWord]);
  const ast::NodeId operand(postfix.payload.words[ast::kPostfixExpressionOperandWord]);
  auto operandFact = nodeTypeFact(operand);
  if (operandFact == zc::none) {
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
        zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
  }
  ZC_IF_SOME(operandType, operandFact) {
    auto owner = enclosingBodyOwner(input.boundModule, site.node);
    if (owner == zc::none) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
          zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
    }
    ZC_IF_SOME(ownerDef, owner) {
      auto ownerPreorder = definitionPreorder(input.boundModule, ownerDef);
      if (ownerPreorder == zc::none) {
        return BodyCheckingResult(rejectInvariant(
            signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
            ownerDef, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
      }
      ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
        // Look up the ErrorUnionShapeFact produced by the operand (a
        // raising call). A missing shape means the operand is not an
        // error union, which is a user error (ZOM4032 or ZOM4026).
        auto shapeFact = factEntry(errorUnionShapes.asPtr(), operand);
        if (shapeFact == zc::none) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectNonUnionErrorOperator(site, ownerOrdinal, operandType.value, operation), input,
              factStoreBrands));
        }
        ZC_IF_SOME(shape, shapeFact) {
          // A degenerate union (fewer than two alternatives) is a user
          // error (ZOM4033).
          auto unionLookup = input.semanticTypes.get(shape.value.valueType);
          if (!unionLookup.is<type::SemanticTypeLookup>()) {
            return BodyCheckingResult(rejectInvariant(
                signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder,
                zc::none, site.node, site.key.sourceSpan.clone(), factPath(site.primaryGroup)));
          }
          const auto& unionData = unionLookup.get<type::SemanticTypeLookup>().data();
          if (!unionData.is<type::semantic::UnionTypeData>() ||
              unionData.get<type::semantic::UnionTypeData>().alternatives.size() < 2) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectErrorUnionEmpty(site, ownerOrdinal), input, factStoreBrands));
          }
          zc::Maybe<identity::SemanticTypeId> enclosingRaises;
          if (operation == ast::PostfixOperatorKind::ErrorPropagate) {
            // `?!` requires the enclosing function to declare a raises
            // clause that accepts the residual type.
            enclosingRaises = callableRaises(input.signatureFacts, ownerDef);
            if (enclosingRaises == zc::none) {
              // The enclosing function has no raises clause at all.
              // Use the residual type as the "produced" type for the
              // diagnostic since there is no enclosing raises to compare
              // against.
              return BodyCheckingResult(attachRecoveryLedger(
                  rejectErrorPropagateOutsideRaises(site, ownerOrdinal, shape.value.residualType,
                                                    shape.value.residualType),
                  input, factStoreBrands));
            }
            ZC_IF_SOME(raises, enclosingRaises) {
              bool accepted = residualAcceptedByRaises(input, shape.value.residualType, raises);
              if (!accepted) {
                return BodyCheckingResult(
                    attachRecoveryLedger(rejectErrorPropagateOutsideRaises(
                                             site, ownerOrdinal, shape.value.residualType, raises),
                                         input, factStoreBrands));
              }
            }
          }
          // The operator is valid. Produce the ErrorOperatorFact and set
          // the produced type to the success type.
          producedType = shape.value.successType;
          const auto opKind = operation == ast::PostfixOperatorKind::ErrorPropagate
                                  ? checked::ErrorOperatorKind::Propagate
                                  : checked::ErrorOperatorKind::ForcedUnwrap;
          errorOperators.add(checked::ErrorOperatorFactMap::Entry{
              site.node,
              checked::ErrorOperatorFact{site.node, opKind, shape.value.valueType,
                                         shape.value.successType, shape.value.residualType,
                                         enclosingRaises, site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      }
    }
  }
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
