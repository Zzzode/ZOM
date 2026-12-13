// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {

/// \brief The integer primitive kind of `type`, or none for non-integers.
zc::Maybe<type::semantic::PrimitiveKind> integerPrimitiveKind(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  if (kind < type::semantic::PrimitiveKind::I8 || kind > type::semantic::PrimitiveKind::Usize) {
    return zc::none;
  }
  return kind;
}

StructLiteralBuildResult buildStructLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::StructLiteralExpr) {
    return zc::none;
  }
  const auto& literal = tree.node(node);
  const ast::NodeId typeSyntax(literal.payload.words[ast::kStructLiteralExprTyWord]);
  const ast::NodeList properties{literal.payload.words[ast::kStructLiteralExprPropertiesFirstWord],
                                 literal.payload.words[ast::kStructLiteralExprPropertiesSizeWord]};
  if (!tree.contains(typeSyntax) || !tree.contains(properties)) return zc::none;
  const auto type = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                    typeSyntax, &input.importedSignatures);
  if (type == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(type));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominal = typeData.get<type::semantic::NominalTypeData>();

  // The complete declared-field set of the nominal; the inventory is the sole
  // authority for "this name is not a field", distinct from a missing fact.
  zc::Vector<identity::DefId> declaredFields;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    for (const auto field :
         nominalSignature.payload.variant().get<signature::NominalSignature>().fields) {
      declaredFields.add(field);
    }
  }
  auto fieldNamed = [&](zc::StringPtr propertyName) -> zc::Maybe<identity::DefId> {
    zc::Maybe<identity::DefId> result;
    for (const auto field : declaredFields) {
      bool named = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == field && definition.record.name() == propertyName) {
          named = true;
        }
      }
      if (!named) continue;
      if (result != zc::none) return zc::none;
      result = field;
    }
    return result;
  };

  zc::Vector<checked::AggregateElementFact> elements(properties.size);
  zc::Vector<StructLiteralFieldErasure> fieldErasures;
  zc::Vector<identity::DefId> initializedFields;
  for (uint32_t index = 0; index < properties.size; ++index) {
    const auto property = tree.list(properties)[index];
    if (!tree.contains(property) || tree.node(property).kind != ast::SyntaxKind::ObjectProperty) {
      return zc::none;
    }
    const auto& syntax = tree.node(property);
    if (syntax.payload.words[ast::kObjectPropertyShortFormWord] != 0) return zc::none;
    const ast::NodeId value(syntax.payload.words[ast::kObjectPropertyValueWord]);
    if (!tree.contains(value)) return zc::none;
    const auto propertyName =
        tree.ident(ast::IdentId(syntax.payload.words[ast::kObjectPropertyNameWord]));
    auto sourceName = identity::SemanticIdentifier::fromSource(propertyName);
    if (sourceName == zc::none) return zc::none;
    if (fieldNamed(propertyName) == zc::none) {
      return StructLiteralBuildResult(StructLiteralRejection{
          StructLiteralRejection::Kind::UnknownField, zc::mv(ZC_ASSERT_NONNULL(sourceName)),
          zc::none, zc::none, zc::none});
    }
    const auto field = nominalFieldShape(input, nominal, propertyName);
    if (field == zc::none) return zc::none;
    zc::Maybe<const checked::NodeTypeMap::Entry&> valueType;
    for (const auto& entry : nodeTypes) {
      if (entry.key != value) continue;
      if (valueType != zc::none) return zc::none;
      valueType = entry;
    }
    if (valueType == zc::none) {
      // A field value whose NodeType fact is produced in a later main-loop
      // expression is legal source the body slice cannot lower. Drain
      // it as a capability rejection rather than falling through to the
      // MissingRequiredFact invariant, which would surface as an ICE.
      return StructLiteralBuildResult(
          StructLiteralRejection{StructLiteralRejection::Kind::UnsupportedFieldValue, zc::none,
                                 zc::none, zc::none, zc::none});
    }
    ZC_IF_SOME(member, field) {
      ZC_IF_SOME(sourceType, valueType) {
        for (const auto initialized : initializedFields) {
          if (initialized == member.definition) {
            return StructLiteralBuildResult(StructLiteralRejection{
                StructLiteralRejection::Kind::DuplicateField, zc::mv(ZC_ASSERT_NONNULL(sourceName)),
                zc::none, zc::none, zc::none});
          }
        }
        if (sourceType.value != member.type) {
          // A concrete value assigned to an existential field is a
          // concrete-to-dyn erasure, not a mismatch, when a unique applicable
          // impl exists. The AggregateElementFact.adjustment stays none here;
          // it is patched after the witness store freezes.
          bool erased = false;
          auto existentialRef = erasableExistentialType(input.semanticTypes, member.type);
          ZC_IF_SOME(existential, existentialRef) {
            ZC_IF_SOME(impl, selectDynEraseImpl(input, sourceType.value, existential)) {
              fieldErasures.add(StructLiteralFieldErasure{value, sourceType.value, member.type,
                                                          impl, existential.principal.definition});
              erased = true;
            }
          }
          if (!erased) {
            // An integer literal assigned to a non-i32 integer field is a valid
            // source relation the numeric-literal unification slice does not
            // implement yet; drain it as ZOM4099 like the scalar positions. Every
            // other unequal pair is a genuine type error (ZOM4009).
            const bool integerLiteralWidening =
                tree.node(value).kind == ast::SyntaxKind::IntLiteral &&
                integerPrimitiveKind(input.semanticTypes, member.type) != zc::none &&
                integerPrimitiveKind(input.semanticTypes, sourceType.value) != zc::none;
            if (integerLiteralWidening) {
              return StructLiteralBuildResult(
                  StructLiteralRejection{StructLiteralRejection::Kind::UnsupportedIntegerField,
                                         zc::none, zc::none, sourceType.value, member.type});
            }
            return StructLiteralBuildResult(
                StructLiteralRejection{StructLiteralRejection::Kind::TypeMismatch, zc::none,
                                       zc::none, sourceType.value, member.type});
          }
        }
        initializedFields.add(member.definition);
        zc::Maybe<identity::DefId> fieldDefinition = member.definition;
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        elements.add(checked::AggregateElementFact{value, zc::mv(fieldDefinition), index,
                                                   sourceType.value, member.type,
                                                   zc::mv(noAdjustment)});
      }
    }
  }
  if (elements.size() != properties.size) return zc::none;
  for (const auto field : declaredFields) {
    bool fieldInitialized = false;
    for (const auto& initialized : initializedFields) {
      if (initialized == field) fieldInitialized = true;
    }
    if (!fieldInitialized) {
      return StructLiteralBuildResult(StructLiteralRejection{
          StructLiteralRejection::Kind::MissingField, zc::none, field, zc::none, zc::none});
    }
  }
  ZC_IF_SOME(value, type) {
    return StructLiteralBuildResult(
        StructLiteralShape{nominal.definition, value, zc::mv(elements), zc::mv(fieldErasures)});
  }
  ZC_UNREACHABLE
}

zc::Maybe<checked::MarkerEvidence> copyEvidence(const BodyCheckingInput& input,
                                                identity::SemanticTypeId subject) {
  auto proofInput = marker::MarkerProofInput::from(input);
  if (proofInput == zc::none) return zc::none;
  ZC_IF_SOME(value, proofInput) {
    marker::MarkerProofEngine engine(zc::mv(value));
    auto proof = engine.prove(
        input.standardMarkers.definition(source::core::CoreSemanticRole::Copy), subject);
    if (!proof.is<marker::MarkerProofPositive>()) return zc::none;
    return zc::mv(proof).get<marker::MarkerProofPositive>().proof.evidence;
  }
  ZC_UNREACHABLE
}

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the six relational comparisons of same-typed scalars.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. Strict identity (`===` / `!==`) and every arithmetic, bitwise, or
/// logical operator return none so their existing rejection stands.
zc::Maybe<PrimitiveOperation> scalarComparisonOperation(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Eq:
      case PrimitiveOperation::Ne:
      case PrimitiveOperation::Lt:
      case PrimitiveOperation::Le:
      case PrimitiveOperation::Gt:
      case PrimitiveOperation::Ge:
        return variant.get<PrimitiveOperation>();
      default:
        return zc::none;
    }
  }
  return zc::none;
}

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the twelve arithmetic or bitwise operators of same-typed scalars, or one
/// of the two logical short-circuit operators (`&&` / `||`) on bool operands.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. The six relational comparisons (handled by
/// `scalarComparisonOperation`) and strict identity return none so their
/// existing handling stands. Unlike a comparison, the result type of the
/// arithmetic and bitwise operators is the operand type, not bool; the logical
/// operators also produce bool, but their operand type is bool too, so the
/// same contract holds.
zc::Maybe<PrimitiveOperation> scalarArithmeticOperation(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Add:
      case PrimitiveOperation::Sub:
      case PrimitiveOperation::Mul:
      case PrimitiveOperation::Div:
      case PrimitiveOperation::Rem:
      case PrimitiveOperation::Pow:
      case PrimitiveOperation::Shl:
      case PrimitiveOperation::Shr:
      case PrimitiveOperation::UShr:
      case PrimitiveOperation::BitAnd:
      case PrimitiveOperation::BitOr:
      case PrimitiveOperation::BitXor:
      case PrimitiveOperation::LogicalAnd:
      case PrimitiveOperation::LogicalOr:
        return variant.get<PrimitiveOperation>();
      default:
        return zc::none;
    }
  }
  return zc::none;
}

/// \brief True when the node is the condition of an enclosing `if`, `while`,
/// or `for` statement. An arithmetic result is not bool, so it is not lowerable
/// as a condition and stays unsupported there; a comparison result is bool and
/// is lowerable in both positions.
bool isConditionPosition(const CheckerBoundModuleView& boundModule, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  const auto parent = tree.parentOf(node);
  if (!tree.contains(parent)) return false;
  const auto& syntax = tree.node(parent);
  switch (syntax.kind) {
    case ast::SyntaxKind::IfStmt:
      return ast::NodeId(syntax.payload.words[ast::kIfStmtCondWord]) == node;
    case ast::SyntaxKind::WhileStmt:
      return ast::NodeId(syntax.payload.words[ast::kWhileStmtCondWord]) == node;
    case ast::SyntaxKind::ForStmt:
      return ast::NodeId(syntax.payload.words[ast::kForStmtCondWord]) == node;
    default:
      return false;
  }
}

/// \brief Resolves a semantic type id to its primitive kind, or none for a
/// non-primitive (nominal, structural, or unknown) type.
zc::Maybe<type::semantic::PrimitiveKind> primitiveKindOf(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  return data.get<type::semantic::PrimitiveTypeData>().kind;
}

// Bound on how deep an unannotated local initializer chain may recurse while
// resolving a result type, mirroring the existential-initializer chain bound.
constexpr unsigned kUnannotatedBinaryMaxDepth = 64;

zc::Maybe<identity::SemanticTypeId> internPrimitiveKind(const BodyCheckingInput& input,
                                                        type::semantic::PrimitiveKind kind) {
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<identity::SemanticTypeId> unannotatedBinaryInitializerType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes, unsigned depth) {
  if (depth > kUnannotatedBinaryMaxDepth) return zc::none;
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  const bool isArithmetic = comparison == zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // A typed operand anchors the result: an identifier resolving to a parameter
  // or an earlier local, or a one-level nested binary. A scalar literal carries
  // no type, so a literal-literal binary has no anchor and yields none.
  auto referenceOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operand, nodeTypes);
  };
  const ast::NodeId operands[2] = {left, right};
  zc::Maybe<identity::SemanticTypeId> operandType;
  for (const ast::NodeId operand : operands) {
    operandType = tree.node(operand).kind == ast::SyntaxKind::BinaryExpr
                      ? unannotatedBinaryInitializerType(input, operand, nodeTypes, depth + 1)
                      : referenceOperandType(operand);
    if (operandType != zc::none) break;
  }
  if (operandType == zc::none) return zc::none;
  const auto operation = ZC_ASSERT_NONNULL(comparison != zc::none ? comparison : arithmetic);
  auto primitive = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(operandType));
  if (primitive == zc::none ||
      !primitiveBinaryOperationAdmits(operation, ZC_ASSERT_NONNULL(primitive))) {
    return zc::none;
  }
  if (!isArithmetic) { return internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool); }
  return operandType;
}

/// \brief Classifies a refused binary operation as ill-typed, not unsupported.
///
/// `primitiveBinaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (nested operands, literal-vs-literal,
/// short-circuit operators), and operands whose types the operator is simply not
/// defined for. The first is a compiler-capability boundary and stays on the
/// invariant rail; the second is a user error and must reach the source rail as
/// `ZOM4029` for a comparison or `ZOM4028` for an arithmetic or bitwise
/// operation. Both operands must resolve to a type for the answer to be
/// trustworthy, so this returns none when either type is unknown, leaving the
/// existing fail-closed rejection in place.
///
/// An operation is ill-typed when the operand types differ, or when they agree
/// on a type the operator is not defined for (any non-scalar, including `Null`
/// and every nominal type).
zc::Maybe<InvalidBinaryOperandTypes> invalidBinaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  auto operation = comparison != zc::none ? comparison : arithmetic;
  if (operation == zc::none) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // Module-level callable values do not participate in primitive dispatch.
  // Their use here follows the function-value capability diagnostic.
  for (const auto operand : {left, right}) {
    if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr &&
        resolvedDefinition(input.boundModule.bindings(), operand) != zc::none) {
      return zc::none;
    }
  }
  // Recursive expression checking has already synthesized both operands.
  auto leftType = factEntry(nodeTypes, left);
  auto rightType = factEntry(nodeTypes, right);
  if (leftType == zc::none || rightType == zc::none) return zc::none;
  identity::SemanticTypeId leftValue;
  identity::SemanticTypeId rightValue;
  ZC_IF_SOME(entry, leftType) { leftValue = entry.value; }
  ZC_IF_SOME(entry, rightType) { rightValue = entry.value; }
  const PrimitiveOperation op = ZC_ASSERT_NONNULL(operation);
  // Operands of different types are ill-typed (ZOM has no numeric widening).
  // Same-typed operands are well-typed only when the operator is defined for
  // that primitive type; `bool + bool` or `bool < bool` are type errors even
  // though both operands agree, because arithmetic and ordering are not defined
  // for bool. A non-primitive (nominal/structural) operand is likewise ill-typed.
  if (leftValue == rightValue) {
    auto kind = primitiveKindOf(input.semanticTypes, leftValue);
    ZC_IF_SOME(value, kind) {
      if (primitiveBinaryOperationAdmits(op, value)) return zc::none;
    }
  }
  return InvalidBinaryOperandTypes{leftValue, rightValue, op, comparison != zc::none};
}

/// \brief Classifies a refused unary operation as ill-typed, not unsupported.
///
/// `primitiveUnaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (a bare literal with no reference
/// anchor, an unresolvable operand), and an operand type the operator is simply
/// not defined for. The first is a compiler-capability boundary and stays on
/// the invariant rail; the second is a user error and must reach the source
/// rail as `ZOM4132`. The operand must resolve to a type for the answer to be
/// trustworthy, so this returns none when the type is unknown, leaving the
/// existing fail-closed rejection in place.
zc::Maybe<InvalidUnaryOperandTypes> invalidUnaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const auto unaryOperator =
      static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
  auto kind = OperatorKind::fromUnary(unaryOperator);
  if (kind == zc::none) return zc::none;
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<PrimitiveOperation>()) return zc::none;
  const auto operation = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return zc::none;
  // Resolve the operand's type the same way the shape validator does: a
  // reference (parameter or owner local) or a scalar literal. An unresolved
  // operand yields none and the caller keeps its existing rejection.
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) {
      operandType = parameter;
    } else {
      operandType = ownerLocalReferenceType(input, operand, nodeTypes);
    }
  } else if (isScalarLiteral(tree.node(operand).kind)) {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { operandType = entry.value; }
  }
  if (operandType == zc::none) return zc::none;
  identity::SemanticTypeId operandTypeValue;
  ZC_IF_SOME(value, operandType) { operandTypeValue = value; }
  auto operandKind = primitiveKindOf(input.semanticTypes, operandTypeValue);
  if (operandKind == zc::none ||
      primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
    return zc::none;
  }
  return InvalidUnaryOperandTypes{operandTypeValue, operation};
}

/// \brief Classifies a refused binary as an initializer annotation mismatch.
///
/// `primitiveBinaryOperationShape` refuses a binary whose result type differs
/// from the annotation of the owner local it initializes (`let x: bool = a + b`)
/// by returning none, which the caller reports as a compiler invariant. That is
/// a user error and belongs on the source rail as `ZOM4009`, exactly as the
/// bare-identifier form `let x: bool = a` does.
///
/// This only answers for a binary whose operands are otherwise well-typed: same
/// primitive scalar type on both sides, so `invalidBinaryOperandTypes` has
/// already declined it. The result type is then the operand type for an
/// arithmetic operation and bool for a comparison, mirroring the shape
/// validator. Returns none when there is no annotation, when it agrees, or when
/// either operand type is unresolved, leaving the existing rejection in place.
zc::Maybe<identity::SemanticTypeId> primitiveBinaryReferenceType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode);

zc::Maybe<identity::SemanticTypeId> internBoolPrimitiveType(type::SemanticTypeStore& semanticTypes);

zc::Maybe<identity::SemanticTypeId> nestedPrimitiveBinaryResultType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode);

zc::Maybe<BinaryInitializerTypeMismatch> binaryInitializerTypeMismatch(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  auto declaredType = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  if (declaredType == zc::none) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // A nested binary operand's node-type fact is produced later in schema
  // preorder than the outer binary site, so fall back to the same structural
  // derivation the shape validator uses; an unresolvable operand keeps the
  // existing fail-closed rejection.
  auto resolveOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { return entry.value; }
    if (tree.node(operand).kind == ast::SyntaxKind::BinaryExpr) {
      return nestedPrimitiveBinaryResultType(input, nodeTypes, operand);
    }
    return zc::none;
  };
  auto leftType = resolveOperandType(left);
  auto rightType = resolveOperandType(right);
  if (leftType == zc::none || rightType == zc::none) return zc::none;
  identity::SemanticTypeId leftValue;
  identity::SemanticTypeId rightValue;
  ZC_IF_SOME(value, leftType) { leftValue = value; }
  ZC_IF_SOME(value, rightType) { rightValue = value; }
  // Ill-typed operands (different types, a type the operator is not defined
  // for, or a non-primitive) are the other diagnostic's business; only a
  // well-typed operand pair can have a meaningful result type to compare.
  if (leftValue != rightValue) { return zc::none; }
  {
    auto operandKind = primitiveKindOf(input.semanticTypes, leftValue);
    if (operandKind == zc::none) { return zc::none; }
    auto operationKind = comparison != zc::none ? comparison : arithmetic;
    if (!primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operationKind),
                                        ZC_ASSERT_NONNULL(operandKind))) {
      return zc::none;
    }
  }
  identity::SemanticTypeId resultType = leftValue;
  if (comparison != zc::none) {
    auto boolType = internBoolPrimitiveType(input.semanticTypes);
    if (boolType == zc::none) return zc::none;
    ZC_IF_SOME(value, boolType) { resultType = value; }
  }
  identity::SemanticTypeId declared;
  ZC_IF_SOME(value, declaredType) { declared = value; }
  if (declared == resultType) return zc::none;
  return BinaryInitializerTypeMismatch{declared, resultType};
}

/// \brief Returns the binary operator the checker does not yet implement.
///
/// Surface admission is deliberately operator-agnostic: it admits every
/// relational, arithmetic, bitwise, and logical short-circuit `BinaryExpr` of
/// the supported shape and leaves operator support to the checker, keeping that
/// contract in one place. The checker supports the six relational, the twelve
/// arithmetic and bitwise, and the two logical short-circuit operations.
/// `===` and `!==` are specified language syntax that it does not implement
/// yet, and reporting a compiler invariant for spec'd syntax is wrong --
/// `ZOM4103` says so honestly, mirroring the `ZOM4095`-`ZOM4099` family that
/// covers unadmitted body syntax.
///
/// Returns none for a supported operator, and for a syntax that maps to no
/// primitive operation at all, so those keep their existing rejection.
zc::Maybe<PrimitiveOperation> unsupportedBinaryOperator(const BodyCheckingInput& input,
                                                        ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(tree.node(node).payload.words[ast::kBinaryExprOpWord]);
  if (scalarComparisonOperation(binaryOperator) != zc::none) return zc::none;
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (arithmetic != zc::none) { return zc::none; }
  ZC_IF_SOME(kind, OperatorKind::fromBinary(binaryOperator)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    return variant.get<PrimitiveOperation>();
  }
  return zc::none;
}

/// \brief True for a supported primitive comparison/arithmetic binary that has
/// no operand the local-binary slice can derive a value type from.
///
/// The shape validator resolves an operand from a callable parameter, an earlier
/// owner local, or a one-level nested binary; a scalar literal alone carries no
/// type. An identifier that resolves to neither a parameter nor a local (a
/// module-level function used as a value, `g + 1`) therefore leaves the binary
/// un-producible. Surface admission structurally lets the binary through, so the
/// checker must drain it as ZOM4099 here rather than falling to an invariant.
/// A literal-vs-literal comparison in a condition position is admitted because
/// the literal NodeType facts supply the operand type. Operands outside the
/// local-binary universe (receiver-field member reads in a method) are
/// deliberately left to their own production path.
bool primitiveBinaryLacksReferenceOperand(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return false;
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(tree.node(node).payload.words[ast::kBinaryExprOpWord]);
  if (scalarComparisonOperation(binaryOperator) == zc::none &&
      scalarArithmeticOperation(binaryOperator) == zc::none) {
    return false;
  }
  const ast::NodeId left(tree.node(node).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(node).payload.words[ast::kBinaryExprRhsWord]);
  bool hasReference = false;
  bool allLiterals = true;
  for (const ast::NodeId operand : {left, right}) {
    if (!tree.contains(operand)) return false;
    const auto kind = tree.node(operand).kind;
    if (kind == ast::SyntaxKind::IdentExpr) {
      allLiterals = false;
      if (callableParameterReferenceType(input, operand) != zc::none ||
          ownerLocalReferenceType(input, operand, nodeTypes) != zc::none) {
        hasReference = true;
      }
    } else if (kind == ast::SyntaxKind::BinaryExpr) {
      allLiterals = false;
      if (unannotatedBinaryInitializerType(input, operand, nodeTypes, 0) != zc::none) {
        hasReference = true;
      }
    } else if (isScalarLiteral(kind)) {
      // A literal contributes no value type; it cannot be the anchor by itself.
    } else {
      // Receiver-field reads and other non-local operands are handled elsewhere.
      return false;
    }
  }
  if (hasReference) return false;
  // A literal-vs-literal binary has no reference operand to anchor the operand
  // type. When the binary is the initializer of an annotated let binding, the
  // annotation supplies the closed primitive type, so the shape validator can
  // resolve it. When the binary is a comparison in a condition position, the
  // literal NodeType facts supply the operand type.
  if (allLiterals &&
      (ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                         node, &input.importedSignatures) != zc::none ||
       (scalarComparisonOperation(binaryOperator) != zc::none &&
        isConditionPosition(input.boundModule, node)))) {
    return false;
  }
  return true;
}

zc::Maybe<identity::SemanticTypeId> primitiveBinaryReferenceType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto parameter = callableParameterReferenceType(input, operandNode);
  if (parameter != zc::none) return parameter;
  return ownerLocalReferenceType(input, operandNode, nodeTypes);
}

/// \brief Interns the canonical Bool primitive type, or none on store failure.
zc::Maybe<identity::SemanticTypeId> internBoolPrimitiveType(
    type::SemanticTypeStore& semanticTypes) {
  auto canonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief Derives the result type of a one-level nested primitive binary
/// operand (`a + b * c`) structurally.
///
/// The inner binary's node-type fact is produced later in schema preorder than
/// the outer binary's production site, so the result type is derived from a
/// reference operand, which resolves independent of node-type facts. Each
/// inner operand must be a reference or a scalar literal with at least one
/// reference; two-level nesting and unresolvable operands return none. A
/// comparison or logical operation yields Bool; arithmetic yields the operand
/// type.
zc::Maybe<identity::SemanticTypeId> nestedPrimitiveBinaryResultType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& inner = tree.node(operandNode);
  const auto innerOperator =
      static_cast<ast::BinaryOperatorKind>(inner.payload.words[ast::kBinaryExprOpWord]);
  const auto innerComparison = scalarComparisonOperation(innerOperator);
  const auto innerArithmetic = scalarArithmeticOperation(innerOperator);
  if (innerComparison == zc::none && innerArithmetic == zc::none) return zc::none;
  const bool innerIsLogical = innerArithmetic == PrimitiveOperation::LogicalAnd ||
                              innerArithmetic == PrimitiveOperation::LogicalOr;
  const bool innerIsArithmetic = innerComparison == zc::none && !innerIsLogical;
  const ast::NodeId innerLeft(inner.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId innerRight(inner.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return zc::none;
  const bool innerLeftIsReference =
      tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr &&
      primitiveBinaryReferenceType(input, nodeTypes, innerLeft) != zc::none;
  const bool innerRightIsReference =
      tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr &&
      primitiveBinaryReferenceType(input, nodeTypes, innerRight) != zc::none;
  const bool innerLeftIsLiteral = isScalarLiteral(tree.node(innerLeft).kind);
  const bool innerRightIsLiteral = isScalarLiteral(tree.node(innerRight).kind);
  // One-level bound: each inner operand is a reference or a scalar literal,
  // with at least one reference; a nested inner operand keeps two-level
  // nesting unsupported.
  if ((!innerLeftIsReference && !innerLeftIsLiteral) ||
      (!innerRightIsReference && !innerRightIsLiteral) ||
      (!innerLeftIsReference && !innerRightIsReference)) {
    return zc::none;
  }
  zc::Maybe<identity::SemanticTypeId> innerOperandType;
  if (innerLeftIsReference) {
    innerOperandType = primitiveBinaryReferenceType(input, nodeTypes, innerLeft);
  } else if (innerRightIsReference) {
    innerOperandType = primitiveBinaryReferenceType(input, nodeTypes, innerRight);
  }
  if (innerOperandType == zc::none) return zc::none;
  identity::SemanticTypeId innerOperand;
  ZC_IF_SOME(value, innerOperandType) { innerOperand = value; }
  auto innerOp = innerComparison != zc::none ? innerComparison : innerArithmetic;
  {
    auto kind = primitiveKindOf(input.semanticTypes, innerOperand);
    if (kind == zc::none ||
        !primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(innerOp), ZC_ASSERT_NONNULL(kind))) {
      return zc::none;
    }
  }
  if (innerIsArithmetic) { return innerOperand; }
  return internBoolPrimitiveType(input.semanticTypes);
}

/// \brief Classifies an arithmetic binary whose operands are both parameters
/// of the enclosing generic callable, typed with one shared type-parameter
/// key (`fn add<T>(a: T, b: T) -> T { return a + b; }`).
///
/// The template body cannot name a concrete machine carrier, so operator
/// legality against the instantiated type is deliberately not decided here; it
/// is re-validated on every substituted instance body. This only proves the
/// shape is parametrically sound: both operands are callable parameters, both
/// resolve to type-parameter data, the keys are equal, and that key is one of
/// the enclosing callable's own generic parameters. A type-parameter operand
/// paired with a concrete operand, two different keys, an owner-local operand,
/// and a parameter belonging to some other generic owner all return none.
zc::Maybe<identity::SemanticTypeId> parametricArithmeticBinary(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right) ||
      tree.node(left).kind != ast::SyntaxKind::IdentExpr ||
      tree.node(right).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  (void)nodeTypes;
  const auto leftType = callableParameterReferenceType(input, left);
  const auto rightType = callableParameterReferenceType(input, right);
  if (leftType == zc::none || rightType == zc::none) { return zc::none; }
  const auto resolveKey =
      [&](identity::SemanticTypeId type) -> zc::Maybe<identity::GenericParameterKey> {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<type::semantic::TypeParameterTypeData>()) { return zc::none; }
    return data.get<type::semantic::TypeParameterTypeData>().parameter.clone();
  };
  auto leftKey = resolveKey(ZC_ASSERT_NONNULL(leftType));
  auto rightKey = resolveKey(ZC_ASSERT_NONNULL(rightType));
  if (leftKey == zc::none || rightKey == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(leftKey) != ZC_ASSERT_NONNULL(rightKey)) { return zc::none; }
  const auto owner = enclosingBodyOwner(input.boundModule, node);
  if (owner == zc::none) { return zc::none; }
  auto callable = sameModuleCallable(input, ZC_ASSERT_NONNULL(owner));
  if (callable == zc::none || ZC_ASSERT_NONNULL(callable).genericParameters.size() == 0) {
    return zc::none;
  }
  for (const auto& generic : ZC_ASSERT_NONNULL(callable).genericParameters) {
    if (generic.parameter == ZC_ASSERT_NONNULL(leftKey)) { return ZC_ASSERT_NONNULL(leftType); }
  }
  return zc::none;
}

zc::Maybe<PrimitiveBinaryOperationShape> primitiveBinaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& syntax = input.boundModule.tree().node(node);
  const auto op =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  const auto comparison = scalarComparisonOperation(op);
  const auto arithmetic = scalarArithmeticOperation(op);
  const bool booleanResult = comparison != zc::none ||
                             arithmetic == PrimitiveOperation::LogicalAnd ||
                             arithmetic == PrimitiveOperation::LogicalOr;
  const auto operation = comparison != zc::none ? comparison : arithmetic;
  if (operation == zc::none || (!booleanResult && isConditionPosition(input.boundModule, node))) {
    return zc::none;
  }
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  const auto leftFact = factEntry(nodeTypes, left);
  const auto rightFact = factEntry(nodeTypes, right);
  if (leftFact == zc::none || rightFact == zc::none) return zc::none;
  const auto operand = ZC_ASSERT_NONNULL(leftFact).value;
  if (operand != ZC_ASSERT_NONNULL(rightFact).value) return zc::none;
  if (!booleanResult && parametricArithmeticBinary(input, node, nodeTypes) != zc::none) {
    return PrimitiveBinaryOperationShape{left, right, operand, operand,
                                         ZC_ASSERT_NONNULL(operation)};
  }
  const auto kind = primitiveKindOf(input.semanticTypes, operand);
  if (kind == zc::none ||
      !primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operation), ZC_ASSERT_NONNULL(kind))) {
    return zc::none;
  }
  const auto result = booleanResult ? internBoolPrimitiveType(input.semanticTypes)
                                    : zc::Maybe<identity::SemanticTypeId>(operand);
  if (result == zc::none) return zc::none;
  const auto declared = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  if (declared != zc::none && declared != result) return zc::none;
  return PrimitiveBinaryOperationShape{left, right, operand, ZC_ASSERT_NONNULL(result),
                                       ZC_ASSERT_NONNULL(operation)};
}

zc::Maybe<PrimitiveUnaryOperationShape> primitiveUnaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const auto unaryOperator =
      static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
  auto kind = OperatorKind::fromUnary(unaryOperator);
  if (kind == zc::none) return zc::none;
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<PrimitiveOperation>()) return zc::none;
  const auto operation = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return zc::none;
  // The operand is a value reference (parameter or owner local) or a scalar
  // literal. At least one must be a reference; a literal-only unary has no
  // place to lower and is left unsupported.
  auto referenceType = [&](ast::NodeId operandNode) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    auto parameter = callableParameterReferenceType(input, operandNode);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operandNode, nodeTypes);
  };
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
    operandType = referenceType(operand);
  } else if (isScalarLiteral(tree.node(operand).kind)) {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { operandType = entry.value; }
  }
  if (operandType == zc::none) { return zc::none; }
  identity::SemanticTypeId operandTypeValue;
  ZC_IF_SOME(value, operandType) { operandTypeValue = value; }
  auto operandKind = primitiveKindOf(input.semanticTypes, operandTypeValue);
  if (operandKind == zc::none ||
      !primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
    return zc::none;
  }
  // Prefix increment/decrement (`++x` / `--x`) writes to its operand, so the
  // operand must be a mutable owner local. Parameters and non-mut locals are
  // capability gaps the HIR write path cannot lower yet; the postfix path
  // applies the same gate.
  if ((operation == PrimitiveOperation::PreIncrement ||
       operation == PrimitiveOperation::PreDecrement) &&
      !isMutableOwnerLocal(input.boundModule, operand)) {
    return zc::none;
  }
  // LogicalNot produces bool; the arithmetic unary operators produce the
  // operand type.
  if (operation == PrimitiveOperation::LogicalNot) {
    auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
    if (boolType == zc::none) return zc::none;
    return PrimitiveUnaryOperationShape{operand, operandTypeValue, ZC_ASSERT_NONNULL(boolType),
                                        operation};
  }
  return PrimitiveUnaryOperationShape{operand, operandTypeValue, operandTypeValue, operation};
}

}  // namespace zomlang::compiler::checker::body::detail
