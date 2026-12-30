// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {
namespace {

using ast::SyntaxKind;

checked::PlaceRoot cloneRoot(const checked::PlaceRoot& root) {
  ZC_SWITCH_ONEOF(root.variant()) {
    ZC_CASE_ONEOF(value, checked::DefinitionPlaceRoot) { return checked::PlaceRoot(value); }
    ZC_CASE_ONEOF(value, checked::OwnerLocalPlaceRoot) { return checked::PlaceRoot(value); }
    ZC_CASE_ONEOF(value, checked::CallableParameterPlaceRoot) { return checked::PlaceRoot(value); }
    ZC_CASE_ONEOF(value, checked::DereferencePlaceRoot) { return checked::PlaceRoot(value); }
    ZC_CASE_ONEOF(value, checked::TemporaryPlaceRoot) { return checked::PlaceRoot(value); }
  }
  ZC_UNREACHABLE
}

zc::Vector<checked::PlaceProjection> cloneProjections(const checked::CheckedPlaceFact& place) {
  zc::Vector<checked::PlaceProjection> projections(place.projections.size() + 1);
  for (const auto& projection : place.projections) {
    ZC_SWITCH_ONEOF(projection.variant()) {
      ZC_CASE_ONEOF(value, checked::FieldProjection) {
        projections.add(checked::PlaceProjection(value));
        break;
      }
      ZC_CASE_ONEOF(value, checked::TupleIndexProjection) {
        projections.add(checked::PlaceProjection(value));
        break;
      }
      ZC_CASE_ONEOF(value, checked::IndexProjection) {
        projections.add(checked::PlaceProjection(value));
        break;
      }
    }
  }
  return projections;
}

bool isIntegerIndexType(const type::SemanticTypeStore& semanticTypes,
                        identity::SemanticTypeId type) {
  const auto kind = primitiveKindOf(semanticTypes, type);
  return kind != zc::none && ZC_ASSERT_NONNULL(kind) >= type::semantic::PrimitiveKind::I8 &&
         ZC_ASSERT_NONNULL(kind) <= type::semantic::PrimitiveKind::Usize;
}

zc::Maybe<checked::CheckedPlaceFact> indexBasePlace(
    const BodyCheckingInput& input, ast::NodeId base, identity::SemanticTypeId type,
    zc::ArrayPtr<const checked::PlaceFactMap::Entry> places) {
  if (input.boundModule.tree().node(base).kind == SyntaxKind::IdentExpr) {
    const auto& bindings = input.boundModule.bindings();
    ZC_IF_SOME(local, resolvedOwnerLocal(bindings, base)) {
      return checked::CheckedPlaceFact{
          base, checked::PlaceRoot(checked::OwnerLocalPlaceRoot{local}), {},
          type, isMutableOwnerLocalBinding(input.boundModule, local),    true};
    }
    ZC_IF_SOME(parameter, resolvedCallableParameter(bindings, base)) {
      return checked::CheckedPlaceFact{
          base, checked::PlaceRoot(checked::CallableParameterPlaceRoot{parameter}), {}, type, false,
          true};
    }
    ZC_IF_SOME(definition, resolvedDefinition(bindings, base)) {
      auto record = input.identities.definition(definition);
      if (record != zc::none) {
        ZC_IF_SOME(entry, record) {
          const auto kind = entry.record().kind();
          if (kind == identity::DefinitionKind::Constant ||
              kind == identity::DefinitionKind::Static) {
            bool writable = false;
            ZC_IF_SOME(signatureValue, valueSignatureOf(input.signatureFacts,
                                                        &input.importedSignatures, definition)) {
              writable = kind == identity::DefinitionKind::Static &&
                         signatureValue.mutability == type::semantic::Mutability::Mutable;
            }
            return checked::CheckedPlaceFact{
                base,     checked::PlaceRoot(checked::DefinitionPlaceRoot{definition}),
                {},       type,
                writable, true};
          }
        }
      }
    }
  }
  ZC_IF_SOME(entry, factEntry(places, base)) {
    const auto& value = entry.value;
    if (value.type == type) {
      return checked::CheckedPlaceFact{base,       cloneRoot(value.root), cloneProjections(value),
                                       value.type, value.mutablePlace,    value.movable};
    }
  }
  return zc::none;
}

struct ReadIndexShape final {
  checked::CheckedPlaceFact basePlace;
  bool writing;
  ast::NodeId baseNode;
  identity::SemanticTypeId collectionType;
  ast::NodeId indexNode;
  identity::SemanticTypeId indexType;
  identity::SemanticTypeId elementType;
  uint64_t fixedLength;
};

bool inBoundsPosition(const ReadIndexShape& shape,
                      zc::ArrayPtr<const checked::LiteralFactMap::Entry> literals) {
  ZC_IF_SOME(entry, factEntry(literals, shape.indexNode)) {
    ZC_IF_SOME(integer, entry.value.literal.integerValue()) {
      if (integer.sign == signature::IntegerSign::Negative ||
          integer.magnitude.size() > sizeof(uint32_t)) {
        return false;
      }
      uint32_t position = 0;
      for (const auto byte : integer.magnitude) { position = (position << 8) | byte; }
      return position < shape.fixedLength;
    }
  }
  return false;
}

zc::Maybe<ReadIndexShape> readIndexShape(const BodyCheckingInput& input, ast::NodeId node,
                                         zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                                         zc::ArrayPtr<const checked::PlaceFactMap::Entry> places) {
  const auto& tree = input.boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeId base(syntax.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId index(syntax.payload.words[ast::kIndexExpressionIndexWord]);
  const auto baseType = factEntry(nodeTypes, base);
  const auto indexType = factEntry(nodeTypes, index);
  if (baseType == zc::none || indexType == zc::none) return zc::none;
  const auto collection = ZC_ASSERT_NONNULL(baseType).value;
  const auto subscript = ZC_ASSERT_NONNULL(indexType).value;
  if (!isIntegerIndexType(input.semanticTypes, subscript)) return zc::none;

  auto basePlace = indexBasePlace(input, base, collection, places);
  if (basePlace == zc::none) return zc::none;
  const bool writing = isIndexAssignmentTarget(tree, node) || isUpdateOperand(tree, node);
  if (writing && ZC_ASSERT_NONNULL(basePlace).projections.empty() &&
      tree.node(base).kind == SyntaxKind::IdentExpr && !ZC_ASSERT_NONNULL(basePlace).mutablePlace) {
    return zc::none;
  }
  const auto lookup = lookupTypeData(input, collection);
  if (lookup == zc::none) return zc::none;
  const auto& data = ZC_ASSERT_NONNULL(lookup);
  zc::Maybe<identity::SemanticTypeId> element;
  uint64_t fixedLength = 0;
  if (data.is<type::semantic::FixedArrayTypeData>()) {
    const auto& array = data.get<type::semantic::FixedArrayTypeData>();
    element = array.element;
    fixedLength = array.length;
  } else if (!writing && !isBorrowOperand(tree, node)) {
    if (data.is<type::semantic::DynamicArrayTypeData>()) {
      element = data.get<type::semantic::DynamicArrayTypeData>().element;
    } else if (data.is<type::semantic::SliceTypeData>()) {
      element = data.get<type::semantic::SliceTypeData>().element;
    }
  }
  ZC_IF_SOME(value, element) {
    return ReadIndexShape{zc::mv(ZC_ASSERT_NONNULL(basePlace)),
                          writing,
                          base,
                          collection,
                          index,
                          subscript,
                          value,
                          fixedLength};
  }
  return zc::none;
}

}  // namespace

bool isIndexAssignmentTarget(const ast::Tree& tree, ast::NodeId node) {
  const auto parent = tree.parentOf(node);
  return tree.contains(parent) && tree.node(parent).kind == SyntaxKind::AssignmentExpr &&
         ast::NodeId(tree.node(parent).payload.words[ast::kAssignmentExprLhsWord]) == node;
}

bool isProjectionBase(const ast::Tree& tree, ast::NodeId node) {
  const auto parent = tree.parentOf(node);
  if (!tree.contains(parent)) return false;
  const auto& syntax = tree.node(parent);
  if (syntax.kind == SyntaxKind::MemberExpression) {
    return ast::NodeId(syntax.payload.words[ast::kMemberExpressionObjectWord]) == node;
  }
  return syntax.kind == SyntaxKind::IndexExpression &&
         ast::NodeId(syntax.payload.words[ast::kIndexExpressionObjectWord]) == node;
}

CheckOutcome BodyCheckingContext::checkReadIndex(const BodyProductionSite& site,
                                                 TypeHint& producedType) {
  auto shape = readIndexShape(input, site.node, nodeTypes.asPtr(), places.asPtr());
  if (shape == zc::none) return rejectUnsupported(site);
  auto& value = ZC_ASSERT_NONNULL(shape);
  if (value.writing && !value.basePlace.mutablePlace) {
    return rejectImmutablePlace(site, value.baseNode);
  }
  const bool borrowed = isBorrowOperand(syntaxTree, site.node);
  const bool projected = isProjectionBase(syntaxTree, site.node);
  const bool readsElement = !value.writing && !borrowed && !projected;
  const bool literal = syntaxTree.node(value.indexNode).kind == SyntaxKind::IntLiteral;
  const bool movable =
      literal && value.basePlace.movable && inBoundsPosition(value, literals.asPtr());
  // An unknown index can alias a moved slot, including through a borrow.
  auto evidence = copyEvidence(input, value.elementType);
  if (!movable && evidence == zc::none) return rejectUnsupported(site);
  auto receiverType = value.collectionType;
  auto accessResult = value.elementType;
  if (value.writing) {
    const auto receiverReference =
        internTypeData(input, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                  type::semantic::Mutability::Mutable, value.collectionType}));
    const auto elementReference =
        internTypeData(input, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                  type::semantic::Mutability::Mutable, value.elementType}));
    if (receiverReference == zc::none || elementReference == zc::none) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Index)));
    }
    receiverType = ZC_ASSERT_NONNULL(receiverReference);
    accessResult = ZC_ASSERT_NONNULL(elementReference);
  }
  producedType = value.elementType;
  zc::Maybe<checked::CoercionAdjustment> noBaseAdjustment;
  zc::Maybe<checked::CheckedArgumentFact> receiver;
  receiver = checked::CheckedArgumentFact{value.baseNode, value.collectionType, receiverType,
                                          zc::mv(noBaseAdjustment)};
  zc::Maybe<signature::ReceiverMode> receiverMode =
      value.writing ? signature::ReceiverMode::Mutable : signature::ReceiverMode::Shared;
  zc::Vector<checked::ReceiverAdjustmentStep> adjustmentSteps;
  adjustmentSteps.add(value.writing ? checked::ReceiverAdjustmentStep::BorrowMutable
                                    : checked::ReceiverAdjustmentStep::BorrowShared);
  zc::Maybe<checked::ReceiverAdjustment> receiverAdjustment;
  receiverAdjustment = checked::ReceiverAdjustment{
      value.collectionType, receiverType, zc::mv(adjustmentSteps), site.key.sourceSpan.clone()};
  zc::Vector<checked::CheckedArgumentFact> arguments;
  zc::Maybe<checked::CoercionAdjustment> noIndexAdjustment;
  arguments.add(checked::CheckedArgumentFact{value.indexNode, value.indexType, value.indexType,
                                             zc::mv(noIndexAdjustment)});
  zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
  zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
  zc::Maybe<identity::SemanticTypeId> noRaises;
  calls.add(checked::CallFactMap::Entry{
      site.node,
      checked::TypedCallFact{
          site.node,
          checked::CheckedCallEnvelope{
              checked::SelectedCallable(checked::PrimitiveCallable{
                  value.writing ? PrimitiveOperation::IndexMut : PrimitiveOperation::Index}),
              value.collectionType, zc::mv(receiver), zc::mv(receiverMode),
              zc::mv(receiverAdjustment), zc::mv(arguments), accessResult, accessResult,
              zc::mv(noSubstitutions), zc::mv(noWitnesses), zc::mv(noRaises)},
          site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  auto projections = zc::mv(value.basePlace.projections);
  projections.add(checked::PlaceProjection(checked::IndexProjection{value.indexNode}));
  const bool writable = (value.writing || borrowed || projected) && value.basePlace.mutablePlace;
  places.add(checked::PlaceFactMap::Entry{
      site.node,
      checked::CheckedPlaceFact{site.node, zc::mv(value.basePlace.root), zc::mv(projections),
                                value.elementType, writable, movable && evidence == zc::none},
      {}});
  indexes.add(checked::IndexFactMap::Entry{
      site.node,
      checked::CheckedIndexFact{
          site.node, value.collectionType, value.indexType, value.elementType,
          value.writing ? checked::IndexAccessMode::MutablePlace : checked::IndexAccessMode::Read,
          accessResult},
      zc::Array<uint8_t>()});
  if (!readsElement || literal) return {};
  ZC_IF_SOME(copy, evidence) {
    markerObligations.add(checked::MarkerObligationFactMap::Entry{
        site.node,
        checked::MarkerObligationFact{
            site.node, value.elementType,
            input.standardMarkers.definition(source::core::CoreSemanticRole::Copy),
            checked::Polarity::Positive, zc::mv(copy)},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkProjectedField(const BodyProductionSite& site,
                                                      TypeHint& producedType) {
  const auto& syntax = syntaxTree.node(site.node);
  const ast::NodeId base(syntax.payload.words[ast::kMemberExpressionObjectWord]);
  if (static_cast<ast::MemberAccessKind>(syntax.payload.words[ast::kMemberExpressionAccessWord]) !=
          ast::MemberAccessKind::Dot ||
      !syntaxTree.contains(base)) {
    return checkDereferencedField(site, producedType);
  }
  const auto baseKind = syntaxTree.node(base).kind;
  const bool baseIsProjection =
      baseKind == SyntaxKind::MemberExpression || baseKind == SyntaxKind::IndexExpression;
  if (baseKind != SyntaxKind::IdentExpr && !baseIsProjection) {
    return checkDereferencedField(site, producedType);
  }
  const auto name =
      syntaxTree.ident(ast::IdentId(syntax.payload.words[ast::kMemberExpressionPropertyWord]));
  const auto emitFieldAccess = [&](identity::SemanticTypeId receiverType,
                                   checked::CheckedPlaceFact&& receiver) -> bool {
    ZC_IF_SOME(data, lookupTypeData(input, receiverType)) {
      if (!data.is<type::semantic::NominalTypeData>()) return false;
      ZC_IF_SOME(field,
                 nominalFieldShape(input, data.get<type::semantic::NominalTypeData>(), name)) {
        auto projections = cloneProjections(receiver);
        projections.add(checked::PlaceProjection(checked::FieldProjection{field.definition}));
        members.add(checked::MemberFactMap::Entry{
            site.node,
            checked::CheckedMemberFact{site.node, receiverType, field.definition, field.type,
                                       zc::none},
            {}});
        places.add(checked::PlaceFactMap::Entry{
            site.node,
            checked::CheckedPlaceFact{site.node, cloneRoot(receiver.root), zc::mv(projections),
                                      field.type, receiver.mutablePlace && field.mutableField,
                                      receiver.movable},
            {}});
        producedType = field.type;
        return true;
      }
    }
    return false;
  };
  if (baseKind == SyntaxKind::IdentExpr) {
    ZC_IF_SOME(definition, resolvedDefinition(input.boundModule.bindings(), base)) {
      auto record = input.identities.definition(definition);
      if (record != zc::none) {
        bool moduleValue = false;
        bool mutableBinding = false;
        ZC_IF_SOME(entry, record) {
          const auto kind = entry.record().kind();
          moduleValue = kind == identity::DefinitionKind::Constant ||
                        kind == identity::DefinitionKind::Static;
          if (moduleValue && kind == identity::DefinitionKind::Static) {
            ZC_IF_SOME(signatureValue, valueSignatureOf(input.signatureFacts,
                                                        &input.importedSignatures, definition)) {
              mutableBinding = signatureValue.mutability == type::semantic::Mutability::Mutable;
            }
          }
        }
        if (moduleValue) {
          ZC_IF_SOME(baseType, typeOf(base)) {
            checked::CheckedPlaceFact receiver{
                base,
                checked::PlaceRoot(checked::DefinitionPlaceRoot{definition}),
                {},
                baseType,
                mutableBinding,
                true};
            if (emitFieldAccess(baseType, zc::mv(receiver))) return {};
          }
          return checkDereferencedField(site, producedType);
        }
      }
    }
    return checkDereferencedField(site, producedType);
  }
  if (baseIsProjection) {
    ZC_IF_SOME(entry, factEntry(places.asPtr(), base)) {
      const auto& receiver = entry.value;
      const bool fromConstant = receiver.root.variant().is<checked::DefinitionPlaceRoot>();
      if (fromConstant || enclosingClosure(input, site.node) != zc::none) {
        checked::CheckedPlaceFact receiverCopy{
            base,          cloneRoot(receiver.root), cloneProjections(receiver),
            receiver.type, receiver.mutablePlace,    receiver.movable};
        if (emitFieldAccess(receiver.type, zc::mv(receiverCopy))) return {};
      }
    }
  }
  return checkDereferencedField(site, producedType);
}

}  // namespace zomlang::compiler::checker::body::detail
